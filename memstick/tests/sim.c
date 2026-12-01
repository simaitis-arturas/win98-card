/* sim.c - see sim.h */
#include <stdlib.h>
#include <string.h>
#include "sim.h"
#include "r592.h"

sim S;

#define IO_DEFAULT 0x44550000u      /* bits 16, 18, 20, 22, 26, 30 after reset */
#define DATA(pba, pg) (S.data + ((size_t)(pba) * SIM_PAGES + (pg)) * 512)
#define EXTRA(pba, pg) (S.extra + ((size_t)(pba) * SIM_PAGES + (pg)) * 4)

unsigned char sim_pattern(unsigned lba, unsigned page, unsigned i, int alt)
{
    return (unsigned char)(lba * 7 + page * 13 + i + (alt ? 0x55 : 0));
}

static void block(unsigned pba, unsigned char ovw, unsigned char mgmt, unsigned lba, int alt)
{
    unsigned pg, i;
    for (pg = 0; pg < SIM_PAGES; pg++) {
        unsigned char *e = EXTRA(pba, pg);
        e[0] = ovw;
        e[1] = mgmt;
        e[2] = (unsigned char)(lba >> 8);
        e[3] = (unsigned char)lba;
        if (lba != 0xFFFF)
            for (i = 0; i < 512; i++)
                DATA(pba, pg)[i] = sim_pattern(lba, pg, i, alt);
    }
}

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }
static void put32(unsigned char *p, unsigned long v) { put16(p, (unsigned)(v >> 16)); put16(p + 2, (unsigned)v); }

static void card_reset(void)
{
    memset(S.regs, 0, sizeof(S.regs));
    S.regs[0x10] = MS_SYS_BAMD;
    S.card_parallel = 0;
    S.intreg = S.pro ? MS_INT_CED : 0;      /* a PRO card is ready after power-up */
    S.pro_cmd = 0;
}

/* PRO: the INT for the next page of the running command */
static void pro_next(void)
{
    if (!S.pro_left) {
        S.pro_cmd = 0;
        S.intreg = MS_INT_CED;
    } else if (S.pro_cmd == MSPRO_CMD_READ_DATA && (int)S.pro_addr == S.pro_err)
        S.intreg = MS_INT_CED | MS_INT_ERR;
    else
        S.intreg = MS_INT_BREQ;
}

static void pro_cmd(unsigned char c)
{
    unsigned count = (S.regs[0x11] << 8) | S.regs[0x12];
    unsigned addr = ((unsigned)S.regs[0x13] << 24) | (S.regs[0x14] << 16) | (S.regs[0x15] << 8) | S.regs[0x16];
    unsigned limit = c == MSPRO_CMD_READ_ATRB ? sizeof(S.attr) / 512 : S.pro_sectors;
    if (c == MSPRO_CMD_STOP) {
        S.pro_cmd = 0;
        S.stops++;
        S.intreg = MS_INT_CED;
        return;
    }
    if ((c != MSPRO_CMD_READ_DATA && c != MSPRO_CMD_READ_ATRB && c != MSPRO_CMD_WRITE_DATA) || !count ||
        addr >= limit || count > limit - addr || (c == MSPRO_CMD_WRITE_DATA && S.pro_wp)) {
        S.intreg = MS_INT_CED | MS_INT_CMDNK;
        return;
    }
    S.pro_cmd = c;
    S.pro_addr = addr;
    S.pro_left = count;
    pro_next();
}

