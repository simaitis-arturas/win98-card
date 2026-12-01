/* mscard.c - the Memory Stick protocol: legacy Memory Stick (MS / MS Duo)
 * read only, Memory Stick PRO read and write. Talks to the controller through
 * mshost.h only; no register is touched here. Follows
 * docs/R5C592-MS-NOTES.md (what Linux memstick.c and ms_block.c do) and
 * docs/MSPRO-NOTES.md (mspro_block.c), sections in [brackets]. */
#include "mshost.h"

#define INT_TIMEOUT_US  500000      /* [3.4] GET_INT loop */
#define BOOT_MAX_PBA    12          /* [5.2] boot block within PBAs 0..11 */

static void stall_ms(ms_host *h, unsigned ms)
{
    while (ms--)
        hal_stall(&h->c, 1000);
}

static u32 be16(const u8 *p) { return ((u32)p[0] << 8) | p[1]; }
static u32 be32(const u8 *p) { return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3]; }

void ms_trace(ms_host *h, u32 code, u32 val)
{
    h->d.trace[h->d.trace_pos % MS_TRACE_LEN] = (code << 24) | (val & 0xFFFFFF);
    h->d.trace_pos++;
}

static void fail(ms_host *h, u32 step, int err)
{
    h->d.last_err = (step << 16) | ((u32)-err & 0xFFFF);
    h->d.io_errors++;
}

/* ---------------------------------------------------------------- host */

/* [2.1] power the card up from scratch: serial, card registers reset */
static void power_on(ms_host *h)
{
    h->d.parallel = 0;
    msh_power_on(h);
    h->system = MS_SYS_BAMD;
    h->window = 0;
}

void ms_host_init(ms_host *h)
{
    u32 inits = h->d.inits;
    int i;
    for (i = 0; i < (int)sizeof(h->d); i++)
        ((u8 *)&h->d)[i] = 0;
    h->d.magic = 0x3839534D;        /* "MS98" */
    h->d.version = 1;
    h->d.inits = inits;
    h->d.write_protect = 1;
    msh_start(h);
    h->present = 0;
    h->d.card_state = MS_NONE;
    h->c.armed = 1;
    ms_poll_media(h);
}

void ms_poll_media(ms_host *h)
{
    int present = msh_present(h);
    if (present && !h->present) {
        ms_trace(h, TR_INSERT, 0);
        h->d.card_state = MS_UNINIT;
        h->c.media_changed = 1;
    } else if (!present && h->present) {
        ms_trace(h, TR_REMOVE, 0);
        msh_power_off(h);
        h->d.card_state = MS_NONE;
        h->d.sectors = 0;
        h->c.media_changed = 1;
    }
    h->present = present;
}

/* ------------------------------------------------------------- one TPC */

/* [3.5] the core re-runs a failed TPC up to two more times */
static int tpc(ms_host *h, unsigned code, const u8 *out, u8 *in, unsigned len, int need_int, u8 *int_reg)
{
    int rc = MS_EIO, i;
    for (i = 0; i < 3; i++) {
        rc = msh_tpc(h, code, out, in, len, need_int, int_reg);
        if (rc == MS_OK || rc == MS_ENOCARD || rc == MS_ERANGE)
            break;
    }
    return rc;
}

/* [5.6] the register window: read r_off/r_len, write w_off/w_len (cached) */
static int window(ms_host *h, u8 r_off, u8 r_len, u8 w_off, u8 w_len)
{
    u8 w[4];
    u32 key = ((u32)r_off << 24) | ((u32)r_len << 16) | ((u32)w_off << 8) | w_len;
    int rc;
    if (h->window == key)
        return MS_OK;
    w[0] = r_off;
    w[1] = r_len;
    w[2] = w_off;
    w[3] = w_len;
    rc = tpc(h, TPC_SET_RW_REG_ADRS, w, 0, 4, 0, 0);
    h->window = rc == MS_OK ? key : 0;
    return rc;
}

