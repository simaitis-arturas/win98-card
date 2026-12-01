/* The SCSI miniport for the Windows 98 SE SCSIPORT (IOS) layer, the same for
 * every card type: each driver is this file linked with one card type
 * (disk/card.h says which, and which controller it looks for).
 *
 * Win98 loads NT-style SCSI miniports (PE images that import only from
 * SCSIPORT.SYS) as .MPD files. The card slot shows up as a removable disk.
 *
 * The driver is fully polled and the controller's interrupt line is never
 * used (the VAIO's BIOS assigns none to its card readers). Big reads and
 * writes are moved in pieces, the rest from HwTimer, so that Windows keeps
 * running during a copy (rwslice.h); everything else is finished inside
 * HwStartIo.
 */
#include <ntdef.h>
#include <ddk/miniport.h>
#include <ddk/srb.h>
#include "rwslice.h"
#include "card.h"
#include "scsidisk.h"

/* type 0 PCI config header, first 0x40 bytes */
typedef struct {
    USHORT VendorID, DeviceID, Command, Status;
    UCHAR  RevisionID, ProgIf, SubClass, BaseClass;
    UCHAR  CacheLineSize, LatencyTimer, HeaderType, BIST;
    ULONG  BaseAddresses[6];
    ULONG  CIS;
    USHORT SubVendorID, SubSystemID;
    ULONG  ROMBaseAddress, Reserved[2];
    UCHAR  InterruptLine, InterruptPin, MinimumGrant, MaximumLatency;
} PCI_CFG;
typedef char pci_cfg_is_64_bytes[sizeof(PCI_CFG) == 0x40 ? 1 : -1];

/* NT PCI_SLOT_NUMBER: device in bits 0-4, function in bits 5-7 */
#define PCI_SLOT(dev, fn) (((dev) & 0x1F) | (((fn) & 7) << 5))

/* the card's own state (card_type.state_size bytes) follows this in the
 * device extension: CARD(ext) */
typedef struct {
    u8      pci[256];        /* PCI configuration space at FindAdapter */
    u32     map[6];          /* physical address, length, from config (1) or bus scan (0), mapped address, bus, slot */
    int     mapped;          /* registers_ready() succeeded */
    /* a READ/WRITE being moved in pieces (common/rwslice.h), finished from HwTimer */
    PSCSI_REQUEST_BLOCK active;
    rw_job  job;
    u32     since_yield;     /* sectors moved since Windows last got the processor */
    int     timer_asked;     /* the timer has been tried (first command) */
} __attribute__((aligned(8))) DEVICE_EXTENSION;

#define CARD(ext) ((card *)((DEVICE_EXTENSION *)(ext) + 1))

/* gcc may emit calls to these */
void *memset(void *d, int c, unsigned n)
{
    unsigned char *p = d;
    while (n--)
        *p++ = (unsigned char)c;
    return d;
}

void *memcpy(void *d, const void *s, unsigned n)
{
    unsigned char *p = d;
    const unsigned char *q = s;
    while (n--)
        *p++ = *q++;
    return d;
}

/* ---- card.h's hal: plain MMIO (x86 ScsiPortRead/WriteRegister* do the same) */

u8   hal_r8 (card *c, unsigned off)        { return *(volatile u8  *)((u8 *)c->regs + off); }
u16  hal_r16(card *c, unsigned off)        { return *(volatile u16 *)((u8 *)c->regs + off); }
u32  hal_r32(card *c, unsigned off)        { return *(volatile u32 *)((u8 *)c->regs + off); }
void hal_w8 (card *c, unsigned off, u8 v)  { *(volatile u8  *)((u8 *)c->regs + off) = v; }
void hal_w16(card *c, unsigned off, u16 v) { *(volatile u16 *)((u8 *)c->regs + off) = v; }
void hal_w32(card *c, unsigned off, u32 v) { *(volatile u32 *)((u8 *)c->regs + off) = v; }

