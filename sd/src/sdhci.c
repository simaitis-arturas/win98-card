/* sdhci.c - the standard SD Host Controller (SDHCI), polled: sdhost.h.
 *
 * Everything is synchronous: commands and PIO data transfers are driven by
 * polling the interrupt status register, with hal_stall() between polls. The
 * controller's IRQ line is never enabled (on the VAIO the BIOS gives this
 * function no IRQ at all).
 *
 * References: SD Host Controller Simplified Specification 3.00, Linux
 * drivers/mmc/host/sdhci*.c (for the Ricoh quirks).
 */
#include "sdhost.h"
#include "sdhci.h"

#define MS 1000u

static u8   r8 (sd_host *h, unsigned off)        { return hal_r8(&h->c, off); }
static u16  r16(sd_host *h, unsigned off)        { return hal_r16(&h->c, off); }
static u32  r32(sd_host *h, unsigned off)        { return hal_r32(&h->c, off); }
static void w8 (sd_host *h, unsigned off, u8 v)  { hal_w8(&h->c, off, v); }
static void w16(sd_host *h, unsigned off, u16 v) { hal_w16(&h->c, off, v); }
static void w32(sd_host *h, unsigned off, u32 v) { hal_w32(&h->c, off, v); }
static void stall(sd_host *h, unsigned us)       { hal_stall(&h->c, us); }

/* the command register's response flags, by sdhost.h response type */
static const u16 rsp_flags[] = {
    CMD_RSP_NONE,
    CMD_RSP_48  | CMD_CRC | CMD_IDX,
    CMD_RSP_48B | CMD_CRC | CMD_IDX,
    CMD_RSP_136 | CMD_CRC,
    CMD_RSP_48,
};

int sdh_card_in(sd_host *h)
{
    return (r32(h, SDHCI_PRESENT_STATE) & PS_CARD_INSERTED) != 0;
}

static void reset_lines(sd_host *h, u8 bits)
{
    u32 us;
    if ((h->d.quirks & Q_NO_CARD_NO_RESET) && !sdh_card_in(h))
        return;
    w8(h, SDHCI_SOFTWARE_RESET, bits);
    for (us = 0; us < 100 * MS; us += 10) {
        if (!(r8(h, SDHCI_SOFTWARE_RESET) & bits))
            return;
        stall(h, 10);
    }
    sd_trace(h, TR_RESET_TO, bits);
}

/* Wait until one of `mask` (or the error summary bit) shows up in the normal
 * interrupt status. Returns the status, or 0 on timeout. */
static u16 wait_int(sd_host *h, u16 mask, u32 us)
{
    for (;;) {
        u16 s = r16(h, SDHCI_INT_STATUS);
        if (s & (mask | NIS_ERROR))
            return s;
        if (us < 2)
            return 0;
        stall(h, 2);
        us -= 2;
    }
}

/* Collect and clear the error status after a failed command/transfer. */
static int fail(sd_host *h, unsigned cmd, u16 nis, int data, u8 reset)
{
    u16 eis = r16(h, SDHCI_ERR_STATUS);
    int rc;

    w16(h, SDHCI_ERR_STATUS, 0xFFFF);
    w16(h, SDHCI_INT_STATUS, NIS_XFER_BITS);
    if (!(nis & NIS_ERROR)) {
        sd_trace(h, data ? TR_DATA_HANG : TR_CMD_HANG, (cmd << 16) | nis);
        rc = SD_EHANG;
    } else {
        sd_trace(h, data ? TR_DATA_ERR : TR_CMD_ERR, (cmd << 16) | eis);
        rc = (eis & (EIS_CMD_TIMEOUT | EIS_DAT_TIMEOUT)) ? SD_ETIMEOUT : SD_EIO;
    }
    h->d.last_err = (cmd << 16) | eis;
    reset_lines(h, reset);
    return rc;
}

/* Issue one command. For data commands block size/count are programmed
 * already; `tmode` is the transfer mode. resp may be 0. */