/* [3.4] the card's INT byte, until CED (serial: GET_INT; parallel: the
 * SET_CMD status already has it, GET_INT only while CED is still missing) */
static int wait_int(ms_host *h, u8 *intv, int have)
{
    u32 t;
    for (t = 0; !have || !(*intv & MS_INT_CED); t += 100) {
        int rc;
        if (t >= INT_TIMEOUT_US) {
            *intv = MS_INT_CMDNK;
            return MS_ETIMEOUT;
        }
        if (have)
            hal_stall(&h->c, 100);
        rc = tpc(h, TPC_GET_INT, 0, intv, 1, 0, 0);
        if (rc != MS_OK)
            return rc;
        have = 1;
    }
    return MS_OK;
}

/* ------------------------------------------------------------- one page */

/* [5.6] page (cp PAGE, 512 bytes into buf) or only its extra data (cp
 * EXTRA); extra[4] = overwrite flag, management flag, LBA (big endian) */
static int read_page_once(ms_host *h, u32 pba, u32 page, u8 cp, u8 *buf, u8 *extra)
{
    u8 param[6], cmd = MS_CMD_BLOCK_READ, intv = 0, st[4];
    int rc, result = MS_OK;

    param[0] = h->system;
    param[1] = 0;
    param[2] = (u8)(pba >> 8);
    param[3] = (u8)pba;
    param[4] = cp;
    param[5] = (u8)page;
    if ((rc = window(h, MS_REG_EXTRA, 4, MS_REG_PARAM, 6)) != MS_OK)
        return rc;
    if ((rc = tpc(h, TPC_WRITE_REG, param, 0, 6, 0, 0)) != MS_OK)
        return rc;
    if ((rc = tpc(h, TPC_SET_CMD, &cmd, 0, 1, 1, &intv)) != MS_OK)
        return rc;
    if ((rc = wait_int(h, &intv, h->d.parallel)) != MS_OK)
        return rc;
    if (intv & MS_INT_CMDNK) {
        ms_trace(h, TR_INT, intv);
        return MS_EIO;
    }
    if (intv & MS_INT_ERR) {
        /* [5.6] which error: status1 */
        if ((rc = window(h, MS_REG_STATUS, 4, MS_REG_PARAM, 6)) != MS_OK)
            return rc;
        if ((rc = tpc(h, TPC_READ_REG, 0, st, 4, 0, 0)) != MS_OK)
            return rc;
        if (st[3] & MS_ST1_UNCORR)
            result = MS_EBADMSG;
        else if (st[3] & MS_ST1_CORR)
            h->d.corrected++;       /* the card fixed it: the data is good */
        else
            result = MS_EIO;
        if ((rc = window(h, MS_REG_EXTRA, 4, MS_REG_PARAM, 6)) != MS_OK)
            return rc;
    }
    if ((rc = tpc(h, TPC_READ_REG, 0, extra, 4, 0, 0)) != MS_OK)
        return rc;
    if (cp == MS_CP_PAGE && (rc = tpc(h, TPC_READ_LONG_DATA, 0, buf, 512, 0, 0)) != MS_OK)
        return rc;
    return result;
}

static int bus_up(ms_host *h);

/* [6] two attempts, a full reset between them */
static int read_page(ms_host *h, u32 pba, u32 page, u8 cp, u8 *buf, u8 *extra)
{
    int rc = read_page_once(h, pba, page, cp, buf, extra);
    if (rc == MS_OK || rc == MS_ENOCARD)
        return rc;
    ms_trace(h, TR_READ_ERR, (pba << 8) | page);
    h->window = 0;
    if (bus_up(h) != MS_OK)
        return rc;
    return read_page_once(h, pba, page, cp, buf, extra);
}

/* ------------------------------------------------------------ the card */

/* ---------------------------------------------------- Memory Stick PRO */

