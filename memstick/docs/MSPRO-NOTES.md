# Memory Stick PRO on the R5C592: notes for the polled Win98 miniport

Companion to `R5C592-MS-NOTES.md` (called **[HOST]** below). [HOST] covers the R5C592 registers, power/serial/parallel host
switching (§2.1), the PIO TPC primitive (§3.2), FIFO byte order (§3.3), the STATUS→INT mapping (§3.4), core TPC retries
(§3.5), TPC codes (§4.1) and card identification (§4.4). Those topics are not repeated here.

Target card: ID register reads type=0x01, category=0x00, class=0x00 (MS PRO).

Sources (Linux `master`, fetched 2026-11-23 from raw.githubusercontent.com/torvalds/linux):

| Tag | File |
|---|---|
| [mspro] | drivers/memstick/core/mspro_block.c |
| [memstick.h] | include/linux/memstick.h |
| [memstick.c] | drivers/memstick/core/memstick.c |
| [r592.c] | drivers/memstick/host/r592.c (only where Pro behaviour depends on it) |

This file describes the code in my own words. **Not in the sources** marks anything those files do not say.
**Observation** marks something I worked out (arithmetic, a likely bug or a design recommendation) that the authors did not state.
I got the struct offsets by compiling the packed structs on the host.

---

## 1. Identification and variants

### 1.1 ID table
The core's matching rule (`memstick_dev_match`) requires an **exact** match on all three bytes: type, category and class.
mspro_block has exactly **one** table entry:

| Field | Value | Constant |
|---|---|---|
| type | 0x01 | `MEMSTICK_TYPE_PRO` |
| category | 0x00 | `MEMSTICK_CATEGORY_STORAGE_DUO` |
| class | 0x00 | `MEMSTICK_CLASS_DUO` |

The target card (01/00/00) matches this entry. For the legacy rows see [HOST] §4.4. The other ID constants in [memstick.h]
are `CATEGORY_IO` 0x01, `CATEGORY_IO_PRO` 0x10, `CLASS_ROM` 0x01, `CLASS_RO` 0x02 and `CLASS_WP` 0x03. Only legacy cards use the class constants.

### 1.2 Variants
- **PRO vs PRO Duo vs PRO-HG.** The sources do not tell them apart. Every one of them has to present 01/00/00 to bind. Which
  ID bytes PRO-HG cards report is **not in the sources**.
- **8-bit (PAR8)** is a *host* capability (`MEMSTICK_CAP_PAR8` = 0x04), not a card ID. mspro tries PAR8 only when the host
  advertises it. r592 advertises only `MEMSTICK_CAP_PAR4` (0x02), and its `set_param` rejects `MEMSTICK_PAR8` with -EINVAL.
  So on this hardware, 8-bit mode is never attempted.
- **Read-only.** No Pro ID value means read-only. A Pro card whose class is 0x01–0x03 would match neither mspro_block
  nor ms_block (type 0x01 is not 0xFF/0x00). Pro write protection comes only from **status0.WP** (§2.3).
- **Observation:** the r592 module description reads "Memstick/Memstick PRO card reader driver", so the r592 PIO path is
  meant to serve Pro cards too.

### 1.3 What changes right after identification
The core does nothing Pro-specific. Power-on, serial mode, the ID window {04,04,04,04}, READ_REG 4 and the table
dispatch are the same as for legacy ([HOST] §4.4). All the differences live in the media driver:

| Step | Legacy (ms_block) | Pro (mspro_block) |
|---|---|---|
| Card RESET command (`SET_CMD 0x3C`) | yes | **none** |
| Register window after ID | varies (r 0x00/4, 0x16/4, w 0x10/6, ...) | fixed: **r 0x00/4, w 0x10/8** |
| Wait before first command | none | **msleep(150)**, then poll GET_INT until **CED** |
| Param `system` byte: serial / 4-bit | 0x80 / 0x88 (BAMD\|PAM) | **0x80 / 0x00** |
| Media metadata | boot block scan + FTL | **READ_ATRB** attribute area. The card runs its own FTL. |
| Addressing | PBA + page in block | **linear page number** (32-bit) + page count (16-bit) |
| Multi-page commands | one page per command | **N pages per command**, with a BREQ handshake per page |

