/* Simulated SDHCI controller + SD memory card, for host-side tests. */
#ifndef SIM_H
#define SIM_H
#include "sd.h"
#include "scsidisk.h"

#define SIM_MAX_BLOCKS 8192

typedef struct sim {
    /* configuration */
    int present;
    int write_protect;
    int sdhc;            /* 1: SD 2.0 high capacity; 0: see v1 */
    int v1;              /* 1: SD 1.x card (no CMD8) */
    int mmc;             /* 1: does not answer CMD55 (like an MMC card) */
    int acmd41_busy;     /* ACMD41 replies "busy" this many times */
    u32 blocks;
    int fail_read_cmd;   /* >0: the Nth data read command gets a data CRC error */
    u16 version;         /* HOST_VERSION register */
    u32 caps;

    /* registers */
    u8  reg[256];

    /* card state */
    int cstate;          /* 0 idle 1 ready 2 ident 3 stby 4 tran 5 data */
    int app_cmd;
    u16 rca;
    int busy_left;
    u32 blklen;
    int bus4;

    /* data transfer */
    int xfer_dir;        /* 0 none, 1 read, 2 write */
    u32 xfer_addr;       /* current block */
    u32 xfer_left;
    u32 xfer_word;
    u8  xbuf[512];
    int read_cmds;
    int pending_dat_err;

    /* bookkeeping for asserts */
    int resets_all;
    int cmd_count[64];
    u32 last_arg[64];
    u8  mem[SIM_MAX_BLOCKS * 512];
} sim;

void sim_init(sim *s);
void sim_insert(sim *s);    /* set present + latch insert event */
void sim_remove(sim *s);
extern sim *g_sim;

#endif
