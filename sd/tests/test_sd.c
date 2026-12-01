/* Host-side tests: the SD protocol, SDHCI and the SCSI disk layer against the simulated controller/card. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sim.h"
#include "sdhci.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static sim S;
static sd_host H;
static u8 data[256 * 512];

static int scsi(const u8 *cdb, unsigned len, u8 *buf, u32 buflen)
{
    scsi_req r;
    r.cdb = cdb; r.cdb_len = len; r.data = buf; r.data_len = buflen;
    scsi_disk_exec(&H.c, &r);
    return r.status;
}

static int sense_key(void) { return H.c.sense[2]; }
static int asc(void) { return H.c.sense[12]; }

static int tur(void) { u8 c[6] = {0}; return scsi(c, 6, 0, 0); }

static int read10(u32 lba, u32 n, u8 *buf)
{
    u8 c[10] = {0x28, 0, (u8)(lba >> 24), (u8)(lba >> 16), (u8)(lba >> 8), (u8)lba, 0, (u8)(n >> 8), (u8)n, 0};
    return scsi(c, 10, buf, n * 512);
}

static int write10(u32 lba, u32 n, u8 *buf)
{
    u8 c[10] = {0x2A, 0, (u8)(lba >> 24), (u8)(lba >> 16), (u8)(lba >> 8), (u8)lba, 0, (u8)(n >> 8), (u8)n, 0};
    return scsi(c, 10, buf, n * 512);
}

static void fresh(void (*cfg)(sim *), u32 quirks)
{
    sim_init(&S);
    if (cfg) cfg(&S);
    memset(&H, 0, sizeof(H));
    sd_host_init(&H, quirks);
}

/* bring a just-inserted card to ready: UNIT ATTENTION, then GOOD */
static void settle(void)
{
    CHECK(tur() == SCSI_CHECK_CONDITION && sense_key() == 6 && asc() == 0x28);
    CHECK(tur() == SCSI_GOOD);
}

static void test_empty_slot(void)
{
    u8 c[6] = {0x12, 0, 0, 0, 36, 0}, buf[36];
    puts("empty slot");
    fresh(0, 0);
    CHECK(tur() == SCSI_CHECK_CONDITION && sense_key() == 2 && asc() == 0x3A);
    CHECK(scsi(c, 6, buf, 36) == SCSI_GOOD);
    CHECK(buf[0] == 0 && buf[1] == 0x80 && memcmp(buf + 8, "Ricoh", 5) == 0);
}

static void test_sdhc(void)
{
    u8 c[10] = {0x25}, cap[8];
    u32 i;
    puts("SDHC card: init, capacity, read/write");
    fresh(0, 0);
    sim_insert(&S);
    settle();
    CHECK(H.d.card_state == SD_READY);
    CHECK(H.d.high_capacity == 1);
    CHECK(H.d.bus_width == 4);
    CHECK(H.d.clock_khz == 25000);
    CHECK(H.d.rca == 0x1234);
    CHECK(H.d.blocks == 4096);
    CHECK((S.last_arg[41] & 0x40000000) != 0);        /* HCS offered */
    CHECK(S.cmd_count[16] == 0);                       /* no CMD16 for SDHC */
    CHECK(S.cmd_count[41] == S.acmd41_busy + 1);

    CHECK(scsi(c, 10, cap, 8) == SCSI_GOOD);
    CHECK(cap[0] == 0 && cap[1] == 0 && cap[2] == 0x0F && cap[3] == 0xFF);   /* 4095 */
    CHECK(cap[6] == 0x02 && cap[7] == 0x00);                                 /* 512 */

    /* single + multi-block read */
    CHECK(read10(7, 1, data) == SCSI_GOOD && memcmp(data, &S.mem[7 * 512], 512) == 0);
    CHECK(read10(100, 5, data) == SCSI_GOOD && memcmp(data, &S.mem[100 * 512], 5 * 512) == 0);
    CHECK(S.cmd_count[17] == 1 && S.cmd_count[18] == 1);

    for (i = 0; i < 3 * 512; i++) data[i] = (u8)(i ^ 0x5A);
    CHECK(write10(10, 3, data) == SCSI_GOOD);
    CHECK(memcmp(&S.mem[10 * 512], data, 3 * 512) == 0);
    memset(data, 0, 3 * 512);
    CHECK(read10(10, 3, data) == SCSI_GOOD);
    for (i = 0; i < 3 * 512; i++) if (data[i] != (u8)(i ^ 0x5A)) break;
    CHECK(i == 3 * 512);

    /* 200 blocks: split into 128 + 72 */
    S.cmd_count[18] = 0;
    CHECK(read10(1000, 200, data) == SCSI_GOOD && memcmp(data, &S.mem[1000 * 512], 200 * 512) == 0);
    CHECK(S.cmd_count[18] == 2);

    /* last block ok, past the end refused */
    CHECK(read10(4095, 1, data) == SCSI_GOOD);
    CHECK(read10(4095, 2, data) == SCSI_CHECK_CONDITION && sense_key() == 5 && asc() == 0x21);
    CHECK(read10(0xFFFFFFFF, 1, data) == SCSI_CHECK_CONDITION && sense_key() == 5);
}

static void cfg_v1(sim *s) { s->sdhc = 0; s->v1 = 1; s->blocks = 2048; }