#define PRO_INT_TIMEOUT_US  2000000     /* the notes give none: generous */
#define PRO_WRITE_END_US    5000000     /* flash programming after the last page */

/* the card's INT byte until one of `want` (or an error) is set */
static int pro_wait(ms_host *h, u8 *intv, int have, u8 want, u32 limit_us)
{
    u32 t;
    for (t = 0;; t += 100) {
        if (have && (*intv & (MS_INT_CMDNK | MS_INT_ERR)))
            return MS_EIO;
        if (have && (*intv & want))
            return MS_OK;
        if (t >= limit_us)
            return MS_ETIMEOUT;
        if (have)
            hal_stall(&h->c, 100);
        if (tpc(h, TPC_GET_INT, 0, intv, 1, 0, 0) != MS_OK)
            return MS_EIO;
        have = 1;
    }
}

/* the param register: system, BE16 count, BE32 address, tpc_param 0 */
static int pro_param(ms_host *h, u32 count, u32 addr)
{
    u8 p[8];
    p[0] = h->system;
    p[1] = (u8)(count >> 8);
    p[2] = (u8)count;
    p[3] = (u8)(addr >> 24);
    p[4] = (u8)(addr >> 16);
    p[5] = (u8)(addr >> 8);
    p[6] = (u8)addr;
    p[7] = 0;
    return tpc(h, TPC_WRITE_REG, p, 0, 8, 0, 0);
}

/* MSPRO-NOTES 3.1 / 3.2: register window, ready wait, then 4-bit (else serial) */
static int pro_bus_up(ms_host *h)
{
    u8 intv = 0, zero[8] = { 0 }, ser[8] = { MSPRO_SYS_SERIAL, 0, 0, 0, 0, 0, 0, 0 };
    int rc;
    if ((rc = window(h, MS_REG_STATUS, 4, MS_REG_PARAM, 8)) != MS_OK)
        return rc;
    stall_ms(h, 150);
    if ((rc = pro_wait(h, &intv, 0, MS_INT_CED, PRO_INT_TIMEOUT_US)) != MS_OK) {
        ms_trace(h, TR_PRO, 0x100 | intv);
        return rc;
    }
    h->system = MSPRO_SYS_SERIAL;
    if (tpc(h, TPC_WRITE_REG, zero, 0, 8, 0, 0) == MS_OK) {     /* system 0x00: 4-bit */
        h->d.parallel = 1;
        msh_mode(h, 1);
        if (msh_tpc(h, TPC_GET_INT, 0, &intv, 1, 0, 0) == MS_OK) {
            h->system = MSPRO_SYS_PAR4;
            ms_trace(h, TR_PARALLEL, 1);
            return MS_OK;
        }
    }
    /* stay serial: power cycle, window, system 0x80, ready wait */
    ms_trace(h, TR_PARALLEL, 0);
    power_on(h);
    if ((rc = window(h, MS_REG_STATUS, 4, MS_REG_PARAM, 8)) != MS_OK)
        return rc;
    if ((rc = tpc(h, TPC_WRITE_REG, ser, 0, 8, 0, 0)) != MS_OK)
        return rc;
    h->system = MSPRO_SYS_SERIAL;
    stall_ms(h, 150);
    intv = 0;
    return pro_wait(h, &intv, 0, MS_INT_CED, PRO_INT_TIMEOUT_US);
}

/* MSPRO-NOTES 5.2 / 5.3 / 6: one command moving `count` 512-byte pages.
 * cmd READ_DATA / READ_ATRB fill buf; WRITE_DATA sends it. */
