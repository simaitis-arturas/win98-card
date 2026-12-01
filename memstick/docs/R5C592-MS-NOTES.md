# Ricoh R5C592 Memory Stick host: notes for a polled, read-only Win98 miniport

Target: PCI 1180:0592 (Ricoh R5C592 MS host), Sony VAIO VPCW11S1E (subsystem 104D:9064).
Card scope: legacy (non-Pro) Memory Stick and Memory Stick Duo. Read only. Polled PIO, no IRQ, no DMA.

Sources (Linux `master`, fetched 2026-11-23 from raw.githubusercontent.com/torvalds/linux):

| Tag | File |
|---|---|
| [r592.h] | drivers/memstick/host/r592.h |
| [r592.c] | drivers/memstick/host/r592.c |
| [memstick.h] | include/linux/memstick.h |
| [memstick.c] | drivers/memstick/core/memstick.c |
| [ms_block.h] | drivers/memstick/core/ms_block.h |
| [ms_block.c] | drivers/memstick/core/ms_block.c |

These notes describe the code in my own words. **Not in the sources** marks anything the six files do not say.
**Observation** marks something I worked out from the code, such as an arithmetic result or a likely quirk.
The authors did not state it.

---

## 1. R5C592 register map

### 1.1 PCI resources

| Item | Value | Source |
|---|---|---|
| PCI ID matched | vendor Ricoh (0x1180), device 0x0592. No subsystem filter. | [r592.c] `r592_pci_id_tbl` |
| Register window | **BAR0**, memory-mapped (`pci_ioremap_bar(pdev, 0)`) | [r592.c] probe |
| BAR0 size | **Not in the sources.** The highest offset the driver uses is 0x3C, so at least 0x40 bytes are needed. | — |
| Bus mastering | Enabled with `pci_set_master`, but only DMA needs it. PIO does not. | [r592.c] |
| DMA mask | 32-bit | [r592.c] |
| IRQ | Shared IRQ, used **only** for card insert/remove and DMA done/error | [r592.c] `r592_irq` |

All accesses are 32-bit. Control registers use normal little-endian `readl`/`writel`. The large FIFO window uses raw access plus a byte swap (see 3.3).

### 1.2 Register summary

| Off | Name | Purpose |
|---|---|---|
| 0x00 | `TPC_EXEC` | A write starts a TPC (TPC code, length, FIFO select) |
| 0x08 | `SFIFO` | Small-FIFO window, big endian, 8-byte chunks. **The driver does not use it.** |
| 0x10 | `STATUS` | Card INT (parallel), small-FIFO state, CRC errors, RDY, CED (serial) |
| 0x18 | `IO` | IO control: direction, serial enables, reset |
| 0x20 | `POWER` | Power and parallel-prep bit. Only bits 0–7 are writable. |
| 0x24 | `IO_MODE` | 1 = serial, 3 = parallel (4-bit) |
| 0x28 | `REG_MSC` | Low 16 bits = status/IRQ-pending. High 16 bits = IRQ enables. Card detect, FIFO state, LED. |
| 0x2C | `FIFO_DMA` | DMA address for the large FIFO |
| 0x30 | `FIFO_PIO` | PIO window to the **large FIFO (512 bytes)**, big endian |
| 0x34 | `FIFO_DMA_SETTINGS` | DMA enable, direction, capability |
| 0x38 | `REG38` | Unknown "delay/debug" register. The driver ignores it. |
| 0x3C | `REG_3C` | Debug register. Hardware writes 0xABCDEF00 on error. Not used. |

### 1.3 Bit definitions

**TPC_EXEC (0x00)**, write only:

| Bits | Meaning |
|---|---|
| 31..28 | TPC code (4 bits) |
| 26 | `BIG_FIFO`: use the large FIFO at 0x30. r592.c **always** sets this. |
| 25..16 | Data length in bytes (10-bit field). The driver rejects anything above 512. |

**STATUS (0x10)**, read:

| Bit | Mask | Name | Meaning |
|---|---|---|---|
| 16 | 0x00010000 | `P_CMDNACK` | Card INT register CMDNK (parallel mode) |
| 17 | 0x00020000 | `P_BREQ` | Card INT BREQ (parallel mode) |
| 18 | 0x00040000 | `P_INTERR` | Card INT ERR (parallel mode) |
| 19 | 0x00080000 | `P_CED` | Card INT CED (parallel mode) |
| 20 | 0x00100000 | `SFIFO_FULL` | Small FIFO almost full |
| 21 | 0x00200000 | `SFIFO_EMPTY` | Small FIFO empty |
| 24 | 0x01000000 | `SEND_ERR` | Send failed (CRC) |
| 25 | 0x02000000 | `RECV_ERR` | Receive failed (CRC) |
| 28 | 0x10000000 | `RDY` | RDY received from card (TPC finished) |
| 29 | 0x20000000 | `CED` | INT: command done (commented "serial mode") |
| 30 | 0x40000000 | `SFIFO_INPUT` | Small FIFO received data |

