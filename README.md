# win98-card: card reader drivers for Windows 98 SE

Drivers for SD card and Memory Stick readers on Windows 98 SE, written for the
Ricoh readers in a Sony VAIO VPCW11S1E. Unofficial: not made or supported by
Ricoh, Sony, the SD Association or Microsoft.

| Folder | What | State |
|---|---|---|
| `sd/` | `RICOHSD.MPD`: SD and SDHC cards on the Ricoh R5C822 (PCI 1180:0822), through the standard SD Host Controller interface | passes its tests on a simulated controller and card; on the VAIO it installs and the reader shows up as a drive, but it has never had a card in it |
| `memstick/` | `RICOHMS.MPD`: Memory Stick and Memory Stick PRO (also Duo) on the Ricoh R5C592 (PCI 1180:0592) | works on the VAIO: MS PRO cards read and write, older Memory Stick types read only |
| `disk/` | the card as a removable SCSI disk, shared by both, and `card.h`, the line between the shared layers and a card type | |
| `win98/` | the SCSI miniport that Windows 98 loads, shared by both | |
| `tools/` | `pefix.py`, `check_layers.sh` | |

## Layers

The same way as the network drivers in win98-net, each driver is a stack, and
only the bottom of it knows the card or the chip:

    win98/miniport.c     Windows 98's SCSIPORT: finds the controller on PCI,
                         maps its registers, moves big transfers in pieces
                         so that Windows keeps running (rwslice.h), and the
                         diagnostic commands
    disk/scsidisk.c      SCSI disk commands (INQUIRY, READ CAPACITY, READ,
                         WRITE, sense data) on top of card.h
    ------------------------------------------------------ disk/card.h
                         SD                          Memory Stick
    the card type        sd/src/sd_glue.c            memstick/src/ms_glue.c
    the card protocol    sd/src/sdcard.c             memstick/src/mscard.c
    ------------------------------------------- sdhost.h / mshost.h
    the controller       sd/src/sdhci.c              memstick/src/r592.c

- **A new card type** (an xD or CompactFlash reader, say) is a new folder with
  its own protocol, controller and glue; `win98/` and `disk/` stay as they
  are.
- **Another SD reader**: nearly every PCI SD reader is a standard SD Host
  Controller, which `sdhci.c` already drives. It needs its PCI ID in
  `sd_glue.c` and, if Linux knows any, its quirks.
- **Another Memory Stick reader** (JMicron, Texas Instruments) is a new file
  implementing `mshost.h` beside `r592.c`. The protocol in `mscard.c`,
  including the block map of the older cards and Memory Stick PRO, is reused.

`tools/check_layers.sh` fails the build if `win98/` or `disk/` name a card or
a chip, or if a protocol file touches a register itself.

Both drivers are polled. The VAIO's BIOS gives its card readers no interrupt,
so none is ever used.

## Build

    ./build.sh

builds both drivers and runs the host tests; the results are in `build/sd`
and `build/memstick`. Needs `clang`, `python3`, `perl` and `mingw-w64`
(`i686-w64-mingw32-gcc`).

The tests run each driver's protocol, controller and disk layers, all but the
Windows side, against a simulated controller and card: insert and remove,
SDHC and SD 1.x cards, write protection, data errors and recovery, the Memory
Stick block map with bad blocks and duplicate copies, PRO reads and writes.

## Sources

Our own code throughout, nothing copied from elsewhere. The SD driver follows
the SD Association's simplified specifications (SD Host Controller 3.00,
Physical Layer 2.00 and 3.01), and Linux's `sdhci-pci` for the Ricoh quirks.
The Memory Stick driver follows notes written in our own words from Linux's
`r592`, `memstick`, `ms_block` and `mspro_block` drivers
(`memstick/docs/`). Linux was read for how the hardware behaves; none of its
code is in here.

## What is not here

`SETUP.EXE`, which installs these on the computer, is in the
[win98-pc](https://github.com/simaitis-arturas/win98-pc) repository, which keeps both drivers built from here
(`machines/<model>/win98-card/`). No vendor file is in this repository, and
none may be added.

## Licence

MIT: see `LICENSE`.