static int pro_xfer(ms_host *h, u8 cmd, u32 addr, u32 count, u8 *buf)
{
    int write = cmd == MSPRO_CMD_WRITE_DATA, rc;
    u8 intv = 0, stop = MSPRO_CMD_STOP;
    u32 i;
    if ((rc = window(h, MS_REG_STATUS, 4, MS_REG_PARAM, 8)) != MS_OK)
        return rc;
    if ((rc = pro_param(h, count, addr)) != MS_OK)
        return rc;
    if ((rc = tpc(h, TPC_SET_CMD, &cmd, 0, 1, 1, &intv)) != MS_OK)
        return rc;
    for (i = 0; i < count; i++, buf += 512) {
        rc = pro_wait(h, &intv, h->d.parallel, MS_INT_BREQ, PRO_INT_TIMEOUT_US);
        if (rc != MS_OK)
            goto fail;
        intv = 0;
        rc = write ? tpc(h, TPC_WRITE_LONG_DATA, buf, 0, 512, 1, &intv)
                   : tpc(h, TPC_READ_LONG_DATA, 0, buf, 512, 1, &intv);
        if (rc != MS_OK)
            goto fail;
    }
    rc = pro_wait(h, &intv, h->d.parallel, MS_INT_CED, write ? PRO_WRITE_END_US : PRO_INT_TIMEOUT_US);
    if (rc == MS_OK)
        return MS_OK;
fail:
    /* a failed command is a failure (Linux reports it as success after STOP) */
    h->d.last_int = intv;
    ms_trace(h, TR_PRO, ((u32)cmd << 8) | intv);
    tpc(h, TPC_SET_CMD, &stop, 0, 1, 1, &intv);
    return rc == MS_ETIMEOUT ? MS_ETIMEOUT : MS_EIO;
}

static u32 be16p(const u8 *p) { return ((u32)p[0] << 8) | p[1]; }

/* MSPRO-NOTES 4: write protect, attribute area, system information */
static int pro_card_init(ms_host *h)
{
    u8 st[4], *buf = h->buf, info[96];
    u32 count, i, found = 0, addr = 0, size = 0, first, last, p, k;
    int rc;
    if ((rc = window(h, MS_REG_STATUS, 4, MS_REG_PARAM, 8)) != MS_OK)
        return rc;
    if ((rc = tpc(h, TPC_READ_REG, 0, st, 4, 0, 0)) != MS_OK)
        return rc;
    h->d.write_protect = (st[2] & 0x01) || !MS_PRO_WRITES;      /* status0.WP */
    if ((rc = pro_xfer(h, MSPRO_CMD_READ_ATRB, 0, 1, buf)) != MS_OK)
        return rc;
    if (be16p(buf) != 0xA5C3) {
        ms_trace(h, TR_PRO, 0x200);
        return MS_EFORMAT;
    }
    count = buf[4] > 41 ? 41 : buf[4];
    h->d.attr_entries = count;
    for (i = 0; i < count; i++) {
        const u8 *e = buf + 0x10 + 12 * i;
        if (e[8] == 0x10) {                                     /* SYSINFO */
            addr = be32(e);
            size = be32(e + 4);
            found = 1;
            break;
        }
    }
    if (!found || size < 0x2E) {
        ms_trace(h, TR_PRO, 0x300);
        return MS_EFORMAT;
    }
    if (size > sizeof(info))
        size = sizeof(info);
    /* the pages that hold it (page 0 is in buf already) */
    first = addr / 512;
    last = (addr + size - 1) / 512;
    for (p = first, k = 0; p <= last; p++) {
        u32 from = p == first ? addr % 512 : 0, n;
        if (p != 0 && (rc = pro_xfer(h, MSPRO_CMD_READ_ATRB, p, 1, buf)) != MS_OK)
            return rc;
        for (n = from; n < 512 && k < size; n++)
            info[k++] = buf[n];
    }
    h->d.block_size = be16p(info + 0x02);
    h->d.user_blocks = be16p(info + 0x06);
    h->d.unit_size = be16p(info + 0x2C);
    if (h->d.unit_size != 512 || !h->d.block_size || !h->d.user_blocks) {
        ms_trace(h, TR_PRO, 0x400 | (h->d.unit_size >> 8));
        return MS_EFORMAT;
    }
    h->d.sectors = h->d.user_blocks * h->d.block_size;
    h->d.page_size = 512;
    ms_trace(h, TR_PRO_OK, h->d.sectors >> 8);
    return MS_OK;
}