Small FIFO: 32 bytes total in 8-byte packets (`R592_SFIFO_SIZE`=32, `R592_SFIFO_PACKET`=8). Large FIFO: `R592_LFIFO_SIZE`=512.

**IO (0x18)**:

| Bit | Mask | Name | Notes |
|---|---|---|---|
| 16 | 0x00010000 | `IO_16` | Set by default. Purpose unknown. |
| 18 | 0x00040000 | `IO_18` | Set by default |
| 20 | 0x00100000 | `SERIAL1` | Set by default. Cleared for parallel. |
| 22 | 0x00400000 | `IO_22` | Set by default |
| 24 | 0x01000000 | `DIRECTION` | TPC direction: 1 = write (host to card), 0 = read |
| 26 | 0x04000000 | `IO_26` | Set by default |
| 30 | 0x40000000 | `SERIAL2` | Set by default. Cleared for parallel. Serial mode does not work while it is clear. |
| 31 | 0x80000000 | `RESET` | Reset. Restores defaults. |

**POWER (0x20)**: bit 0 (0x01) and bit 1 (0x02) must be set for "on" and are cleared for "off". Bit 3 (0x08) must stay clear. Bit 5 (0x20, `POWER_20`) is set *before* switching to parallel and cleared in serial.

**IO_MODE (0x24)**: `1` = serial, `3` = parallel.

**REG_MSC (0x28)**: the low half is status/pending and the high half (bits+16) holds the matching IRQ enables. To acknowledge an IRQ, **write 0** to its status bit; the handler writes back `reg & ~pending`.

| Bit | Mask | Name | Meaning |
|---|---|---|---|
| 1 | 0x0002 | `PRSNT` | Card present. Status only. |
| 8 | 0x0100 | `IRQ_INSERT` | Insert event / insert detect enable |
| 9 | 0x0200 | `IRQ_REMOVE` | Remove event / remove detect enable |
| 10 | 0x0400 | `FIFO_EMPTY` | Large FIFO empty |
| 11 | 0x0800 | `FIFO_DMA_DONE` | DMA done / DMA enable |
| 12 | 0x1000 | `FIFO_USER_ORN` | Software read the FIFO while it was empty |
| 13 | 0x2000 | `FIFO_MISMATH` | FIFO data amount does not match the TPC length |
| 14 | 0x4000 | `FIFO_DMA_ERR` | IO failure |
| 15 | 0x8000 | `LED` | Clear to turn the LED off. The header comment also says "only status". |

Masks: `IRQ_ALL_ACK_MASK` = 0x00007F00 (bits 8..14), `IRQ_ALL_EN_MASK` = 0x7F000000. `DMA_IRQ_ACK_MASK` = bits 11|14, and `DMA_IRQ_EN_MASK` is that mask shifted left by 16.

**FIFO_DMA_SETTINGS (0x34)**: bit 0 = DMA enable. Bit 1 = direction (1 = read from card, 0 = write). Bit 24 = DMA capable (read only).

**REG38 (0x38)**: bit 16 starts a delay, bits 17..19 set its length (about 50 spins × 2^n), and bit 20 reports done. The header calls it ignorable.

### 1.4 What the driver does NOT program
- **No clock register.** `set_param` handles only POWER and INTERFACE, and the core's `enum memstick_param` has only those two. Clock setup is **not in the sources**.
- No LED-on write. The driver only clears `REG_MSC` bit 15 after every TPC.

---

## 2. Host bring-up (as r592.c and memstick.c do it)

### 2.1 Primitive operations

| Operation | Register actions | Delay |
|---|---|---|
| **Power ON** (`r592_enable_device(true)`) | 1. Write `POWER` = 0x00000003 (bits 0\|1). 2. Read-modify-write: `IO` \|= bit 31 (`RESET`). | **msleep(100)** after the reset |
| **Power OFF** | Write `POWER` = 0 | none |
| **Serial mode** | 1. Write `IO_MODE` = 1. 2. Read-modify-write: `POWER` &= ~0x20. | none |
| **Parallel (4-bit) mode** | 1. `POWER` \|= 0x20 (must come first). 2. `IO` &= ~(bit 20 \| bit 30). 3. Write `IO_MODE` = 3. | none |
| **Host reset, card stays powered** (`r592_host_reset`) | `IO` \|= bit 31. Then re-apply the current serial/parallel mode. | **msleep(100)** |
| **Disable/ack all IRQs** (suspend/resume path) | `REG_MSC` &= ~0x00007F00, then `REG_MSC` &= ~0x7F000000 | none |
| **DMA quiesce** (`r592_stop_dma`, also run at probe) | `FIFO_DMA_SETTINGS` &= ~bit 0. Write a dummy page address to `FIFO_DMA`. Clear the DMA enable and ack bits in `REG_MSC`. | none |