static int command(sd_host *h, unsigned idx, u32 arg, unsigned flags, u16 tmode, u32 *resp)
{
    u32 inhibit = PS_CMD_INHIBIT, us;
    u16 s;
    int busy = (flags & CMD_RSP_MASK) == CMD_RSP_48B;

    if ((flags & CMD_DATA) || busy)
        inhibit |= PS_DAT_INHIBIT;
    for (us = 0; r32(h, SDHCI_PRESENT_STATE) & inhibit; us += 10) {
        if (us >= 100 * MS) {
            sd_trace(h, TR_INHIBIT, (idx << 16) | (r32(h, SDHCI_PRESENT_STATE) & 0xFFFF));
            reset_lines(h, RST_CMD | RST_DAT);
            return SD_EHANG;
        }
        stall(h, 10);
    }

    w16(h, SDHCI_ERR_STATUS, 0xFFFF);
    w16(h, SDHCI_INT_STATUS, NIS_XFER_BITS);
    w32(h, SDHCI_ARGUMENT, arg);
    if (flags & CMD_DATA)
        w16(h, SDHCI_TRANSFER_MODE, tmode);
    w16(h, SDHCI_COMMAND, (u16)((idx << 8) | (flags & 0x3B)));

    s = wait_int(h, NIS_CMD_DONE, 100 * MS);
    if (!(s & NIS_CMD_DONE) || (s & NIS_ERROR))
        return fail(h, idx, s, 0, (flags & CMD_DATA) ? (RST_CMD | RST_DAT) : RST_CMD);
    w16(h, SDHCI_INT_STATUS, NIS_CMD_DONE);

    if (resp) {
        resp[0] = r32(h, SDHCI_RESPONSE);
        if ((flags & CMD_RSP_MASK) == CMD_RSP_136) {
            resp[1] = r32(h, SDHCI_RESPONSE + 4);
            resp[2] = r32(h, SDHCI_RESPONSE + 8);
            resp[3] = r32(h, SDHCI_RESPONSE + 12);
        }
    }

    if (busy) {   /* R1b: transfer complete = card released DAT0 */
        s = wait_int(h, NIS_XFER_DONE, 1000 * MS);
        if (!(s & NIS_XFER_DONE) || (s & NIS_ERROR))
            return fail(h, idx, s, 1, RST_CMD | RST_DAT);
        w16(h, SDHCI_INT_STATUS, NIS_XFER_DONE);
    }
    return SD_OK;
}

int sdh_cmd(sd_host *h, unsigned idx, u32 arg, int rsp, u32 *resp)
{
    return command(h, idx, arg, rsp_flags[rsp], 0, resp);
}

int sdh_clock(sd_host *h, u32 khz)
{
    u32 base = h->d.base_khz, div, actual, us;
    u16 reg;

    w16(h, SDHCI_CLOCK_CONTROL, 0);
    h->d.clock_khz = 0;
    if (!khz)
        return SD_OK;

    if ((h->d.host_version & 0xFF) >= 2) {
        /* 3.0: 10-bit divider, f = base / 2N (N = 0: base) */
        div = base <= khz ? 0 : (base + 2 * khz - 1) / (2 * khz);
        if (div > 1023)
            div = 1023;
        reg = (u16)(((div & 0xFF) << 8) | (((div >> 8) & 3) << 6));
    } else {
        /* 1.0/2.0: power-of-two divider in bits 8-15 */
        div = 0;
        if (base > khz)
            for (div = 1; div < 128 && base / (2 * div) > khz; div <<= 1)
                ;
        reg = (u16)(div << 8);
    }
    actual = div ? base / (2 * div) : base;

    w16(h, SDHCI_CLOCK_CONTROL, reg | CLK_INT_EN);
    for (us = 0; !(r16(h, SDHCI_CLOCK_CONTROL) & CLK_INT_STABLE); us += 10) {
        if (us >= 20 * MS) {
            sd_trace(h, TR_CLK_TO, khz);
            return SD_EHANG;
        }
        stall(h, 10);
    }
    w16(h, SDHCI_CLOCK_CONTROL, reg | CLK_INT_EN | CLK_SD_EN);
    h->d.clock_khz = actual;
    return SD_OK;
}

void sdh_power_on(sd_host *h)
{
    u32 caps = h->d.caps;
    u8 v = (caps & CAP_V330) ? PWR_330 : (caps & CAP_V300) ? PWR_300
         : (caps & CAP_V180) ? PWR_180 : PWR_330;
    /* voltage first, then the enable bit, in two writes (some hosts need it) */
    w8(h, SDHCI_POWER_CONTROL, v);
    w8(h, SDHCI_POWER_CONTROL, v | PWR_ON);
    stall(h, 10 * MS);
}

void sdh_off(sd_host *h)
{
    sdh_clock(h, 0);
    w8(h, SDHCI_HOST_CONTROL, 0);
    w8(h, SDHCI_POWER_CONTROL, 0);
}