/* power, identify, reset, parallel: everything before the media is read */
static int bus_up(ms_host *h)
{
    u8 id[4], cmd = MS_CMD_RESET, sys, intv;
    int rc;

    power_on(h);
    /* [4.4] identify (serial) */
    if ((rc = window(h, MS_REG_ID, 4, MS_REG_ID, 4)) != MS_OK)
        return rc;
    if ((rc = tpc(h, TPC_READ_REG, 0, id, 4, 0, 0)) != MS_OK)
        return rc;
    h->d.type = id[0];
    h->d.category = id[2];
    h->d.class_ = id[3];
    ms_trace(h, TR_ID, ((u32)id[0] << 16) | ((u32)id[2] << 8) | id[3]);
    h->d.pro = id[0] == 0x01 && id[2] == 0x00 && id[3] == 0x00;      /* MSPRO-NOTES 1.1 */
    if (h->d.pro)
        return pro_bus_up(h);
    if (!((id[0] == 0xFF && id[2] == 0xFF && (id[3] == 0xFF || (id[3] >= 1 && id[3] <= 3))) ||
          (id[0] == 0 && id[2] == 0 && id[3] == 0)))
        return MS_EFORMAT;          /* I/O card, ...: neither legacy nor PRO storage */
    /* [5.1] card reset, no INT wait */
    if ((rc = tpc(h, TPC_SET_CMD, &cmd, 0, 1, 0, 0)) != MS_OK)
        return rc;
    h->system = MS_SYS_BAMD;
    /* [4.5] 4-bit parallel, as Linux always does on this controller */
    sys = MS_SYS_BAMD | MS_SYS_PAM;
    if (window(h, MS_REG_EXTRA, 4, MS_REG_PARAM, 1) == MS_OK && tpc(h, TPC_WRITE_REG, &sys, 0, 1, 0, 0) == MS_OK) {
        h->d.parallel = 1;
        msh_mode(h, 1);
        if (msh_tpc(h, TPC_GET_INT, 0, &intv, 1, 0, 0) == MS_OK) {
            h->system = sys;
            h->window = 0;
            ms_trace(h, TR_PARALLEL, 1);
            return MS_OK;
        }
    }
    /* the switch failed: start again and stay serial */
    ms_trace(h, TR_PARALLEL, 0);
    power_on(h);
    if ((rc = window(h, MS_REG_ID, 4, MS_REG_ID, 4)) != MS_OK)
        return rc;
    if ((rc = tpc(h, TPC_SET_CMD, &cmd, 0, 1, 0, 0)) != MS_OK)
        return rc;
    return MS_OK;
}

static u32 lba_zone(u32 lba) { return lba < 494 ? 0 : (lba - 494) / 496 + 1; }