The sources never clear the RESET bit explicitly, and they never re-set `SERIAL1`/`SERIAL2` after a parallel session. Defaults come back only through the reset done at power-on. **Not in the sources:** whether bit 31 clears itself.

### 2.2 Order of events in Linux
1. Probe: enable the PCI device, map BAR0, read the DMA capability, quiesce DMA, request the IRQ, and arm card detect (see 2.3).
2. `memstick_add_host` sets power OFF and schedules a detect.
3. Detect (`memstick_check`) with no card known: **Power ON** (POWER=3, RESET, 100 ms), then **Serial mode**.
4. The core reads the card ID in serial mode (section 4.4). If that fails, power goes OFF.
5. ms_block init: card RESET command, then switch to parallel (the host advertises `MEMSTICK_CAP_PAR4`), then the boot block scan, and so on (section 5).

### 2.3 Card presence: what a polled driver must poll instead of the IRQ
- Presence is **`REG_MSC` bit 1 (`PRSNT`)**. `r592_execute_tpc` refuses every TPC with -ENODEV when this bit is 0. Do the same.
- Linux arms detection with an edge enable: when a card is present it enables `IRQ_REMOVE<<16`, otherwise `IRQ_INSERT<<16`.
- On an insert/remove IRQ, Linux debounces before rescanning: **500 ms after insert, 50 ms after remove**.
- Polled replacement: leave every `REG_MSC` enable bit (16..30) clear. Sample `PRSNT` instead, for example on each SCSI TEST UNIT READY / INQUIRY or on a timer. After a 0→1 transition, wait 500 ms before powering up. On 1→0, drop all card state.
- PIO TPC execution in r592.c is **already polled**. It busy-waits on `STATUS` (2.4), so the IRQ only serves card detect and DMA. With DMA unused, nothing else depends on interrupts.

### 2.4 Timeouts and delays used anywhere

| What | Value | Where |
|---|---|---|
| After host RESET bit | 100 ms | r592 enable / host_reset |
| TPC completion wait (STATUS poll) | 1000 ms, busy loop | `r592_wait_status` |
| DMA completion | 1000 ms | r592 (DMA only) |
| Card INT polling (repeated GET_INT until CED) | 500 ms default | ms_block `msb_read_int_reg` |
| Card-detect debounce | 500 ms insert, 50 ms remove | r592 IRQ handler |

---

## 3. Executing one TPC in PIO mode (`r592_execute_tpc`)

### 3.1 Request model (core)
- A request carries a TPC code, a direction, a `need_card_int` flag and either short data (≤ **15 bytes**, clamped by `memstick_init_req`) or long data (a scatterlist).
- Direction: the TPC is a write when `tpc & 0x08` (core). r592 tests `tpc >= 0x08`, which gives the same result.
- `need_card_int` = 1 only for `SET_CMD` (0x0E) and `EX_SET_CMD` (0x09). ms_block also sets it on `WRITE_LONG_DATA` during block writes, which a read-only driver can ignore.

### 3.2 Step sequence
1. If len > 512, fail (-ENOSYS).
2. If `REG_MSC.PRSNT` is 0, fail (-ENODEV).
3. Set direction: `IO` \|= bit 24 for a write TPC, `IO` &= ~bit 24 for a read TPC.
4. FIFO must be empty: check `REG_MSC` bit 10. If it is not set, do a host reset (IO RESET, 100 ms, re-apply the mode) and check again. If it is still not set, fail with -EIO.
5. **Write TPCs:** push the payload into `FIFO_PIO` (0x30) as 32-bit words (see 3.3) *before* triggering.
6. Trigger: write `TPC_EXEC` = `(tpc << 28) | (1 << 26) | (len << 16)`.
7. Wait: poll `STATUS` until `(STATUS & want) == want`. `want` = `RDY` (bit 28), plus `CED` (bit 29) if `need_card_int`. Abort with -EIO if bit 24 or 25 (SEND_ERR/RECV_ERR) is seen. Abort with -ETIME after 1000 ms.
8. Read `STATUS` once more. If bit 24 or 25 is set, return -EIO.
9. **Read TPCs:** drain `len` bytes from `FIFO_PIO` as 32-bit words.
10. If in **parallel mode and `need_card_int`**, build the card INT byte from `STATUS` (3.4).
11. Clear `REG_MSC` bit 15 (LED).

Precomputed `TPC_EXEC` values:

| TPC | len | TPC_EXEC |
|---|---|---|
| GET_INT (7) | 1 | 0x74010000 |
| READ_REG (4) | 4 | 0x44040000 |
| SET_RW_REG_ADRS (8) | 4 | 0x84040000 |
| WRITE_REG (0xB) | 1 | 0xB4010000 |
| WRITE_REG (0xB) | 6 | 0xB4060000 |
| SET_CMD (0xE) | 1 | 0xE4010000 |
| READ_LONG_DATA (2) | 512 | 0x26000000 |

