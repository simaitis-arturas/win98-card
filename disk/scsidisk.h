/* scsidisk.h - the card as a removable SCSI disk, which is how Windows 98's
 * IOS sees it (like a ZIP drive). Talks to the card through card.h only. */
#ifndef SCSIDISK_H
#define SCSIDISK_H
#include "card.h"

#define SCSI_GOOD            0x00
#define SCSI_CHECK_CONDITION 0x02

typedef struct scsi_req {
    const u8 *cdb;
    unsigned  cdb_len;
    u8       *data;
    u32       data_len;    /* buffer size */
    u32       xfer_len;    /* out: bytes actually transferred */
    int       status;      /* out: SCSI_GOOD or SCSI_CHECK_CONDITION */
} scsi_req;

void scsi_disk_exec(card *c, scsi_req *r);

#endif
