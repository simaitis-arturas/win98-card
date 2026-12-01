/* test_ms.c - host tests: the R5C592 + legacy Memory Stick read path against
 * the simulator (tests/sim.c), and the SCSI disk it presents */
#include <stdio.h>
#include <string.h>
#include "ms.h"
#include "scsidisk.h"
#include "r592.h"
#include "sim.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static ms_host H;
static unsigned char buf[512 * 4];

static int sector_is(unsigned lba, unsigned page, int alt, const unsigned char *p)
{
    unsigned i;
    for (i = 0; i < 512; i++)
        if (p[i] != sim_pattern(lba, page, i, alt))
            return 0;
    return 1;
}

static int read1(unsigned lba, unsigned page)
{
    return ms_read(&H, lba * SIM_PAGES + page, 1, buf);
}

static void fresh(void)
{
    sim_new_card();
    memset(&H, 0, sizeof(H));
    ms_host_init(&H);
}

static void test_init(void)
{
    fresh();
    CHECK(H.d.card_state == MS_UNINIT && H.c.media_changed);
    CHECK((S.msc & (R592_REG_MSC_EN_MASK | R592_REG_MSC_ACK_MASK)) == 0);   /* no IRQ enables, nothing pending */
    CHECK(S.power == 0);
    CHECK(ms_card_init(&H) == MS_OK && H.d.card_state == MS_READY);
    CHECK(H.d.type == 0 && H.d.category == 0 && H.d.class_ == 0);
    CHECK(H.d.parallel == 1 && S.card_parallel == 1 && S.io_mode == R592_IO_MODE_PARALLEL);
    CHECK(H.d.boot_pba[0] == 0 && H.d.boot_pba[1] == 1);
    CHECK(H.d.block_count == 1024 && H.d.pages_in_block == 32 && H.d.zones == 2);
    CHECK(H.d.bad_blocks == 2);                         /* 5 and 700; 5000 is past the end */
    CHECK(H.d.sectors == (2 * 496 - 2) * 32);           /* 31680 */
    CHECK(H.d.collisions == 2);                         /* logical 10 and 20 */
    CHECK(H.d.mapped_blocks == 990 - 1);                /* all but logical 100 */
}

static void test_reads(void)
{
    unsigned i;
    CHECK(read1(0, 0) == MS_OK && sector_is(0, 0, 0, buf));
    CHECK(read1(493, 31) == MS_OK && sector_is(493, 31, 0, buf));
    CHECK(read1(494, 0) == MS_OK && sector_is(494, 0, 0, buf));      /* first of zone 1 */
    CHECK(read1(989, 31) == MS_OK && sector_is(989, 31, 0, buf));    /* last sector */
    CHECK(read1(10, 3) == MS_OK && sector_is(10, 3, 1, buf));        /* the newer copy (UDST clear) */
    CHECK(read1(20, 3) == MS_OK && sector_is(20, 3, 0, buf));        /* the old copy (UDST clear) */
    CHECK(read1(30, 0) == MS_OK && sector_is(30, 0, 0, buf));        /* not the bad block's */
    CHECK(read1(40, 0) == MS_OK && sector_is(40, 0, 0, buf));        /* not the system block's */
    CHECK(read1(50, 0) == MS_OK && sector_is(50, 0, 0, buf));        /* not the temporary table's */
    CHECK(read1(600, 0) == MS_OK && sector_is(600, 0, 0, buf));      /* not zone 0's stray copy */
    CHECK(read1(100, 7) == MS_OK);                                   /* never written: all FF */
    for (i = 0; i < 512 && buf[i] == 0xFF; i++)
        ;
    CHECK(i == 512);
    /* several sectors across a block boundary */
    CHECK(ms_read(&H, 5 * 32 + 30, 4, buf) == MS_OK && sector_is(5, 30, 0, buf) && sector_is(5, 31, 0, buf + 512) &&
          sector_is(6, 0, 0, buf + 1024) && sector_is(6, 1, 0, buf + 1536));
    CHECK(ms_read(&H, H.d.sectors - 1, 2, buf) == MS_ERANGE);
}

static void test_errors(void)
{
    unsigned pba = H.l2p[60], before;
    /* the card corrects an error: the data is used */
    S.corr_pba = (int)pba;
    S.corr_page = 2;
    before = H.d.corrected;
    CHECK(read1(60, 2) == MS_OK && sector_is(60, 2, 0, buf) && H.d.corrected == before + 1);
    S.corr_pba = -1;
    /* one uncorrectable read: the retry (after a full reset) gets the data */
    S.uncorr_pba = (int)pba;
    S.uncorr_page = 4;
    S.uncorr_times = 1;
    CHECK(read1(60, 4) == MS_OK && sector_is(60, 4, 0, buf));
    CHECK(H.d.parallel == 1);                           /* back in parallel after the reset */
    /* uncorrectable every time: an error */
    S.uncorr_times = -1;
    CHECK(read1(60, 4) == MS_EBADMSG);
    S.uncorr_pba = -1;
    CHECK(read1(60, 4) == MS_OK && sector_is(60, 4, 0, buf));
}

