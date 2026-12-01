/* sim.h - a simulated Ricoh R5C592 with a legacy Memory Stick (Duo) card:
 * the host registers and FIFO as docs/R5C592-MS-NOTES.md describes them, and
 * a card with a boot block, a bad-block list and a logical block map. */
#ifndef SIM_H
#define SIM_H
#include "ms.h"
#include "scsidisk.h"

#define SIM_BLOCKS 1024     /* 16 MB: 2 zones */
#define SIM_PAGES  32       /* 16 KB blocks */

typedef struct sim {
    /* host registers */
    u32 io, power, io_mode, msc, status, dma;
    unsigned char fifo[512];
    unsigned fifo_len, fifo_pos;    /* bytes in the FIFO, next to read */
    /* card */
    int present, card_parallel;
    unsigned char regs[32];         /* card register file */
    unsigned char r_off, r_len, w_off, w_len;
    unsigned char intreg;
    unsigned char page[512];
    unsigned char id[4];            /* type, if_mode, category, class */
    unsigned char *data;            /* SIM_BLOCKS * SIM_PAGES * 512 */
    unsigned char *extra;           /* SIM_BLOCKS * SIM_PAGES * 4 */
    /* fault injection */
    int no_parallel;                /* the card ignores the parallel switch */
    int uncorr_pba, uncorr_page, uncorr_times;  /* uncorrectable reads left */
    int corr_pba, corr_page;        /* this page always reports "corrected" */
    /* Memory Stick PRO card (sim_new_pro_card) */
    int pro, pro_wp;
    unsigned pro_sectors;
    unsigned char *pro_data;        /* pro_sectors * 512 */
    unsigned char attr[1024];       /* attribute area: header page + system information page */
    unsigned char pro_cmd;          /* command in progress, 0 none */
    unsigned pro_addr, pro_left;
    int pro_err;                    /* this sector always fails (-1: none) */
    unsigned stops;
    /* counters */
    unsigned tpcs, page_reads;
} sim;

extern sim S;

void sim_new_card(void);            /* the standard 16 MB card, inserted */
void sim_new_pro_card(void);        /* an 8 MB Memory Stick PRO Duo, inserted */
unsigned char sim_pro_pattern(unsigned sector, unsigned i);
void sim_remove(void);
/* the bytes logical block lba, page p holds on the standard card */
unsigned char sim_pattern(unsigned lba, unsigned page, unsigned i, int alt);

#endif