void sim_new_card(void)
{
    unsigned pba, lba, b;
    free(S.data);
    free(S.extra);
    free(S.pro_data);
    memset(&S, 0, sizeof(S));
    S.data = malloc((size_t)SIM_BLOCKS * SIM_PAGES * 512);
    S.extra = malloc((size_t)SIM_BLOCKS * SIM_PAGES * 4);
    memset(S.data, 0xFF, (size_t)SIM_BLOCKS * SIM_PAGES * 512);
    S.uncorr_pba = S.corr_pba = -1;
    S.id[0] = S.id[1] = S.id[2] = S.id[3] = 0;   /* MS Duo: 00/00/00 */
    S.present = 1;
    S.io = IO_DEFAULT;
    S.msc = R592_REG_MSC_EN_MASK | 0x0300;     /* enables and stale events: the driver clears them */
    card_reset();

    /* every block free to start with */
    for (pba = 0; pba < SIM_BLOCKS; pba++)
        block(pba, 0xF8, 0x3C, 0xFFFF, 0);
    /* boot blocks 0 and 1: system flag clear */
    for (b = 0; b < 2; b++) {
        unsigned char *p = DATA(b, 0), *l = DATA(b, 1);
        block(b, 0xF8, 0x38, 0xFFFF, 0);
        memset(p, 0, 512);
        put16(p + 0x000, 0x0001);
        put32(p + 0x170, 0);            /* disabled block list: page 1 */
        put32(p + 0x174, 6);            /* three entries */
        put16(p + 0x1A2, SIM_PAGES / 2);
        put16(p + 0x1A4, SIM_BLOCKS);
        put16(p + 0x1A6, SIM_BLOCKS - 24);
        put16(p + 0x1A8, 512);
        p[0x1D3] = 1;
        memset(l, 0xFF, 512);
        put16(l + 0, 5);
        put16(l + 2, 700);
        put16(l + 4, 5000);             /* beyond the card: ignored */
    }
    /* PBA 5 and 700 are factory bad: no valid data on them */
    block(5, 0x78, 0x3C, 33, 1);
    block(700, 0x78, 0x3C, 600, 1);

    /* zone 0: logical 0..493 on PBA 6.. (logical 100 never written) */
    for (lba = 0, pba = 6; lba < 494; lba++) {
        if (lba == 100)
            continue;
        block(pba++, lba == 20 ? 0xE8 : 0xF8, 0x3C, lba, 0);
    }
    /* the cases the map must get right */
    block(500, 0xE8, 0x3C, 10, 1);      /* newer copy of 10, UDST clear: it wins */
    block(501, 0xF8, 0x3C, 20, 1);      /* copy of 20, UDST set; the old one (clear) wins */
    block(502, 0x78, 0x3C, 30, 1);      /* bad block claiming 30 */
    block(503, 0xF8, 0x30, 40, 1);      /* system block claiming 40 */
    block(504, 0xF8, 0x34, 50, 1);      /* temporary table claiming 50 */
    block(505, 0xF8, 0x3C, 600, 1);     /* zone 1's logical block in zone 0 */

    /* zone 1: logical 494..989 on PBA 512.. (700 is bad) */
    for (lba = 494, pba = 512; lba < 990; lba++, pba++) {
        if (pba == 700)
            pba++;
        block(pba, 0xF8, 0x3C, lba, 0);
    }
}

unsigned char sim_pro_pattern(unsigned sector, unsigned i)
{
    return (unsigned char)((sector * 3 + i) ^ 0x5A);
}

void sim_new_pro_card(void)
{
    unsigned i;
    free(S.data);
    free(S.extra);
    free(S.pro_data);
    memset(&S, 0, sizeof(S));
    S.pro = 1;
    S.pro_err = -1;
    S.uncorr_pba = S.corr_pba = -1;
    S.id[0] = 0x01;                     /* type PRO, category 0, class 0 */
    S.present = 1;
    S.io = IO_DEFAULT;
    S.pro_sectors = 500 * 32;           /* user_block_count 500 x block_size 32 */
    S.pro_data = malloc((size_t)S.pro_sectors * 512);
    for (i = 0; i < S.pro_sectors * 512u; i++)
        S.pro_data[i] = sim_pro_pattern(i / 512, i % 512);
    /* attribute area: header in page 0, system information and device
     * information in page 1 (so the driver must read a second page) */
    put16(S.attr + 0x00, 0xA5C3);
    S.attr[4] = 2;
    put32(S.attr + 0x10, 0x200);        /* SYSINFO at byte 0x200, 96 bytes */
    put32(S.attr + 0x14, 96);
    S.attr[0x18] = 0x10;
    put32(S.attr + 0x1C, 0x260);        /* DEVINFO at 0x260, 16 bytes */
    put32(S.attr + 0x20, 16);
    S.attr[0x24] = 0x30;
    put16(S.attr + 0x200 + 0x02, 32);   /* block_size */
    put16(S.attr + 0x200 + 0x04, 512);  /* block_count */
    put16(S.attr + 0x200 + 0x06, 500);  /* user_block_count */
    put16(S.attr + 0x200 + 0x08, 0x2000);
    put16(S.attr + 0x200 + 0x2C, 512);  /* unit_size */
    card_reset();
}

void sim_remove(void)
{
    S.present = 0;
}