---

## 2. Registers used by mspro_block

### 2.1 Pro register file (`struct mspro_register`, 58 = 0x3A bytes)

| Off | Len | Field | Used by mspro_block |
|---|---|---|---|
| 0x00 | 4 | status: reserved, **INT**, **status0**, status1 (same bits as [HOST] §4.2/4.3) | read window |
| 0x04 | 4 | id: type, if_mode, category, class | core ID read only |
| 0x08 | 8 | reserved0 | — |
| 0x10 | 8 | **param** (`mspro_param_register`) | write window |
| 0x18 | 8 | reserved1 | — |
| 0x20 | 5 | io_info: version, io_category, current_req, card_opt_info, rdy_wait_time | no (I/O cards) |
| 0x25 | 4 | io_func: func_enable, func_select, func_intmask, transfer_mode | no |
| 0x29 | 7 | reserved2 | — |
| 0x30 | 8 | io_cmd: tpc_param(2), data_count(2), data_address(4), host-endian in the header | no |
| 0x38 | 1 | io_int | no |
| 0x39 | 1 | io_int_func | no |

### 2.2 Param register (`struct mspro_param_register`, 8 bytes, at card register 0x10)

| Param off | Card reg | Len | Field | Byte order / values |
|---|---|---|---|---|
| 0 | 0x10 | 1 | **system** | 0x80 = `SYS_SERIAL`, 0x00 = `SYS_PAR4`, 0x40 = `SYS_PAR8` |
| 1 | 0x11 | 2 | **data_count** | **big endian**. Number of pages (units of `page_size`). |
| 3 | 0x13 | 4 | **data_address** | **big endian**. Start page number (units of `page_size`). |
| 7 | 0x17 | 1 | **tpc_param** | always 0 in mspro_block. Meaning **not in the sources**. |

FIFO image for `WRITE_REG` (8 bytes, TPC_EXEC = **0xB4080000**). The byte order follows [HOST] §3.3:
- dword0 = `system<<24 | count_hi<<16 | count_lo<<8 | addr[31:24]`
- dword1 = `addr[23:16]<<24 | addr[15:8]<<16 | addr[7:0]<<8 | tpc_param`

Example: read 8 pages at page 0x00012345, in 4-bit mode → bytes `00 00 08 00 01 23 45 00` → dwords `0x00000800`, `0x01234500`.

**Every** WRITE_REG of the param block carries the `system` byte. Always send the interface value currently in use (0x00
once in 4-bit mode). mspro stores it in `msb->system` and uses it for every transfer.

### 2.3 Status/INT reads

| What | How | Bits used |
|---|---|---|
| Write-protect check (once, at init) | `READ_REG` 4 bytes through the r window 0x00/4. FIFO dword = `rsv<<24 \| INT<<16 \| status0<<8 \| status1`. | **status0 bit 0x01 (WP)** set → read-only |
| INT during commands | 4-bit: r592 builds `int_reg` from STATUS bits 16..19 after a `need_card_int` TPC ([HOST] §3.4). Serial: an explicit `GET_INT` (1 byte). | CMDNK 0x01, BREQ 0x20, ERR 0x40, CED 0x80 |

mspro_block **never reads status1** and never reads status after an error. The status0/status1 error bits are not used for Pro.

### 2.4 Register window (SET_RW_REG_ADRS)

| When | Bytes {r_off, r_len, w_off, w_len} | FIFO dword |
|---|---|---|
| Core identification (before the probe) | {0x04, 0x04, 0x04, 0x04} | 0x04040404 |
| mspro init, and again after a fallback power cycle | **{0x00, 0x04, 0x10, 0x08}** | **0x00041008** |

