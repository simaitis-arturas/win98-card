/* host test for rwslice.h: a fake miniport loop (StartIo + timer) over a
 * sequence of requests; checks the pieces cover each request exactly, in
 * order, and that no more than RW_BUDGET sectors run between yields. */
#include <stdio.h>
#include <string.h>
#include "rwslice.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static unsigned since, max_run, pieces, next_lba, deferred;

/* run pieces while allowed: 1 finished, 0 must wait for the timer */
static int run(rw_job *j)
{
    unsigned char cdb[10];
    while (j->left) {
        unsigned n = rw_piece_len(j), got;
        if (!rw_may_run(since, n))
            return 0;
        got = rw_piece(j, cdb);
        CHECK(got == n && n <= RW_BUDGET && n > 0);
        CHECK(cdb[0] == j->op && cdb[1] == j->flags);
        CHECK((((unsigned)cdb[2] << 24) | (cdb[3] << 16) | (cdb[4] << 8) | cdb[5]) == next_lba);
        CHECK((((unsigned)cdb[7] << 8) | cdb[8]) == n);
        next_lba += n;
        since += n;
        if (since > max_run)
            max_run = since;
        pieces++;
        rw_advance(j, n);
    }
    return 1;
}

static void request(unsigned char op, unsigned lba, unsigned n)
{
    unsigned char cdb[10] = { op, 0x08, (unsigned char)(lba >> 24), (unsigned char)(lba >> 16),
                              (unsigned char)(lba >> 8), (unsigned char)lba, 0,
                              (unsigned char)(n >> 8), (unsigned char)n, 0 };
    rw_job j;
    unsigned guard = 0;
    CHECK(rw_parse(&j, cdb, 10, n * RW_SECTOR));
    CHECK(j.lba == lba && j.left == n && j.done == 0 && j.flags == 0x08);
    next_lba = lba;
    if (!run(&j)) {                     /* StartIo returned; the timer finishes it */
        deferred++;
        do {
            since = 0;                  /* HwTimer: Windows ran in between */
            CHECK(++guard < 10000);
        } while (!run(&j) && guard < 10000);
    }
    CHECK(j.left == 0 && j.done == n && next_lba == lba + n);
}

int main(void)
{
    rw_job j;
    unsigned char c[10] = { 0x28 };
    unsigned i;

    /* not for slicing */
    CHECK(!rw_parse(&j, c, 10, 512));                       /* 0 sectors */
    c[8] = 4;
    CHECK(!rw_parse(&j, c, 10, 3 * 512));                   /* buffer too small */
    CHECK(!rw_parse(&j, c, 6, 4 * 512));                    /* READ(6)-sized CDB */
    c[0] = 0x25;
    CHECK(!rw_parse(&j, c, 10, 4096));                      /* READ CAPACITY */

    /* one big read: 128 sectors = 4 pieces, 3 of them from the timer */
    since = 0;
    request(0x28, 1000, 128);
    CHECK(pieces == 4 && deferred == 1 && max_run <= RW_BUDGET);
    /* a long copy of small writes: they run at once until the budget is
     * used, then one waits for the timer */
    pieces = deferred = since = 0;
    for (i = 0; i < 64; i++)
        request(0x2A, 5000 + i * 8, 8);
    CHECK(pieces == 64 && deferred == 64 * 8 / RW_BUDGET - 1 && max_run <= RW_BUDGET);
    /* odd sizes and a top-of-range LBA */
    request(0x28, 0xFFFFFF00u, 77);
    request(0x2A, 7, 1);
    request(0x28, 9, 65535);
    CHECK(max_run <= RW_BUDGET);

    if (fails)
        return 1;
    printf("rwslice tests: ok\n");
    return 0;
}