/* ---------------------------------------------------------------- card */

static void card_cmd(unsigned char c)
{
    if (S.pro) {
        pro_cmd(c);
        return;
    }
    if (c == MS_CMD_RESET) {
        card_reset();
        S.intreg = MS_INT_CED;
        return;
    }
    if (c == MS_CMD_BLOCK_READ) {
        unsigned pba = (S.regs[0x12] << 8) | S.regs[0x13], cp = S.regs[0x14], pg = S.regs[0x15];
        if (pba >= SIM_BLOCKS || pg >= SIM_PAGES || (cp != MS_CP_PAGE && cp != MS_CP_EXTRA)) {
            S.intreg = MS_INT_CED | MS_INT_CMDNK;
            return;
        }
        memcpy(S.regs + 0x16, EXTRA(pba, pg), 4);
        if (cp == MS_CP_PAGE)
            memcpy(S.page, DATA(pba, pg), 512);
        S.page_reads++;
        S.regs[3] = 0;
        S.intreg = MS_INT_CED | MS_INT_BREQ;
        if ((int)pba == S.uncorr_pba && (int)pg == S.uncorr_page && S.uncorr_times) {
            if (S.uncorr_times > 0)
                S.uncorr_times--;
            S.regs[3] = 0x10;           /* UCDT */
            S.intreg = MS_INT_CED | MS_INT_ERR;
            memset(S.page, 0xEE, 512);
        } else if ((int)pba == S.corr_pba && (int)pg == S.corr_page) {
            S.regs[3] = 0x20;           /* DTER: corrected */
            S.intreg = MS_INT_CED | MS_INT_ERR;
        }
        return;
    }
    S.intreg = MS_INT_CED | MS_INT_CMDNK;
}

static void fifo_out(const unsigned char *p, unsigned n)
{
    memcpy(S.fifo, p, n);
    S.fifo_len = (n + 3) & ~3u;
    S.fifo_pos = 0;
}

static void execute(unsigned v)
{
    unsigned tpc = v >> 28, len = (v >> 16) & 0x3FF, write = tpc >= 8;
    unsigned char d[512];
    int host_par = S.io_mode == R592_IO_MODE_PARALLEL;
    S.tpcs++;
    S.status = 0;
    if (!S.present || (S.power & 3) != 3)
        return;                         /* nobody answers: RDY never comes */
    if (!(v & R592_TPC_EXEC_BIG_FIFO) || len > 512 || write != !!(S.io & R592_IO_DIRECTION) ||
        host_par != S.card_parallel) {
        S.status = write ? R592_STATUS_SEND_ERR : R592_STATUS_RECV_ERR;
        S.fifo_len = S.fifo_pos = 0;
        return;
    }
    if (write) {
        if (S.fifo_len < len) {
            S.status = R592_STATUS_SEND_ERR;
            return;
        }
        memcpy(d, S.fifo, len);
        S.fifo_len = S.fifo_pos = 0;
    }
    switch (tpc) {
    case TPC_SET_RW_REG_ADRS:
        S.r_off = d[0];
        S.r_len = d[1];
        S.w_off = d[2];
        S.w_len = d[3];
        break;
    case TPC_WRITE_REG: {
        unsigned i;
        for (i = 0; i < len && S.w_off + i < sizeof(S.regs); i++)
            S.regs[S.w_off + i] = d[i];
        break;
    }
    case TPC_SET_CMD:
        card_cmd(d[0]);
        break;
    case TPC_READ_REG: {
        unsigned i;
        unsigned char r[32];
        for (i = 0; i < len; i++) {
            unsigned a = S.r_off + i;
            r[i] = a >= 4 && a < 8 ? S.id[a - 4] : a < sizeof(S.regs) ? S.regs[a] : 0;
            if (a == 1)
                r[i] = S.intreg;
            if (a == 2 && S.pro)
                r[i] = S.pro_wp ? 0x01 : 0x00;
        }
        fifo_out(r, len);
        break;
    }
    case TPC_GET_INT:
        fifo_out(&S.intreg, 1);
        break;
    case TPC_READ_LONG_DATA:
        if (S.pro) {
            if ((S.pro_cmd != MSPRO_CMD_READ_DATA && S.pro_cmd != MSPRO_CMD_READ_ATRB) || !S.pro_left ||
                !(S.intreg & MS_INT_BREQ) || len != 512) {
                S.status = R592_STATUS_RECV_ERR;
                return;
            }
            fifo_out(S.pro_cmd == MSPRO_CMD_READ_ATRB ? S.attr + S.pro_addr * 512
                                                       : S.pro_data + (size_t)S.pro_addr * 512, 512);
            S.pro_addr++;
            S.pro_left--;
            S.page_reads++;
            pro_next();
            break;
        }
        fifo_out(S.page, len);
        break;
    case TPC_WRITE_LONG_DATA:
        if (!S.pro || S.pro_cmd != MSPRO_CMD_WRITE_DATA || !S.pro_left || !(S.intreg & MS_INT_BREQ) || len != 512) {
            S.status = R592_STATUS_SEND_ERR;
            return;
        }
        memcpy(S.pro_data + (size_t)S.pro_addr * 512, d, 512);
        S.pro_addr++;
        S.pro_left--;
        pro_next();
        break;
    default:
        S.status = R592_STATUS_SEND_ERR;
        return;
    }
    S.status = R592_STATUS_RDY;
    if (S.intreg & MS_INT_CED)
        S.status |= R592_STATUS_CED;
    if (host_par)
        S.status |= ((S.intreg & MS_INT_CMDNK) ? R592_STATUS_P_CMDNACK : 0) |
                    ((S.intreg & MS_INT_BREQ) ? R592_STATUS_P_BREQ : 0) |
                    ((S.intreg & MS_INT_ERR) ? R592_STATUS_P_INTERR : 0) |
                    ((S.intreg & MS_INT_CED) ? R592_STATUS_P_CED : 0);
    /* the parallel switch takes effect after the WRITE_REG that asks for it */
    if (tpc == TPC_WRITE_REG && S.w_off == 0x10 && !S.pro && (d[0] & MS_SYS_PAM) && !S.no_parallel)
        S.card_parallel = 1;
    if (tpc == TPC_WRITE_REG && S.w_off == 0x10 && S.pro)
        S.card_parallel = d[0] == MSPRO_SYS_PAR4 && !S.no_parallel;
}