### 3.3 FIFO word format and byte order
- Every FIFO access is a 32-bit access to offset 0x30. The FIFO is **big endian**: the driver uses a raw 32-bit access plus `be32_to_cpu`/`cpu_to_be32`.
- On x86 this means **the first byte of the stream sits in bits 31..24** of the dword value, the second in 23..16, the third in 15..8 and the fourth in 7..0. Reading or writing through a byte pointer therefore needs a byte swap per dword.
- Short tails: on a write, pad the final dword with zeros in the less significant byte lanes. On a read, read one full dword, keep the leading bytes and discard the rest.
  - Example: `SET_CMD 0xAA` writes the dword `0xAA000000`.
  - Example: `GET_INT` reads one dword, and the INT byte is `value >> 24`.
- The driver does not check FIFO status in the middle of a transfer. It fills the whole payload before the trigger (write), or drains it all after `RDY` (read).
- Long reads (512 bytes) are 128 dword reads. Linux uses DMA only when DMA is available and len == 512 exactly. Everything else, and everything when DMA is disabled, takes this PIO path.
- Small FIFO (0x08, 32 bytes, 8-byte packets) vs. large FIFO (0x30, 512 bytes): r592.c always selects the large FIFO (bit 26), even for 1-byte TPCs. Per the header, the large FIFO "does better job". The sources do not document how to drive the small FIFO.

### 3.4 Card INT register (need_card_int / GET_INT)
- **Parallel mode:** after a `need_card_int` TPC, r592 builds `int_reg` from `STATUS`: bit 16 sets CMDNK (0x01), bit 17 sets BREQ (0x20), bit 18 sets ERR (0x40), bit 19 sets CED (0x80). When ms_block's `MEMSTICK_CAP_AUTO_GET_INT` is set (only after a successful parallel switch), it uses this byte and skips the GET_INT TPC.
- **Serial mode:** r592 does not fill `int_reg`. ms_block issues an explicit `GET_INT` TPC (read, 1 byte), and the INT byte comes back in the FIFO.
- Either way, r592 waits for `STATUS.CED` (bit 29) in addition to `RDY` on every `need_card_int` TPC. The comment calls bit 29 "serial mode", yet the code also waits on it in parallel mode. **Open question:** whether bit 29 always asserts in parallel mode. Linux depends on it.
- ms_block's INT loop: if CED is not yet set, issue GET_INT again. After 500 ms it fakes CMDNK and fails with -EIO.

### 3.5 Core-level TPC retry
`memstick_next_req`: when a TPC fails and retries remain, the host re-executes **the same TPC**. `cmd_retries` defaults to 3, so each TPC gets up to 2 automatic re-executions before the media layer sees the error.

---

## 4. Memory Stick core protocol

### 4.1 TPC codes ([memstick.h] `enum memstick_tpc`)

| Code | Name | Dir | Use for a legacy MS reader |
|---|---|---|---|
| 0x01 | READ_MG_STATUS | R | — |
| 0x02 | **READ_LONG_DATA** | R | 512-byte page data |
| 0x03 | READ_SHORT_DATA / READ_MG_DATA | R | — |
| 0x04 | **READ_REG** | R | read the register window |
| 0x05 | READ_QUAD_DATA / READ_IO_DATA | R | — |
| 0x07 | **GET_INT** | R | 1-byte INT register |
| 0x08 | **SET_RW_REG_ADRS** | W | 4 bytes: r_offset, r_length, w_offset, w_length |
| 0x09 | EX_SET_CMD | W | (Pro) |
| 0x0A | WRITE_QUAD_DATA / WRITE_IO_DATA | W | — |
| 0x0B | **WRITE_REG** | W | write the register window |
| 0x0C | WRITE_SHORT_DATA / WRITE_MG_DATA | W | — |
| 0x0D | WRITE_LONG_DATA | W | (writes only) |
| 0x0E | **SET_CMD** | W | 1-byte command |

Legacy commands (`SET_CMD` payload): BLOCK_END 0x33, **RESET 0x3C**, BLOCK_WRITE 0x55, SLEEP 0x5A, BLOCK_ERASE 0x99, **BLOCK_READ 0xAA**, CLEAR_BUF 0xC3, FLASH_STOP 0xCC, LOAD_ID 0x60, CMP_ICV 0x7F. Pro commands (0x10–0x28, 0x46/0x47, 0xB0–0xB6) are out of scope.

### 4.2 Legacy MS register file (`struct ms_register`, 26 bytes)

Offsets below come from compiling the packed structs.

