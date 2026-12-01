/* SD Host Controller Standard (SDHCI) register map, spec versions 1.0-3.0.
 * Only what the polled PIO driver uses. Offsets are from BAR0. */
#ifndef SDHCI_H
#define SDHCI_H

#define SDHCI_SDMA_ADDR      0x00
#define SDHCI_BLOCK_SIZE     0x04   /* 16: bits 0-11 size, 12-14 SDMA boundary */
#define SDHCI_BLOCK_COUNT    0x06   /* 16 */
#define SDHCI_ARGUMENT       0x08   /* 32 */
#define SDHCI_TRANSFER_MODE  0x0C   /* 16 */
#define  TM_DMA               0x0001
#define  TM_BLKCNT_EN         0x0002
#define  TM_ACMD12            0x0004
#define  TM_READ              0x0010
#define  TM_MULTI             0x0020
#define SDHCI_COMMAND        0x0E   /* 16: index << 8 | flags */
#define  CMD_RSP_NONE         0x00
#define  CMD_RSP_136          0x01
#define  CMD_RSP_48           0x02
#define  CMD_RSP_48B          0x03
#define  CMD_RSP_MASK         0x03
#define  CMD_CRC              0x08
#define  CMD_IDX              0x10
#define  CMD_DATA             0x20
#define SDHCI_RESPONSE       0x10   /* 4 x 32 */
#define SDHCI_BUFFER         0x20   /* 32 */
#define SDHCI_PRESENT_STATE  0x24   /* 32 */
#define  PS_CMD_INHIBIT       0x00000001
#define  PS_DAT_INHIBIT       0x00000002
#define  PS_DAT_ACTIVE        0x00000004
#define  PS_WR_ACTIVE         0x00000100
#define  PS_RD_ACTIVE         0x00000200
#define  PS_BUF_WR_EN         0x00000400
#define  PS_BUF_RD_EN         0x00000800
#define  PS_CARD_INSERTED     0x00010000
#define  PS_CARD_STABLE       0x00020000
#define  PS_CARD_DETECT_PIN   0x00040000
#define  PS_WRITE_ENABLED     0x00080000   /* WP switch: 1 = writable */
#define SDHCI_HOST_CONTROL   0x28   /* 8 */
#define  HC_4BIT              0x02
#define  HC_HIGH_SPEED        0x04
#define SDHCI_POWER_CONTROL  0x29   /* 8 */
#define  PWR_ON               0x01
#define  PWR_180              0x0A
#define  PWR_300              0x0C
#define  PWR_330              0x0E
#define SDHCI_CLOCK_CONTROL  0x2C   /* 16 */
#define  CLK_INT_EN           0x0001
#define  CLK_INT_STABLE       0x0002
#define  CLK_SD_EN            0x0004
#define SDHCI_TIMEOUT_CONTROL 0x2E  /* 8 */
#define SDHCI_SOFTWARE_RESET 0x2F   /* 8 */
#define  RST_ALL              0x01
#define  RST_CMD              0x02
#define  RST_DAT              0x04
#define SDHCI_INT_STATUS     0x30   /* 16 normal, write 1 to clear */
#define  NIS_CMD_DONE         0x0001
#define  NIS_XFER_DONE        0x0002
#define  NIS_BLOCK_GAP        0x0004
#define  NIS_DMA              0x0008
#define  NIS_BUF_WR_READY     0x0010
#define  NIS_BUF_RD_READY     0x0020
#define  NIS_CARD_INSERT      0x0040
#define  NIS_CARD_REMOVE      0x0080
#define  NIS_CARD_INT         0x0100
#define  NIS_ERROR            0x8000
#define  NIS_XFER_BITS        0x003F   /* everything a command may leave behind */
#define SDHCI_ERR_STATUS     0x32   /* 16 */
#define  EIS_CMD_TIMEOUT      0x0001
#define  EIS_CMD_CRC          0x0002
#define  EIS_CMD_END          0x0004
#define  EIS_CMD_INDEX        0x0008
#define  EIS_DAT_TIMEOUT      0x0010
#define  EIS_DAT_CRC          0x0020
#define  EIS_DAT_END          0x0040
#define  EIS_CUR_LIMIT        0x0080
#define  EIS_ACMD12           0x0100
#define SDHCI_INT_ENABLE     0x34   /* 16 normal status enable */
#define SDHCI_ERR_ENABLE     0x36   /* 16 error status enable */
#define SDHCI_SIGNAL_ENABLE  0x38   /* 16 normal -> IRQ line */
#define SDHCI_ERR_SIGNAL_EN  0x3A   /* 16 error  -> IRQ line */
#define SDHCI_ACMD12_ERR     0x3C   /* 16 */
#define SDHCI_CAPABILITIES   0x40   /* 32 */
#define  CAP_BASE_SHIFT       8
#define  CAP_HIGH_SPEED       0x00200000
#define  CAP_SDMA             0x00400000
#define  CAP_V330             0x01000000
#define  CAP_V300             0x02000000
#define  CAP_V180             0x04000000
#define SDHCI_MAX_CURRENT    0x48
#define SDHCI_HOST_VERSION   0xFE   /* 16: bits 0-7 spec version (0=1.0, 1=2.0, 2=3.0) */

#endif