mspro sets the window once and never changes it: READ_REG returns status, and WRITE_REG writes the 8-byte param. If the
first SET_RW_REG_ADRS fails, init fails with -EIO. On re-detect, the core re-sends the card's stored window before it checks the ID.

---

## 3. Interface switching (serial → 4-bit)

### 3.1 Linux sequence (`mspro_block_init_card` + `mspro_block_switch_interface`)
The host is in serial mode and `msb->system` = 0x80.

1. `SET_RW_REG_ADRS` {00,04,10,08}.
2. **msleep(150)**.
3. **Wait for CED:** `GET_INT` (1 byte) repeatedly until INT has CED (0x80). CMDNK (0x01) or ERR (0x40) → fail (-EFAULT).
   mspro has **no loop timeout**. Each TPC has only r592's 1000 ms limit.
4. If the host has PAR4 (r592 does): `WRITE_REG` param = **{0x00, 00 00, 00 00 00 00, 00}**, sent while the host is still serial.
   This is a plain register write: no SET_CMD, no `need_card_int`.
   - If this TPC fails: log it and **stay serial**. This is not an error, and `system` stays 0x80.
5. On success: `system = 0x00`, then switch the host to 4-bit ([HOST] §2.1 parallel mode).
6. (PAR8 step: skipped, see 1.2.)
7. **Verify:** one `GET_INT` (1 byte) in 4-bit mode. Only the TPC's success counts. The INT value is ignored.
8. If the verify fails → **fallback** (3.2).
9. If `system` ≠ serial, set `AUTO_GET_INT` (0x01) in mspro's caps. From now on the INT byte comes from the
   r592 STATUS snapshot after each `need_card_int` TPC, and no GET_INT is sent unless more polling is needed.
10. `READ_REG` 4 bytes (status) → read_only = status0 & 0x01.

### 3.2 Fallback when the 4-bit check fails
1. `system` = 0x80 (serial).
2. Host power OFF, **msleep(10)**, power ON (r592: POWER=3, RESET, 100 ms), host serial.
3. `SET_RW_REG_ADRS` {00,04,10,08}.
4. `WRITE_REG` param with system **0x80** (all other bytes 0).
5. **msleep(150)**, then wait for CED as in 3.1 step 3. If that fails, init fails.
6. (When PAR8 was in use, clear PAR8 and retry the whole switch. Not relevant here.)
7. Continue in serial mode. AUTO_GET_INT is not set, and every INT comes from an explicit GET_INT.

### 3.3 8-bit
`SYS_PAR8` = 0x40 and host `MEMSTICK_PAR8` = 2 exist, but r592 cannot do 8-bit. **Do not use them.**

---

## 4. Attribute area (READ_ATRB) at init

### 4.1 Reading it
- Command **`MSPRO_CMD_READ_ATRB` = 0x24**. It is driven exactly like a data read (§5), with `page_size` forced to **512**.
- First read: data_address = 0 and data_count = **1** (one 512-byte page).
- Further reads cover entries that lie outside the page already buffered: data_address = `addr/512`, and data_count = enough pages to reach `addr+size`.
- The attribute "address" in the entries is a **byte offset** in the attribute space. The READ_ATRB data_address is that offset ÷ 512.
- **Observation (Linux quirk):** Linux tests "already buffered" only against the *first* page of its current buffer, and it
  grows the buffer without ever shrinking it. That can cost extra or larger reads but causes no wrong data. A simpler correct
  rule: for each wanted entry, read pages `addr/512 .. (addr+size−1)/512`.

### 4.2 Attribute header (page 0, offset 0)