| Off | Len | Field | Notes |
|---|---|---|---|
| 0x00 | 1 | reserved | |
| 0x01 | 1 | **INT** | the same bits GET_INT returns |
| 0x02 | 1 | status0 | WP 0x01, SL 0x02, BF 0x10, BE 0x20, FB0 0x40, MB 0x80 |
| 0x03 | 1 | **status1** | UCFG 0x01, FGER 0x02, UCEX 0x04, EXER 0x08, UCDT 0x10, DTER 0x20, FB1 0x40, MB 0x80 |
| 0x04 | 1 | **type** | |
| 0x05 | 1 | if_mode | only logged |
| 0x06 | 1 | **category** | |
| 0x07 | 1 | **class** | |
| 0x08 | 8 | reserved | |
| 0x10 | 1 | **system** (param) | `SYS_PAM` 0x08 = parallel, `SYS_BAMD` 0x80 |
| 0x11 | 1 | block_address_msb | ms_block always leaves this at 0 |
| 0x12 | 2 | **block_address** | **big endian** PBA |
| 0x14 | 1 | **cp** | BLOCK 0x00, PAGE 0x20, EXTRA 0x40, OVERWRITE 0x80 |
| 0x15 | 1 | **page_address** | page in block |
| 0x16 | 1 | **overwrite_flag** (extra) | UDST 0x10, PGST1 0x20, PGST0 0x40, BKST 0x80 |
| 0x17 | 1 | **management_flag** | SYSFLG 0x04, ATFLG 0x08, SCMS1 0x10, SCMS0 0x20 |
| 0x18 | 2 | **logical_address** | **big endian** LBA |

Windows that ms_block uses:

| Purpose | Offset / length |
|---|---|
| Status read | 0x00 / 4 |
| ID read (core) | 0x04 / 4 |
| Param write | 0x10 / 6 |
| Param write, system byte only (parallel switch) | 0x10 / 1 |
| Extra-data read | 0x16 / 4 |

Grouped masks ([ms_block.h]):

| Mask | Value | Meaning |
|---|---|---|
| `UNCORR_ERROR` | UCFG\|UCEX\|UCDT = 0x15 | uncorrectable |
| `CORR_ERROR` | FGER\|EXER\|DTER = 0x2A | correctable |
| `INT_ERROR` | CMDNK\|ERR = 0x41 | INT error |
| `OVERWRITE_FLAG_NORMAL` | 0xE0 | |
| `OV_PG_NORMAL` | 0x60 | |
| `MANAGEMENT_FLAG_NORMAL` | SYSFLG\|SCMS1\|SCMS0 = 0x34 | |

The sources do not spell out these status-bit names.

### 4.3 INT register bits

| Bit | Name | Meaning |
|---|---|---|
| 0x80 | `CED` | command ended |
| 0x40 | `ERR` | error |
| 0x20 | `BREQ` | buffer request / data ready |
| 0x10 | `IOBREQ` | |
| 0x08 | `IOREQ` | |
| 0x01 | `CMDNAK` | command not accepted |

### 4.4 Card identification (core, serial mode, right after power-on)
1. `SET_RW_REG_ADRS` with bytes {r_off=0x04, r_len=4, w_off=0x04, w_len=4}.
2. `READ_REG`, 4 bytes, returning type, if_mode, category, class.
3. Match against these tables:

| Card | type | category | class | Driver |
|---|---|---|---|---|
| MS (flash) | 0xFF | 0xFF | 0xFF | ms_block |
| MS ROM | 0xFF | 0xFF | 0x01 | ms_block (read-only) |
| MS read-only | 0xFF | 0xFF | 0x02 | ms_block |
| MS write-protected | 0xFF | 0xFF | 0x03 | ms_block |
| MS Duo | 0x00 | 0x00 | 0x00 | ms_block |
| MS Pro | type 0x01 (`MEMSTICK_TYPE_PRO`) | — | — | mspro_block (**its ID table is not in the sources**) |

Other constants: `CATEGORY_IO` 0x01, `CATEGORY_IO_PRO` 0x10. ms_block forces read-only when class == 0x01 (ROM), and also when the boot block's `device_type & 0x03` is non-zero. A read-only driver can accept all five legacy rows.

### 4.5 Serial and parallel interface switching
- The host starts in serial mode after power-on, as the core requires.
- ms_block switches to 4-bit parallel immediately after the card RESET whenever the host advertises PAR4, which r592 does. The boot block's `transfer_supporting == 1` is recorded but not consulted. The later conditional switch is compiled out with `#if 0`.
- Switch procedure (`h_msb_parallel_switch`):
  1. Set `system |= PAM` (0x80→0x88).
  2. `SET_RW_REG_ADRS` with w=0x10/1.
  3. `WRITE_REG`, 1 byte: 0x88.
  4. Host to parallel mode (2.1).
  5. A dummy `GET_INT` (1-byte read) confirms the switch.
  6. On success, ms_block enables the AUTO_GET_INT behaviour. On failure it clears PAM and does a full reset (power cycle, serial).
- `system` defaults to `SYS_BAMD` (0x80) after each reset, and the PAM bit is ORed in on top.
- Host bit-rate/clock: **not in the sources**. Values for 8-bit parallel (`SYS_PAR8` etc.) exist only for Pro.

---

## 5. ms_block: what read-only access needs