void hal_stall(card *c, unsigned us)
{
    (void)c;
    while (us > 1000) {          /* keep each stall short */
        ScsiPortStallExecution(1000);
        us -= 1000;
    }
    ScsiPortStallExecution(us);
}

/* ---- PCI ----------------------------------------------------------------- */

/* Fallback when SCSIPORT did not hand us the resources: scan the bus. */
static BOOLEAN find_on_bus(DEVICE_EXTENSION *ext, PPORT_CONFIGURATION_INFORMATION ci,
                           ULONG *slot_out, PCI_CFG *cfg)
{
    ULONG dev, fn;

    for (dev = 0; dev < 32; dev++) {
        for (fn = 0; fn < 8; fn++) {
            if (ScsiPortGetBusData(ext, PCIConfiguration, ci->SystemIoBusNumber,
                                   PCI_SLOT(dev, fn), cfg, 0x40) < 0x40)
                continue;
            if (cfg->VendorID == card_type.pci_vendor && cfg->DeviceID == card_type.pci_device) {
                *slot_out = PCI_SLOT(dev, fn);
                return TRUE;
            }
        }
    }
    return FALSE;
}

static ULONG NTAPI HwFindAdapter(PVOID dev_ext, PVOID context, PVOID bus_info, PCHAR args,
                                 PPORT_CONFIGURATION_INFORMATION ci, PBOOLEAN again)
{
    DEVICE_EXTENSION *ext = dev_ext;
    u32 range_from_config;
    PACCESS_RANGE range = &(*ci->AccessRanges)[0];
    PCI_CFG cfg;
    SCSI_PHYSICAL_ADDRESS pa;
    ULONG slot = ci->SlotNumber, len;
    BOOLEAN in_io;

    (void)context; (void)bus_info; (void)args;
    *again = FALSE;

    range_from_config = range->RangeLength != 0;
    if (range->RangeLength == 0) {
        static int scanned __attribute__((section(".data")));
        if (scanned || !find_on_bus(ext, ci, &slot, &cfg))
            return SP_RETURN_NOT_FOUND;
        scanned = 1;
        if ((cfg.BaseAddresses[0] & 1) || !(cfg.BaseAddresses[0] & ~0xFFu))
            return SP_RETURN_NOT_FOUND;   /* expect a memory BAR */
        pa = ScsiPortConvertUlongToPhysicalAddress(cfg.BaseAddresses[0] & ~0xFFu);
        len = card_type.regs_size;
        in_io = FALSE;
        range->RangeStart = pa;
        range->RangeLength = len;
        range->RangeInMemory = TRUE;
        ci->SlotNumber = slot;
    } else {
        pa = range->RangeStart;
        len = range->RangeLength;
        in_io = !range->RangeInMemory;
    }
    if (in_io || len < card_type.regs_size)
        return SP_RETURN_BAD_CONFIG;

    CARD(ext)->regs = ScsiPortGetDeviceBase(ext, ci->AdapterInterfaceType,
                                            ci->SystemIoBusNumber, pa, len, FALSE);
    if (!CARD(ext)->regs)
        return SP_RETURN_ERROR;
    ScsiPortGetBusData(ext, PCIConfiguration, ci->SystemIoBusNumber, ci->SlotNumber, ext->pci, 256);
    ext->map[0] = pa.LowPart;
    ext->map[1] = len;
    ext->map[2] = range_from_config;
    ext->map[3] = (u32)CARD(ext)->regs;
    ext->map[4] = ci->SystemIoBusNumber;
    ext->map[5] = ci->SlotNumber;

    card_setup(CARD(ext), ext->pci);       /* quirks, from the subsystem IDs */

    ci->BusInterruptLevel = 0;           /* polled: no interrupt */
    ci->BusInterruptVector = 0;
    ci->MaximumTransferLength = 0x10000;
    ci->NumberOfPhysicalBreaks = 16;
    ci->NumberOfBuses = 1;
    ci->InitiatorBusId[0] = 7;
    ci->MaximumNumberOfTargets = 1;
    ci->ScatterGather = FALSE;
    ci->Master = FALSE;
    ci->CachesData = FALSE;
    ci->AlignmentMask = 0;
    return SP_RETURN_FOUND;
}