void sdh_reset(sd_host *h)
{
    reset_lines(h, RST_CMD | RST_DAT);
    w16(h, SDHCI_ERR_STATUS, 0xFFFF);
    w16(h, SDHCI_INT_STATUS, NIS_XFER_BITS);
}

void sdh_bus4(sd_host *h)
{
    w8(h, SDHCI_HOST_CONTROL, r8(h, SDHCI_HOST_CONTROL) | HC_4BIT);
}

int sdh_write_enabled(sd_host *h)
{
    return (r32(h, SDHCI_PRESENT_STATE) & PS_WRITE_ENABLED) != 0;
}

void sdh_start(sd_host *h)
{
    u32 caps, mhz;

    h->d.host_version = r16(h, SDHCI_HOST_VERSION);
    caps = h->d.caps = r32(h, SDHCI_CAPABILITIES);
    mhz = (h->d.host_version & 0xFF) >= 2 ? (caps >> CAP_BASE_SHIFT) & 0xFF
                                          : (caps >> CAP_BASE_SHIFT) & 0x3F;
    if (!mhz)
        mhz = 50;   /* "get from another source": every Ricoh of this era is 50 MHz */
    h->d.base_khz = mhz * 1000;

    /* internal clock on before the reset (Ricoh CLOCK_BEFORE_RESET) */
    w16(h, SDHCI_CLOCK_CONTROL, CLK_INT_EN);
    reset_lines(h, RST_ALL);

    /* status bits latch, but nothing is routed to the IRQ line */
    w16(h, SDHCI_SIGNAL_ENABLE, 0);
    w16(h, SDHCI_ERR_SIGNAL_EN, 0);
    w16(h, SDHCI_INT_ENABLE, 0x00FF);    /* all but card interrupt */
    w16(h, SDHCI_ERR_ENABLE, 0x01FF);
    w16(h, SDHCI_ERR_STATUS, 0xFFFF);
    w16(h, SDHCI_INT_STATUS, 0xFFFF);
    w8(h, SDHCI_TIMEOUT_CONTROL, 0x0E);
}

int sdh_media(sd_host *h)
{
    u32 ps = r32(h, SDHCI_PRESENT_STATE);
    u16 ev = r16(h, SDHCI_INT_STATUS) & (NIS_CARD_INSERT | NIS_CARD_REMOVE);

    if (ev)
        w16(h, SDHCI_INT_STATUS, ev);
    return ev | ((ps & PS_CARD_STABLE) ? SDH_STABLE : 0) | ((ps & PS_CARD_INSERTED) ? SDH_INSERTED : 0);
}

/* ---- data -------------------------------------------------------------------- */

int sdh_data_cmd(sd_host *h, unsigned idx, u32 arg, int write, u32 n, u32 *r1)
{
    u16 tmode = TM_BLKCNT_EN | (write ? 0 : TM_READ) | (n > 1 ? TM_MULTI | TM_ACMD12 : 0);

    w16(h, SDHCI_BLOCK_SIZE, 512 | (7 << 12));
    w16(h, SDHCI_BLOCK_COUNT, (u16)n);
    return command(h, idx, arg, rsp_flags[SD_RSP_R1] | CMD_DATA, tmode, r1);
}

int sdh_data(sd_host *h, unsigned idx, int write, u32 n, u8 *buf)
{
    u16 ready = write ? NIS_BUF_WR_READY : NIS_BUF_RD_READY;
    u32 b, i, *p;
    u16 s;

    for (b = 0; b < n; b++) {
        s = wait_int(h, ready, (write ? 1000 : 500) * MS);
        if (!(s & ready) || (s & NIS_ERROR))
            return fail(h, idx, s, 1, RST_CMD | RST_DAT);
        w16(h, SDHCI_INT_STATUS, ready);
        p = (u32 *)(buf + b * 512);
        if (write)
            for (i = 0; i < 128; i++)
                w32(h, SDHCI_BUFFER, p[i]);
        else
            for (i = 0; i < 128; i++)
                p[i] = r32(h, SDHCI_BUFFER);
    }
    s = wait_int(h, NIS_XFER_DONE, (write ? 2000 : 500) * MS);
    if (!(s & NIS_XFER_DONE) || (s & NIS_ERROR))
        return fail(h, idx, s, 1, RST_CMD | RST_DAT);
    w16(h, SDHCI_INT_STATUS, NIS_XFER_DONE);
    return SD_OK;
}
