/* sdcard.c - the SD memory card protocol: start the card, read and write it.
 * Talks to the controller through sdhost.h only; no register is touched here.
 *
 * References: SD Physical Layer Simplified Specification 2.00/3.01.
 */
#include "sdhost.h"

#define MS 1000u

/* R1 card status bits that mean "this transfer did not happen" */
#define R1_OUT_OF_RANGE   0x80000000u
#define R1_ADDRESS_ERROR  0x40000000u
#define R1_WP_VIOLATION   0x04000000u
#define R1_XFER_ERRORS    (R1_OUT_OF_RANGE | R1_ADDRESS_ERROR | R1_WP_VIOLATION)

#define OCR_BUSY          0x80000000u   /* set = power-up finished */
#define OCR_CCS           0x40000000u
#define OCR_VDD_27_36     0x00FF8000u

#define R_NONE  SD_RSP_NONE
#define R1      SD_RSP_R1
#define R1B     SD_RSP_R1B
#define R2      SD_RSP_R2
#define R3      SD_RSP_R3
#define R6      R1
#define R7      R1

#define MAX_BLOCKS_PER_CMD 128u          /* 64 KB */

void sd_trace(sd_host *h, u32 code, u32 val)
{
    h->d.trace[h->d.trace_pos % SD_TRACE_LEN] = (code << 24) | (val & 0x00FFFFFFu);
    h->d.trace_pos++;
}

static void stall(sd_host *h, unsigned us) { hal_stall(&h->c, us); }

static int sd_acmd(sd_host *h, unsigned idx, u32 arg, int rsp, u32 *resp)
{
    u32 r;
    int rc = sdh_cmd(h, 55, (u32)h->d.rca << 16, R1, &r);
    if (rc)
        return rc;
    return sdh_cmd(h, idx, arg, rsp, resp);
}

static void card_off(sd_host *h)
{
    sdh_off(h);
    h->d.rca = 0;
    h->d.blocks = 0;
    h->d.bus_width = 0;
}

/* ---- the slot ------------------------------------------------------------- */

void sd_host_init(sd_host *h, u32 quirks)
{
    unsigned i;
    u8 *p = (u8 *)&h->d;

    for (i = 0; i < sizeof(h->d); i++)
        p[i] = 0;
    h->d.magic = 0x38394453u;   /* "SD98" */
    h->d.version = 1;
    h->d.quirks = quirks;
    h->c.media_changed = 0;

    sdh_start(h);
    card_off(h);
    h->d.card_state = SD_NONE;
    h->c.armed = 1;
    sd_trace(h, TR_INIT, h->d.host_version);
}

void sd_poll_media(sd_host *h)
{
    int m = sdh_media(h), ev = m & SDH_EVENTS;

    if (!(m & SDH_STABLE))
        return;   /* still debouncing; decide next time */

    if (!(m & SDH_INSERTED)) {
        if (h->d.card_state != SD_NONE) {
            sd_trace(h, TR_REMOVE, 0);
            card_off(h);
            h->d.card_state = SD_NONE;
            h->c.media_changed = 1;
        }
        return;
    }
    if (h->d.card_state == SD_NONE || (ev && h->d.card_state != SD_UNINIT)) {
        sd_trace(h, TR_INSERT, ev);
        if (h->d.card_state != SD_NONE)
            card_off(h);
        h->d.card_state = SD_UNINIT;
        h->c.media_changed = 1;
    }
}

/* ---- card ------------------------------------------------------------------ */

/* Bit n (127..8) of a 136-bit R2 response. SDHCI stores R[127:8] in
 * RESPONSE[119:0], i.e. shifted down by 8. */
static u32 r2_bits(const u32 *r, unsigned hi, unsigned lo)
{
    u32 v = 0;
    unsigned n;
    for (n = hi + 1; n-- > lo;) {
        unsigned p = n - 8;
        v = (v << 1) | ((r[p >> 5] >> (p & 31)) & 1);
    }
    return v;
}

static u32 csd_blocks(const u32 *csd)
{
    u32 structure = r2_bits(csd, 127, 126);
    if (structure == 0) {
        u32 c_size = r2_bits(csd, 73, 62);
        u32 mult = r2_bits(csd, 49, 47);
        u32 bl_len = r2_bits(csd, 83, 80);
        u32 shift = mult + 2 + bl_len;     /* log2(bytes per C_SIZE unit) */
        return shift >= 9 ? (c_size + 1) << (shift - 9) : (c_size + 1) >> (9 - shift);
    }
    if (structure == 1)
        return (r2_bits(csd, 69, 48) + 1) << 10;
    return 0;   /* SDUC (structure 2) or unknown */
}

static int init_fail(sd_host *h, u32 step, int rc)
{
    sd_trace(h, TR_CARD_FAIL, step);
    card_off(h);
    h->d.card_state = SD_FAILED;
    return rc ? rc : SD_ECARD;
}