| Off | Len | Field | Notes |
|---|---|---|---|
| 0x00 | 2 | signature | **big endian**, must be **0xA5C3**. Otherwise -ENODEV. |
| 0x02 | 2 | version | host-endian `unsigned short` in the header, never used |
| 0x04 | 1 | count | number of entries. Clamped to **41** (`MSPRO_BLOCK_MAX_ATTRIBUTES`). |
| 0x05 | 11 | reserved | |
| 0x10 | 12×n | entries[] | 16 + 41×12 = 508, which fits in page 0 |

Entry (12 bytes, entry *i* at 0x10 + 12·i):

| Off | Len | Field |
|---|---|---|
| 0x0 | 4 | address (**BE32**, byte offset in attribute space) |
| 0x4 | 4 | size (**BE32**, bytes). If 0, Linux skips reading it. |
| 0x8 | 1 | id |
| 0x9 | 3 | reserved |

Entry IDs:

| ID | Name | Needed? |
|---|---|---|
| **0x10** | SYSINFO | **required** (without it, Linux fails init with -ENODEV) |
| 0x15 | MODELNAME (string) | no |
| 0x20 | MBR | no |
| 0x21 / 0x22 | PBR16 / PBR32 | no |
| 0x25 / 0x26 | SPECFILEVALUES1 / 2 | no |
| **0x30** | DEVINFO | **required** by Linux (CHS geometry) |

### 4.3 System information entry (id 0x10, `struct mspro_sys_info`, 96 bytes)
All multi-byte fields are **big endian**.

| Off | Len | Field | Use |
|---|---|---|---|
| 0x00 | 1 | class | shown only |
| 0x02 | 2 | **block_size** | capacity factor |
| 0x04 | 2 | block_count | shown only (total blocks) |
| 0x06 | 2 | **user_block_count** | capacity factor |
| 0x08 | 2 | page_size | shown only. **Not** used for transfers. |
| 0x0C | 8 | assembly_date | [0] = time zone in ¼ h, two's complement above 0x80. [1..2] = BE year. [3] month, [4] day, [5] hour, [6] min, [7] sec. |
| 0x14 | 4 | serial_number | |
| 0x18 | 1 | assembly_maker_code | |
| 0x19 | 3 | assembly_model_code | |
| 0x1C | 2 | memory_maker_code | |
| 0x1E | 2 | memory_model_code | |
| 0x24 | 1 | vcc | |
| 0x25 | 1 | vpp | |
| 0x26 | 2 | controller_number | |
| 0x28 | 2 | controller_function | |
| 0x2A | 2 | start_sector | shown only (meaning **not in the sources**) |
| 0x2C | 2 | **unit_size** | **transfer page size**, in bytes |
| 0x2E | 1 | ms_sub_class | shown only |
| 0x33 | 1 | interface_type | shown only (meaning **not in the sources**) |
| 0x34 | 2 | controller_code | |
| 0x36 | 1 | format_type | |
| 0x38 | 1 | device_type | shown only |
| 0x40 | 16 | mspro_id | printed as a string |

Gaps 0x01, 0x0A–0x0B, 0x20–0x23, 0x2F–0x32, 0x37, 0x39–0x3F and 0x50–0x5F are reserved.

DEVINFO (id 0x30, 16 bytes, BE16 fields): cylinders @0x0, heads @0x2, bytes_per_track @0x4, bytes_per_sector @0x6,
sectors_per_track @0x8. Linux uses only cylinders, heads and sectors_per_track, as the reported CHS.

### 4.4 Derived values
- `page_size` = **unit_size**. After init this becomes the disk's logical block size and the unit for data_address/data_count.
- **Capacity (512-byte sectors) = user_block_count × block_size × (unit_size / 512)**.
- Linux does not check that the entry is at least 96 bytes long, and it does not check that unit_size is a multiple of 512.
- **Read-only:** only status0.WP (§2.3). class and device_type are only displayed, and their read-only meaning is **not in the sources**.
- **Observation:** a miniport that reports 512-byte blocks should require unit_size == 512. Otherwise it would have to translate LBAs and do read-modify-write. Typical unit_size values are **not in the sources**.