/* Nothing here touches the controller: Windows starts with the slot looking
 * empty, and CARDTEST starts the host later (vendor command C2 01). */
static BOOLEAN NTAPI HwInitialize(PVOID dev_ext)
{
    (void)dev_ext;
    return TRUE;
}


static BOOLEAN NTAPI HwResetBus(PVOID dev_ext, ULONG path)
{
    DEVICE_EXTENSION *ext = dev_ext;
    (void)path;
    /* only a READ/WRITE in pieces can be outstanding */
    if (ext->active) {
        ext->active->SrbStatus = SRB_STATUS_BUS_RESET;
        ext->active->DataTransferLength = 0;
        ScsiPortNotification(RequestComplete, dev_ext, ext->active);
        ext->active = NULL;
    }
    ScsiPortNotification(NextRequest, dev_ext, NULL);
    return TRUE;
}

/* ---- vendor command 0xC2: CARDTEST drives the controller step by step,
 * after Windows has started (nothing touches the hardware before that).
 *   C2 01  start the host controller        -> diagnostic page
 *   C2 02  check for a card                  -> diagnostic page
 *   C2 03  initialise the card               -> diagnostic page
 *   C2 04 hh ll ww  read register hhll, ww = 1/2/4 bytes -> 4 bytes
 *   C2 05  PCI configuration space as found  -> 256 bytes
 */
/* Windows 98's SCSIPORT hands memory-mapped registers back unmapped:
 * ScsiPortGetDeviceBase returned the physical address itself (CARDTEST log
 * 2: F0300000 -> F0300000), and reading that froze the machine. So the
 * driver maps the registers itself with VMM's _MapPhysToLinear (VMMCall,
 * device 1, service 6Ch, C convention: physical address, bytes, flags 0;
 * linear address in EAX, FFFFFFFF on failure). Only ever on request (the
 * vendor commands below), never while Windows starts. */
static u32 map_phys(u32 pa, u32 len)
{
    u32 r;
    __asm__ volatile("pushl $0\n\t"
                     "pushl %2\n\t"
                     "pushl %1\n\t"
                     "int $0x20\n\t"
                     ".long 0x0001006C\n\t"
                     "addl $12, %%esp\n\t"
                     : "=a"(r)
                     : "r"(pa), "r"(len)
                     : "ecx", "edx", "memory", "cc");
    return r;
}

/* the registers, usable; 0 when they cannot be mapped (then nothing is touched) */
static int registers_ready(DEVICE_EXTENSION *ext)
{
    u32 pa = ext->map[0], len = ext->map[1], va;
    if (ext->mapped)
        return 1;
    if (!pa || !len)
        return 0;
    va = (u32)CARD(ext)->regs;
    if (va == pa) {                     /* not mapped by SCSIPORT: do it */
        va = map_phys(pa, len);
        if (va == 0xFFFFFFFFu || va == 0 || va == pa)
            return 0;
        CARD(ext)->regs = (void *)va;
    }
    ext->map[3] = va;
    ext->mapped = 1;
    return 1;
}