static void test_sdsc_v1(void)
{
    u8 c6[6] = {0x08, 0, 0, 3, 2, 0};   /* READ(6) lba 3, 2 blocks */
    puts("SD 1.x standard-capacity card: byte addressing, CMD16");
    fresh(cfg_v1, 0);
    sim_insert(&S);
    settle();
    CHECK(H.d.card_state == SD_READY);
    CHECK(H.d.high_capacity == 0);
    CHECK(H.d.blocks == 2048);
    CHECK(S.cmd_count[16] == 1 && S.last_arg[16] == 512);
    CHECK((S.last_arg[41] & 0x40000000) == 0);
    CHECK(scsi(c6, 6, data, 1024) == SCSI_GOOD && memcmp(data, &S.mem[3 * 512], 1024) == 0);
    CHECK(S.last_arg[18] == 3 * 512);
}

static void cfg_wp(sim *s) { s->write_protect = 1; }

static void test_write_protect(void)
{
    u8 ms[6] = {0x1A, 0, 0x3F, 0, 255, 0}, buf[255];
    puts("write-protected card");
    fresh(cfg_wp, 0);
    sim_insert(&S);
    settle();
    CHECK(H.d.write_protect == 1);
    CHECK(scsi(ms, 6, buf, 255) == SCSI_GOOD && buf[0] == 3 && (buf[2] & 0x80));
    CHECK(write10(5, 1, data) == SCSI_CHECK_CONDITION && sense_key() == 7 && asc() == 0x27);
}

static void test_remove_reinsert(void)
{
    puts("remove / reinsert");
    fresh(0, 0);
    sim_insert(&S);
    settle();
    sim_remove(&S);
    CHECK(tur() == SCSI_CHECK_CONDITION && sense_key() == 2 && asc() == 0x3A);
    CHECK(H.d.card_state == SD_NONE);
    CHECK(tur() == SCSI_CHECK_CONDITION && sense_key() == 2);
    sim_insert(&S);
    settle();
    CHECK(H.d.inits == 2);
    CHECK(read10(0, 1, data) == SCSI_GOOD);

    /* swapped between two commands: insert event latched while still READY */
    sim_remove(&S);
    sim_insert(&S);
    settle();
    CHECK(H.d.inits == 3);
}

static void cfg_crc(sim *s) { s->fail_read_cmd = 2; }

static void test_crc_error(void)
{
    puts("data CRC error -> MEDIUM ERROR, then re-init and recover");
    fresh(cfg_crc, 0);
    sim_insert(&S);
    settle();
    CHECK(read10(0, 1, data) == SCSI_GOOD);                         /* read #1 */
    CHECK(read10(50, 4, data) == SCSI_CHECK_CONDITION && sense_key() == 3 && asc() == 0x11);
    CHECK(H.d.io_errors == 1);
    CHECK(read10(50, 4, data) == SCSI_GOOD && memcmp(data, &S.mem[50 * 512], 4 * 512) == 0);
    CHECK(H.d.inits == 2);
}

static void cfg_mmc(sim *s) { s->mmc = 1; }

static void test_unsupported_card(void)
{
    puts("MMC card (no CMD55): NOT READY, initialised only once");
    fresh(cfg_mmc, 0);
    sim_insert(&S);
    CHECK(tur() == SCSI_CHECK_CONDITION && sense_key() == 6);
    CHECK(tur() == SCSI_CHECK_CONDITION && sense_key() == 2 && asc() == 0x3A);
    CHECK(H.d.card_state == SD_FAILED);
    CHECK(tur() == SCSI_CHECK_CONDITION && sense_key() == 2);
    CHECK(H.d.inits == 1);
}

static void test_quirk_no_reset(void)
{
    puts("Sony quirk: no reset with the slot empty");
    fresh(0, Q_NO_CARD_NO_RESET);
    CHECK(S.resets_all == 0);
    fresh(0, 0);
    CHECK(S.resets_all == 1);
}

static void test_request_sense_and_diag(void)
{
    u8 rs[6] = {0x03, 0, 0, 0, 18, 0}, buf[18], diag[6] = {0xC1}, d[sizeof(sd_diag)];
    puts("REQUEST SENSE, diagnostic page");
    fresh(0, 0);
    CHECK(tur() == SCSI_CHECK_CONDITION);
    CHECK(scsi(rs, 6, buf, 18) == SCSI_GOOD && buf[0] == 0x70 && buf[2] == 2 && buf[12] == 0x3A);
    CHECK(scsi(rs, 6, buf, 18) == SCSI_GOOD && buf[2] == 0);         /* consumed */
    CHECK(scsi(diag, 6, d, sizeof(d)) == SCSI_GOOD);
    CHECK(memcmp(d, "SD98", 4) == 0);
    CHECK(((sd_diag *)d)->base_khz == 50000);
}

static void cfg_v3(sim *s) { s->version = 0x0002; s->caps = CAP_V330 | (200u << CAP_BASE_SHIFT); }

static void test_clock_divider(void)
{
    puts("clock dividers (2.0 power-of-two, 3.0 10-bit)");
    fresh(0, 0);
    sim_insert(&S);
    settle();
    CHECK(H.d.clock_khz == 25000);
    fresh(cfg_v3, 0);
    sim_insert(&S);
    settle();
    CHECK(H.d.base_khz == 200000);
    CHECK(H.d.clock_khz == 25000);
}

int main(void)
{
    test_empty_slot();
    test_sdhc();
    test_sdsc_v1();
    test_write_protect();
    test_remove_reinsert();
    test_crc_error();
    test_unsupported_card();
    test_quirk_no_reset();
    test_request_sense_and_diag();
    test_clock_divider();
    if (failures) {
        printf("%d check(s) failed\n", failures);
        return 1;
    }
    puts("all SD tests passed");
    return 0;
}