---

## 5. READ N sectors at LBA

### 5.1 Command setup (`h_mspro_block_setup_cmd`)
- **EX_SET_CMD (0x09) is not used** by mspro_block. Its payload layout is **not in the sources**. The core only marks it `need_card_int`.
- mspro uses **WRITE_REG param + SET_CMD**:
  - data_count = bytes / page_size (truncated to **16 bits**)
  - data_address = byte_offset / page_size (32 bits)
  - With unit_size = 512, **data_address = LBA and data_count = N**.
- Command **`MSPRO_CMD_READ_DATA` = 0x20**.
- **Observation:** Linux allows up to `MSPRO_BLOCK_MAX_PAGES` = 0x1FFFF pages but casts the count to `uint16_t`. Cap each command at **≤ 0xFFFF pages**.

### 5.2 TPC sequence (`h_mspro_block_transfer_data`)

| # | TPC | Data | need_card_int | Then |
|---|---|---|---|---|
| 1 | WRITE_REG (0xB), 8 B | param {system, BE16 N, BE32 LBA, 0} | 0 | TPC error → request fails |
| 2 | SET_CMD (0xE), 1 B | **0x20** (dword 0x20000000) | **1** | evaluate INT (4-bit: STATUS snapshot; serial: GET_INT) |
| 3 | evaluate INT | see 5.3 | | |
| 4 | READ_LONG_DATA (0x2), 512 B | one page out of the FIFO (TPC_EXEC 0x26000000) | **1** | page++, then evaluate INT again |

The loop is **INT → (BREQ ⇒ READ_LONG_DATA) → INT → …** until N pages have been moved, then the end check.

### 5.3 INT evaluation, applied to each INT value in order

| Condition | Action |
|---|---|
| CMDNK (0x01) or ERR (0x40) | `SET_CMD` **`MSPRO_CMD_STOP` = 0x25** (need_card_int 1). Then end the request. |
| pages done == N, **and CED (0x80)** | success |
| pages done == N, no CED | poll `GET_INT` until CED. CMDNK/ERR → fail (-EFAULT). No timeout in mspro. |
| BREQ (0x20) not set | issue `GET_INT` (1 B, need_card_int 0) and evaluate again |
| BREQ set | next `READ_LONG_DATA` |

- In 4-bit/AUTO_GET_INT mode, the INT byte after SET_CMD and after each LONG_DATA comes from r592's STATUS bits 16..19, so no GET_INT is needed. Explicit GET_INTs appear only while BREQ/CED has not arrived yet.
- In serial mode, every step is followed by an explicit GET_INT.
- mspro never reads the status register on errors, never retries at the command level, and needs no STOP after a normal end (CED).
- **Observation (Linux bug):** after STOP, the completion code compares `current_mrq.tpc` (0x0E) with `MSPRO_CMD_STOP` (0x25),
  which never matches. A STOP that itself succeeds therefore reports the **whole request as successful**. Do not copy this: CMDNK/ERR is a failure.
- When a TPC itself fails (CRC or timeout from r592), the core re-executes the same TPC up to 2 more times ([HOST] §3.5),
  then fails the request **without** sending STOP. **Observation:** a robust driver should send STOP 0x25 (and, if that
  fails, do the power-cycle re-init) after any mid-transfer failure.

### 5.4 r592 caveat for Pro (important for the polled TPC primitive)
r592 waits for `STATUS` RDY **and bit 29 (CED, "serial mode")** on every `need_card_int` TPC ([HOST] §3.2 step 7).
mspro marks SET_CMD **and every READ/WRITE_LONG_DATA** as `need_card_int`. Yet after SET_CMD 0x20, and after any page
except the last, the card raises **BREQ, not CED**.
- **Observation:** for Linux Pro transfers to work on r592, STATUS bit 29 must rise on *any* card INT, not only CED. The sources do not confirm this.
- **Recommendation for our primitive:** for Pro data commands, wait for **RDY only** (still abort on SEND_ERR/RECV_ERR), and treat bit 29 as optional.
  Then take INT from STATUS bits 16..19 (4-bit). If none of BREQ/CED/ERR/CMDNK is set, poll with `GET_INT` under the driver's own timeout.
