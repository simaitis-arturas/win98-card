/* ms_glue.c - card.h for Memory Stick cards on the Ricoh R5C592
 * (PCI\VEN_1180&DEV_0592). */
#include "card.h"
#include "ms.h"
#include "r592.h"

typedef char states_match_card_h[MS_NONE == CARD_NONE && MS_UNINIT == CARD_UNINIT &&
                                 MS_READY == CARD_READY && MS_FAILED == CARD_FAILED ? 1 : -1];

const struct card_type card_type = {
    0x1180, 0x0592,                 /* Ricoh R5C592 */
    R592_REGS_SIZE,
    sizeof(ms_host),
    "Ricoh   Memory Stick    0.1 ",
    TR_SCSI,
};

static ms_host *H(card *c) { return (ms_host *)c; }

void card_setup(card *c, const u8 *pci) { (void)c; (void)pci; }  /* no quirks known */
void card_start(card *c)               { ms_host_init(H(c)); }
void card_poll(card *c)                { ms_poll_media(H(c)); }
int  card_state(card *c)               { return (int)H(c)->d.card_state; }
void card_init(card *c)                { ms_card_init(H(c)); }
void card_restart(card *c)             { H(c)->d.card_state = MS_UNINIT; }
u32  card_sectors(card *c)             { return H(c)->d.sectors; }
int  card_write_protected(card *c)     { return H(c)->d.write_protect != 0; }
void card_trace(card *c, u32 code, u32 val) { ms_trace(H(c), code, val); }
card_pieces *card_pieces_of(card *c)   { return &H(c)->d.pieces; }

int card_rw(card *c, int write, u32 lba, u32 n, u8 *buf)
{
    int rc = write ? ms_write(H(c), lba, n, buf) : ms_read(H(c), lba, n, buf);
    return rc == MS_OK ? CARD_OK : rc == MS_EBADMSG ? CARD_EDATA : CARD_EIO;
}

/* 32-bit registers only */
u32 card_reg(card *c, unsigned off, unsigned width)
{
    (void)width;
    return hal_r32(c, off & ~3u);
}

const void *card_diag(card *c, u32 *len)
{
    *len = sizeof(H(c)->d);
    return &H(c)->d;
}
