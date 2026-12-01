/* Simulated SDHCI 2.0 controller with one SD card behind it. Commands
 * complete instantly; the driver still has to follow the protocol. */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "sim.h"
#include "sdhci.h"

sim *g_sim;

#define R8(o)  (s->reg[o])
#define R16(o) (*(u16 *)&s->reg[o])
#define R32(o) (*(u32 *)&s->reg[o])

static void die(const char *m) { fprintf(stderr, "sim: %s\n", m); exit(2); }

static void set_r2_bits(u32 *r, unsigned hi, unsigned lo, u32 v)
{
    unsigned n;
    for (n = lo; n <= hi; n++, v >>= 1) {
        unsigned p = n - 8;
        if (v & 1) r[p >> 5] |= 1u << (p & 31);
        else       r[p >> 5] &= ~(1u << (p & 31));
    }
}

void sim_init(sim *s)
{
    memset(s, 0, sizeof(*s));
    s->sdhc = 1;
    s->blocks = 4096;
    s->acmd41_busy = 3;
    s->version = 0x0401;   /* vendor 4, spec 2.0 */
    s->caps = CAP_V330 | CAP_HIGH_SPEED | (50u << CAP_BASE_SHIFT) | 0x30;
    for (unsigned i = 0; i < sizeof(s->mem); i++)
        s->mem[i] = (u8)(i * 7 + (i >> 9));
    g_sim = s;
}

void sim_insert(sim *s) { s->present = 1; s->cstate = 0; s->rca = 0; s->bus4 = 0; R16(SDHCI_INT_STATUS) |= NIS_CARD_INSERT; }
void sim_remove(sim *s) { s->present = 0; s->xfer_dir = 0; R16(SDHCI_INT_STATUS) |= NIS_CARD_REMOVE; }

static u32 present_state(sim *s)
{
    u32 v = PS_CARD_STABLE;
    if (s->present) v |= PS_CARD_INSERTED | PS_CARD_DETECT_PIN;
    if (!s->write_protect) v |= PS_WRITE_ENABLED;
    if (s->xfer_dir == 1) v |= PS_RD_ACTIVE | PS_DAT_ACTIVE;
    if (s->xfer_dir == 2) v |= PS_WR_ACTIVE | PS_DAT_ACTIVE;
    return v;
}

static void cmd_error(sim *s, u16 eis)
{
    R16(SDHCI_ERR_STATUS) |= eis;
    R16(SDHCI_INT_STATUS) |= NIS_ERROR;
}

static void resp48(sim *s, u32 v) { R32(SDHCI_RESPONSE) = v; }

static u32 r1(sim *s) { return (u32)s->cstate << 9 | (s->app_cmd ? 0x20 : 0); }

static int addr_to_block(sim *s, u32 arg, u32 *blk)
{
    if (s->sdhc) { *blk = arg; return 1; }
    if (arg % 512) return 0;   /* driver must send byte addresses for SDSC */
    *blk = arg / 512;
    return 1;
}

static void start_block(sim *s)
{
    s->xfer_word = 0;
    if (s->xfer_dir == 1) {
        memcpy(s->xbuf, &s->mem[s->xfer_addr * 512], 512);
        R16(SDHCI_INT_STATUS) |= NIS_BUF_RD_READY;
    } else {
        R16(SDHCI_INT_STATUS) |= NIS_BUF_WR_READY;
    }
}

static void finish_xfer(sim *s)
{
    s->xfer_dir = 0;
    R16(SDHCI_INT_STATUS) |= NIS_XFER_DONE;
    if (R16(SDHCI_TRANSFER_MODE) & TM_ACMD12)
        s->cmd_count[12]++;
    s->cstate = 4;
}