- Bring-up test: after `SET_CMD 0x24`, log STATUS. Check whether bit 29 and bit 17 (P_BREQ) are both set.

---

## 6. WRITE N sectors at LBA

Same as §5, with these changes:

| Item | Value |
|---|---|
| Command | **`MSPRO_CMD_WRITE_DATA` = 0x21** (SET_CMD dword 0x21000000) |
| Param | identical: {system, BE16 N, BE32 LBA, 0} |
| Per page | on BREQ: **WRITE_LONG_DATA** (0xD), 512 B, `need_card_int` 1. Fill the FIFO with 128 dwords *before* the trigger. TPC_EXEC = **0xD6000000**. |
| After each page | evaluate INT as in 5.3 (BREQ → next page) |
| End | after page N: CED → done. Otherwise poll GET_INT until CED (the card may still be programming). No mspro timeout. |
| Errors | CMDNK/ERR → SET_CMD STOP 0x25 (same bug as 5.3) |
| WP | Linux only marks the disk read-only. It does not re-check status0.WP before writes. |

- **Observation:** the r592 bit-29 caveat (5.4) applies to WRITE_LONG_DATA too.
- The last page's CED may come late, after flash programming. Its duration is **not in the sources**.

---

## 7. Other commands, timeouts, retries, need_card_int

### 7.1 Pro commands ([memstick.h]); what mspro_block uses

| Cmd | Name | Used |
|---|---|---|
| 0x10 | FORMAT | no |
| 0x11 / 0x12 | SLEEP / WAKEUP | no |
| **0x20** | **READ_DATA** | yes |
| **0x21** | **WRITE_DATA** | yes |
| **0x24** | **READ_ATRB** | yes (init) |
| **0x25** | **STOP** | yes (after CMDNK/ERR) |
| 0x26 | ERASE | no |
| 0x27 / 0x28 | READ_QUAD / WRITE_QUAD | no |
| 0x46 / 0x47 | SET_IBD / GET_IBD | no |
| 0xB0–0xB6 | I/O commands | no |

No sleep, flush or shutdown command is sent on removal, suspend or idle. The parameters and semantics of the unused
commands are **not in the sources**.

### 7.2 need_card_int per TPC (as mspro issues them)

| TPC | need_card_int |
|---|---|
| SET_RW_REG_ADRS, WRITE_REG (param or interface), READ_REG (status), GET_INT | 0 |
| SET_CMD (0x20/0x21/0x24/0x25) | 1 (core default for SET_CMD/EX_SET_CMD) |
| READ_LONG_DATA / WRITE_LONG_DATA | 1 (set explicitly so r592 fills `int_reg` in 4-bit mode) |

### 7.3 Delays, timeouts, retries

