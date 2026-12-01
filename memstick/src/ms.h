/* ms.h - a Memory Stick slot: its state, shared by the Memory Stick protocol
 * (mscard.c: legacy MS / MS Duo read only, MS PRO read and write) and the host
 * controller below it (mshost.h, r592.c); and the protocol's own numbers. No
 * OS calls: registers and delays go through card.h's hal_* functions. */
#ifndef MS_H
#define MS_H
#include "card.h"

#define MS_MAX_BLOCKS   8192            /* 16 zones of 512 physical blocks */

/* writes to Memory Stick PRO cards: on since reads were confirmed on the
 * VAIO with the owner's MS PRO Duo (2026-11-23) */
#ifndef MS_PRO_WRITES
#define MS_PRO_WRITES   1
#endif
#define MS_UNMAPPED     0xFFFF

/* card_state: the same values as card.h's CARD_* */
#define MS_NONE    0    /* slot empty */
#define MS_UNINIT  1    /* card present, not yet read */
#define MS_READY   2    /* boot block and block map read: ready for reads */
#define MS_FAILED  3    /* card present, but not readable (damaged, unsupported type, ...) */

/* ms_* error codes */
#define MS_OK        0
#define MS_ETIMEOUT -1  /* no RDY / CED from the card in time */
#define MS_EIO      -2  /* CRC error, CMDNK */
#define MS_EBADMSG  -3  /* uncorrectable data error */
#define MS_ENOCARD  -4
#define MS_EFIFO    -5  /* FIFO not empty before a TPC */
#define MS_EFORMAT  -6  /* no boot block / unsupported geometry */
#define MS_ERANGE   -7

#define MS_TRACE_LEN 64

/* "diagnostic page" (vendor SCSI command 0xC1): append only */
typedef struct ms_diag {
    u32 magic;              /* 'MS98' */
    u32 version;            /* 1 */
    u32 card_state;
    u32 type, category, class_;
    u32 parallel;           /* 1 when the 4-bit interface is in use */
    u32 block_count, pages_in_block, page_size, zones;
    u32 boot_pba[2];
    u32 bad_blocks, mapped_blocks, collisions;
    u32 sectors;            /* capacity in 512-byte sectors */
    u32 write_protect;      /* 1: legacy cards (read only here), or the PRO card's switch */
    u32 last_err;           /* (step << 16) | error */
    u32 io_errors, corrected, inits;
    u32 trace_pos;
    u32 trace[MS_TRACE_LEN];
    /* Memory Stick PRO */
    u32 pro;                /* 1: a PRO card (type 01/00/00) */
    u32 unit_size, block_size, user_blocks;
    u32 attr_entries;       /* entries in its attribute area */
    u32 last_int;           /* the card INT byte when the last PRO command failed */
    card_pieces pieces;     /* the miniport: transfers done in pieces (card.h) */
} ms_diag;

typedef struct ms_host {
    card c;                 /* first: what the layers above share (card.h) */
    ms_diag d;
    int present;            /* a card was in, last time we looked */
    u8  system;             /* param system byte: 0x80 serial, 0x88 parallel */
    u32 window;             /* cached SET_RW_REG_ADRS (r_off, r_len, w_off, w_len); 0 = unknown */
    u16 l2p[MS_MAX_BLOCKS]; /* logical block -> physical block */
    u8  l2p_udst[MS_MAX_BLOCKS / 8];   /* the mapped copy's UDST bit, for collisions */
    u8  used[MS_MAX_BLOCKS / 8];       /* boot and factory-bad blocks (scan only) */
    u8  boot[512], buf[512];           /* scan buffers: kernel stacks are small */
} ms_host;

/* mscard.c: the Memory Stick protocol */
void ms_host_init(ms_host *h);           /* controller only: quiesce, power off */
void ms_poll_media(ms_host *h);          /* track insert / remove */
int  ms_card_init(ms_host *h);           /* power up, identify, boot block, block map */
int  ms_read(ms_host *h, u32 sector, u32 count, u8 *buf);
int  ms_write(ms_host *h, u32 sector, u32 count, const u8 *buf);   /* PRO, MS_PRO_WRITES only */
void ms_trace(ms_host *h, u32 code, u32 val);

/* trace codes (top byte; low 24 bits = value) */
#define TR_INIT      0x01
#define TR_INSERT    0x02
#define TR_REMOVE    0x03
#define TR_TPC_ERR   0x04   /* val = tpc << 16 | low status bits */
#define TR_TPC_TIME  0x05   /* val = tpc << 16 */
#define TR_FIFO      0x06
#define TR_ID        0x07   /* val = type << 16 | category << 8 | class */
#define TR_PARALLEL  0x08   /* val = 1 ok, 0 fell back to serial */
#define TR_BOOT      0x09   /* val = PBA */
#define TR_GEOMETRY  0x0A   /* val = blocks */
#define TR_CARD_OK   0x0B   /* val = sectors >> 8 */
#define TR_CARD_FAIL 0x0C   /* val = step */
#define TR_READ_ERR  0x0D   /* val = PBA << 8 | page */
#define TR_SCSI      0x0E   /* val = opcode */
#define TR_INT       0x0F   /* val = INT byte that failed */
#define TR_PRO       0x10   /* val = step << 8 | INT (PRO init / transfer trouble) */
#define TR_PRO_OK    0x11   /* val = sectors >> 8 */

/* TPCs (memstick protocol) */
#define TPC_READ_LONG_DATA      0x2
#define TPC_READ_REG            0x4
#define TPC_GET_INT             0x7
#define TPC_SET_RW_REG_ADRS     0x8
#define TPC_WRITE_REG           0xB
#define TPC_WRITE_LONG_DATA     0xD
#define TPC_SET_CMD             0xE

/* legacy Memory Stick commands (SET_CMD) */
#define MS_CMD_BLOCK_READ       0xAA
#define MS_CMD_RESET            0x3C

/* Memory Stick PRO commands (SET_CMD), docs/MSPRO-NOTES.md */
#define MSPRO_CMD_READ_DATA     0x20
#define MSPRO_CMD_WRITE_DATA    0x21
#define MSPRO_CMD_READ_ATRB     0x24
#define MSPRO_CMD_STOP          0x25
#define MSPRO_SYS_SERIAL        0x80
#define MSPRO_SYS_PAR4          0x00

/* card INT register */
#define MS_INT_CMDNK            0x01
#define MS_INT_BREQ             0x20
#define MS_INT_ERR              0x40
#define MS_INT_CED              0x80

/* card register file offsets */
#define MS_REG_STATUS           0x00    /* window 0x00/4: reserved, INT, status0, status1 */
#define MS_REG_ID               0x04    /* type, if_mode, category, class */
#define MS_REG_PARAM            0x10    /* system, 0, PBA hi, PBA lo, cp, page */
#define MS_REG_EXTRA            0x16    /* overwrite, management, LBA hi, LBA lo */

#define MS_SYS_BAMD             0x80
#define MS_SYS_PAM              0x08    /* parallel */
#define MS_CP_PAGE              0x20
#define MS_CP_EXTRA             0x40

#define MS_ST1_UNCORR           0x15    /* status1: uncorrectable */
#define MS_ST1_CORR             0x2A    /* status1: corrected */

/* extra data flags */
#define MS_OVW_BKST             0x80    /* block is good */
#define MS_OVW_UDST             0x10    /* clear: this copy is the one being replaced */
#define MS_MGMT_SYSFLG          0x04    /* clear: system (boot) block */
#define MS_MGMT_ATFLG           0x08    /* clear: temporary table block */
#define MS_MGMT_NORMAL          0x34

#endif