static void test_serial_fallback(void)
{
    fresh();
    S.no_parallel = 1;
    CHECK(ms_card_init(&H) == MS_OK && H.d.parallel == 0 && S.io_mode == R592_IO_MODE_SERIAL);
    CHECK(read1(123, 9) == MS_OK && sector_is(123, 9, 0, buf));
    CHECK(read1(10, 0) == MS_OK && sector_is(10, 0, 1, buf));
}

static void test_other_cards(void)
{
    /* a Memory Stick I/O card (category 01): not storage */
    fresh();
    S.id[0] = 0x01;
    S.id[2] = 0x01;
    S.id[3] = 0x00;
    CHECK(ms_card_init(&H) == MS_EFORMAT && H.d.card_state == MS_FAILED && !H.d.pro);
    /* plain Memory Stick (FF/FF/FF) is fine */
    fresh();
    S.id[0] = S.id[2] = S.id[3] = 0xFF;
    CHECK(ms_card_init(&H) == MS_OK);
    /* no boot block */
    fresh();
    S.data[0] = S.data[1] = 0;                          /* PBA 0 page 0 no longer 00 01 */
    S.data[(size_t)SIM_PAGES * 512 + 1] = 0;            /* nor PBA 1 */
    CHECK(ms_card_init(&H) == MS_EFORMAT);
    /* boot block #0 unreadable: #1 is used */
    fresh();
    S.uncorr_pba = 0;
    S.uncorr_page = 0;
    S.uncorr_times = -1;
    CHECK(ms_card_init(&H) == MS_OK && H.d.boot_pba[0] == 1);
}

static void scsi(const unsigned char *cdb, unsigned n, scsi_req *r)
{
    r->cdb = cdb;
    r->cdb_len = n;
    r->data = buf;
    r->data_len = sizeof(buf);
    scsi_disk_exec(&H.c, r);
}

static void test_cold(void)
{
    static const unsigned char tur[6] = { 0 };
    scsi_req r;
    unsigned tpcs;
    sim_new_card();
    memset(&H, 0, sizeof(H));                           /* the miniport at boot: no ms_host_init */
    tpcs = S.tpcs;
    r.cdb = tur;
    r.cdb_len = 6;
    r.data = buf;
    r.data_len = sizeof(buf);
    scsi_disk_exec(&H.c, &r);
    CHECK(r.status == SCSI_CHECK_CONDITION && H.c.sense[2] == 0x02 && H.c.sense[12] == 0x3A);
    CHECK(S.tpcs == tpcs && S.power == 0);              /* nothing touched */
}

static int pro_is(unsigned sector, const unsigned char *p)
{
    unsigned i;
    for (i = 0; i < 512; i++)
        if (p[i] != sim_pro_pattern(sector, i))
            return 0;
    return 1;
}

static void pro_fresh(void)
{
    sim_new_pro_card();
    memset(&H, 0, sizeof(H));
    ms_host_init(&H);
}

