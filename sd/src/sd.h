/* sd.h - an SD card slot: its state, shared by the SD card protocol
 * (sdcard.c) and the host controller below it (sdhost.h, sdhci.c). No OS
 * calls: registers and delays go through card.h's hal_* functions. */
#ifndef SD_H
#define SD_H
#include "card.h"

/* card_state: the same values as card.h's CARD_* */
#define SD_NONE    0   /* slot empty */
#define SD_UNINIT  1   /* card present, not yet initialised */
#define SD_READY   2   /* card selected, 4-bit (or 1-bit), ready for I/O */
#define SD_FAILED  3   /* card present but initialisation failed */

/* sd_* error codes */
#define SD_OK        0
#define SD_ETIMEOUT -1   /* card did not answer (command or data timeout) */
#define SD_EIO      -2   /* CRC / end bit / index error */
#define SD_EHANG    -3   /* controller never signalled completion */
#define SD_ENOCARD  -4
#define SD_ECARD    -5   /* card returned an error in its status */
#define SD_ERANGE   -6

#define SD_TRACE_LEN 64

/* controller quirks (sd_glue.c finds them, sdhci.c obeys them) */
#define Q_NO_CARD_NO_RESET 0x01  /* don't issue resets with the slot empty (Sony/Samsung Ricoh) */

/* "Diagnostic page" returned by vendor SCSI command 0xC1 (disk/scsidisk.c).
 * The layout is a contract with the diagnostic tool: append only. */
typedef struct sd_diag {
    u32 magic;            /* 'SD98' */
    u32 version;          /* layout version = 1 */
    u32 caps;             /* the controller: */
    u32 host_version;
    u32 base_khz;
    u32 clock_khz;
    u32 quirks;
    u32 card_state;       /* the card: */
    u32 ocr;
    u32 rca;
    u32 high_capacity;
    u32 bus_width;
    u32 blocks;
    u32 write_protect;
    u32 cid[4];
    u32 csd[4];
    u32 last_err;         /* (cmd << 16) | error status of the last failure */
    u32 io_errors;
    u32 inits;
    u32 trace_pos;
    u32 trace[SD_TRACE_LEN];
    card_pieces pieces;   /* the miniport: transfers done in pieces (card.h) */
} sd_diag;

typedef struct sd_host {
    card c;               /* first: what the layers above share (card.h) */
    sd_diag d;            /* state that is also exported for diagnostics */
} sd_host;

/* sdcard.c: the SD protocol */
void sd_host_init(sd_host *h, u32 quirks);  /* controller only, never touches a card */
void sd_poll_media(sd_host *h);              /* track insert / remove */
int  sd_card_init(sd_host *h);
int  sd_rw(sd_host *h, int write, u32 lba, u32 count, u8 *buf);
void sd_trace(sd_host *h, u32 code, u32 val);

/* trace codes (top byte of a trace entry; low 24 bits = value) */
#define TR_INIT      0x01
#define TR_INSERT    0x02
#define TR_REMOVE    0x03
#define TR_CMD_ERR   0x04   /* val = cmd << 16 | error status */
#define TR_CMD_HANG  0x05   /* val = cmd << 16 | interrupt status */
#define TR_INHIBIT   0x06   /* val = cmd << 16 | present state low 16 */
#define TR_DATA_ERR  0x07   /* val = cmd << 16 | error status */
#define TR_DATA_HANG 0x08   /* val = cmd << 16 | interrupt status */
#define TR_CARD_OK   0x09   /* val = blocks >> 8 */
#define TR_CARD_FAIL 0x0A   /* val = step */
#define TR_RESET_TO  0x0B   /* val = reset bits */
#define TR_CLK_TO    0x0C
#define TR_SCSI      0x0D   /* val = opcode */

#endif