int sd_card_init(sd_host *h)
{
    u32 r[4], ocr = 0, i;
    int rc, v2;

    if (!sdh_card_in(h)) {
        h->d.card_state = SD_NONE;
        return SD_ENOCARD;
    }
    h->d.inits++;
    card_off(h);
    stall(h, 10 * MS);                  /* let the card see power off */
    sdh_reset(h);

    sdh_power_on(h);
    if ((rc = sdh_clock(h, 400)) != SD_OK)
        return init_fail(h, 1, rc);
    stall(h, 10 * MS);                  /* >= 74 clocks before CMD0 */

    if ((rc = sdh_cmd(h, 0, 0, R_NONE, 0)) != SD_OK)
        return init_fail(h, 2, rc);
    stall(h, 1 * MS);

    /* CMD8: voltage check, 2.7-3.6 V + pattern 0xAA. No answer = SD 1.x card */
    rc = sdh_cmd(h, 8, 0x1AA, R7, r);
    if (rc == SD_OK && (r[0] & 0xFFF) != 0x1AA)
        return init_fail(h, 3, SD_ECARD);
    v2 = rc == SD_OK;

    h->d.rca = 0;
    for (i = 0; i < 100; i++) {         /* up to ~1 s */
        rc = sd_acmd(h, 41, (v2 ? OCR_CCS : 0) | OCR_VDD_27_36, R3, r);
        if (rc != SD_OK)
            return init_fail(h, 4, rc);   /* MMC cards end up here (unsupported) */
        ocr = r[0];
        if (ocr & OCR_BUSY)
            break;
        stall(h, 10 * MS);
    }
    if (!(ocr & OCR_BUSY))
        return init_fail(h, 5, SD_ETIMEOUT);
    h->d.ocr = ocr;
    h->d.high_capacity = v2 && (ocr & OCR_CCS);

    if ((rc = sdh_cmd(h, 2, 0, R2, h->d.cid)) != SD_OK)
        return init_fail(h, 6, rc);
    for (i = 0; i < 3 && h->d.rca == 0; i++) {
        if ((rc = sdh_cmd(h, 3, 0, R6, r)) != SD_OK)
            return init_fail(h, 7, rc);
        h->d.rca = r[0] >> 16;
    }
    if (!h->d.rca)
        return init_fail(h, 7, SD_ECARD);
    if ((rc = sdh_cmd(h, 9, h->d.rca << 16, R2, h->d.csd)) != SD_OK)
        return init_fail(h, 8, rc);
    h->d.blocks = csd_blocks(h->d.csd);
    if (!h->d.blocks)
        return init_fail(h, 9, SD_ECARD);

    if ((rc = sdh_cmd(h, 7, h->d.rca << 16, R1B, r)) != SD_OK)
        return init_fail(h, 10, rc);

    /* 4-bit bus (mandatory for SD memory cards); stay 1-bit if it fails */
    h->d.bus_width = 1;
    if (sd_acmd(h, 6, 2, R1, r) == SD_OK) {
        sdh_bus4(h);
        h->d.bus_width = 4;
    }
    if (!h->d.high_capacity && (rc = sdh_cmd(h, 16, 512, R1, r)) != SD_OK)
        return init_fail(h, 11, rc);

    if ((rc = sdh_clock(h, 25000)) != SD_OK)
        return init_fail(h, 12, rc);

    h->d.write_protect = !sdh_write_enabled(h);
    h->d.card_state = SD_READY;
    sd_trace(h, TR_CARD_OK, h->d.blocks >> 8);
    return SD_OK;
}

/* ---- data -------------------------------------------------------------------- */

static int xfer(sd_host *h, int write, u32 lba, u32 n, u8 *buf)
{
    unsigned cmd = write ? (n > 1 ? 25 : 24) : (n > 1 ? 18 : 17);
    u32 arg = h->d.high_capacity ? lba : lba << 9;
    u32 r;
    int rc;

    rc = sdh_data_cmd(h, cmd, arg, write, n, &r);
    if (rc)
        return rc;
    if (r & R1_XFER_ERRORS) {
        h->d.last_err = (cmd << 16) | 0xFFFF;
        sdh_reset(h);
        if (n > 1)
            sdh_cmd(h, 12, 0, R1B, 0);
        return SD_ECARD;
    }
    rc = sdh_data(h, cmd, write, n, buf);
    if (rc && n > 1 && sdh_card_in(h))
        sdh_cmd(h, 12, 0, R1B, 0);      /* make sure the card leaves data state */
    return rc;
}

int sd_rw(sd_host *h, int write, u32 lba, u32 count, u8 *buf)
{
    int rc;

    if (h->d.card_state != SD_READY)
        return SD_ENOCARD;
    if (lba >= h->d.blocks || count > h->d.blocks - lba)
        return SD_ERANGE;
    while (count) {
        u32 n = count < MAX_BLOCKS_PER_CMD ? count : MAX_BLOCKS_PER_CMD;
        rc = xfer(h, write, lba, n, buf);
        if (rc) {
            h->d.io_errors++;
            return rc;
        }
        lba += n;
        count -= n;
        buf += n * 512;
    }
    return SD_OK;
}