static void do_command(sim *s, u16 cmdreg)
{
    unsigned idx = cmdreg >> 8;
    u32 arg = R32(SDHCI_ARGUMENT);
    int app = s->app_cmd;
    u16 tm = R16(SDHCI_TRANSFER_MODE);

    s->app_cmd = 0;
    if (idx < 64) { s->cmd_count[idx]++; s->last_arg[idx] = arg; }
    if (!(R16(SDHCI_CLOCK_CONTROL) & CLK_SD_EN)) die("command with SD clock off");
    if (!(R8(SDHCI_POWER_CONTROL) & PWR_ON)) die("command with bus power off");
    if (s->xfer_dir && idx != 12) die("command during data transfer");

    if (!s->present) { cmd_error(s, EIS_CMD_TIMEOUT); return; }

    if (app) {
        switch (idx) {
        case 41:
            if ((cmdreg & 3) != CMD_RSP_48) die("ACMD41 needs R3");
            if (s->cstate != 0 && s->cstate != 1) { cmd_error(s, EIS_CMD_TIMEOUT); return; }
            if (s->busy_left > 0) { s->busy_left--; resp48(s, 0x00FF8000); break; }
            s->cstate = 1;
            resp48(s, 0x80FF8000 | ((s->sdhc && (arg & 0x40000000)) ? 0x40000000 : 0));
            break;
        case 6:
            if (s->cstate != 4) { cmd_error(s, EIS_CMD_TIMEOUT); return; }
            s->bus4 = (arg & 3) == 2;
            resp48(s, r1(s));
            break;
        default:
            die("unexpected ACMD");
        }
        R16(SDHCI_INT_STATUS) |= NIS_CMD_DONE;
        return;
    }

    switch (idx) {
    case 0:
        s->cstate = 0; s->rca = 0; s->busy_left = s->acmd41_busy; s->bus4 = 0;
        R16(SDHCI_INT_STATUS) |= NIS_CMD_DONE;
        return;
    case 8:
        if (s->v1) { cmd_error(s, EIS_CMD_TIMEOUT); return; }
        resp48(s, arg & 0xFFF);
        break;
    case 55:
        if (s->mmc) { cmd_error(s, EIS_CMD_TIMEOUT); return; }
        if (s->cstate >= 3 && (arg >> 16) != s->rca) { cmd_error(s, EIS_CMD_TIMEOUT); return; }
        s->app_cmd = 1;
        resp48(s, r1(s) | 0x20);
        break;
    case 2: {
        u32 *r = (u32 *)&s->reg[SDHCI_RESPONSE];
        if (s->cstate != 1) { cmd_error(s, EIS_CMD_TIMEOUT); return; }
        if ((cmdreg & 3) != CMD_RSP_136) die("CMD2 needs R2");
        r[0] = 0x11223344; r[1] = 0x55667788; r[2] = 0x99AABBCC; r[3] = 0x00DDEEFF;
        s->cstate = 2;
        break;
    }
    case 3:
        if (s->cstate != 2 && s->cstate != 3) { cmd_error(s, EIS_CMD_TIMEOUT); return; }
        s->rca = 0x1234; s->cstate = 3;
        resp48(s, (u32)s->rca << 16 | 0x0500);
        break;
    case 9: {
        u32 *r = (u32 *)&s->reg[SDHCI_RESPONSE];
        if (s->cstate != 3 || (arg >> 16) != s->rca) { cmd_error(s, EIS_CMD_TIMEOUT); return; }
        memset(r, 0, 16);
        if (s->sdhc) {
            set_r2_bits(r, 127, 126, 1);
            set_r2_bits(r, 69, 48, s->blocks / 1024 - 1);
        } else {   /* READ_BL_LEN 9, C_SIZE_MULT 0: 4 blocks per C_SIZE unit */
            set_r2_bits(r, 83, 80, 9);
            set_r2_bits(r, 49, 47, 0);
            set_r2_bits(r, 73, 62, s->blocks / 4 - 1);
        }
        break;
    }
    case 7:
        if ((cmdreg & 3) != CMD_RSP_48B) die("CMD7 needs R1b");
        if ((arg >> 16) != s->rca) { cmd_error(s, EIS_CMD_TIMEOUT); return; }
        s->cstate = 4;
        resp48(s, r1(s));
        R16(SDHCI_INT_STATUS) |= NIS_XFER_DONE;
        break;
    case 16:
        s->blklen = arg;
        resp48(s, r1(s));
        break;
    case 12:
        s->xfer_dir = 0; s->cstate = 4;
        resp48(s, r1(s));
        R16(SDHCI_INT_STATUS) |= NIS_XFER_DONE;
        break;
    case 17: case 18: case 24: case 25: {
        u32 blk, n = R16(SDHCI_BLOCK_COUNT);
        int multi = idx == 18 || idx == 25, rd = idx == 17 || idx == 18;
        if (!(cmdreg & CMD_DATA)) die("data command without DATA flag");
        if ((R16(SDHCI_BLOCK_SIZE) & 0xFFF) != 512) die("block size != 512");
        if (!!(tm & TM_READ) != rd) die("transfer direction mismatch");
        if (multi != !!(tm & TM_MULTI)) die("multi flag mismatch");
        if (multi && !(tm & TM_ACMD12)) die("multi-block without auto CMD12");
        if (!multi && n != 1) die("single-block command with count != 1");
        if (s->cstate != 4) { cmd_error(s, EIS_CMD_TIMEOUT); return; }
        if (!s->bus4) die("data transfer on 1-bit bus (expected 4-bit)");
        if (!s->sdhc && s->blklen != 512) die("SDSC without CMD16 512");
        if (!addr_to_block(s, arg, &blk)) die("SDSC card got a block address");
        if (blk + n > s->blocks) { resp48(s, 0x80000000 | r1(s)); R16(SDHCI_INT_STATUS) |= NIS_CMD_DONE; return; }
        resp48(s, r1(s));
        R16(SDHCI_INT_STATUS) |= NIS_CMD_DONE;
        if (rd && s->fail_read_cmd && ++s->read_cmds == s->fail_read_cmd) {
            s->xfer_dir = 1;          /* data phase fails once CMD_DONE is consumed */
            s->pending_dat_err = 1;
            s->cstate = 5;
            return;
        }
        if (!rd && s->write_protect) die("write to write-protected card");
        s->cstate = 5;
        s->xfer_dir = rd ? 1 : 2;
        s->xfer_addr = blk;
        s->xfer_left = n;
        start_block(s);
        return;
    }
    default:
        die("unexpected command");
    }
    R16(SDHCI_INT_STATUS) |= NIS_CMD_DONE;
}

