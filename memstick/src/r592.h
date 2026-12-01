/* r592.h - Ricoh R5C592 Memory Stick host controller registers (BAR0, MMIO,
 * 32-bit access only). From docs/R5C592-MS-NOTES.md (Linux r592.h). */
#ifndef R592_H
#define R592_H

#define R592_TPC_EXEC           0x00    /* write: (tpc << 28) | BIG_FIFO | (len << 16) */
#define   R592_TPC_EXEC_BIG_FIFO 0x04000000u
#define R592_STATUS             0x10
#define   R592_STATUS_P_CMDNACK 0x00010000u    /* card INT, parallel mode */
#define   R592_STATUS_P_BREQ    0x00020000u
#define   R592_STATUS_P_INTERR  0x00040000u
#define   R592_STATUS_P_CED     0x00080000u
#define   R592_STATUS_SEND_ERR  0x01000000u
#define   R592_STATUS_RECV_ERR  0x02000000u
#define   R592_STATUS_RDY       0x10000000u
#define   R592_STATUS_CED       0x20000000u
#define R592_IO                 0x18
#define   R592_IO_SERIAL1       0x00100000u
#define   R592_IO_DIRECTION     0x01000000u    /* 1 = host to card */
#define   R592_IO_SERIAL2       0x40000000u
#define   R592_IO_RESET         0x80000000u
#define R592_POWER              0x20
#define   R592_POWER_ON         0x00000003u
#define   R592_POWER_20         0x00000020u    /* set before parallel, clear in serial */
#define R592_IO_MODE            0x24
#define   R592_IO_MODE_SERIAL   1
#define   R592_IO_MODE_PARALLEL 3
#define R592_REG_MSC            0x28
#define   R592_REG_MSC_PRSNT    0x00000002u
#define   R592_REG_MSC_FIFO_EMPTY 0x00000400u
#define   R592_REG_MSC_LED      0x00008000u
#define   R592_REG_MSC_ACK_MASK 0x00007F00u
#define   R592_REG_MSC_EN_MASK  0x7F000000u
#define R592_FIFO_DMA           0x2C
#define R592_FIFO_PIO           0x30    /* large FIFO, 512 bytes, big endian */
#define R592_FIFO_DMA_SETTINGS  0x34
#define   R592_FIFO_DMA_ENABLE  0x00000001u
#define R592_REGS_SIZE          0x40    /* the driver touches nothing above 0x3C */

#endif