### 5.1 Card initialisation order (`msb_init_card`)
1. Card reset: `SET_CMD 0x3C` with **no INT wait** (`need_card_int` forced to 0). The param system byte becomes 0x80 locally, but is not sent yet.
2. Switch to parallel (4.5).
3. Set `page_size` to 512 (= sizeof boot page) and run the boot block scan (5.2).
4. From boot block #0, take `block_count` = number_of_blocks, `page_size` = attr.page_size, `pages_in_block` = **attr.block_size × 2**, and `block_size` = page_size × pages_in_block.
   - **Observation:** the ×2 means `block_size` is in KiB with 512-byte pages.
   - The driver rejects page_size above the CPU page size.
5. Build the FTL tables, read the bad-block table (5.3) and scan every block (5.5).

### 5.2 Boot block search
- Scan PBAs **0 .. 11** (`MS_BLOCK_MAX_BOOT_ADDR` = 0x0C) and read **page 0** of each one together with its extra data.
- A PBA counts as a boot block only if all three hold:
  - the read succeeded,
  - `management_flag & SYSFLG(0x04)` is **0**,
  - `be16(block_id) == 0x0001`.
- Keep the first **two** hits (primary and backup). Fail if none is found.

Boot page layout (512 bytes, multi-byte fields **big endian**):

| Off | Size | Field |
|---|---|---|
| 0x000 | 2 | block_id (must be 0x0001) |
| 0x002 | 2 | format_reserved |
| 0x0BC | 1 | data_entry |
| 0x170 | 4 | disabled_block.start_addr |
| 0x174 | 4 | disabled_block.data_size (bytes) |
| 0x178 | 1 | disabled_block.data_type_id |
| 0x17C | 4 | cis_idi.start_addr |
| 0x180 | 4 | cis_idi.data_size |
| 0x1A0 | 1 | memorystick_class |
| 0x1A2 | 2 | **block_size** (pages_in_block = ×2) |
| 0x1A4 | 2 | **number_of_blocks** (physical) |
| 0x1A6 | 2 | number_of_effective_blocks (**ms_block does not use it**) |
| 0x1A8 | 2 | **page_size** |
| 0x1AA | 1 | extra_data_size |
| 0x1AC | 8 | assembly_time |
| 0x1BC | 2 | memory_manufacturer_code |
| 0x1BE | 2 | memory_device_code |
| 0x1C0 | 2 | implemented_capacity |
| 0x1D3 | 1 | transfer_supporting (1 means parallel capable) |
| 0x1D6 | 1 | format_type |
| 0x1D7 | 1 | memorystick_application |
| 0x1D8 | 1 | device_type (`& 0x03` non-zero means read-only) |

### 5.3 Disabled (factory bad) block list
- The list lives in the boot block's own PBA. Its byte offset is **512 + disabled_block.start_addr**, counted from the start of the block. In other words, `start_addr` counts from page 1.
- Read starting at page `offset / page_size`, whole pages, until `data_size` plus the in-page offset is covered.
- Entries are **big-endian u16 PBAs**. Skip entries that are ≥ block_count or duplicates. Mark the rest "used", never mapped.
- Read the table from boot block #0. If that read fails (other than -ENOMEM), use boot block #1.
- **Observation (likely quirk):** the parse loop starts at u16 index `page_offset`, a *byte* offset, and stops at `data_size/2`. That is only correct when `start_addr` is page-aligned. A clean implementation should start at byte `page_offset` and parse `data_size/2` entries.

### 5.4 Geometry, zones and capacity
- Zones: **512 physical blocks per zone**, and up to 16 zones (`MS_MAX_ZONES`), so block_count can be at most 8192. `zone_count = block_count / 512`.
- Logical blocks: **494 in zone 0 and 496 in each later zone**. `logical_block_count = zone_count × 496 − 2`.
  - zone(LBA) = 0 if LBA < 494, else `(LBA − 494)/496 + 1`.
  - zone(PBA) = PBA / 512.
- The extra-data `logical_address` is a **card-global LBA**, not one relative to its zone.
- Capacity in 512-byte sectors = `pages_in_block × logical_block_count × (page_size/512)`.
- Sector N → page-unit P = N / (page_size/512). Then LBA = P / pages_in_block and page = P % pages_in_block.
- Page/block size per capacity (4/8/16/32/64/128 MB): **not in the sources**. ms_block reads both from the boot block.
- The only per-size table in the sources is the emulated CHS geometry, keyed on raw MB = block_size × block_count >> 20:

| MB | sectors/track | cylinders | heads |
|---|---|---|---|
| 4 | 16 | 247 | 2 |
| 8 | 16 | 495 | 2 |
| 16 | 16 | 495 | 4 |
| 32 | 16 | 991 | 4 |
| 64 | 16 | 991 | 8 |
| 128 | 16 | 991 | 16 |

### 5.5 Building the LBA→PBA table (`msb_ftl_scan`)
- Start with every table entry = 0xFFFF (unmapped). Mark the boot block PBAs and the factory-bad PBAs as used.
- For every other PBA, read the **extra data of page 0** (cp = EXTRA, see 5.6) and classify it in this order:

| Test (in order) | Classification | Action in Linux | Read-only action |
|---|---|---|---|
| OOB read fails with uncorrectable error | damaged | mark used + erase | mark used, skip |
| OOB read fails otherwise | — | **abort the scan** | abort or fail the card |
| `overwrite_flag & BKST(0x80)` == 0 | bad block | used | skip |
| `(management_flag & 0x34) != 0x34` | system/DRM block | used | skip |
| `management_flag & ATFLG(0x08)` == 0 | temporary table | used + erase | skip |
| `logical_address == 0xFFFF` | free | — | skip |
| zone(LBA) ≠ zone(PBA) | bad LBA | used + erase | skip |
| table[LBA] unused | normal | map | map |
| table[LBA] already mapped | collision | see below | see below |

Collision rule, with `UDST` = overwrite_flag bit 0x10:
- If the **new** PBA has UDST **clear**, keep the new PBA and erase the old one.
- Otherwise, if the **old** PBA has UDST clear, keep the old one and erase the new one.
- Otherwise (both set), keep the new PBA (the later, higher-numbered one) and erase the old one.

For context: when Linux updates a block it first clears UDST on the old copy (0xFF & ~0x10), writes the new copy with overwrite_flag 0xF8, and then erases the old copy. The scan therefore prefers the copy whose UDST is clear. A read-only driver should apply the same choice without erasing anything.

An unmapped LBA reads as all **0xFF** (Linux returns 0xFF data and does not touch the card).

### 5.6 Reading one page (`h_msb_read_page`): exact TPC sequence
Inputs: PBA, page, cp = PAGE (0x20). For an extra-data-only read, cp = EXTRA (0x40).

The param block is 6 bytes, `{system, 0x00, PBA>>8, PBA&0xFF, cp, page}`. `system` is 0x88 in parallel and 0x80 in serial.

| # | TPC | Payload / result | Condition |
|---|---|---|---|
| 1 | SET_RW_REG_ADRS (4 B W) | {r_off, r_len, **0x10, 6**} | only if the cached write window ≠ 0x10/6 or it is invalid |
| 2 | WRITE_REG (6 B W) | the param block. FIFO dwords: `sys<<24 \| 0<<16 \| pbaHi<<8 \| pbaLo`, then `cp<<24 \| page<<16` | always |
| 3 | SET_CMD (1 B W, need_card_int) | 0xAA (BLOCK_READ). FIFO dword 0xAA000000 | always |
| 4 | GET_INT (1 B R) | INT byte. Skipped in parallel+AUTO_GET_INT, where the step-3 `int_reg` is used. | repeat while CED == 0, up to 500 ms |
| — | evaluate INT | CMDNK → fail (-EIO). No CED → back to 4. CED+ERR → go to 5. CED → go to 6. | |
| 5 | SET_RW_REG_ADRS + READ_REG (4 B) | status regs 0x00..0x03 (window 0x00/4) | only on INT.ERR |
| 6 | SET_RW_REG_ADRS (if needed) + READ_REG (4 B R) | extra data at 0x16/4. Dword: `ovw<<24 \| mgmt<<16 \| lbaHi<<8 \| lbaLo` | always (the OOB is read **before** the data) |
| 7 | READ_LONG_DATA (512 B R) | page data, 128 dwords, MSB first | skipped when cp == EXTRA |

- **SET_RW_REG_ADRS bytes** are `r_offset, r_length, w_offset, w_length`, i.e. FIFO dword `r_off<<24 | r_len<<16 | w_off<<8 | w_len`.
- ms_block caches one 4-byte window holding both read and write halves. In steady state (window = r 0x16/4, w 0x10/6) a page read is just WRITE_REG, SET_CMD, (GET_INT), READ_REG, READ_LONG_DATA.
- After any error, the window is reset to the ID window (0x04/4 both) and marked invalid, which forces a fresh SET_RW_REG_ADRS.
- Result evaluation after step 7:
  - INT.ERR clear: success.
  - INT.ERR set and `status1 & 0x15` (uncorrectable): **-EBADMSG**.
  - `status1 & 0x2A` (correctable): -EUCLEAN, and the data is used (treated as success).
  - ERR with neither group set: -EIO.

---

## 6. Read robustness in ms_block and the core

| Layer | Mechanism |
|---|---|
| Core | Each failed TPC is re-executed up to 2 more times (`cmd_retries` = 3) |
| ms_block INT wait | Re-issue GET_INT until CED. After 500 ms, treat as CMDNK, which gives -EIO. |
| `msb_read_page` | Up to **2 attempts**. Between them `msb_reset(full)` power-cycles the host (POWER off, POWER on with RESET + 100 ms, serial), sends card RESET 0x3C, and re-enters parallel if the card was parallel. A failed reset aborts the retries and sets read-only. |
| Correctable ECC | Logged. The page is returned as good. |
| Uncorrectable ECC | Returns -EBADMSG. Linux also writes PGST0=0 into that page's overwrite flag (**a write; skip it in a read-only driver**). |
| Boot scan | Unreadable candidate PBAs are skipped. Two copies are kept. The bad-block table falls back to copy #1. |
| FTL scan | An uncorrectable OOB read means the block is treated as damaged. Any other OOB error aborts the scan. |
| r592 | FIFO-not-empty before a TPC triggers a host reset (100 ms) and one re-check. CRC errors (STATUS bits 24/25) give -EIO, and a 1000 ms timeout gives -ETIME. |