/* ---------------------------------------------------------- registers */

u32 hal_r32(card *h, unsigned off)
{
    (void)h;
    switch (off) {
    case R592_STATUS: return S.status;
    case R592_IO: return S.io;
    case R592_POWER: return S.power;
    case R592_IO_MODE: return S.io_mode;
    case R592_REG_MSC:
        return (S.msc & ~(R592_REG_MSC_PRSNT | R592_REG_MSC_FIFO_EMPTY)) |
               (S.present ? R592_REG_MSC_PRSNT : 0) |
               (S.fifo_pos >= S.fifo_len ? R592_REG_MSC_FIFO_EMPTY : 0);
    case R592_FIFO_DMA_SETTINGS: return S.dma;
    case R592_FIFO_PIO: {
        u32 v = 0;
        unsigned k;
        for (k = 0; k < 4; k++)
            v |= (u32)S.fifo[(S.fifo_pos + k) % 512] << (24 - 8 * k);
        S.fifo_pos += 4;
        if (S.fifo_pos >= S.fifo_len)
            S.fifo_pos = S.fifo_len = 0;
        return v;
    }
    }
    return 0;
}

void hal_w32(card *h, unsigned off, u32 v)
{
    unsigned k;
    (void)h;
    switch (off) {
    case R592_TPC_EXEC:
        execute(v);
        break;
    case R592_FIFO_PIO:
        for (k = 0; k < 4 && S.fifo_len < 512; k++)
            S.fifo[S.fifo_len++] = (unsigned char)(v >> (24 - 8 * k));
        break;
    case R592_IO:
        S.io = (v & R592_IO_RESET) ? IO_DEFAULT : v;
        if (v & R592_IO_RESET) {
            S.io_mode = R592_IO_MODE_SERIAL;
            S.fifo_len = S.fifo_pos = 0;
        }
        break;
    case R592_POWER:
        if ((v & 3) == 3 && (S.power & 3) != 3)
            card_reset();               /* power cycle: the card starts serial */
        S.power = v & 0xFF;
        break;
    case R592_IO_MODE:
        S.io_mode = v;
        break;
    case R592_REG_MSC:
        S.msc = v;
        break;
    case R592_FIFO_DMA_SETTINGS:
        S.dma = v;
        break;
    }
}

void hal_stall(card *h, unsigned us)
{
    (void)h;
    (void)us;
}
