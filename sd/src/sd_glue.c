/* sd_glue.c - card.h for SD cards on an SDHCI controller, and what is
 * particular to the one this driver is for: the Ricoh R5C822
 * (PCI\VEN_1180&DEV_0822). Another SDHCI controller is a new entry in
 * card_type and, if it needs any, its quirks in card_setup. */
#include "card.h"
#include "sd.h"

#define SONY_VENDOR    0x104D
#define SAMSUNG_VENDOR 0x144D

typedef char states_match_card_h[SD_NONE == CARD_NONE && SD_UNINIT == CARD_UNINIT &&
                                 SD_READY == CARD_READY && SD_FAILED == CARD_FAILED ? 1 : -1];

const struct card_type card_type = {
    0x1180, 0x0822,                 /* Ricoh R5C822 */
    0x100,                          /* SDHCI registers */
    sizeof(sd_host),
    "Ricoh   SD Card Reader  0.1 ",
    TR_SCSI,
};

static sd_host *H(card *c) { return (sd_host *)c; }

void card_setup(card *c, const u8 *pci)
{
    u32 subsys_vendor = pci[0x2C] | (u32)pci[0x2D] << 8, quirks = 0;
    /* Linux sdhci-pci ricoh_probe: Sony/Samsung boards must not be reset
     * with the slot empty. */
    if (subsys_vendor == SONY_VENDOR || subsys_vendor == SAMSUNG_VENDOR)
        quirks |= Q_NO_CARD_NO_RESET;
    H(c)->d.quirks = quirks;
}

void card_start(card *c)               { sd_host_init(H(c), H(c)->d.quirks); }
void card_poll(card *c)                { sd_poll_media(H(c)); }
int  card_state(card *c)               { return (int)H(c)->d.card_state; }
void card_init(card *c)                { sd_card_init(H(c)); }
void card_restart(card *c)             { H(c)->d.card_state = SD_UNINIT; }
u32  card_sectors(card *c)             { return H(c)->d.blocks; }
int  card_write_protected(card *c)     { return H(c)->d.write_protect != 0; }
void card_trace(card *c, u32 code, u32 val) { sd_trace(H(c), code, val); }
card_pieces *card_pieces_of(card *c)   { return &H(c)->d.pieces; }

int card_rw(card *c, int write, u32 lba, u32 n, u8 *buf)
{
    return sd_rw(H(c), write, lba, n, buf) == SD_OK ? CARD_OK : CARD_EIO;
}

u32 card_reg(card *c, unsigned off, unsigned width)
{
    return width == 1 ? hal_r8(c, off) : width == 2 ? hal_r16(c, off) : hal_r32(c, off);
}

const void *card_diag(card *c, u32 *len)
{
    *len = sizeof(H(c)->d);
    return &H(c)->d;
}