/* ---- hal ---------------------------------------------------------------- */

u8 hal_r8(card *h, unsigned off) { sim *s = g_sim; (void)h; return R8(off); }

u16 hal_r16(card *h, unsigned off)
{
    sim *s = g_sim; (void)h;
    if (off == SDHCI_HOST_VERSION) return s->version;
    if (off == SDHCI_INT_STATUS && s->pending_dat_err && !(R16(off) & NIS_CMD_DONE)) {
        s->pending_dat_err = 0;
        cmd_error(s, EIS_DAT_CRC);
    }
    return R16(off);
}

u32 hal_r32(card *h, unsigned off)
{
    sim *s = g_sim; (void)h;
    if (off == SDHCI_PRESENT_STATE) return present_state(s);
    if (off == SDHCI_CAPABILITIES) return s->caps;
    if (off == SDHCI_BUFFER) {
        u32 v;
        if (s->xfer_dir != 1) die("buffer read outside read transfer");
        if (R16(SDHCI_INT_STATUS) & NIS_BUF_RD_READY) die("buffer read before clearing BUF_RD_READY");
        memcpy(&v, &s->xbuf[s->xfer_word * 4], 4);
        if (++s->xfer_word == 128) {
            s->xfer_addr++;
            if (--s->xfer_left) start_block(s); else finish_xfer(s);
        }
        return v;
    }
    return R32(off);
}

void hal_w8(card *h, unsigned off, u8 v)
{
    sim *s = g_sim; (void)h;
    if (off == SDHCI_SOFTWARE_RESET) {
        if (v & RST_ALL) {
            s->resets_all++;
            memset(&s->reg[0x04], 0, 0x3C - 0x04);
            R16(SDHCI_INT_STATUS) = 0;
        }
        if (v & RST_DAT) { s->xfer_dir = 0; s->pending_dat_err = 0; }
        return;   /* reset completes instantly */
    }
    R8(off) = v;
}

void hal_w16(card *h, unsigned off, u16 v)
{
    sim *s = g_sim; (void)h;
    switch (off) {
    case SDHCI_INT_STATUS:
        R16(off) &= ~(v & 0x7FFF);
        if (!R16(SDHCI_ERR_STATUS)) R16(off) &= ~NIS_ERROR;
        return;
    case SDHCI_ERR_STATUS:
        R16(off) &= ~v;
        if (!R16(off)) R16(SDHCI_INT_STATUS) &= ~NIS_ERROR;
        return;
    case SDHCI_CLOCK_CONTROL:
        R16(off) = (v & CLK_INT_EN) ? (v | CLK_INT_STABLE) : (v & ~CLK_INT_STABLE);
        return;
    case SDHCI_COMMAND:
        R16(off) = v;
        do_command(s, v);
        return;
    }
    R16(off) = v;
}

void hal_w32(card *h, unsigned off, u32 v)
{
    sim *s = g_sim; (void)h;
    if (off == SDHCI_BUFFER) {
        if (s->xfer_dir != 2) die("buffer write outside write transfer");
        if (R16(SDHCI_INT_STATUS) & NIS_BUF_WR_READY) die("buffer write before clearing BUF_WR_READY");
        memcpy(&s->xbuf[s->xfer_word * 4], &v, 4);
        if (++s->xfer_word == 128) {
            memcpy(&s->mem[s->xfer_addr * 512], s->xbuf, 512);
            s->xfer_addr++;
            if (--s->xfer_left) start_block(s); else finish_xfer(s);
        }
        return;
    }
    R32(off) = v;
}

void hal_stall(card *h, unsigned us) { (void)h; (void)us; }