static int vendor(DEVICE_EXTENSION *ext, const u8 *c, u8 *data, ULONG len, ULONG *xfer)
{
    card *h = CARD(ext);
    u32 diag_len, v;
    const u8 *src = (const u8 *)card_diag(h, &diag_len);
    ULONG n = diag_len, i;
    if (c[1] >= 1 && c[1] <= 4 && !registers_ready(ext))
        return 0;                       /* registers cannot be mapped: touch nothing */
    switch (c[1]) {
    case 1:
        card_start(h);
        break;
    case 2:
        if (!h->armed)
            return 0;
        card_poll(h);
        break;
    case 3:
        if (!h->armed)
            return 0;
        card_init(h);
        break;
    case 4: {
        unsigned off = ((unsigned)c[2] << 8) | c[3], w = c[4];
        if (off + 4 > card_type.regs_size)
            return 0;
        v = card_reg(h, off, w);
        src = (const u8 *)&v;
        n = 4;
        break;
    }
    case 5:
        src = ext->pci;
        n = sizeof(ext->pci);
        break;
    case 6:
        src = (const u8 *)ext->map;
        n = sizeof(ext->map);
        break;
    case 8:
        registers_ready(ext);
        src = (const u8 *)ext->map;
        n = sizeof(ext->map);
        break;
    case 7: {
        /* only PCI configuration reads: the host bridge, then every bridge on
         * bus 0 as [dev][fn][0][0] + 64 bytes */
        static const u8 devs[] = { 0x01, 0x1C, 0x1E };
        ULONG o = 0, k, fn;
        if (len < 256)
            return 0;
        if (ScsiPortGetBusData(ext, PCIConfiguration, 0, PCI_SLOT(0, 0), data, 256) < 256)
            return 0;
        o = 256;
        for (k = 0; k < sizeof(devs); k++)
            for (fn = 0; fn < 8 && o + 68 <= len; fn++) {
                u8 *e = data + o;
                if (ScsiPortGetBusData(ext, PCIConfiguration, 0, PCI_SLOT(devs[k], fn), e + 4, 64) < 64)
                    continue;
                if ((e[4] == 0xFF && e[5] == 0xFF) || (e[4 + 0x0E] & 0x7F) != 1)
                    continue;           /* nothing there, or not a PCI-PCI bridge */
                e[0] = devs[k];
                e[1] = (u8)fn;
                e[2] = e[3] = 0;
                o += 68;
            }
        *xfer = o;
        return 1;
    }
    default:
        return 0;
    }
    if (n > len)
        n = len;
    for (i = 0; i < n; i++)
        data[i] = src[i];
    *xfer = n;
    return 1;
}

static VOID NTAPI HwTimer(PVOID dev_ext);

/* the SRB's status (and sense) from the core's answer */
static void finish_srb(DEVICE_EXTENSION *ext, PSCSI_REQUEST_BLOCK srb, const scsi_req *rr)
{
    scsi_req r = *rr;
    ULONG n;

    srb->ScsiStatus = (UCHAR)r.status;
    if (r.status == SCSI_GOOD) {
        srb->SrbStatus = SRB_STATUS_SUCCESS;
        if (r.xfer_len < srb->DataTransferLength) {
            srb->DataTransferLength = r.xfer_len;
            if (r.xfer_len)
                srb->SrbStatus = SRB_STATUS_DATA_OVERRUN;   /* = underrun, NT convention */
        }
        return;
    }
    srb->SrbStatus = SRB_STATUS_ERROR;
    srb->DataTransferLength = 0;
    if (srb->SenseInfoBuffer && srb->SenseInfoBufferLength &&
        !(srb->SrbFlags & SRB_FLAGS_DISABLE_AUTOSENSE)) {
        n = srb->SenseInfoBufferLength < sizeof(CARD(ext)->sense)
          ? srb->SenseInfoBufferLength : sizeof(CARD(ext)->sense);
        memcpy(srb->SenseInfoBuffer, CARD(ext)->sense, n);
        srb->SenseInfoBufferLength = (UCHAR)n;
        srb->SrbStatus |= SRB_STATUS_AUTOSENSE_VALID;
    }
}

/* the active READ/WRITE: pieces while the budget lasts. 1 = finished (status
 * set), 0 = the rest waits for the timer. */
