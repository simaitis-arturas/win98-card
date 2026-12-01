/* sdhost.h - what the SD protocol (sdcard.c) needs from a host controller.
 * sdhci.c implements it for the standard SD Host Controller, which nearly
 * every PCI SD reader is; a controller that is not would be a new file
 * implementing these, with sdcard.c unchanged. */
#ifndef SDHOST_H
#define SDHOST_H
#include "sd.h"

/* response types */
#define SD_RSP_NONE  0
#define SD_RSP_R1    1      /* 48 bits, CRC and index checked (also R6, R7) */
#define SD_RSP_R1B   2      /* R1, then the card holds DAT0 while busy */
#define SD_RSP_R2    3      /* 136 bits (CID, CSD) */
#define SD_RSP_R3    4      /* 48 bits, no CRC, no index (OCR) */

/* sdh_media() */
#define SDH_STABLE    0x10000   /* card detect has settled */
#define SDH_INSERTED  0x20000   /* a card is in */
#define SDH_EVENTS    0x0FFFF   /* insert / remove events since the last call (cleared) */

void sdh_start(sd_host *h);             /* reset; caps, version and base clock into h->d */
int  sdh_media(sd_host *h);             /* SDH_* */
int  sdh_card_in(sd_host *h);
int  sdh_write_enabled(sd_host *h);     /* the card's write-protect switch is off */
void sdh_off(sd_host *h);               /* clock, bus width and card power off */
void sdh_reset(sd_host *h);             /* command and data lines, and their status */
void sdh_power_on(sd_host *h);
int  sdh_clock(sd_host *h, u32 khz);    /* 0: off. The clock reached is in h->d.clock_khz */
void sdh_bus4(sd_host *h);              /* 4-bit data bus */
/* one command without data; resp gets 1 or (R2) 4 words, may be 0 */
int  sdh_cmd(sd_host *h, unsigned idx, u32 arg, int rsp, u32 *resp);
/* a data command for n 512-byte blocks (R1 into *r1), CMD12 sent by the
 * controller after more than one; then sdh_data moves the blocks */
int  sdh_data_cmd(sd_host *h, unsigned idx, u32 arg, int write, u32 n, u32 *r1);
int  sdh_data(sd_host *h, unsigned idx, int write, u32 n, u8 *buf);

#endif
