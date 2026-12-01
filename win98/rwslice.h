/* rwslice.h - splitting READ(10) / WRITE(10) into pieces, for the miniport
 * (miniport.c) that every card reader driver here is built on.
 *
 * The readers have no interrupt, so every transfer is polled. Done in one go
 * inside HwStartIo, a big file copy kept Windows 98 from running at all: the
 * mouse and the copy window's progress froze until the copy finished. With
 * these helpers a miniport moves at most RW_BUDGET sectors, then returns and
 * finishes the rest from its HwTimer callback, so Windows runs in between.
 *
 * Plain C with no driver types, so the host tests can run it.
 */
#ifndef RWSLICE_H
#define RWSLICE_H

#define RW_SECTOR   512u
#define RW_BUDGET   32u      /* sectors (16 KB) moved before Windows gets the processor back */
#define RW_GAP_US   1000u    /* the timer delay between pieces */

typedef struct {
    unsigned char op, flags;            /* 0x28 READ(10) / 0x2A WRITE(10); CDB byte 1 */
    unsigned lba, left, done;           /* in sectors */
} rw_job;

/* 1: a READ(10) / WRITE(10) of at least one sector, with a buffer for all of it */
static int rw_parse(rw_job *j, const unsigned char *cdb, unsigned cdb_len, unsigned data_len)
{
    unsigned n;
    if (cdb_len < 10 || (cdb[0] != 0x28 && cdb[0] != 0x2A))
        return 0;
    n = ((unsigned)cdb[7] << 8) | cdb[8];
    if (!n || data_len / RW_SECTOR < n)
        return 0;
    j->op = cdb[0];
    j->flags = cdb[1];
    j->lba = ((unsigned)cdb[2] << 24) | ((unsigned)cdb[3] << 16) | ((unsigned)cdb[4] << 8) | cdb[5];
    j->left = n;
    j->done = 0;
    return 1;
}

static unsigned rw_piece_len(const rw_job *j)
{
    return j->left < RW_BUDGET ? j->left : RW_BUDGET;
}

/* the next piece as its own READ(10) / WRITE(10); returns its sector count */
static unsigned rw_piece(const rw_job *j, unsigned char cdb[10])
{
    unsigned n = rw_piece_len(j), i;
    for (i = 0; i < 10; i++)
        cdb[i] = 0;
    cdb[0] = j->op;
    cdb[1] = j->flags;
    cdb[2] = (unsigned char)(j->lba >> 24);
    cdb[3] = (unsigned char)(j->lba >> 16);
    cdb[4] = (unsigned char)(j->lba >> 8);
    cdb[5] = (unsigned char)j->lba;
    cdb[7] = (unsigned char)(n >> 8);
    cdb[8] = (unsigned char)n;
    return n;
}

static void rw_advance(rw_job *j, unsigned n)
{
    j->lba += n;
    j->left -= n;
    j->done += n;
}

/* may a piece of n sectors run now? Always after a yield (so every timer call
 * makes progress), otherwise only while the budget lasts. */
static int rw_may_run(unsigned since_yield, unsigned n)
{
    return since_yield == 0 || since_yield + n <= RW_BUDGET;
}

#endif