There is no ECC data that the host can see. The card does the correction and reports it through status1.

---

## 7. Polled miniport checklist (read-only, legacy MS)

**One-time (driver init)**
1. Find PCI 1180:0592 and map BAR0 (MMIO, about 0x40+ bytes). Ensure Memory Space is enabled in the PCI command register. Bus master is not needed for PIO.
2. Quiesce the hardware:
   - `FIFO_DMA_SETTINGS` &= ~1.
   - `REG_MSC` &= ~0x7F000000 (no IRQ enables), then `REG_MSC` &= ~0x00007F00 (ack).
   - Do not hook the IRQ.
3. Write `POWER` = 0 (off).

**Card bring-up (when `REG_MSC & 0x02` becomes set, after a 500 ms debounce)**
4. Write `POWER` = 3, set `IO` \|= 0x80000000, and wait 100 ms.
5. Serial mode: `IO_MODE` = 1, `POWER` &= ~0x20.
6. Read the ID: SET_RW_REG_ADRS {04,04,04,04}, then READ_REG 4. Require type/category/class to be (FF,FF,FF/01/02/03) or (00,00,00). Otherwise power off and report no medium.
7. Card reset: SET_CMD 0x3C with **no** CED wait (wait for RDY only).
8. Optional parallel switch. Do it if serial misbehaves; Linux always does it on r592.
   - SET_RW_REG_ADRS {r?,?,0x10,0x01}, then WRITE_REG {0x88}.
   - `POWER` \|= 0x20, `IO` &= ~0x40100000, `IO_MODE` = 3.
   - GET_INT as a check.
   - Once in parallel mode, the INT byte can be taken from STATUS bits 16..19 after SET_CMD.

**Every TPC (3.2):** PRSNT check, direction bit, FIFO_EMPTY check, FIFO fill, TPC_EXEC, poll STATUS for RDY(+CED) with CRC-error abort and 1 s timeout, FIFO drain, retry ×2.

**Media mount**
9. Boot scan: for PBA 0..11, read page 0 (5.6, cp=0x20). Accept it if SYSFLG is clear in the OOB and the first two bytes are 00 01. Keep two copies.
10. Parse: number_of_blocks at 0x1A4, page_size at 0x1A8, pages_in_block = be16(0x1A2) × 2, read-only bits. Require page_size == 512.
11. Read the disabled-block list (5.3) and mark those PBAs used.
12. For every remaining PBA, OOB-read page 0 (cp=0x40, which skips READ_LONG_DATA). Classify it and fill LBA→PBA with the collision rule (5.5) and **no erases**. RAM needed is 2 × logical_block_count bytes, at most 16 KB for 8192 blocks.
13. Report capacity = pages_in_block × (zone_count×496 − 2) sectors of 512 bytes. Report write-protected.

**Read logical sector N**
14. LBA = N / pages_in_block and page = N % pages_in_block. PBA = table[LBA]. If PBA is 0xFFFF, return 512 × 0xFF.
15. WRITE_REG param {sys, 0, PBA>>8, PBA, 0x20, page}, then SET_CMD 0xAA, then INT wait for CED (fail on CMDNK).
16. If INT.ERR is set, READ_REG status (0x00/4) and classify via status1.
17. READ_REG extra (0x16/4), then READ_LONG_DATA 512, with bytes taken MSB-first from each dword.
18. Uncorrectable or other errors: full reset (steps 4, 5, 7 and optionally 8), retry once, then report a SCSI medium error.

**Card removal:** when PRSNT drops, write POWER = 0, clear all state, and report a unit attention / no medium.

---

## 8. Open questions and things not in the sources
- BAR0 size; whether IO bit 31 (RESET) clears itself; the meaning of IO bits 16/18/22/26 and POWER bit 3.
- No clock programming exists in r592/core. The serial and parallel bus clocks are whatever the hardware defaults to.
- LED: the driver only clears bit 15. How to turn the LED on is not shown.
- STATUS bit 29 (CED) is waited on in parallel mode too. Linux relies on it asserting, but the header comment says "serial".
- Per-capacity block and page sizes are not given. They come from the boot block at run time.
- `number_of_effective_blocks` is ignored. Logical capacity comes from the 494/496-per-zone rule.
- Bad-block table indexing quirk (5.3).
- The UDST collision preference (5.5) is reproduced as coded. The sources do not explain its rationale.
- The Vcc/power sequencing of the card slot beyond POWER bits 0/1 is not described.
