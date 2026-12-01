/* card.h - what the layers above a card type need from it.
 *
 *   win98/miniport.c   Windows 98's SCSIPORT: PCI, registers, transfers in pieces
 *   disk/scsidisk.c    SCSI disk commands -> the functions below
 *   ---------------------------------------------------------------- card.h
 *   sd/src/sd_glue.c        SD cards       (sdcard.c over sdhci.c)
 *   memstick/src/ms_glue.c  Memory Stick   (mscard.c over r592.c)
 *
 * Each driver links exactly one implementation of this file. Nothing above
 * it names a card or a chip, and the build fails if it does: a new card type
 * or controller is new code below this line only. */
#ifndef CARD_H
#define CARD_H

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;

/* The part of a card's state that the layers above share. Every card type's
 * state begins with it, so a card * is also a pointer to that state. */
typedef struct card {
    void *regs;           /* the controller's registers, mapped */
    int   armed;          /* card_start has run: until then the hardware is not touched */
    int   media_changed;  /* say UNIT ATTENTION before the next media command */
    u8    sense[18];      /* the last sense data, for REQUEST SENSE */
} card;

/* card_state() */
#define CARD_NONE    0    /* the slot is empty */
#define CARD_UNINIT  1    /* a card is in and has not been started */
#define CARD_READY   2    /* ready for reads (and writes) */
#define CARD_FAILED  3    /* a card is in but cannot be used */

/* card_rw() */
#define CARD_OK      0
#define CARD_EDATA  -1    /* these sectors cannot be read; the card itself is fine */
#define CARD_EIO    -2    /* anything else: the card is started again */

/* Big transfers are moved in pieces (win98/rwslice.h); the miniport counts
 * how that went in the card's diagnostic page, which ends with these. */
typedef struct card_pieces {
    u32 timer_calls;      /* HwTimer calls; 0 = the timer never fired, everything is done in one go */
    u32 deferred;         /* READ/WRITE commands finished from the timer */
    u32 low_buffer;       /* ... done in one go because the buffer was not a global address */
} card_pieces;

/* the card type and its controller */
struct card_type {
    u16  pci_vendor, pci_device;    /* the controller */
    u32  regs_size;                 /* bytes of registers (BAR 0, memory) */
    u32  state_size;                /* bytes of the card's state, beginning with struct card */
    char inquiry[28] __attribute__((nonstring));    /* INQUIRY: vendor (8), product (16), revision (4) */
    u8   trace_scsi;                /* the trace code that records a SCSI command */
};
extern const struct card_type card_type;

void card_setup(card *c, const u8 *pci);     /* once, with the PCI configuration space (64 bytes) */
void card_start(card *c);                    /* the controller only, never a card; sets armed */
void card_poll(card *c);                     /* notice insert and remove; sets media_changed */
int  card_state(card *c);                    /* CARD_* */
void card_init(card *c);                     /* start the card that is in */
void card_restart(card *c);                  /* start it again before the next command */
u32  card_sectors(card *c);                  /* capacity in 512-byte sectors */
int  card_write_protected(card *c);
int  card_rw(card *c, int write, u32 lba, u32 n, u8 *buf);     /* CARD_OK, CARD_EDATA, CARD_EIO */
void card_trace(card *c, u32 code, u32 val);
u32  card_reg(card *c, unsigned off, unsigned width);   /* one register, for CARDTEST (vendor command C2 04) */
const void *card_diag(card *c, u32 *len);    /* the diagnostic page (vendor command C1) */
card_pieces *card_pieces_of(card *c);

/* Register access and delays: win98/miniport.c, or a simulator in tests/.
 * Only a controller's code (sdhci.c, r592.c) reads or writes registers. */
u8   hal_r8 (card *c, unsigned off);
u16  hal_r16(card *c, unsigned off);
u32  hal_r32(card *c, unsigned off);
void hal_w8 (card *c, unsigned off, u8  v);
void hal_w16(card *c, unsigned off, u16 v);
void hal_w32(card *c, unsigned off, u32 v);
void hal_stall(card *c, unsigned us);

#endif