int ms_card_init(ms_host *h)
{
    u8 *used = h->used, *boot = h->boot, *buf = h->buf, ext[4];
    u32 boots = 0, pba, i, block_count, pages, page_size, zones, logical;
    u32 start, size, off, cur_page;
    int rc;

    h->d.inits++;
    ms_trace(h, TR_INIT, h->d.inits);
    h->d.card_state = MS_FAILED;
    h->d.sectors = 0;
    for (i = 0; i < sizeof(h->used); i++)
        used[i] = 0;

    rc = bus_up(h);
    if (rc != MS_OK) {
        fail(h, 1, rc);
        ms_trace(h, TR_CARD_FAIL, 1);
        return rc;
    }
    if (h->d.pro) {
        rc = pro_card_init(h);
        if (rc != MS_OK) {
            fail(h, 7, rc);
            ms_trace(h, TR_CARD_FAIL, 7);
            return rc;
        }
        h->d.card_state = MS_READY;
        return MS_OK;
    }

    /* [5.2] boot block: page 0 of one of PBAs 0..11, system flag clear, 00 01 */
    for (pba = 0; pba < BOOT_MAX_PBA && boots < 2; pba++) {
        if (read_page(h, pba, 0, MS_CP_PAGE, buf, ext) != MS_OK)
            continue;
        if ((ext[1] & MS_MGMT_SYSFLG) || buf[0] != 0x00 || buf[1] != 0x01)
            continue;
        if (boots == 0)
            for (i = 0; i < 512; i++)
                boot[i] = buf[i];
        h->d.boot_pba[boots++] = pba;
        ms_trace(h, TR_BOOT, pba);
    }
    if (!boots) {
        fail(h, 2, MS_EFORMAT);
        ms_trace(h, TR_CARD_FAIL, 2);
        return MS_EFORMAT;
    }

    /* [5.1] geometry from the boot page */
    pages = be16(boot + 0x1A2) * 2;
    block_count = be16(boot + 0x1A4);
    page_size = be16(boot + 0x1A8);
    h->d.pages_in_block = pages;
    h->d.block_count = block_count;
    h->d.page_size = page_size;
    ms_trace(h, TR_GEOMETRY, block_count);
    if (page_size != 512 || pages == 0 || pages > 256 || block_count < 512 || block_count > MS_MAX_BLOCKS ||
        block_count % 512) {
        fail(h, 3, MS_EFORMAT);
        ms_trace(h, TR_CARD_FAIL, 3);
        return MS_EFORMAT;
    }
    zones = block_count / 512;
    logical = zones * 496 - 2;          /* [5.4] */
    h->d.zones = zones;

    for (i = 0; i < boots; i++)
        used[h->d.boot_pba[i] / 8] |= (u8)(1 << (h->d.boot_pba[i] % 8));

    /* [5.3] factory bad blocks: big-endian PBAs, from byte 512 + start_addr of
     * the boot block (copy #1 if copy #0 cannot be read) */
    start = be32(boot + 0x170);
    size = be32(boot + 0x174);
    if (size > 2 * MS_MAX_BLOCKS)
        size = 2 * MS_MAX_BLOCKS;
    for (i = 0; i < boots; i++) {
        u32 e, ok = 1;
        cur_page = 0xFFFFFFFF;
        for (e = 0; e + 1 < size; e += 2) {
            u32 bad;
            off = 512 + start + e;
            if (off / 512 != cur_page) {
                cur_page = off / 512;
                if (cur_page >= pages || read_page(h, h->d.boot_pba[i], cur_page, MS_CP_PAGE, buf, ext) != MS_OK) {
                    ok = 0;
                    break;
                }
            }
            bad = (u32)buf[off % 512] << 8;
            /* an entry split across two pages */
            if ((off % 512) == 511) {
                cur_page++;
                if (cur_page >= pages || read_page(h, h->d.boot_pba[i], cur_page, MS_CP_PAGE, buf, ext) != MS_OK) {
                    ok = 0;
                    break;
                }
                bad |= buf[0];
            } else
                bad |= buf[off % 512 + 1];
            if (bad < block_count && !(used[bad / 8] & (1 << (bad % 8)))) {
                used[bad / 8] |= (u8)(1 << (bad % 8));
                h->d.bad_blocks++;
            }
        }
        if (ok)
            break;
    }

    /* [5.5] the logical -> physical map from every block's page 0 extra data */
    for (i = 0; i < MS_MAX_BLOCKS; i++)
        h->l2p[i] = MS_UNMAPPED;
    for (i = 0; i < sizeof(h->l2p_udst); i++)
        h->l2p_udst[i] = 0;
    h->d.mapped_blocks = h->d.collisions = 0;
    for (pba = 0; pba < block_count; pba++) {
        u32 lba;
        int udst;
        if (used[pba / 8] & (1 << (pba % 8)))
            continue;
        rc = read_page(h, pba, 0, MS_CP_EXTRA, buf, ext);
        if (rc == MS_EBADMSG)
            continue;                   /* damaged block */
        if (rc != MS_OK) {
            fail(h, 4, rc);
            ms_trace(h, TR_CARD_FAIL, 4);
            return rc;
        }
        if (!(ext[0] & MS_OVW_BKST))
            continue;                   /* bad block */
        if ((ext[1] & MS_MGMT_NORMAL) != MS_MGMT_NORMAL)
            continue;                   /* system / DRM block */
        if (!(ext[1] & MS_MGMT_ATFLG))
            continue;                   /* temporary table */
        lba = be16(ext + 2);
        if (lba == 0xFFFF || lba >= logical || lba_zone(lba) != pba / 512)
            continue;                   /* free, or not this zone's */
        udst = (ext[0] & MS_OVW_UDST) != 0;
        if (h->l2p[lba] != MS_UNMAPPED) {
            int old_udst = (h->l2p_udst[lba / 8] >> (lba % 8)) & 1;
            h->d.collisions++;
            /* keep the copy whose UDST is clear; with both set, the later one */
            if (udst && !old_udst)
                continue;
        } else
            h->d.mapped_blocks++;
        h->l2p[lba] = (u16)pba;
        if (udst)
            h->l2p_udst[lba / 8] |= (u8)(1 << (lba % 8));
        else
            h->l2p_udst[lba / 8] &= (u8)~(1 << (lba % 8));
    }

    h->d.sectors = logical * pages;
    h->d.card_state = MS_READY;
    ms_trace(h, TR_CARD_OK, h->d.sectors >> 8);
    return MS_OK;
}