| Item | Value | Source |
|---|---|---|
| Before the first CED wait (init and fallback) | 150 ms | [mspro] |
| Power-off time in the 4-bit fallback | 10 ms (+ r592's 100 ms after power on) | [mspro], [r592.c] |
| Per-TPC completion | 1000 ms | [r592.c] |
| CED / BREQ polling loops | **no limit** in mspro | [mspro] |
| TPC retries | same TPC re-executed up to 2× (cmd_retries 3) | [memstick.c] |
| Command-level retry | none | [mspro] |

**Observation:** the polled driver needs its own limits on the CED/BREQ GET_INT loops. Values are **not in the sources**.
Use something generous (seconds), especially for the CED after the last write page. On expiry, send STOP and re-initialise.

---

## 8. Polled-driver checklist (Pro)

**Init (after ID = 01/00/00, host serial, card powered as in [HOST] §2.1)**
1. `SET_RW_REG_ADRS` dword **0x00041008**. If it fails: power off, no medium.
2. Wait 150 ms. Poll `GET_INT` until CED (0x80). CMDNK/ERR or timeout → fail.
3. `WRITE_REG` 8 B, dwords **0x00000000, 0x00000000** (system = 0x00). If it fails: stay serial (system = 0x80) and go to 6.
4. Host to 4-bit: `POWER |= 0x20`, `IO &= ~0x40100000`, `IO_MODE = 3`. Set system = 0x00.
5. `GET_INT`. If it fails: power off, 10 ms, power on (POWER=3, RESET, 100 ms), serial, step 1 again, then `WRITE_REG`
   dwords **0x80000000, 0x00000000**, 150 ms, CED wait. Continue in serial (system = 0x80).
6. `READ_REG` 4 B. WP = `(dword >> 8) & 0x01` → report write-protected.
7. Read attribute page 0: param {system, 00 01, 00000000, 00}, `SET_CMD 0x24`, then the BREQ/READ_LONG_DATA/CED loop (§5.2–5.4) for 1 page.
8. Check `be16(buf[0..1]) == 0xA5C3`. Walk `min(buf[4], 41)` entries at 0x10 + 12·i and find id 0x10 (and 0x30).
9. If needed, read the pages holding SYSINFO (and DEVINFO) with READ_ATRB at `addr/512`, count `(addr+size−1)/512 − addr/512 + 1`.
10. Parse SYSINFO: `unit_size` @0x2C, `block_size` @0x02, `user_block_count` @0x06 (all BE16). Require unit_size == 512.
    Capacity = ubc × bs × (unit_size/512) sectors. Optional CHS comes from DEVINFO.

**Read sector LBA, count N (≤ 0xFFFF)**
11. `WRITE_REG` param {system, BE16 N, BE32 LBA, 0x00}.
12. `SET_CMD 0x20`. Wait for RDY (see 5.4), then get INT (STATUS bits 16..19 in 4-bit, else `GET_INT`).
13. Loop over pages i = 0..N−1:
    - If CMDNK or ERR: STOP and fail.
    - While BREQ is clear: `GET_INT` (with a timeout).
    - Then `READ_LONG_DATA` 512 (128 dwords, MSB-first) and get INT again.
14. After page N, wait for CED (GET_INT poll). ERR/CMDNK → STOP and fail. Success.
15. On any TPC failure or timeout: `SET_CMD 0x25`. If that fails too, redo init (steps 1–10 after a power cycle). Retry once, then report a SCSI medium error.

**Write sector LBA, count N** (only if not WP)
16. Same as 11–15 with `SET_CMD 0x21`. On each BREQ, fill the FIFO with 512 bytes (128 dwords), then trigger
    `WRITE_LONG_DATA` (0xD6000000). Allow a longer CED wait after the last page.

**Removal:** as in [HOST] §7 (PRSNT drop → POWER = 0 and drop all state). mspro sends nothing to the card.

---

## 9. Open questions / not in the sources
- Does STATUS bit 29 assert on BREQ as well as CED? Linux-on-r592 Pro transfers seem to depend on it (5.4).
- Do STATUS bits 16..19 show the live INT lines when read outside a TPC? r592 samples them only right after a TPC.
- EX_SET_CMD (0x09) payload layout; tpc_param meaning; parameters of FORMAT/SLEEP/ERASE/QUAD/IBD.
- PRO-HG identification bytes; the meaning of sysinfo class, interface_type, device_type, start_sector and page_size versus unit_size.
- Typical unit_size values; whether any card reports unit_size ≠ 512.
- Programming/busy times for writes; sensible CED/BREQ timeouts.
- Byte order of the MBR/specfile attribute fields (declared host-endian, displayed raw). Not needed for the driver.
