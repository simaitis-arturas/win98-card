/* r592.c - the Ricoh R5C592 Memory Stick host controller, polled: mshost.h.
 * Follows docs/R5C592-MS-NOTES.md (what Linux r592.c does), sections in
 * [brackets]. No DMA, no interrupt: PIO through the 512-byte FIFO. */
#include "mshost.h"
#include "r592.h"

#define TPC_TIMEOUT_US  1000000     /* [3.2] RDY / CED wait */

static u32 rd(ms_host *h, unsigned off) { return hal_r32(&h->c, off); }
static void wr(ms_host *h, unsigned off, u32 v) { hal_w32(&h->c, off, v); }
static void set_bits(ms_host *h, unsigned off, u32 b) { wr(h, off, rd(h, off) | b); }
static void clr_bits(ms_host *h, unsigned off, u32 b) { wr(h, off, rd(h, off) & ~b); }

static void stall_ms(ms_host *h, unsigned ms)
{
    while (ms--)
        hal_stall(&h->c, 1000);
}

/* [2.1] the bus mode: the host side only */
void msh_mode(ms_host *h, int parallel)
{
    if (parallel) {
        set_bits(h, R592_POWER, R592_POWER_20);
        clr_bits(h, R592_IO, R592_IO_SERIAL1 | R592_IO_SERIAL2);
        wr(h, R592_IO_MODE, R592_IO_MODE_PARALLEL);
    } else {
        wr(h, R592_IO_MODE, R592_IO_MODE_SERIAL);
        clr_bits(h, R592_POWER, R592_POWER_20);
    }
}

/* [2.1] host reset, card stays powered */
static void host_reset(ms_host *h)
{
    set_bits(h, R592_IO, R592_IO_RESET);
    stall_ms(h, 100);
    msh_mode(h, h->d.parallel);
}

/* [2.1] power the card up from scratch: serial, card registers reset */
void msh_power_on(ms_host *h)
{
    wr(h, R592_POWER, 0);
    stall_ms(h, 10);
    wr(h, R592_POWER, R592_POWER_ON);
    set_bits(h, R592_IO, R592_IO_RESET);
    stall_ms(h, 100);
    msh_mode(h, 0);
}

void msh_power_off(ms_host *h)
{
    wr(h, R592_POWER, 0);
}

/* [7.2] quiesce: no DMA, no IRQ enables, nothing pending, power off */
void msh_start(ms_host *h)
{
    clr_bits(h, R592_FIFO_DMA_SETTINGS, R592_FIFO_DMA_ENABLE);
    clr_bits(h, R592_REG_MSC, R592_REG_MSC_EN_MASK);
    clr_bits(h, R592_REG_MSC, R592_REG_MSC_ACK_MASK);
    wr(h, R592_POWER, 0);
}

int msh_present(ms_host *h)
{
    return (rd(h, R592_REG_MSC) & R592_REG_MSC_PRSNT) != 0;
}

/* [3.2] one TPC */
int msh_tpc(ms_host *h, unsigned code, const u8 *out, u8 *in, unsigned len, int need_int, u8 *int_reg)
{
    /* RDY only: Linux also waits for STATUS bit 29 ("CED") on need_int TPCs,
     * but a PRO card raises BREQ, not CED, between pages (MSPRO-NOTES 5.4);
     * the card's INT is read separately (STATUS bits 16..19 or GET_INT) */
    u32 want = R592_STATUS_RDY, st, t;
    unsigned i, k;
    int write = code >= 8;

    if (len > 512)
        return MS_ERANGE;
    if (!(rd(h, R592_REG_MSC) & R592_REG_MSC_PRSNT))
        return MS_ENOCARD;
    if (write)
        set_bits(h, R592_IO, R592_IO_DIRECTION);
    else
        clr_bits(h, R592_IO, R592_IO_DIRECTION);
    if (!(rd(h, R592_REG_MSC) & R592_REG_MSC_FIFO_EMPTY)) {
        host_reset(h);
        if (!(rd(h, R592_REG_MSC) & R592_REG_MSC_FIFO_EMPTY)) {
            ms_trace(h, TR_FIFO, code);
            return MS_EFIFO;
        }
    }
    /* [3.3] the FIFO is big endian: the first byte in bits 31..24 */
    if (write)
        for (i = 0; i < len; i += 4) {
            u32 v = 0;
            for (k = 0; k < 4; k++)
                if (i + k < len)
                    v |= (u32)out[i + k] << (24 - 8 * k);
            wr(h, R592_FIFO_PIO, v);
        }
    wr(h, R592_TPC_EXEC, ((u32)code << 28) | R592_TPC_EXEC_BIG_FIFO | ((u32)len << 16));
    for (t = 0;; t += 10) {
        st = rd(h, R592_STATUS);
        if (st & (R592_STATUS_SEND_ERR | R592_STATUS_RECV_ERR)) {
            ms_trace(h, TR_TPC_ERR, (code << 16) | (st >> 16));
            return MS_EIO;
        }
        if ((st & want) == want)
            break;
        if (t >= TPC_TIMEOUT_US) {
            ms_trace(h, TR_TPC_TIME, code << 16);
            return MS_ETIMEOUT;
        }
        hal_stall(&h->c, 10);
    }
    st = rd(h, R592_STATUS);
    if (st & (R592_STATUS_SEND_ERR | R592_STATUS_RECV_ERR))
        return MS_EIO;
    if (!write)
        for (i = 0; i < len; i += 4) {
            u32 v = rd(h, R592_FIFO_PIO);
            for (k = 0; k < 4; k++)
                if (i + k < len)
                    in[i + k] = (u8)(v >> (24 - 8 * k));
        }
    /* [3.4] parallel mode: the card's INT comes with the status */
    if (need_int && int_reg && h->d.parallel)
        *int_reg = (u8)(((st & R592_STATUS_P_CMDNACK) ? MS_INT_CMDNK : 0) |
                        ((st & R592_STATUS_P_BREQ) ? MS_INT_BREQ : 0) |
                        ((st & R592_STATUS_P_INTERR) ? MS_INT_ERR : 0) |
                        ((st & R592_STATUS_P_CED) ? MS_INT_CED : 0));
    clr_bits(h, R592_REG_MSC, R592_REG_MSC_LED);
    return MS_OK;
}