/* PRO: up to 128 pages per command; on failure the card is brought up
 * again and the command retried once */
static int pro_rw(ms_host *h, u8 cmd, u32 sector, u32 count, u8 *buf)
{
    while (count) {
        u32 n = count > 128 ? 128 : count;
        int rc = pro_xfer(h, cmd, sector, n, buf);
        if (rc != MS_OK) {
            if (rc == MS_ENOCARD || bus_up(h) != MS_OK)
                return rc;
            rc = pro_xfer(h, cmd, sector, n, buf);
            if (rc != MS_OK) {
                fail(h, 6, rc);
                return rc;
            }
        }
        sector += n;
        count -= n;
        buf += n * 512;
    }
    return MS_OK;
}

int ms_write(ms_host *h, u32 sector, u32 count, const u8 *buf)
{
    if (h->d.card_state != MS_READY)
        return MS_ENOCARD;
    if (!h->d.pro || h->d.write_protect)
        return MS_EFORMAT;
    if (sector >= h->d.sectors || count > h->d.sectors - sector)
        return MS_ERANGE;
    return pro_rw(h, MSPRO_CMD_WRITE_DATA, sector, count, (u8 *)buf);
}

int ms_read(ms_host *h, u32 sector, u32 count, u8 *buf)
{
    u8 ext[4];
    u32 pages = h->d.pages_in_block;
    if (h->d.card_state != MS_READY)
        return MS_ENOCARD;
    if (sector >= h->d.sectors || count > h->d.sectors - sector)
        return MS_ERANGE;
    if (h->d.pro)
        return pro_rw(h, MSPRO_CMD_READ_DATA, sector, count, buf);
    for (; count; count--, sector++, buf += 512) {
        u32 lba = sector / pages, page = sector % pages, pba = h->l2p[lba];
        int rc;
        if (pba == MS_UNMAPPED) {
            u32 i;
            for (i = 0; i < 512; i++)
                buf[i] = 0xFF;          /* [5.5] never written */
            continue;
        }
        rc = read_page(h, pba, page, MS_CP_PAGE, buf, ext);
        if (rc != MS_OK) {
            fail(h, 5, rc);
            return rc;
        }
    }
    return MS_OK;
}