static void test_pro(void)
{
    static unsigned char big[300 * 512], w[2 * 512];
    unsigned i;
    pro_fresh();
    CHECK(ms_card_init(&H) == MS_OK && H.d.card_state == MS_READY && H.d.pro == 1);
    CHECK(H.d.parallel == 1 && S.card_parallel == 1 && H.system == MSPRO_SYS_PAR4);
    CHECK(H.d.unit_size == 512 && H.d.block_size == 32 && H.d.user_blocks == 500 && H.d.sectors == 16000);
    CHECK(H.d.attr_entries == 2);
    CHECK(H.d.write_protect == 0);                      /* the host tests build with MS_PRO_WRITES 1 */
    CHECK(ms_read(&H, 100, 3, buf) == MS_OK && pro_is(100, buf) && pro_is(102, buf + 1024));
    CHECK(ms_read(&H, 1000, 300, big) == MS_OK && pro_is(1000, big) && pro_is(1127, big + 127 * 512) &&
          pro_is(1128, big + 128 * 512) && pro_is(1299, big + 299 * 512));   /* across the 128-page commands */
    CHECK(ms_read(&H, 15999, 1, buf) == MS_OK && pro_is(15999, buf));
    CHECK(ms_read(&H, 15999, 2, buf) == MS_ERANGE);
    /* write and read back */
    for (i = 0; i < sizeof(w); i++)
        w[i] = (unsigned char)(i * 7 + 1);
    CHECK(ms_write(&H, 50, 2, w) == MS_OK);
    CHECK(ms_read(&H, 50, 2, buf) == MS_OK && memcmp(buf, w, sizeof(w)) == 0);
    CHECK(ms_read(&H, 52, 1, buf) == MS_OK && pro_is(52, buf));
    /* a sector that always fails: STOP, one retry after a new bring-up, error */
    S.pro_err = 777;
    i = S.stops;
    CHECK(ms_read(&H, 770, 10, big) == MS_EIO && S.stops >= i + 2);
    S.pro_err = -1;
    CHECK(ms_read(&H, 770, 10, big) == MS_OK && pro_is(777, big + 7 * 512));

    /* write-protected card */
    pro_fresh();
    S.pro_wp = 1;
    CHECK(ms_card_init(&H) == MS_OK && H.d.write_protect == 1);
    CHECK(ms_write(&H, 50, 1, w) == MS_EFORMAT);
    /* the card refuses 4-bit: serial */
    pro_fresh();
    S.no_parallel = 1;
    CHECK(ms_card_init(&H) == MS_OK && H.d.parallel == 0 && H.system == MSPRO_SYS_SERIAL);
    CHECK(ms_read(&H, 4321, 2, buf) == MS_OK && pro_is(4321, buf) && pro_is(4322, buf + 512));
    /* a broken attribute area */
    pro_fresh();
    S.attr[0] = 0;
    CHECK(ms_card_init(&H) == MS_EFORMAT && H.d.card_state == MS_FAILED);
    /* SCSI */
    {
        static const unsigned char cap[10] = { 0x25 }, wr10[10] = { 0x2A, 0, 0, 0, 0, 9, 0, 0, 1, 0 },
            rd10[10] = { 0x28, 0, 0, 0, 0, 9, 0, 0, 1, 0 }, ms6[6] = { 0x1A, 0, 0x3F, 0, 4, 0 };
        scsi_req r;
        pro_fresh();
        ms_card_init(&H);
        H.c.media_changed = 0;
        r.cdb = cap; r.cdb_len = 10; r.data = buf; r.data_len = sizeof(buf);
        scsi_disk_exec(&H.c, &r);
        CHECK(r.status == SCSI_GOOD && ((buf[0] << 24) | (buf[1] << 16) | (buf[2] << 8) | buf[3]) == 15999);
        r.cdb = ms6; r.cdb_len = 6;
        scsi_disk_exec(&H.c, &r);
        CHECK(r.status == SCSI_GOOD && !(buf[2] & 0x80));       /* writable */
        memset(buf, 0x3C, 512);
        r.cdb = wr10; r.cdb_len = 10; r.data_len = 512;
        scsi_disk_exec(&H.c, &r);
        CHECK(r.status == SCSI_GOOD);
        memset(buf, 0, 512);
        r.cdb = rd10;
        scsi_disk_exec(&H.c, &r);
        CHECK(r.status == SCSI_GOOD && buf[0] == 0x3C && buf[511] == 0x3C);
    }
}

static void test_scsi(void)
{
    static const unsigned char inq[6] = { 0x12, 0, 0, 0, 36, 0 }, tur[6] = { 0 }, cap[10] = { 0x25 },
        rd10[10] = { 0x28, 0, 0, 0, 0x00, 0x20, 0, 0, 2, 0 }, wr10[10] = { 0x2A, 0, 0, 0, 0, 0, 0, 0, 1, 0 },
        ms6[6] = { 0x1A, 0, 0x3F, 0, 4, 0 }, sense[6] = { 0x03, 0, 0, 0, 18, 0 };
    scsi_req r;
    fresh();
    scsi(inq, 6, &r);
    CHECK(r.status == SCSI_GOOD && (buf[1] & 0x80) && memcmp(buf + 16, "Memory Stick    ", 16) == 0);
    scsi(tur, 6, &r);                                   /* a new card: unit attention first */
    CHECK(r.status == SCSI_CHECK_CONDITION && H.c.sense[2] == 0x06);
    scsi(tur, 6, &r);
    CHECK(r.status == SCSI_GOOD && H.d.card_state == MS_READY);
    scsi(cap, 10, &r);
    CHECK(r.status == SCSI_GOOD && r.xfer_len == 8 &&
          ((buf[0] << 24) | (buf[1] << 16) | (buf[2] << 8) | buf[3]) == 31679 && buf[6] == 2 && buf[7] == 0);
    scsi(rd10, 10, &r);                                 /* sectors 32, 33 = logical 1, pages 0, 1 */
    CHECK(r.status == SCSI_GOOD && r.xfer_len == 1024 && sector_is(1, 0, 0, buf) && sector_is(1, 1, 0, buf + 512));
    scsi(wr10, 10, &r);
    CHECK(r.status == SCSI_CHECK_CONDITION && H.c.sense[2] == 0x07 && H.c.sense[12] == 0x27);   /* write protected */
    scsi(ms6, 6, &r);
    CHECK(r.status == SCSI_GOOD && (buf[2] & 0x80));    /* WP bit */
    sim_remove();
    scsi(tur, 6, &r);
    CHECK(r.status == SCSI_CHECK_CONDITION && H.c.sense[2] == 0x02 && H.c.sense[12] == 0x3A);   /* no medium */
    scsi(sense, 6, &r);
    CHECK(r.status == SCSI_GOOD && buf[2] == 0x02);
    CHECK(S.power == 0);                                /* powered off when the card left */
}

int main(void)
{
    test_init();
    test_reads();
    test_errors();
    test_serial_fallback();
    test_other_cards();
    test_cold();
    test_pro();
    test_scsi();
    if (fails) {
        printf("%d FAILED (last error %08x, trace pos %u)\n", fails, H.d.last_err, H.d.trace_pos);
        return 1;
    }
    printf("memory stick tests: ok (%u TPCs)\n", S.tpcs);
    return 0;
}
