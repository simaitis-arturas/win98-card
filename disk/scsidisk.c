/* SCSI direct-access (removable disk) emulation over card.h. Windows 98's IOS
 * sees a card slot as a removable SCSI disk, like a ZIP drive. Shared by every
 * card type: nothing here knows which card it is. */
#include "scsidisk.h"

/* sense keys */
#define SK_NOT_READY       0x02
#define SK_MEDIUM_ERROR    0x03
#define SK_ILLEGAL_REQUEST 0x05
#define SK_UNIT_ATTENTION  0x06
#define SK_DATA_PROTECT    0x07

static u32 be32(const u8 *p) { return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3]; }
static u32 be16(const u8 *p) { return ((u32)p[0] << 8) | p[1]; }

static void put_be32(u8 *p, u32 v)
{
    p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v;
}

static void zero(u8 *p, u32 n) { while (n--) *p++ = 0; }

static void reply(scsi_req *r, const u8 *src, u32 n)
{
    u32 i;
    if (n > r->data_len)
        n = r->data_len;
    for (i = 0; i < n; i++)
        r->data[i] = src[i];
    r->xfer_len = n;
    r->status = SCSI_GOOD;
}

static void check(card *c, scsi_req *r, u8 key, u8 asc, u8 ascq)
{
    zero(c->sense, sizeof(c->sense));
    c->sense[0] = 0x70;          /* current error, fixed format */
    c->sense[2] = key;
    c->sense[7] = 10;            /* additional length */
    c->sense[12] = asc;
    c->sense[13] = ascq;
    r->xfer_len = 0;
    r->status = SCSI_CHECK_CONDITION;
}

static void good(card *c, scsi_req *r)
{
    zero(c->sense, sizeof(c->sense));
    c->sense[0] = 0x70;
    c->sense[7] = 10;
    r->xfer_len = 0;
    r->status = SCSI_GOOD;
}

static void inquiry(card *c, scsi_req *r)
{
    u8 id[36];
    unsigned i;
    if (r->cdb[1] & 0x01) {      /* EVPD pages: not supported */
        check(c, r, SK_ILLEGAL_REQUEST, 0x24, 0);
        return;
    }
    id[0] = 0x00;                /* direct access block device */
    id[1] = 0x80;                /* removable */
    id[2] = 0x02;                /* SCSI-2 */
    id[3] = 0x02;                /* response data format */
    id[4] = 31;
    id[5] = id[6] = id[7] = 0;
    for (i = 0; i < 28; i++)     /* vendor, product, revision */
        id[8 + i] = (u8)card_type.inquiry[i];
    reply(r, id, sizeof(id));
}

static void mode_sense(card *c, scsi_req *r, int ten)
{
    u8 hdr[8];
    zero(hdr, sizeof(hdr));
    /* header only: no block descriptors, no pages; just the WP bit */
    if (ten) {
        hdr[1] = 6;
        hdr[3] = card_write_protected(c) ? 0x80 : 0;
        reply(r, hdr, 8);
    } else {
        hdr[0] = 3;
        hdr[2] = card_write_protected(c) ? 0x80 : 0;
        reply(r, hdr, 4);
    }
}

static void rw(card *c, scsi_req *r, int write, u32 lba, u32 n)
{
    u32 sectors = card_sectors(c);
    int rc;

    if (n == 0) {
        good(c, r);
        return;
    }
    if (write && card_write_protected(c)) {
        check(c, r, SK_DATA_PROTECT, 0x27, 0);           /* write protected */
        return;
    }
    if (lba >= sectors || n > sectors - lba) {
        check(c, r, SK_ILLEGAL_REQUEST, 0x21, 0);        /* LBA out of range */
        return;
    }
    if (n > r->data_len / 512) {
        check(c, r, SK_ILLEGAL_REQUEST, 0x24, 0);
        return;
    }
    rc = card_rw(c, write, lba, n, r->data);
    if (rc == CARD_OK) {
        good(c, r);
        r->xfer_len = n * 512;
        return;
    }
    /* still there? Then start it again before the next command (no UNIT
     * ATTENTION: it is the same medium), unless only these sectors are bad */
    card_poll(c);
    if (card_state(c) == CARD_NONE) {
        check(c, r, SK_NOT_READY, 0x3A, 0);
        return;
    }
    if (rc != CARD_EDATA)
        card_restart(c);
    check(c, r, SK_MEDIUM_ERROR, write ? 0x0C : 0x11, 0);   /* write / unrecovered read error */
}

void scsi_disk_exec(card *c, scsi_req *r)
{
    const u8 *cdb = r->cdb;
    u8 buf[8];

    r->xfer_len = 0;
    card_trace(c, card_type.trace_scsi, cdb[0]);

    switch (cdb[0]) {
    case 0x12:  /* INQUIRY */
        inquiry(c, r);
        return;
    case 0x03:  /* REQUEST SENSE */
        if (c->sense[0] == 0)
            good(c, r);
        reply(r, c->sense, sizeof(c->sense));
        zero(c->sense, sizeof(c->sense));
        return;
    case 0xC1: {  /* vendor: the card's diagnostic page */
        u32 len;
        const void *d = card_diag(c, &len);
        reply(r, (const u8 *)d, len);
        return;
    }
    }

    /* everything else needs the medium; until the controller has been started
     * (the miniport does it on the first command that needs the card, or
     * CARDTEST) the slot looks empty and the hardware is not touched */
    if (!c->armed) {
        c->media_changed = 0;
        check(c, r, SK_NOT_READY, 0x3A, 0);
        return;
    }
    card_poll(c);
    if (card_state(c) == CARD_NONE) {
        c->media_changed = 0;    /* "no medium" says it all */
        check(c, r, SK_NOT_READY, 0x3A, 0);
        return;
    }
    if (c->media_changed) {
        c->media_changed = 0;
        check(c, r, SK_UNIT_ATTENTION, 0x28, 0);       /* medium may have changed */
        return;
    }
    if (card_state(c) == CARD_UNINIT)
        card_init(c);
    if (card_state(c) != CARD_READY) {
        /* unreadable or unsupported card: looks like no disk */
        check(c, r, SK_NOT_READY, 0x3A, 0);
        return;
    }

    switch (cdb[0]) {
    case 0x00:  /* TEST UNIT READY */
    case 0x1B:  /* START STOP UNIT */
    case 0x1E:  /* PREVENT ALLOW MEDIUM REMOVAL */
    case 0x2F:  /* VERIFY(10) */
    case 0x35:  /* SYNCHRONIZE CACHE(10) */
        good(c, r);
        return;
    case 0x25:  /* READ CAPACITY(10) */
        put_be32(buf, card_sectors(c) - 1);
        put_be32(buf + 4, 512);
        reply(r, buf, 8);
        return;
    case 0x1A:  /* MODE SENSE(6) */
        mode_sense(c, r, 0);
        return;
    case 0x5A:  /* MODE SENSE(10) */
        mode_sense(c, r, 1);
        return;
    case 0x08:  /* READ(6) */
    case 0x0A:  /* WRITE(6) */
        rw(c, r, cdb[0] == 0x0A, ((u32)(cdb[1] & 0x1F) << 16) | be16(cdb + 2), cdb[4] ? cdb[4] : 256);
        return;
    case 0x28:  /* READ(10) */
    case 0x2A:  /* WRITE(10) */
        rw(c, r, cdb[0] == 0x2A, be32(cdb + 2), be16(cdb + 7));
        return;
    default:
        check(c, r, SK_ILLEGAL_REQUEST, 0x20, 0);      /* invalid command operation code */
        return;
    }
}