static int rw_run(DEVICE_EXTENSION *ext)
{
    PSCSI_REQUEST_BLOCK srb = ext->active;
    u8 cdb[10];
    scsi_req r;
    for (;;) {
        unsigned n = rw_piece_len(&ext->job);
        if (!rw_may_run(ext->since_yield, n))
            return 0;
        rw_piece(&ext->job, cdb);
        r.cdb = cdb;
        r.cdb_len = 10;
        r.data = (u8 *)srb->DataBuffer + ext->job.done * RW_SECTOR;
        r.data_len = n * RW_SECTOR;
        r.xfer_len = 0;
        scsi_disk_exec(CARD(ext), &r);
        ext->since_yield += n;
        if (r.status != SCSI_GOOD) {
            finish_srb(ext, srb, &r);
            return 1;
        }
        rw_advance(&ext->job, n);
        if (!ext->job.left) {
            r.xfer_len = ext->job.done * RW_SECTOR;
            finish_srb(ext, srb, &r);
            return 1;
        }
    }
}

/* 1 = the SRB is finished, 0 = it is active and HwTimer finishes it */
static int execute(DEVICE_EXTENSION *ext, PSCSI_REQUEST_BLOCK srb)
{
    scsi_req r;

    if (srb->PathId || srb->TargetId || srb->Lun) {
        srb->SrbStatus = SRB_STATUS_SELECTION_TIMEOUT;
        return 1;
    }
    /* try the timer once; when it fires, big transfers can be done in pieces */
    if (!ext->timer_asked) {
        ext->timer_asked = 1;
        ScsiPortNotification(RequestTimerCall, ext, HwTimer, RW_GAP_US);
    }
    if (srb->Cdb[0] == 0xC2) {
        ULONG xfer = 0;
        if (srb->DataBuffer && vendor(ext, srb->Cdb, srb->DataBuffer, srb->DataTransferLength, &xfer)) {
            srb->ScsiStatus = SCSI_GOOD;
            srb->SrbStatus = xfer < srb->DataTransferLength ? SRB_STATUS_DATA_OVERRUN : SRB_STATUS_SUCCESS;
            srb->DataTransferLength = xfer;
        } else {
            srb->ScsiStatus = SCSI_GOOD;
            srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
        }
        return 1;
    }
    /* the first command that needs the card starts the controller: map the
     * registers (VMM, see registers_ready) and initialise the host. INQUIRY,
     * REQUEST SENSE and the diagnostic page never touch the hardware. */
    if (!CARD(ext)->armed && srb->Cdb[0] != 0x12 && srb->Cdb[0] != 0x03 && srb->Cdb[0] != 0xC1 &&
        registers_ready(ext))
        card_start(CARD(ext));
    /* reads and writes: in pieces, once the timer is known to work and the
     * buffer is a global address (the timer may run in any process) */
    if (card_pieces_of(CARD(ext))->timer_calls && srb->DataBuffer &&
        rw_parse(&ext->job, srb->Cdb, srb->CdbLength, srb->DataTransferLength)) {
        if ((u32)srb->DataBuffer >= 0x80000000u) {
            ext->active = srb;
            if (rw_run(ext)) {
                ext->active = NULL;
                return 1;
            }
            card_pieces_of(CARD(ext))->deferred++;
            ScsiPortNotification(RequestTimerCall, ext, HwTimer, RW_GAP_US);
            return 0;
        }
        card_pieces_of(CARD(ext))->low_buffer++;
    }
    r.cdb = srb->Cdb;
    r.cdb_len = srb->CdbLength;
    r.data = srb->DataBuffer;
    r.data_len = srb->DataBuffer ? srb->DataTransferLength : 0;
    r.xfer_len = 0;
    scsi_disk_exec(CARD(ext), &r);
    finish_srb(ext, srb, &r);
    return 1;
}

/* the rest of the active READ/WRITE, after Windows has run */
static VOID NTAPI HwTimer(PVOID dev_ext)
{
    DEVICE_EXTENSION *ext = dev_ext;
    PSCSI_REQUEST_BLOCK srb = ext->active;
    card_pieces_of(CARD(ext))->timer_calls++;
    ext->since_yield = 0;
    if (!srb)
        return;
    if (!rw_run(ext)) {
        ScsiPortNotification(RequestTimerCall, ext, HwTimer, RW_GAP_US);
        return;
    }
    ext->active = NULL;
    ScsiPortNotification(RequestComplete, ext, srb);
    ScsiPortNotification(NextRequest, ext, NULL);
}

/* finish the active READ/WRITE now (only if SCSIPORT sends a request anyway) */
static void drain_active(DEVICE_EXTENSION *ext)
{
    PSCSI_REQUEST_BLOCK srb = ext->active;
    if (!srb)
        return;
    do
        ext->since_yield = 0;
    while (!rw_run(ext));
    ext->active = NULL;
    ScsiPortNotification(RequestComplete, ext, srb);
}

static BOOLEAN NTAPI HwStartIo(PVOID dev_ext, PSCSI_REQUEST_BLOCK srb)
{
    DEVICE_EXTENSION *ext = dev_ext;

    drain_active(ext);
    switch (srb->Function) {
    case SRB_FUNCTION_EXECUTE_SCSI:
        if (!execute(ext, srb))
            return TRUE;                /* HwTimer completes it */
        break;
    case SRB_FUNCTION_RESET_BUS:
    case SRB_FUNCTION_RESET_DEVICE:
    case SRB_FUNCTION_ABORT_COMMAND:
    case SRB_FUNCTION_FLUSH:
    case SRB_FUNCTION_SHUTDOWN:
        srb->SrbStatus = SRB_STATUS_SUCCESS;
        break;
    default:
        srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
        break;
    }
    ScsiPortNotification(RequestComplete, dev_ext, srb);
    ScsiPortNotification(NextRequest, dev_ext, NULL);
    return TRUE;
}

ULONG NTAPI DriverEntry(PVOID arg1, PVOID arg2)
{
    HW_INITIALIZATION_DATA hw;
    static char vendor[5] __attribute__((section(".data"))), device[5] __attribute__((section(".data")));
    static const char hex[] = "0123456789ABCDEF";
    int i;

    for (i = 0; i < 4; i++) {           /* four hex digits each */
        vendor[i] = hex[(card_type.pci_vendor >> (12 - 4 * i)) & 15];
        device[i] = hex[(card_type.pci_device >> (12 - 4 * i)) & 15];
    }
    memset(&hw, 0, sizeof(hw));
    /* Windows 98's SCSIPORT is NT4's: its HW_INITIALIZATION_DATA ends at
     * DeviceId. A larger size (mingw's, with Windows 2000's HwAdapterControl)
     * is refused as a revision mismatch and the adapter gets Code 10. */
    hw.HwInitializationDataSize = (ULONG)FIELD_OFFSET(HW_INITIALIZATION_DATA, HwAdapterControl);
    hw.AdapterInterfaceType = PCIBus;
    hw.HwInitialize = HwInitialize;
    hw.HwStartIo = HwStartIo;
    /* no interrupt: everything is polled, and the VAIO gives this function no
     * IRQ (a handler would be hooked to IRQ 0, the system timer) */
    hw.HwInterrupt = NULL;
    hw.HwFindAdapter = HwFindAdapter;
    hw.HwResetBus = HwResetBus;
    hw.DeviceExtensionSize = sizeof(DEVICE_EXTENSION) + card_type.state_size;
    hw.NumberOfAccessRanges = 1;
    hw.MapBuffers = TRUE;
    hw.NeedPhysicalAddresses = FALSE;
    hw.AutoRequestSense = TRUE;
    hw.VendorId = vendor;
    hw.VendorIdLength = 4;
    hw.DeviceId = device;
    hw.DeviceIdLength = 4;
    return ScsiPortInitialize(arg1, arg2, &hw, NULL);
}
