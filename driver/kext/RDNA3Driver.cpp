// KEXT shim: HAL on top of IOPCIDevice/IODMACommand, delegating to the C core.
// Ported from the DriverKit (DEXT) implementation.
#include <IOKit/IOLib.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/OSAtomic.h>

#include "RDNA3Driver.h"
#include "RDNA3UserClient.h"
#include "RDNA3NativeClient.h"
#include "rdna3_core.h"
#include "rdna3_discovery.h"
#include "rdna3_gmc.h"
#include "rdna3_n48n.h"
#include "rdna3_psp.h"
#include "rdna3_rebar.h"
#include "rdna3_ring.h"
#include "rdna3_smu.h"
#include "rdna3_gfx.h"
#include "rdna3_ih.h"
#include "rdna3_mes.h"
#include "rdna3_fw.h"
#include <libkern/OSKextLib.h>
#include <kern/clock.h>
#include "rdna3_dcn.h"
#include "rdna3_sdma.h"

#define LOG(fmt, ...) IOLog("RDNA3: " fmt "\n", ##__VA_ARGS__)

struct DmaObj {
    IOBufferMemoryDescriptor* mem;
    IODMACommand*             cmd;
    IOMemoryMap*              map;
    mach_vm_address_t         cpuAddr;
};

struct RDNA3Driver::IVars {
    IOPCIDevice*  pci;
    IOMemoryMap*  barMap[6];
    IOWorkLoop*   workLoop;
    IOInterruptEventSource* irqSource;
    IOLock*       lock;                     // serializes driver state / userclient calls
    bool          opened;
    bool          started;                  // start() completed and service is live
    bool          stopping;                 // stop() in progress; reject new work
    bool          recovering;               // recovery/reset in progress
    bool          suspended;                // power-managed sleep state
    bool          coreReady;                // rdna3_core_init/probe succeeded
    bool          ringsCreated;             // rdna3_ring_create_all succeeded
    rdna3_core_t  core;
    rdna3_gmc_t   gmc;
    rdna3_gfx_t   gfx;
    rdna3_gfx_ring_t gfx_ring;
    uint64_t      gfx_ring_gart;            // GART base of [ring][wb], 0 = not mapped
    uint32_t      gfx_ring_gart_pages;
    rdna3_sdma_t  sdma;
    rdna3_sdma_emit_t sdma_emit;
    uint64_t      sdma_ring_gart;           // GART base of SDMA0 [ring][wb]
    uint32_t      sdma_ring_gart_pages;
    rdna3_ih_ring_t ih;
    rdna3_mes_t   mes;
    rdna3_dcn_dmub_t dmub;                  // ready only after LoadDMUB()
    rdna3_psp_ring_t psp_ring;              // KM ring + TMR, created on first PSP load
    bool          pspOwnsFirmware;          // LoadAllFirmware() ran: no direct loads
    bool          pspFwLoaded;              // ...and succeeded: pspBoot is valid
    bool          dmubAttempted;            // LoadDMUB() ran once for this load
    rdna3_psp_boot_info_t pspBoot;
    bool          ihReady;                  // the IH ring is enabled and the handler may run
    bool          ihMemoryLeaked;           // IH disable failed: DMA memory must not be freed
    uint32_t      ihLogBudget;              // rate limit for fault logging
    /* Notify backpressure/coalescing/rate limiting (InterruptOccurred only). */
    uint64_t      notifyLastEop;
    uint64_t      notifyLastVmFault;
    uint64_t      notifyLastCpFault;
    uint64_t      notifyLastSdma;
    uint64_t      notifyLastMes;
    uint64_t      notifyLastOverflow;
    uint64_t      notifyLastStorm;
    uint64_t      notifyLastRecovery;
    uint32_t      notifyDropped;
    uint32_t      notifyCooldown;           /* interrupt-drain windows to suppress floody events */
};

#ifndef kIOInterruptTypePCIMessaged
#define kIOInterruptTypePCIMessaged 0x00010000
#endif
#define RDNA3_IH_MAX_MSI_INDEX   16u    // how many interrupt indices to inspect
#define RDNA3_IH_MAX_DRAIN       16u    // process() batches per interrupt before yielding
#define RDNA3_IH_LOG_BUDGET      32u    // fault / overflow messages per driver instance
#define RDNA3_IH_IRQ_SOURCE      0u     // logical HAL source handle: the shared IH vector

static inline IOMemoryMap* BarMap(RDNA3Driver::IVars* iv, uint8_t bar)
{
    if (bar >= 6) return nullptr;
    if (iv->barMap[bar]) return iv->barMap[bar];
    IODeviceMemory* mem = iv->pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0 + (bar * 4));
    if (!mem) return nullptr;
    iv->barMap[bar] = mem->map();
    return iv->barMap[bar];
}

// ---------- HAL ----------
static int hCfgRead16(void* c, uint16_t o, uint16_t* v)
{
    auto* iv = (RDNA3Driver::IVars*)c;
    *v = iv->pci->configRead16(o);
    return 0;
}
static int hCfgWrite16(void* c, uint16_t o, uint16_t v)
{
    auto* iv = (RDNA3Driver::IVars*)c;
    iv->pci->configWrite16(o, v);
    return 0;
}
static int hCfgRead32(void* c, uint16_t o, uint32_t* v)
{
    auto* iv = (RDNA3Driver::IVars*)c;
    *v = iv->pci->configRead32(o);
    return 0;
}
static int hCfgWrite32(void* c, uint16_t o, uint32_t v)
{
    auto* iv = (RDNA3Driver::IVars*)c;
    iv->pci->configWrite32(o, v);
    return 0;
}
static int hBarInfo(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t)
{
    auto* iv = (RDNA3Driver::IVars*)c;
    IODeviceMemory* mem = iv->pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0 + (i * 4));
    if (!mem) return -1;
    if (idx) *idx = i;
    if (sz)  *sz = mem->getLength();
    if (t)   *t = 0; // memory space
    return 0;
}
static int hMmioRead32(void* c, uint8_t bar, uint32_t o, uint32_t* v)
{
    auto* iv = (RDNA3Driver::IVars*)c;
    IOMemoryMap* map = BarMap(iv, bar);
    if (!map) return RDNA3_E_IO;
    volatile uint32_t* base = (volatile uint32_t*)(uintptr_t)map->getVirtualAddress();
    *v = base[o / 4];
    return 0;
}
static int hMmioWrite32(void* c, uint8_t bar, uint32_t o, uint32_t v)
{
    auto* iv = (RDNA3Driver::IVars*)c;
    IOMemoryMap* map = BarMap(iv, bar);
    if (!map) return RDNA3_E_IO;
    volatile uint32_t* base = (volatile uint32_t*)(uintptr_t)map->getVirtualAddress();
    base[o / 4] = v;
    OSSynchronizeIO();
    return 0;
}
static int hMmioWrite64(void* c, uint8_t bar, uint32_t o, uint64_t v)
{
    auto* iv = (RDNA3Driver::IVars*)c;
    IOMemoryMap* map = BarMap(iv, bar);
    if (!map) return RDNA3_E_IO;
    volatile uint32_t* base = (volatile uint32_t*)(uintptr_t)map->getVirtualAddress();
    // low dword last (matches doorbell convention in core fallback)
    base[o / 4 + 1] = (uint32_t)(v >> 32);
    OSSynchronizeIO();
    base[o / 4] = (uint32_t)v;
    OSSynchronizeIO();
    return 0;
}

static void InvalidateBarMap(RDNA3Driver::IVars* iv, uint8_t bar)
{
    if (!iv || bar >= 6) return;
    if (iv->barMap[bar]) {
        iv->barMap[bar]->release();
        iv->barMap[bar] = nullptr;
    }
}

static int hBarReassign(void* c, uint8_t bar, uint64_t size)
{
    auto* iv = (RDNA3Driver::IVars*)c;
    /* Dangerous by default: BAR reassignment can break an active device mapping.
     * Only an explicit bring-up property enables this path. */
    OSBoolean* bringup = OSDynamicCast(OSBoolean, iv->pci->getProperty("RDNA3Bringup"));
    OSBoolean* allow = OSDynamicCast(OSBoolean, iv->pci->getProperty("RDNA3RebarResize"));
    if (bringup != kOSBooleanTrue || allow != kOSBooleanTrue) {
        LOG("ReBAR: refused (set RDNA3Bringup=true and RDNA3RebarResize=true to gate)");
        return RDNA3_E_UNSUPP;
    }
    if (bar != 0) {
        LOG("ReBAR: unsupported BAR%u reassignment (only BAR0 is supported)", bar);
        return RDNA3_E_UNSUPP;
    }
    if (size == 0 || (size & (size - 1)) != 0) {
        LOG("ReBAR: invalid requested BAR0 size 0x%llx", size);
        return RDNA3_E_INVAL;
    }

    /* Core has already disabled memory decoding and programmed the new BAR size.
     * DriverKit/macOS owns PCI bridge window assignment; this dext cannot safely
     * relocate BARs. We only accept the resize when the platform-assigned base is
     * still valid for the new size, then re-latch it and refresh our mapping. */
    uint32_t lo = iv->pci->configRead32(kIOPCIConfigBaseAddress0);
    uint32_t hi = iv->pci->configRead32(kIOPCIConfigBaseAddress1);
    const uint32_t lo_flags = lo & 0xFu;
    const bool is_mem = (lo & 0x1u) == 0;
    const bool is_64 = (lo & 0x6u) == 0x4u;
    if (!is_mem || !is_64) {
        LOG("ReBAR: BAR0 has unexpected type (lo=0x%08x); refusing to reassign", lo);
        return RDNA3_E_UNSUPP;
    }

    uint64_t base = ((uint64_t)hi << 32) | (uint64_t)(lo & ~0xFu);
    if (base == 0) {
        LOG("ReBAR: BAR0 base is not assigned by platform/firmware; cannot relocate from dext");
        return RDNA3_E_IO;
    }
    if ((base & (size - 1)) != 0) {
        LOG("ReBAR: BAR0 base 0x%llx is not aligned to requested size 0x%llx; "
            "platform must reassign BARs (enable Above 4G/Resizable BAR in firmware)",
            base, size);
        return RDNA3_E_NOSPC;
    }

    /* Re-latch the assigned base (flags preserved) and invalidate stale mapping. */
    iv->pci->configWrite32(kIOPCIConfigBaseAddress1, hi);
    iv->pci->configWrite32(kIOPCIConfigBaseAddress0, (uint32_t)((base & 0xFFFFFFFFu) | lo_flags));
    uint32_t lo_rb = iv->pci->configRead32(kIOPCIConfigBaseAddress0);
    uint32_t hi_rb = iv->pci->configRead32(kIOPCIConfigBaseAddress1);
    uint64_t base_rb = ((uint64_t)hi_rb << 32) | (uint64_t)(lo_rb & ~0xFu);
    if (base_rb != base) {
        LOG("ReBAR: BAR0 base readback mismatch (wrote 0x%llx, read 0x%llx)", base, base_rb);
        return RDNA3_E_IO;
    }

    InvalidateBarMap(iv, bar);
    LOG("ReBAR: BAR0 base 0x%llx re-latched for size 0x%llx; mapping invalidated", base, size);
    return RDNA3_OK;
}

static int hDmaAlloc(void* c, uint64_t size, void** opaque, uint64_t* iova)
{
    auto* iv = (RDNA3Driver::IVars*)c;
    IOBufferMemoryDescriptor* buf = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryKernelUserShared,
        size, 4096);
    if (!buf) return RDNA3_E_NOMEM;
    buf->setLength(size);
    bzero(buf->getBytesNoCopy(), (size_t)size);

    IODMACommand* cmd = IODMACommand::withSpecification(
        kIODMACommandOutputHost64, 48, 0x000FFFFFFFFFF000ULL,
        IODMACommand::kMapped, 0, 1);
    if (!cmd) { buf->release(); return RDNA3_E_NOMEM; }
    cmd->setMemoryDescriptor(buf);
    if (cmd->prepare() != kIOReturnSuccess) {
        cmd->clearMemoryDescriptor();
        cmd->release();
        buf->release();
        return RDNA3_E_NOMEM;
    }

    IODMACommand::Segment64 seg = {};
    UInt64 offset = 0;
    UInt32 numSegs = 1;
    if (cmd->gen64IOVMSegments(&offset, &seg, &numSegs) != kIOReturnSuccess || numSegs != 1) {
        cmd->complete();
        cmd->clearMemoryDescriptor();
        cmd->release();
        buf->release();
        return RDNA3_E_NOSPC;
    }

    DmaObj* o = (DmaObj*)IOMallocZero(sizeof(DmaObj));
    if (!o) {
        cmd->complete();
        cmd->clearMemoryDescriptor();
        cmd->release();
        buf->release();
        return RDNA3_E_NOMEM;
    }
    memset(o, 0, sizeof(*o));
    o->mem = buf;
    o->cmd = cmd;
    o->cpuAddr = (mach_vm_address_t)buf->getBytesNoCopy();
    o->map = nullptr;
    *opaque = o;
    *iova = seg.fIOVMAddr;
    return 0;
}

static void hDmaFree(void*, void* opaque)
{
    DmaObj* o = (DmaObj*)opaque;
    if (!o) return;
    if (o->cmd) {
        o->cmd->complete();
        o->cmd->clearMemoryDescriptor();
        o->cmd->release();
        o->cmd = nullptr;
    }
    if (o->mem) { o->mem->release(); o->mem = nullptr; }
    IOFree(o, sizeof(DmaObj));
}

static void hDelayMs(void*, uint32_t ms) { IOSleep(ms); }

static void* hDmaCpu(void*, void* opaque)
{
    DmaObj* o = (DmaObj*)opaque;
    return o ? (void*)o->cpuAddr : nullptr;
}

// All rings share the one IH vector, so a ring "attaches" to a logical source handle; the IH
// handlers (rdna3_ih.c) mark the ring when its vector arrives.
static int  hIrqCreate(void*, uint32_t* source) { *source = RDNA3_IH_IRQ_SOURCE; return 0; }
static void hIrqDestroy(void*, uint32_t) {}

static kern_return_t K(int rc)
{
    switch (rc) {
        case RDNA3_OK:      return kIOReturnSuccess;
        case RDNA3_E_INVAL: return kIOReturnBadArgument;
        case RDNA3_E_NODEV: return kIOReturnNoDevice;
        case RDNA3_E_NOMEM: return kIOReturnNoMemory;
        case RDNA3_E_NOSPC: return kIOReturnNoResources;
        case RDNA3_E_NOENT: return kIOReturnNotFound;
        case RDNA3_E_TIMEDOUT: return kIOReturnTimeout;
        case RDNA3_E_UNSUPP:   return kIOReturnUnsupported;
        case RDNA3_E_NOTREADY: return kIOReturnNotReady;
        case RDNA3_E_REJECT:   return kIOReturnNotPermitted;
        default:            return kIOReturnIOError;
    }
}

static inline bool DriverReady(RDNA3Driver::IVars* iv)
{
    return iv && iv->started && !iv->stopping && !iv->suspended;
}

static inline bool DriverBringupReady(RDNA3Driver::IVars* iv)
{
    return DriverReady(iv) && !iv->recovering;
}

OSDefineMetaClassAndStructors(RDNA3Driver, IOService)

// ---------- IOService ----------
static void RDNA3Lock(void* ctx) { if (ctx) IOLockLock((IOLock*)ctx); }
static void RDNA3Unlock(void* ctx) { if (ctx) IOLockUnlock((IOLock*)ctx); }

static inline void DriverLock(RDNA3Driver::IVars* iv) { if (iv && iv->lock) IOLockLock(iv->lock); }
static inline void DriverUnlock(RDNA3Driver::IVars* iv) { if (iv && iv->lock) IOLockUnlock(iv->lock); }

void RDNA3Driver::Lock() { DriverLock(ivars); }
void RDNA3Driver::Unlock() { DriverUnlock(ivars); }

bool RDNA3Driver::init(OSDictionary* dict)
{
    if (!IOService::init(dict)) return false;
    ivars = (IVars*)IOMallocZero(sizeof(IVars));
    if (!ivars) return false;
    memset(ivars, 0, sizeof(*ivars));
    ivars->lock = IOLockAlloc();
    if (!ivars->lock) {
        IOFree(ivars, sizeof(IVars));
        ivars = nullptr;
        return false;
    }
    ivars->gfx.ring_slot = 0xFFFFFFFFu;
    ivars->ihLogBudget = RDNA3_IH_LOG_BUDGET;
    ivars->mes.fw[0].slot = ivars->mes.fw[0].data_slot = 0xFFFFFFFFu;
    ivars->mes.fw[1].slot = ivars->mes.fw[1].data_slot = 0xFFFFFFFFu;
    ivars->mes.mes_ring_slot = 0xFFFFFFFFu;
    return true;
}

void RDNA3Driver::free()
{
    if (ivars) {
        if (ivars->lock) { IOLockFree(ivars->lock); ivars->lock = nullptr; }
        IOFree(ivars, sizeof(IVars));
        ivars = nullptr;
    }
    IOService::free();
}

bool RDNA3Driver::start(IOService* provider)
{
    if (!IOService::start(provider)) return false;

    ivars->pci = OSDynamicCast(IOPCIDevice, provider);
    if (!ivars->pci) return false;
    ivars->pci->retain();

    ivars->workLoop = IOWorkLoop::workLoop();
    if (!ivars->workLoop) {
        LOG("failed to create workloop");
        OSSafeReleaseNULL(ivars->pci);
        return false;
    }

    if (!ivars->pci->open(this)) {
        LOG("PCI open failed");
        OSSafeReleaseNULL(ivars->workLoop);
        OSSafeReleaseNULL(ivars->pci);
        return false;
    }
    ivars->opened = true;
    ivars->pci->setBusMasterEnable(true);
    ivars->pci->setMemoryEnable(true);

    rdna3_hal_t hal = {};
    hal.ctx = ivars;
    hal.cfg_read16 = hCfgRead16;
    hal.cfg_write16 = hCfgWrite16;
    hal.bar_info = hBarInfo;
    hal.mmio_read32 = hMmioRead32;
    hal.mmio_write32 = hMmioWrite32;
    hal.dma_alloc = hDmaAlloc;
    hal.dma_free = hDmaFree;
    hal.delay_ms = hDelayMs;
    hal.cfg_read32 = hCfgRead32;
    hal.cfg_write32 = hCfgWrite32;
    hal.bar_reassign = hBarReassign; /* gated: RDNA3Bringup + RDNA3RebarResize */
    hal.dma_cpu = hDmaCpu;
    hal.irq_create = hIrqCreate;
    hal.irq_destroy = hIrqDestroy;
    hal.irq_dispatch = nullptr;      // IH handlers do the dispatch
    hal.mmio_write64 = hMmioWrite64;

    int rc = rdna3_core_init(&ivars->core, &hal);
    if (!rc) rc = rdna3_core_probe(&ivars->core);
    if (rc) {
        LOG("probe failed %d", rc);
        if (ivars->opened) { ivars->pci->close(this); ivars->opened = false; }
        OSSafeReleaseNULL(ivars->workLoop);
        OSSafeReleaseNULL(ivars->pci);
        return false;
    }
    ivars->coreReady = true;
    LOG("GPU %04x:%04x rev %02x, MMIO BAR%u (%llu KB), VRAM BAR%u (%llu MB), doorbell BAR%u (%llu KB)",
        ivars->core.info.vendorID, ivars->core.info.deviceID, ivars->core.info.revision,
        ivars->core.mmio_bar, (unsigned long long)(ivars->core.mmio_size >> 10),
        ivars->core.vram_bar, (unsigned long long)(ivars->core.vram_bar_size >> 20),
        ivars->core.doorbell_bar, (unsigned long long)(ivars->core.doorbell_bar_size >> 10));

    rdna3_rebar_t rebar;
    if (!rdna3_rebar_query(&ivars->core, &rebar))
        LOG("BAR0: %llu MB, resizable (supported size mask 0x%x)",
            1ull << rebar.current_code, rebar.supported);
    else
        LOG("BAR0: %llu MB, no resizable BAR capability", ivars->core.info.barSize[0] >> 20);

    /* Explicitly gated BAR0 resize path (bring-up only, no HW validation).
     * Dangerous: disabled by default. Requires RDNA3Bringup + RDNA3RebarResize and
     * optional RDNA3RebarMB target. Runs before discovery/MMIO-heavy bring-up. */
    OSBoolean* rebarGate = OSDynamicCast(OSBoolean, getProperty("RDNA3RebarResize"));
    OSNumber* rebarMB = OSDynamicCast(OSNumber, getProperty("RDNA3RebarMB"));
    if (BringupRequested() && rebarGate == kOSBooleanTrue && rebarMB) {
        uint64_t want = ((uint64_t)rebarMB->unsigned64BitValue()) << 20;
        rdna3_rebar_t rb = {};
        if (want && rdna3_rebar_query(&ivars->core, &rb) == RDNA3_OK) {
            uint8_t best = rb.current_code;
            if (rdna3_rebar_best_code(&rb, want, &best) == RDNA3_OK) {
                int rrc = rdna3_rebar_resize(&ivars->core, best);
                if (rrc == RDNA3_OK) {
                    /* Refresh BAR classification/mapping after a real size change. */
                    InvalidateBarMap(ivars, 0);
                    int rfr = rdna3_core_refresh_bars(&ivars->core);
                    LOG("BAR0 resize: want %llu MB code %u -> rc %d (now %llu MB, refresh rc %d, vram_bar=%u doorbell_bar=%u mmio_bar=%u)",
                        want >> 20, best, rrc, ivars->core.info.barSize[0] >> 20, rfr,
                        ivars->core.vram_bar, ivars->core.doorbell_bar, ivars->core.mmio_bar);
                } else {
                    LOG("BAR0 resize: want %llu MB code %u -> rc %d (kept %llu MB). "
                        "Enable Above 4G Decoding/Resizable BAR in firmware or ensure platform can reassign BAR0.",
                        want >> 20, best, rrc, ivars->core.info.barSize[0] >> 20);
                }
            } else {
                LOG("BAR0 resize: requested %llu MB not supported by device (supported mask 0x%x)", want >> 20, rb.supported);
            }
        } else if (want) {
            LOG("BAR0 resize: requested %llu MB but no resizable BAR0 capability/query failed", want >> 20);
        }
    }

    DiscoverIPs();

    // Read-only: MC base of VRAM and the BAR0-visible size. Needed to stage the SOS through
    // BAR0 before the GMC is programmed (see LoadFirmwareVram()). Runs in every mode.
    if (rdna3_gmc_probe_aperture(&ivars->core) == RDNA3_OK) {
        LOG("VRAM aperture: fb_start 0x%llx, %llu MB BAR0 visible",
            ivars->core.vram_fb_start, ivars->core.vram_visible >> 20);
    } else {
        LOG("VRAM aperture probe failed; firmware can only use the system DMA slot");
    }

    // Bring-up order: IP discovery -> PSP SOS -> GMC/SMU. The GMC and the SMU mailbox are not
    // touched until the secure OS is running, because the firmware owns the GFXHUB/SMU state.
    // If the VBIOS did not leave the SOS running, the rest is deferred until user space uploads
    // card-specific PSP SOS blob through kRDNA3LoadFirmwareVram / kRDNA3LoadFirmware.
    if (BringupRequested()) {
        if (InitPSP()) {
            InitGMC();
            LoadAllFirmware();
            ProbeSMU();
            LoadDMUB();
            // Rings (GFX, SDMA, IH) and the doorbell BAR (BAR2) mapping need the GMC.
            InitRings();
            StartFirmware();
        } else {
            LOG("PSP SOS is not running; upload card-specific PSP SOS blob with kRDNA3LoadFirmwareVram / "
                "kRDNA3LoadFirmware; GMC/SMU/ring/FW bring-up deferred");
        }
    } else {
        LOG("PSP, SMU and GMC skipped (read-only mode)");
    }

    // Firmware and queue initialization are driven by user-space uploads (kRDNA3LoadFirmware /
    // kRDNA3LoadFirmwareVram / kRDNA3LoadGCFirmware) once bring-up mode is enabled.
    PMinit();
    provider->joinPMtree(this);
    static IOPMPowerState kPowerStates[] = {
        { kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
        { kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 }
    };
    registerPowerDriver(this, kPowerStates, 2);

    ivars->started = true;

    // ---------------------------------------------------------------------
    // Metal visibility (variant A1, personality-based matching only)
    //
    // - RDNA3Accelerator is declared in driver/kext/Info.plist with
    //   IOProviderClass=RDNA3Driver and IOMatchCategory=IOAccelerator.
    // - IOKit will instantiate/start RDNA3Accelerator AFTER this provider is
    //   published by registerService() below. No manual alloc/init/attach here:
    //   that would create a second unmanaged instance conflicting with matching.
    //
    // Ordering rule: all setProperty() calls that must be visible to matchers
    // MUST happen BEFORE registerService() publishes this node.
    // ---------------------------------------------------------------------
    setProperty("MetalPluginName", "Navi3MetalPlugin");
    setProperty("MetalPluginClassName", "Navi3MetalDevice");
    setProperty("MetalPlugin", "Navi3MetalPlugin");
    setProperty("IOAcceleratorFamily", true);
    setProperty("IOAcceleratorClassName", "RDNA3Accelerator");

    registerService();  // line 536 in original: publish RDNA3Driver -> triggers RDNA3Accelerator matching
    return true;
}

static void UnmapGfxRing(RDNA3Driver::IVars* ivars)
{
    if (!ivars || !ivars->gfx_ring_gart || !ivars->gmc.ready) return;
    if (rdna3_gart_unmap(&ivars->core, &ivars->gmc, ivars->gfx_ring_gart, ivars->gfx_ring_gart_pages))
        LOG("GFX ring GART unmap failed");
    ivars->gfx_ring_gart = 0;
    ivars->gfx_ring_gart_pages = 0;
    ivars->gfx.ring_gpu = 0;
    ivars->gfx.wb_gpu = 0;
}

static void UnmapSdmaRing(RDNA3Driver::IVars* ivars)
{
    if (!ivars || !ivars->sdma_ring_gart || !ivars->gmc.ready) return;
    if (rdna3_gart_unmap(&ivars->core, &ivars->gmc, ivars->sdma_ring_gart, ivars->sdma_ring_gart_pages))
        LOG("SDMA ring GART unmap failed");
    ivars->sdma_ring_gart = 0;
    ivars->sdma_ring_gart_pages = 0;
    if (ivars->sdma.num_instances > 0) {
        ivars->sdma.ring[0].ring_gpu = 0;
        ivars->sdma.ring[0].wb_gpu = 0;
    }
}

static void MapSdmaRing(RDNA3Driver::IVars* ivars)
{
    if (!ivars || !ivars->gmc.ready || ivars->sdma.num_instances == 0) return;
    rdna3_sdma_ring_t* r = &ivars->sdma.ring[0];
    if (r->ring_slot == 0xFFFFFFFFu || r->ring_iova == 0) return;
    if (ivars->sdma_ring_gart) return;

    uint32_t npages = (r->ring_size + RDNA3_SDMA_WB_SIZE) >> 12;
    uint64_t* pages = (uint64_t*)IOMalloc(sizeof(uint64_t) * npages);
    if (!pages) return;
    for (uint32_t i = 0; i < npages; i++)
        pages[i] = r->ring_iova + (uint64_t)i * RDNA3_GPU_PAGE_SIZE;
    uint64_t gpu = 0;
    int rc = rdna3_gart_map(&ivars->core, &ivars->gmc, pages, npages, &gpu);
    IOFree(pages, sizeof(uint64_t) * npages);
    if (rc) {
        LOG("SDMA ring GART map failed: %d", rc);
        return;
    }
    ivars->sdma_ring_gart = gpu;
    ivars->sdma_ring_gart_pages = npages;
    r->ring_gpu = gpu;
    r->wb_gpu = gpu + r->ring_size;
}

static void MapGfxRing(RDNA3Driver::IVars* ivars)
{
    if (!ivars || !ivars->gmc.ready) return;
    rdna3_gfx_t* gfx = &ivars->gfx;
    if (gfx->ring_slot >= RDNA3_MAX_DMA || gfx->ring_iova == 0 || gfx->ring_size == 0) return;
    if (ivars->gfx_ring_gart) return;

    uint64_t total = (uint64_t)gfx->ring_size + RDNA3_GFX_WB_SIZE;
    uint32_t npages = (uint32_t)((total + RDNA3_GPU_PAGE_SIZE - 1) / RDNA3_GPU_PAGE_SIZE);
    uint64_t pages[(RDNA3_GFX_RING_SIZE + RDNA3_GFX_WB_SIZE) / RDNA3_GPU_PAGE_SIZE];
    if (npages > (uint32_t)(sizeof(pages) / sizeof(pages[0]))) {
        LOG("GFX ring too large to map");
        return;
    }
    for (uint32_t i = 0; i < npages; i++)
        pages[i] = gfx->ring_iova + (uint64_t)i * RDNA3_GPU_PAGE_SIZE;
    uint64_t gpu = 0;
    int rc = rdna3_gart_map(&ivars->core, &ivars->gmc, pages, npages, &gpu);
    if (rc) {
        LOG("GFX ring GART map failed: %d", rc);
        return;
    }
    ivars->gfx_ring_gart = gpu;
    ivars->gfx_ring_gart_pages = npages;
    gfx->ring_gpu = gpu;
    gfx->wb_gpu = gpu + gfx->ring_size;
}

// GART window for the RS64 CP firmware buffers (rdna3_gfx_mapper_t).
static int MapGfxFw(void* ctx, uint64_t iova, uint32_t npages, uint64_t* gpu)
{
    RDNA3Driver::IVars* iv = (RDNA3Driver::IVars*)ctx;
    if (!iv->gmc.ready) return RDNA3_E_NOTREADY;
    uint64_t* pages = (uint64_t*)IOMallocZero(sizeof(uint64_t) * (npages));
    if (!pages) return RDNA3_E_NOMEM;
    for (uint32_t i = 0; i < npages; i++)
        pages[i] = iova + (uint64_t)i * RDNA3_GPU_PAGE_SIZE;
    int rc = rdna3_gart_map(&iv->core, &iv->gmc, pages, npages, gpu);
    IOFree(pages, sizeof(uint64_t) * (npages));
    return rc;
}

static void UnmapGfxFw(void* ctx, uint64_t gpu, uint32_t npages)
{
    RDNA3Driver::IVars* iv = (RDNA3Driver::IVars*)ctx;
    if (iv->gmc.ready && rdna3_gart_unmap(&iv->core, &iv->gmc, gpu, npages))
        LOG("GFX firmware GART unmap failed");
}

// rdna3_gfx_probe() clears the structure, so this follows every probe.
static void SetGfxMapper(RDNA3Driver::IVars* ivars)
{
    ivars->gfx.mapper.ctx = ivars;
    ivars->gfx.mapper.map = MapGfxFw;
    ivars->gfx.mapper.unmap = UnmapGfxFw;
}

// Allocate GFX ring storage and bring up the interrupt handler.
void RDNA3Driver::InitRings()
{
    if (!ivars || ivars->stopping) return;

    bool gfxReady = false;
    bool sdmaReady = false;

    if (rdna3_gfx_probe(&ivars->core, &ivars->gfx) == RDNA3_OK) {
        SetGfxMapper(ivars);
        if (rdna3_gfx_init_ring(&ivars->core, &ivars->gfx, RDNA3_GFX_RING_SIZE) == RDNA3_OK) {
            ivars->gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
            MapGfxRing(ivars);
            (void)rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
            gfxReady = true;
        } else {
            LOG("GFX ring init failed");
        }
    } else {
        LOG("GFX probe failed; GFX ring not initialized");
    }

    if (rdna3_sdma_probe(&ivars->core, &ivars->sdma) == RDNA3_OK) {
        if (rdna3_sdma_ring_init(&ivars->core, &ivars->sdma, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK) {
            MapSdmaRing(ivars);
            (void)rdna3_sdma_emit_init(&ivars->sdma_emit, &ivars->core, &ivars->sdma, 0);
            /* Boot path: optional direct FW load (none here) + start + status/error checks.
             * Firmware may be PSP-loaded later; failure is non-fatal for driver bring-up. */
            int src = rdna3_sdma_boot(&ivars->core, &ivars->sdma, 0, nullptr, 0);
            if (src) LOG("SDMA0 boot/start skipped/failed: %d (firmware/hw bring-up may be required)", src);
            else LOG("SDMA0 ring started (status verified)");
            sdmaReady = true;
        } else {
            LOG("SDMA ring init failed");
        }
    } else {
        LOG("SDMA probe failed; SDMA ring not initialized");
    }

    /* IH is optional: without it rings stay polled. */
    (void)InitIH();
    (void)rdna3_mes_probe(&ivars->core, &ivars->mes);

    if (rdna3_ring_create_all(&ivars->core, RDNA3_RING_DEFAULT_SLOTS) != RDNA3_OK) {
        LOG("ring setup failed; rolling back ring/IH/GFX/SDMA bring-up");
        rdna3_ring_destroy_all(&ivars->core);
        StopIH();
        if (sdmaReady) {
            (void)rdna3_sdma_stop(&ivars->core, &ivars->sdma, 0);
            UnmapSdmaRing(ivars);
        }
        if (gfxReady) {
            (void)rdna3_gfx_stop(&ivars->core, &ivars->gfx);
            UnmapGfxRing(ivars);
        }
        ivars->ringsCreated = false;
        return;
    }
    ivars->ringsCreated = true;

    if (!ivars->ihReady) return;        // no interrupt vector: rings stay polled
    for (uint32_t i = 0; i < ivars->core.nrings; i++) {
        if (rdna3_ring_irq_attach(&ivars->core, i) == RDNA3_OK)
            LOG("ring %u attached to interrupt source", i);
    }
}

// Interrupt handler bring-up. Order matters: the MSI source is armed first, so that the vector
// the IH raises as soon as it is enabled cannot be lost; the ring is enabled last. Not fatal:
// without it the driver still works, rings are just not interrupt driven. Runs on the workloop.
bool RDNA3Driver::InitIH()
{
    if (!ivars || !ivars->workLoop) return false;
    if (ivars->ihReady) return true;
    if (ivars->ih.valid || ivars->irqSource) {
        /* Clean up a stale partial state before reinitializing. */
        StopIH();
    }

    // 1. Find an interrupt vector. Try indices 0..N and pick the first that can be attached.
    //    Optional property RDNA3IHInterruptIndex forces a specific index (HW verification).
    int index = -1;
    int forcedIndex = -1;
    OSNumber* forceProp = OSDynamicCast(OSNumber, ivars->pci->getProperty("RDNA3IHInterruptIndex"));
    if (forceProp) forcedIndex = (int)forceProp->unsigned32BitValue();
    const int first = (forcedIndex >= 0) ? forcedIndex : 0;
    const int last  = (forcedIndex >= 0) ? forcedIndex : (int)RDNA3_IH_MAX_MSI_INDEX - 1;
    for (int i = first; i <= last && i < (int)RDNA3_IH_MAX_MSI_INDEX; i++) {
        IOInterruptEventSource* test = IOInterruptEventSource::interruptEventSource(
            this,
            (IOInterruptEventSource::Action)&RDNA3Driver::InterruptOccurred,
            ivars->pci, i);
        if (test) {
            ivars->irqSource = test;
            index = i;
            break;
        }
    }
    if (index < 0 || !ivars->irqSource) {
        LOG("IH: no interrupt vector on this device; interrupts disabled");
        return false;
    }
    /* MSI/MSI-X verification is HW-dependent; we record the selected vector index.
     * Delivery is verified by IH selftest counters/timestamps after enable. */
    LOG("IH: selected interrupt index %d", index);

    // 2. Ring memory, dummy page, default handlers.
    // Doorbell RPTR mode: opt-in (RDNA3IHUseDoorbell=true). Falls back to MMIO when BAR2 is
    // not mapped/valid; core also verifies and records fallback.
    uint32_t doorbell0 = 0;
    uint32_t doorbell1 = 0;
    OSBoolean* dbProp = OSDynamicCast(OSBoolean, ivars->pci->getProperty("RDNA3IHUseDoorbell"));
    if (dbProp == kOSBooleanTrue) {
        OSNumber* db0 = OSDynamicCast(OSNumber, ivars->pci->getProperty("RDNA3IHDoorbellIndex"));
        OSNumber* db1 = OSDynamicCast(OSNumber, ivars->pci->getProperty("RDNA3IHRing1DoorbellIndex"));
        doorbell0 = db0 ? db0->unsigned32BitValue() : 8u;
        doorbell1 = db1 ? db1->unsigned32BitValue() : (doorbell0 ? doorbell0 + 1u : 0u);
    }
    int rc = rdna3_ih_init(&ivars->core, &ivars->ih, RDNA3_IH_RING_SIZE, doorbell0);
    if (rc) { LOG("IH: init failed: %d", rc); StopIH(); return false; }
    // Ring 1: retry page faults. Best-effort; failure is not fatal for ring 0.
    int rc1 = rdna3_ih_init_ring1(&ivars->core, &ivars->ih, RDNA3_IH_RING_SIZE, doorbell1);
    if (rc1) LOG("IH: ring1 init skipped: %d", rc1);
    rc = rdna3_ih_install_default_handlers(&ivars->ih);
    if (rc) { LOG("IH: handler setup failed: %d", rc); StopIH(); return false; }

    /* Bind MES so IH can drain MES logs asynchronously. */
    rdna3_ih_set_mes(&ivars->ih, &ivars->mes,
                     [](rdna3_core_t* c, void* mes) {
                         (void)rdna3_mes_irq_handle(c, (rdna3_mes_t*)mes);
                     });

    // 3. With the GMC up the PSP owns IH_CHICKEN (see rdna3_ih.h), so address the ring through
    //    the GART; without it fall back to the bus address.
    if (ivars->gmc.ready) {
        uint32_t npages = (uint32_t)(RDNA3_IH_TOTAL_SIZE(ivars->ih.ring_size) / RDNA3_GPU_PAGE_SIZE);
        uint64_t pages[(RDNA3_IH_RING_SIZE + RDNA3_IH_WB_SIZE) / RDNA3_GPU_PAGE_SIZE];
        uint64_t gpu = 0;
        if (npages <= sizeof(pages) / sizeof(pages[0])) {
            for (uint32_t i = 0; i < npages; i++)
                pages[i] = ivars->ih.ring_iova + (uint64_t)i * RDNA3_GPU_PAGE_SIZE;
            rc = rdna3_gart_map(&ivars->core, &ivars->gmc, pages, npages, &gpu);
        } else {
            rc = RDNA3_E_NOSPC;
        }
        if (rc) { LOG("IH: GART mapping failed: %d", rc); StopIH(); return false; }
        ivars->ih.ring_gpu = gpu;

        if (ivars->ih.ring1_valid) {
            uint32_t np1 = (uint32_t)(RDNA3_IH_TOTAL_SIZE(ivars->ih.ring1_size) / RDNA3_GPU_PAGE_SIZE);
            uint64_t gpu1 = 0;
            if (np1 <= sizeof(pages) / sizeof(pages[0])) {
                for (uint32_t i = 0; i < np1; i++)
                    pages[i] = ivars->ih.ring1_iova + (uint64_t)i * RDNA3_GPU_PAGE_SIZE;
                rc = rdna3_gart_map(&ivars->core, &ivars->gmc, pages, np1, &gpu1);
                if (rc == RDNA3_OK) ivars->ih.ring1_gpu = gpu1;
                else LOG("IH: ring1 GART mapping failed: %d (ring1 disabled)", rc);
            }
        }
    }

    // 4. Attach the interrupt source to the workloop.
    if (ivars->workLoop->addEventSource(ivars->irqSource) != kIOReturnSuccess) {
        LOG("IH: failed to add interrupt source to workloop");
        StopIH();
        return false;
    }
    ivars->irqSource->enable();

    // 5. Enable the ring and its interrupt.
    rc = rdna3_ih_enable(&ivars->core, &ivars->ih);
    if (rc) { LOG("IH: enable failed: %d", rc); StopIH(); return false; }
    ivars->ihReady = true;

    uint32_t cntl0 = 0, cntl1 = 0, st0 = 0, st1 = 0;
    (void)rdna3_ih_selftest(&ivars->core, &ivars->ih, &cntl0, &cntl1, &st0, &st1);
    LOG("IH: ring0 %u KB at %s 0x%llx (db=%u%s), ring1 %s %s (db=%u%s), irq=%d cntl0=0x%08x cntl1=0x%08x",
        ivars->ih.ring_size >> 10, ivars->ih.ring_gpu ? "GART" : "bus",
        rdna3_ih_ring_addr(&ivars->ih),
        ivars->ih.doorbell_index, ivars->ih.doorbell_use_mmio ? "/mmio-fallback" : "",
        (ivars->ih.ring1_valid && ivars->ih.ring1_enabled) ? "on" : "off",
        ivars->ih.ring1_gpu ? "GART" : "bus",
        ivars->ih.ring1_doorbell_index, ivars->ih.ring1_doorbell_use_mmio ? "/mmio-fallback" : "",
        index, cntl0, cntl1);
    return true;
}

// Tear the interrupt handler down: hardware first (no more vectors, no more MSI), then the
// interrupt source, then the GART mapping, then the memory. If the IH cannot be disabled the
// GPU may still write to the ring, so everything it can touch is left in place.
void RDNA3Driver::StopIH()
{
    if (!ivars) return;
    rdna3_ih_ring_t* ih = &ivars->ih;
    ivars->ihReady = false;                     // InterruptOccurred() ignores what is still queued

    const bool programmed = ih->valid && ih->programmed;
    bool disableFailed = false;
    if (programmed) {
        if (rdna3_ih_disable(&ivars->core, ih) != RDNA3_OK) {
            LOG("IH: could not disable the ring; keeping its memory mapped");
            disableFailed = true;
        } else {
            ih->programmed = 0;
            ih->ring1_programmed = 0;
        }
    }

    if (ivars->irqSource) {
        ivars->irqSource->disable();
        if (ivars->workLoop)
            ivars->workLoop->removeEventSource(ivars->irqSource);
        OSSafeReleaseNULL(ivars->irqSource);
    }

    /* If disable failed, do not unmap/free memory the GPU may still touch. */
    if (disableFailed) {
        ivars->ihMemoryLeaked = true;
        return;
    }

    if (ih->valid && ih->ring_gpu && ivars->gmc.ready) {
        uint32_t npages = (uint32_t)(RDNA3_IH_TOTAL_SIZE(ih->ring_size) / RDNA3_GPU_PAGE_SIZE);
        if (rdna3_gart_unmap(&ivars->core, &ivars->gmc, ih->ring_gpu, npages))
            LOG("IH: GART unmap failed");
    }
    if (ih->ring1_valid && ih->ring1_gpu && ivars->gmc.ready) {
        uint32_t np1 = (uint32_t)(RDNA3_IH_TOTAL_SIZE(ih->ring1_size) / RDNA3_GPU_PAGE_SIZE);
        if (rdna3_gart_unmap(&ivars->core, &ivars->gmc, ih->ring1_gpu, np1))
            LOG("IH: ring1 GART unmap failed");
    }
    ih->ring_gpu = 0;
    ih->ring1_gpu = 0;
    if (!ih->valid && !ih->ring1_valid) return;                     // read-only mode: the IH was never set up
    LOG("IH: %llu vectors, %llu unhandled, %llu overflows, %llu EOP, %llu CP faults, %llu page faults, %llu SDMA, %llu MES, %llu retry, %llu storms",
        ih->stats.entries, ih->stats.unhandled, ih->stats.overflows,
        ih->stats.cp_eop, ih->stats.cp_faults, ih->stats.vm_faults,
        ih->stats.sdma_irqs, ih->stats.mes_irqs, ih->stats.vm_fault_retries, ih->stats.storms);
    if (rdna3_ih_stop(&ivars->core, ih)) LOG("IH: stop failed; memory kept");
}

void RDNA3Driver::rdna3_notify_event(RDNA3Driver* self, uint8_t type, uint8_t source,
                                       uint64_t counter, uint64_t* last, bool coalesce)
{
    if (!self || !self->ivars || self->ivars->stopping) return;
    if (coalesce && *last == counter) {
        self->ivars->notifyDropped++;
        return;
    }
    /* Rate limiting during interrupt storms: suppress high-frequency event types
     * (EOP/SDMA/MES) while cooldown is active. Fault/overflow/reset/recovery/storm
     * events are still delivered (coalesced by counter) so diagnostics are not lost. */
    if (self->ivars->notifyCooldown > 0) {
        const bool floody = (type == RDNA3_EVT_EOP || type == RDNA3_EVT_SDMA_IRQ || type == RDNA3_EVT_MES_IRQ);
        if (floody) {
            self->ivars->notifyDropped++;
            /* Do not advance *last: deliver the next change after cooldown expires. */
            return;
        }
    }
    *last = counter;
    self->messageClients(kRDNA3MessageEvent, (void*)rdna3_event_pack(type, source, counter));
}

// MSI handler: drain the IH ring.
void RDNA3Driver::InterruptOccurred(OSObject* owner, IOInterruptEventSource* /*src*/, int /*count*/)
{
    auto* self = OSDynamicCast(RDNA3Driver, owner);
    if (!self || !self->ivars || self->ivars->stopping || self->ivars->recovering || !self->ivars->ihReady) return;

    const rdna3_ih_stats_t before = self->ivars->ih.stats;
    int n = 0;
    for (uint32_t i = 0; i < RDNA3_IH_MAX_DRAIN; i++) {
        n = rdna3_ih_process(&self->ivars->core, &self->ivars->ih);
        if (n != (int)RDNA3_IH_MAX_BATCH) break;    // fewer than a full batch: drained
    }
    if (n < 0) { LOG("IH: process failed: %d", n); return; }

    const rdna3_ih_stats_t& s = self->ivars->ih.stats;
    if (self->ivars->notifyCooldown > 0) self->ivars->notifyCooldown--;

    /* Storm/flood throttling: if we drained at the batch limit repeatedly, back off by
     * disabling the interrupt source briefly and rate-limiting floody notifications. */
    if (s.storms != before.storms && self->ivars->irqSource && !self->ivars->stopping) {
        self->ivars->irqSource->disable();
        /* Re-enable immediately after drain; hardware will re-signal if pending. */
        if (!self->ivars->stopping)
            self->ivars->irqSource->enable();
        self->ivars->notifyCooldown = 32; /* suppress floody EOP/SDMA/MES notifications */
        rdna3_notify_event(self, RDNA3_EVT_STORM, 0, s.storms, &self->ivars->notifyLastStorm, true);
        if (self->ivars->ihLogBudget) {
            self->ivars->ihLogBudget--;
            LOG("IH: interrupt storm throttled (%llu storms)", s.storms);
        }
    }

    /* EOP wakeup: notify user clients that work completed. Coalesced/rate-limited. */
    if (s.cp_eop != before.cp_eop && !self->ivars->stopping) {
        const bool suppress = (self->ivars->notifyCooldown > 0);
        if (!suppress) {
            /* Legacy compat message + generic event. */
            self->messageClients(kRDNA3MessageEop, (void*)(uintptr_t)s.cp_eop);
        } else {
            self->ivars->notifyDropped++;
        }
        rdna3_notify_event(self, RDNA3_EVT_EOP, 0, s.cp_eop, &self->ivars->notifyLastEop, true);
    }

    if (s.vm_faults != before.vm_faults) {
        rdna3_notify_event(self, RDNA3_EVT_VM_FAULT, s.last_vm_fault_hub, s.vm_faults,
                           &self->ivars->notifyLastVmFault, true);
        if (self->ivars->ihLogBudget) {
            self->ivars->ihLogBudget--;
            LOG("IH: %s page fault at 0x%llx (vmid %u, pasid %u) status=0x%08x%s, %llu so far",
                s.last_vm_fault_hub ? "mmhub" : "gfxhub", s.last_vm_fault_addr,
                s.last_vm_fault_vmid, s.last_vm_fault_pasid, s.last_vm_fault_status,
                (s.vm_fault_retries != before.vm_fault_retries) ? " retry" : "",
                s.vm_faults);
        }
    }
    if (s.cp_faults != before.cp_faults) {
        rdna3_notify_event(self, RDNA3_EVT_CP_FAULT, s.last_cp_fault_source, s.cp_faults,
                           &self->ivars->notifyLastCpFault, true);
        /* Source-specific recovery hook: CP fault marks GFX ring hung in core; request
         * targeted GFX reset path is deferred to explicit recovery/reset IOCTL. */
        if (self->ivars->ihLogBudget) {
            self->ivars->ihLogBudget--;
            LOG("IH: CP fault (source %u), %llu so far; graphics ring marked hung",
                s.last_cp_fault_source, s.cp_faults);
        }
    }
    if (s.sdma_irqs != before.sdma_irqs) {
        uint8_t inst = (s.last_sdma_client >= RDNA3_IH_CLIENT_SDMA0 && s.last_sdma_client <= RDNA3_IH_CLIENT_SDMA3)
            ? (uint8_t)(s.last_sdma_client - RDNA3_IH_CLIENT_SDMA0) : 0xFFu;
        rdna3_notify_event(self, RDNA3_EVT_SDMA_IRQ, inst, s.sdma_irqs,
                           &self->ivars->notifyLastSdma, true);
        /* Queue-specific recovery hook (best-effort, workloop context): record source.
         * Full per-queue reset/restart is performed via GPURecovery/reset paths. */
    }
    if (s.mes_irqs != before.mes_irqs) {
        rdna3_notify_event(self, RDNA3_EVT_MES_IRQ, s.last_mes_source, s.mes_irqs,
                           &self->ivars->notifyLastMes, true);
    }
    if (s.overflows != before.overflows) {
        rdna3_notify_event(self, RDNA3_EVT_OVERFLOW, 0, s.overflows, &self->ivars->notifyLastOverflow, true);
        if (self->ivars->ihLogBudget) {
            self->ivars->ihLogBudget--;
            LOG("IH: ring overflow, vectors were lost (%llu so far)", s.overflows);
        }
    }

    /* Publish dropped-notification count for polling clients. */
    if (self->ivars->notifyDropped)
        self->ivars->ih.stats.notify_dropped = self->ivars->notifyDropped;
}

// PSP status probe. Read-only: resolves MP0 from IP discovery and reads the mailbox/sign-of-life
// registers. Returns true when the secure OS is already running. Runs before registerService(),
// so it cannot race with user clients.
bool RDNA3Driver::InitPSP()
{
    int rc = rdna3_psp_probe(&ivars->core);
    if (rc) {
        LOG("PSP probe failed: %d%s", rc,
            (rc == RDNA3_E_NOENT) ? " (IP discovery did not find MP0)" : "");
        return false;
    }

    const RDNA3PSPInfo& p = ivars->core.psp_info;
    LOG("PSP: MP0 at 0x%x (dwords), C2PMSG_35=0x%08x, C2PMSG_81=0x%08x%s",
        p.mp0Base, p.bootloader, p.status,
        (p.flags & kRDNA3PSPFlagSosAlive) ? ", SOS alive" : ", SOS not loaded");
    if (p.flags & kRDNA3PSPFlagSosAlive)
        LOG("PSP: SOS firmware version 0x%08x", p.sosVersion);
    return (p.flags & kRDNA3PSPFlagSosAlive) != 0;
}

// Boot the PSP secure OS from a DMA slot filled by user space. The slot must hold the complete
// .bin file (card-specific PSP SOS blob) and be at least 2 MB so a 1 MB aligned window can be found.
// After a successful boot the GMC and SMU stages that start() deferred are run once.
kern_return_t RDNA3Driver::LoadFirmware(uint32_t slot, uint32_t size)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;

    int rc = rdna3_psp_load_slot(&ivars->core, slot, size);
    if (rc) {
        LOG("PSP firmware load failed: %d (slot %u, %u bytes)", rc, slot, size);
        return K(rc);
    }

    const RDNA3PSPInfo& p = ivars->core.psp_info;
    LOG("PSP: SOS booted from 0x%llx (%u bytes), version 0x%08x",
        p.fwMcAddr, p.fwSize, p.sosVersion);

    CompleteDeferredBringup();
    return kIOReturnSuccess;
}

// Preferred firmware path: the host fills a DMA slot with the complete .bin, the driver copies the
// validated SOS payload into VRAM through BAR0 at `vram_offset`, and boots from the matching MC
// address. Requires the read-only aperture probe done in start() to have succeeded.
kern_return_t RDNA3Driver::LoadFirmwareVram(uint32_t slot, uint32_t size, uint64_t vramOffset)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;

    /* Refresh the firmware-lit display surfaces before writing BAR0. These ranges
     * belong to VBIOS/GOP scanout and must not be overwritten by the PSP image.
     * Fail closed if DCN readback is unavailable: the caller cannot override it. */
    ivars->core.vram_reserved_count = 0;
    rdna3_dcn_info_t dcn = {};
    int dcnRc = rdna3_dcn_probe(&ivars->core, &dcn);
    if (dcnRc) return K(dcnRc);
    for (uint32_t i = 0; i < dcn.npipes && i < 4u; i++) {
        const rdna3_dcn_pipe_t& p = dcn.pipe[i];
        if (!p.hubp_active || !p.in_vram) continue;
        /* An active VRAM surface whose footprint cannot be computed fails closed. */
        uint64_t rows = p.v_active ? p.v_active : p.viewport_h;
        uint64_t bpp = p.bpp / 8u;
        if (!bpp || !rows || !p.pitch_pixels || (uint64_t)p.pitch_pixels > UINT64_MAX / bpp)
            return kIOReturnBadArgument;
        uint64_t row = (uint64_t)p.pitch_pixels * bpp;
        if (rows > UINT64_MAX / row) return kIOReturnBadArgument;
        uint64_t bytes = rows * row;
        if (p.vram_offset >= ivars->core.vram_visible ||
            bytes > ivars->core.vram_visible - p.vram_offset) continue; /* outside the BAR0 window */
        uint32_t n = ivars->core.vram_reserved_count++;
        ivars->core.vram_reserved[n].offset = p.vram_offset;
        ivars->core.vram_reserved[n].size = bytes;
    }

    int rc = rdna3_psp_load_vram(&ivars->core, slot, size, vramOffset);
    if (rc) {
        LOG("PSP VRAM firmware load failed: %d (slot %u, %u bytes, VRAM offset 0x%llx)",
            rc, slot, size, vramOffset);
        return K(rc);
    }

    const RDNA3PSPInfo& p = ivars->core.psp_info;
    LOG("PSP: SOS booted from VRAM 0x%llx (MC 0x%llx, %u bytes), version 0x%08x",
        vramOffset, p.fwMcAddr, p.fwSize, p.sosVersion);

    CompleteDeferredBringup();
    return kIOReturnSuccess;
}

bool RDNA3Driver::PSPLoadRequested()
{
    OSBoolean* b = OSDynamicCast(OSBoolean, getProperty("RDNA3PSPLoad"));
    return (b == kOSBooleanTrue);
}

// Creates the PSP KM ring and TMR on first use. Needs the GMC (buffers are GART mapped).
int RDNA3Driver::EnsurePSPRing()
{
    int rc = RDNA3_OK;
    if (!ivars->psp_ring.initialized) {
        ivars->psp_ring.mapper.ctx = ivars;
        ivars->psp_ring.mapper.map = MapGfxFw;
        ivars->psp_ring.mapper.unmap = UnmapGfxFw;
        rc = rdna3_psp_ring_init(&ivars->core, &ivars->psp_ring);
        if (rc) LOG("PSP ring init failed: %d", rc);
    }
    if (!rc) {
        rc = rdna3_psp_tmr_init(&ivars->core, &ivars->psp_ring);
        if (rc) LOG("PSP SETUP_TMR failed: %d (status 0x%x)", rc, ivars->core.psp_info.status);
    }
    return rc;
}

kern_return_t RDNA3Driver::LoadPSPFirmware(uint32_t slot, uint32_t size, uint32_t kind)
{
    if (!ivars->gmc.ready) return kIOReturnNotReady;

    int rc = EnsurePSPRing();
    if (!rc) {
        rc = kind == RDNA3_FW_IMU
                 ? rdna3_psp_load_imu(&ivars->core, &ivars->psp_ring, slot, size)
                 : rdna3_psp_load_rs64(&ivars->core, &ivars->psp_ring, (rdna3_fw_kind_t)kind, slot, size);
        if (rc) LOG("PSP LOAD_IP_FW failed: kind %u rc %d (status 0x%x)", kind, rc, ivars->core.psp_info.status);
        else LOG("PSP accepted firmware kind %u", kind);
    }
    return K(rc);
}

kern_return_t RDNA3Driver::LoadGCFirmware(uint32_t slot, uint32_t size, uint32_t kind)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (kind >= RDNA3_FW_KIND_COUNT) return kIOReturnBadArgument;
    if (ivars->pspOwnsFirmware) return kIOReturnExclusiveAccess;

    rdna3_fw_kind_t fwKind = (rdna3_fw_kind_t)kind;
    int rc;
    if (fwKind == RDNA3_FW_MES || fwKind == RDNA3_FW_MES_KIQ) {
        const uint32_t pipe = fwKind == RDNA3_FW_MES ? RDNA3_MES_PIPE_SCH : RDNA3_MES_PIPE_KIQ;
        /* Reloading a live scheduler: stop it first (this drops both staged images). */
        rc = 0;
        if (ivars->mes.booted || ivars->mes.running)
            rc = rdna3_mes_stop(&ivars->core, &ivars->mes);
        if (!rc) rc = rdna3_mes_load_fw(&ivars->core, &ivars->mes, pipe, slot, size);
        if (rc) {
            LOG("MES: staging pipe %u firmware failed: %d", pipe, rc);
        } else if (ivars->mes.fw[0].size && ivars->mes.fw[1].size) {
            /* Both images present, in either upload order: start. */
            int db = rdna3_nbio_doorbell_init(&ivars->core);
            if (db) LOG("MES: doorbell routing not programmed: %d", db);
            rdna3_gfx_mapper_t mapper = { ivars, MapGfxFw, UnmapGfxFw };
            rc = rdna3_mes_start(&ivars->core, &ivars->mes, &mapper);
            if (rc) LOG("MES: direct start failed: %d", rc);
            else LOG("MES: scheduler ready, version 0x%x", ivars->mes.sched_version);
        }
    } else if (PSPLoadRequested() &&
               (fwKind == RDNA3_FW_PFP || fwKind == RDNA3_FW_ME || fwKind == RDNA3_FW_MEC ||
                fwKind == RDNA3_FW_IMU)) {
        /* Experimental: hands the image to the PSP only. It does not advance the
         * direct-load stages of rdna3_gfx, so it cannot start the CP yet. */
        return LoadPSPFirmware(slot, size, kind);
    } else if (fwKind == RDNA3_FW_IMU) {
        rc = rdna3_gfx_load_imu(&ivars->core, &ivars->gfx, slot, size);
        if (rc) LOG("IMU load/start failed: %d", rc);
    } else {
        rc = rdna3_gfx_load_ucode(&ivars->core, &ivars->gfx,
                                  fwKind, slot, size);
        if (rc) {
            rdna3_gfx_status_t st = {};
            (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
            LOG("GFX: load failed (kind=%u stage=%u fail=%u err=%d) "
                "CP_STAT=0x%08x RB_ACTIVE=0x%08x GRBM_SOFT_RESET=0x%08x "
                "RLC_CNTL=0x%08x ME_CNTL=0x%08x MEC_CNTL=0x%08x",
                kind, (unsigned)st.stage, (unsigned)st.fail_stage, rc,
                st.cp_stat, st.rb_active, st.grbm_soft_reset,
                st.rlc_cntl, st.me_cntl, st.mec_cntl);
        } else {
            LOG("GFX: loaded kind=%u (stage=%u)", kind, (unsigned)ivars->gfx.stage);
        }
    }
    if (!rc && fwKind == RDNA3_FW_MEC) {
        ivars->gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
        MapGfxRing(ivars);
        (void)rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
        rc = rdna3_gfx_start(&ivars->core, &ivars->gfx);
        if (rc) {
            rdna3_gfx_status_t st = {};
            (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
            LOG("GFX: start failed (stage=%u fail=%u err=%d) "
                "CP_STAT=0x%08x RB_ACTIVE=0x%08x RB_CNTL=0x%08x GRBM_SOFT_RESET=0x%08x "
                "RLC_CNTL=0x%08x ME_CNTL=0x%08x MEC_CNTL=0x%08x",
                (unsigned)st.stage, (unsigned)st.fail_stage, rc,
                st.cp_stat, st.rb_active, st.rb_cntl, st.grbm_soft_reset,
                st.rlc_cntl, st.me_cntl, st.mec_cntl);
            /* Do not leave a half-started CP exposed as usable. */
            (void)rdna3_gfx_stop(&ivars->core, &ivars->gfx);
            UnmapGfxRing(ivars);
        } else {
            rdna3_gfx_status_t st = {};
            (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
            LOG("GFX: ring started (CP_STAT=0x%08x RB_ACTIVE=0x%08x RLC_CNTL=0x%08x ME_CNTL=0x%08x)",
                st.cp_stat, st.rb_active, st.rlc_cntl, st.me_cntl);
        }
    }
    return rc ? K(rc) : kIOReturnSuccess;
}

// IP discovery. Not fatal: without it the driver still loads, it just cannot look up register bases.
// Runs before registerService(), so no user client can touch MM_INDEX/MM_DATA concurrently.
void RDNA3Driver::DiscoverIPs()
{
    uint8_t* buf = (uint8_t*)IOMallocZero(RDNA3_DISCOVERY_BUF_SIZE);
    if (!buf) { LOG("IP discovery: out of memory"); return; }
    int rc = rdna3_discovery_load(&ivars->core, buf, RDNA3_DISCOVERY_BUF_SIZE);
    IOFree(buf, RDNA3_DISCOVERY_BUF_SIZE);
    if (rc) { LOG("IP discovery failed: %d", rc); return; }

    const RDNA3IPSummary& s = ivars->core.ip_info;
    LOG("IP discovery: %u MB VRAM, table at 0x%llx, binary v%u.%u, table v%u, %u die(s), %u IPs%s",
        s.vramSizeMB, s.tmrOffset, s.binVerMajor, s.binVerMinor, s.tableVersion, s.numDies, s.totalIPs,
        (s.flags & kRDNA3IPFlagTruncated) ? " (truncated)" : "");
    for (uint32_t i = 0; i < s.numIPs; i++) {
        const RDNA3IPEntry& e = ivars->core.ip[i];
        LOG("  %s(%u) #%u v%u.%u.%u base0=0x%x (%u base%s)", rdna3_ip_name(e.hwID), e.hwID, e.instance,
            e.major, e.minor, e.revision, e.numBase ? e.base[0] : 0, e.numBase, e.numBase == 1 ? "" : "s");
    }
}

// Bring-up mode is opt-in through the RDNA3Bringup boolean in the IOKit personality (Info.plist).
bool RDNA3Driver::BringupRequested()
{
    OSBoolean* b = OSDynamicCast(OSBoolean, getProperty("RDNA3Bringup"));
    return (b == kOSBooleanTrue);
}

// SMU v13 probe (read-only queries over the MP1 mailbox). Not fatal. Needs IP discovery, because the
// MP1 register base comes from it. Runs before registerService(), so it cannot race with user clients.
void RDNA3Driver::ProbeSMU()
{
    int rc = rdna3_smu_probe(&ivars->core);
    if (rc) { LOG("SMU probe failed: %d", rc); return; }

    const RDNA3SMUInfo& s = ivars->core.smu_info;
    LOG("SMU: MP1 v%u.%u.%u at 0x%x, firmware %u.%u.%u (program %u), driver IF 0x%x%s",
        s.mp1Major, s.mp1Minor, s.mp1Revision, s.mp1Base,
        RDNA3_SMU_VER_MAJOR(s.smuVersion), RDNA3_SMU_VER_MINOR(s.smuVersion), RDNA3_SMU_VER_DEBUG(s.smuVersion),
        RDNA3_SMU_VER_PROGRAM(s.smuVersion), s.driverIfVersion,
        (s.flags & kRDNA3SMUFlagTestOK) ? "" : " (TestMessage did not echo)");
    if (s.flags & kRDNA3SMUFlagFeaturesValid)
        LOG("SMU: running features 0x%016llx", s.enabledFeatures);
}

// GMC bring-up: apertures, GART and the VM contexts on both hubs. Not fatal. Writes hardware,
// so it only runs in bring-up mode; before registerService(), so nothing else touches the hubs.
void RDNA3Driver::InitGMC()
{
    if (!ivars || ivars->stopping || ivars->gmc.ready) return;
    int rc = rdna3_gmc_init(&ivars->core, &ivars->gmc, nullptr);
    if (rc) {
        LOG("GMC init failed: %d", rc);
        /* Ensure partially-initialized GMC is not treated as ready. */
        ivars->gmc.ready = 0;
        ivars->core.gart_aperture_valid = 0;
        return;
    }

    const RDNA3GMCInfo& i = ivars->gmc.info;
    ivars->core.gart_aperture_valid = 1;
    ivars->core.gart_start = i.gartStart;
    ivars->core.gart_end = i.gartEnd;
    LOG("GMC: VRAM 0x%llx-0x%llx (%llu MB CPU visible%s), GART 0x%llx-0x%llx",
        i.fbStart, i.fbEnd, i.visibleVramSize >> 20,
        (i.flags & kRDNA3GMCFlagLargeBAR) ? ", large BAR" : "", i.gartStart, i.gartEnd);
}

// ---------- DMUB firmware from the kext bundle ----------

namespace {
struct FwRequest {
    IOLock*  lock;
    uint8_t* data;
    uint32_t len;
    OSReturn result;
    bool     done;
};

void FwCallback(OSKextRequestTag, OSReturn result, const void* data, uint32_t len, void* context)
{
    FwRequest* r = static_cast<FwRequest*>(context);
    IOLockLock(r->lock);
    r->result = result;
    if (result == kOSReturnSuccess && data && len && len <= (4u << 20)) {
        r->data = static_cast<uint8_t*>(IOMalloc(len));
        if (r->data) { memcpy(r->data, data, len); r->len = len; }
    }
    r->done = true;
    IOLockWakeup(r->lock, r, true);
    IOLockUnlock(r->lock);
}

// Reads Contents/Resources/<name>. The caller IOFree()s *data. Waits at most 10 s.
bool RequestKextResource(const char* name, uint8_t** data, uint32_t* len)
{
    FwRequest r = {};
    r.lock = IOLockAlloc();
    if (!r.lock) return false;
    OSKextRequestTag tag = 0;
    if (OSKextRequestResource(OSKextGetCurrentIdentifier(), name, FwCallback, &r, &tag) == kOSReturnSuccess) {
        AbsoluteTime deadline;
        clock_interval_to_deadline(10, kSecondScale, &deadline);
        IOLockLock(r.lock);
        while (!r.done) {
            if (IOLockSleepDeadline(r.lock, &r, deadline, THREAD_UNINT) != THREAD_TIMED_OUT) continue;
            IOLockUnlock(r.lock);
            void* ctx = nullptr;
            bool cancelled = OSKextCancelRequest(tag, &ctx) == kOSReturnSuccess;
            IOLockLock(r.lock);
            if (cancelled) break;          // the callback will not run
            while (!r.done) IOLockSleep(r.lock, &r, THREAD_UNINT);
        }
        IOLockUnlock(r.lock);
    }
    IOLockFree(r.lock);
    *data = r.data;
    *len = r.len;
    return r.data != nullptr;
}
} // namespace

// Finishes bring-up after a user-space SOS upload when Start() deferred it because the
// VBIOS did not leave the secure OS running. Mirrors the SOS-alive sequence in Start():
// GMC, full PSP load (if requested), SMU, DMUB, then rings and engine start.
// Safe to call when Start() already completed these stages; each step is idempotent.
void RDNA3Driver::CompleteDeferredBringup()
{
    if (!ivars || ivars->stopping) return;
    if (!ivars->gmc.ready) InitGMC();
    if (!ivars->pspOwnsFirmware) LoadAllFirmware();
    if (!ivars->core.smu_valid) ProbeSMU();
    LoadDMUB();
    if (!ivars->ringsCreated) InitRings();
    StartFirmware();
}

// Gated by RDNA3Bringup + RDNA3PSPLoad + RDNA3PSPLoadAll. Images come from Contents/Resources.
// Not fatal. Loads firmware only: CP, MES, SDMA and VCN queues are not started.
void RDNA3Driver::LoadAllFirmware()
{
    if (getProperty("RDNA3PSPLoadAll") != kOSBooleanTrue || !PSPLoadRequested()) return;
    if (!ivars->gmc.ready) { LOG("FW: GMC not ready, not loading"); return; }

    static const struct { uint32_t hwid; const char* fmt; bool required; } files[] = {
        { RDNA3_HWID_MP0,   "psp_%u_%u_%u_sos.bin",   true  },
        { RDNA3_HWID_MP1,   "smu_%u_%u_%u.bin",       false },
        { RDNA3_HWID_SDMA0, "sdma_%u_%u_%u.bin",      true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_pfp.bin",    true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_me.bin",     true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_mec.bin",    true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_mes_2.bin",  true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_mes1.bin",   true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_imu.bin",    true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_rlc.bin",    true  },
        { RDNA3_HWID_VCN,   "vcn_%u_%u_%u.bin",       false },
    };
    rdna3_psp_fw_set_t set = {};
    rdna3_psp_image_t* img[] = { &set.sos, &set.smu, &set.sdma, &set.pfp, &set.me, &set.mec,
                                 &set.mes, &set.mes_kiq, &set.imu, &set.rlc, &set.vcn };
    uint8_t* buf[11] = {};
    uint32_t len[11] = {};
    bool complete = true;
    for (uint32_t i = 0; complete && i < 11; i++) {
        const RDNA3IPEntry* e = nullptr;
        char name[40] = "?";
        bool got = false;
        if (!rdna3_ip_find(&ivars->core, files[i].hwid, 0, &e)) {
            snprintf(name, sizeof(name), files[i].fmt, e->major, e->minor, e->revision);
            got = RequestKextResource(name, &buf[i], &len[i]);
        }
        if (got) { img[i]->data = buf[i]; img[i]->len = len[i]; }
        else if (files[i].required) { LOG("FW: missing %s", name); complete = false; }
        else LOG("FW: optional %s not loaded", name);
    }
    if (complete) {
        // Not EnsurePSPRing(): the TOC must set the TMR size before the TMR exists.
        ivars->psp_ring.mapper.ctx = ivars;
        ivars->psp_ring.mapper.map = MapGfxFw;
        ivars->psp_ring.mapper.unmap = UnmapGfxFw;
        uint32_t type = 0;
        const int info = rdna3_psp_boot_info(&set, &ivars->pspBoot);
        int rc = rdna3_psp_ring_init(&ivars->core, &ivars->psp_ring);
        if (!rc) rc = rdna3_psp_load_all(&ivars->core, &ivars->psp_ring, &set, &type);
        // After any attempt the direct loaders must not overwrite what the PSP owns.
        ivars->pspOwnsFirmware = true;
        if (rc) LOG("FW: full load failed %d (type %u, status 0x%x)", rc, type, ivars->core.psp_info.status);
        else LOG("FW: PSP loaded all firmware, RLC autoload complete");
        ivars->pspFwLoaded = !rc && !info;
    }
    for (uint32_t i = 0; i < 11; i++)
        if (buf[i]) IOFree(buf[i], len[i]);
}

// Runs after InitRings() when LoadAllFirmware() succeeded. Not fatal. SDMA0 is started by
// InitRings(); VCN has no driver yet.
void RDNA3Driver::StartFirmware()
{
    if (!ivars->pspFwLoaded) return;
    const rdna3_psp_boot_info_t& b = ivars->pspBoot;

    int rc = rdna3_nbio_doorbell_init(&ivars->core);
    if (rc) LOG("FW: doorbell routing not programmed: %d", rc);

    // amdgpu brings up MES before the graphics ring.
    rc = rdna3_mes_boot_psp(&ivars->core, &ivars->mes, b.mes_start, b.mes_kiq_start);
    if (!rc) {
        rdna3_gfx_mapper_t mapper = { ivars, MapGfxFw, UnmapGfxFw };
        rc = rdna3_mes_hw_init(&ivars->core, &ivars->mes, &mapper);
    }
    if (rc) LOG("FW: MES did not start: %d", rc);
    else LOG("FW: MES scheduler ready, version 0x%x", ivars->mes.sched_version);

    // SDMA0 was started by InitRings(); check that its firmware executes.
    if (ivars->ringsCreated && ivars->sdma.ring[0].enabled) {
        uint64_t sdmaFence = 0;
        rc = rdna3_sdma_smoke_copy(&ivars->core, &ivars->sdma, 0, 100, &sdmaFence);
        if (rc) LOG("FW: SDMA0 wrote no fence: %d", rc);
        else LOG("FW: SDMA0 running");
    }

    if (!ivars->ringsCreated) { LOG("FW: no rings, CP not started"); return; }
    rc = rdna3_gfx_adopt_psp(&ivars->core, &ivars->gfx, &b.pfp, &b.me, &b.mec);
    if (!rc) rc = rdna3_gfx_start(&ivars->core, &ivars->gfx);
    if (!rc) rc = rdna3_gfx_mec_start(&ivars->core, &ivars->gfx);
    if (rc) { LOG("FW: CP start failed: %d (stage %u)", rc, (unsigned)ivars->gfx.fail_stage); return; }

    // CP_RB_ACTIVE alone does not show that the CP executes: ask it to write a fence.
    uint64_t fence = 0;
    rc = rdna3_gfx_smoke_submit(&ivars->core, &ivars->gfx, &ivars->gfx_ring, 100, &fence);
    if (rc) LOG("FW: CP started but wrote no fence: %d", rc);
    else LOG("FW: CP running, fence %llu written by the GPU", (unsigned long long)fence);
}

// Gated by RDNA3Bringup + RDNA3DMUBLoad. Restarting DMCUB may drop the boot display.
// Not fatal. Runs before registerService().
void RDNA3Driver::LoadDMUB()
{
    if (getProperty("RDNA3DMUBLoad") != kOSBooleanTrue) return;
    if (ivars->dmubAttempted) return;
    if (!ivars->gmc.ready) { LOG("DMUB: GMC not ready, not loading"); return; }
    ivars->dmubAttempted = true;

    const RDNA3IPEntry* e = nullptr;
    if (rdna3_ip_find(&ivars->core, RDNA3_HWID_DMU, 0, &e) || e->major != 3 || e->minor != 2 || e->revision > 1) {
        LOG("DMUB: unsupported or missing DCN");
        return;
    }
    char name[32];
    snprintf(name, sizeof(name), "dcn_3_2_%u_dmcub.bin", e->revision);
    uint8_t* fw = nullptr;
    uint32_t len = 0;
    if (!RequestKextResource(name, &fw, &len)) {
        LOG("DMUB: resource %s not available in the kext bundle", name);
        return;
    }
    // With RDNA3PSPLoad the PSP must accept the image; there is no backdoor fallback.
    const bool psp = PSPLoadRequested();
    if (psp) {
        int prc = EnsurePSPRing();
        if (!prc) prc = rdna3_psp_load_dmub(&ivars->core, &ivars->psp_ring, fw, len);
        if (prc) {
            LOG("DMUB: PSP load failed %d (status 0x%x), DMCUB not started", prc, ivars->core.psp_info.status);
            IOFree(fw, len);
            return;
        }
        LOG("DMUB: PSP accepted firmware");
    }
    int rc = RDNA3_E_NOSPC;
    uint64_t off = 16ull << 20;
    // NOSPC is returned before anything is written, so try the next slot.
    for (; off + RDNA3_DCN_DMUB_VRAM_SPAN <= ivars->core.vram_visible; off += RDNA3_DCN_DMUB_VRAM_SPAN) {
        rc = (psp ? rdna3_dcn_dmub_start_psp : rdna3_dcn_dmub_load)(
                 &ivars->core, fw, len, off, &ivars->dmub, RDNA3_DCN_BRINGUP_DMUB);
        if (rc != RDNA3_E_NOSPC) break;
    }
    IOFree(fw, len);
    // After a timeout the DMCUB may still be running from this range: keep it reserved.
    if ((rc == RDNA3_OK || rc == RDNA3_E_TIMEDOUT) && ivars->core.vram_layout)
        (void)rdna3_vram_layout_add(ivars->core.vram_layout, off, RDNA3_DCN_DMUB_VRAM_SPAN,
                                    RDNA3_VRAM_REGION_USER_RESERVED, 0);
    if (rc) LOG("DMUB: load failed %d", rc);
    else LOG("DMUB: running, VRAM 0x%llx", off);
}

IOReturn RDNA3Driver::setPowerState(unsigned long powerStateOrdinal, IOService* /*whatDevice*/)
{
    if (!ivars) return IOPMAckImplied;

    if (powerStateOrdinal == 0) {
        DriverLock(ivars);
        if (ivars->started && !ivars->stopping && !ivars->suspended) {
            ivars->suspended = true;
            if (ivars->coreReady) {
                (void)rdna3_mes_stop(&ivars->core, &ivars->mes);
                ivars->mes.running = 0; ivars->mes.booted = 0;
                ivars->mes.kiq_booted = 0;
                (void)rdna3_gfx_stop(&ivars->core, &ivars->gfx);
                if (ivars->sdma.num_instances > 0)
                    (void)rdna3_sdma_stop(&ivars->core, &ivars->sdma, 0);
            }
            StopIH();
            ivars->dmub.ready = 0;
            LOG("PM: suspended (engines halted, IH stopped; FW/CP reload required on wake)");
        }
        DriverUnlock(ivars);
        return IOPMAckImplied;
    }

    DriverLock(ivars);
    if (ivars->started && !ivars->stopping && ivars->suspended) {
        ivars->suspended = false;
        /* Re-arm IH after wake. Engines/firmware are not restarted automatically. */
        if (ivars->ringsCreated && !ivars->ihMemoryLeaked) {
            (void)InitIH();
            if (ivars->ihReady) {
                for (uint32_t i = 0; i < ivars->core.nrings; i++)
                    (void)rdna3_ring_irq_attach(&ivars->core, i);
            }
        }
        LOG("PM: resumed (IH rearmed; CP/MES/SDMA firmware reload may be required)");
    }
    DriverUnlock(ivars);
    return IOPMAckImplied;
}

void RDNA3Driver::stop(IOService* provider)
{
    if (!ivars) {
        IOService::stop(provider);
        return;
    }
    if (ivars->stopping) {
        IOService::stop(provider);
        return;
    }

    ivars->stopping = true;
    ivars->started = false;
    DriverLock(ivars);

    /* Teardown is best-effort: a failed engine halt must not leave the driver half-stopped
     * (the system unloads the kext and releases its memory regardless). */
    if (ivars->coreReady) {
        int mesRc = rdna3_mes_stop(&ivars->core, &ivars->mes);
        if (mesRc) LOG("MES stop failed during teardown: %d", mesRc);

        int gfxRc = rdna3_gfx_stop(&ivars->core, &ivars->gfx);
        if (gfxRc) LOG("GFX stop failed during teardown: %d", gfxRc);

        if (ivars->sdma.num_instances > 0) {
            int sRc = rdna3_sdma_stop(&ivars->core, &ivars->sdma, 0);
            if (sRc) LOG("SDMA stop failed during teardown: %d", sRc);
        }
        for (uint32_t i = 1; i < ivars->sdma.num_instances && i < RDNA3_SDMA_MAX_INSTANCES; i++) {
            int sRc = rdna3_sdma_stop(&ivars->core, &ivars->sdma, i);
            if (sRc) LOG("SDMA%u stop failed during teardown: %d", i, sRc);
        }
    }

    StopIH();

    /* The PSP ring and its buffers are GART mapped: destroy before the GMC. */
    if (ivars->coreReady) (void)rdna3_psp_ring_destroy(&ivars->core, &ivars->psp_ring);

    /* Unmap ring GART windows while GMC tables are still valid. */
    UnmapGfxRing(ivars);            // CP is halted before its GART mapping is removed
    UnmapSdmaRing(ivars);

    if (ivars->coreReady) {
        if (ivars->gmc.ready) {
            int rc = rdna3_gmc_fini(&ivars->core, &ivars->gmc);
            if (rc) LOG("GMC teardown failed: %d", rc);
        }
        ivars->core.gart_aperture_valid = 0;
        ivars->core.gart_start = 0;
        ivars->core.gart_end = 0;

        if (ivars->ihMemoryLeaked) {
            /* IH disable failed: GPU may still DMA into IH ring memory. Destroy rings but
             * leak IH DMA slots to avoid freeing memory the hardware can still touch. */
            LOG("IH memory was kept after failed disable; leaking IH DMA slots during teardown");
            rdna3_ring_destroy_all(&ivars->core);
            for (uint32_t i = 0; i < RDNA3_MAX_DMA; i++) {
                if (!ivars->core.dma[i].used) continue;
                if (i == ivars->ih.ring_slot || i == ivars->ih.dummy_slot || i == ivars->ih.ring1_slot)
                    continue;
                ivars->core.dma[i].pins = 0;
                (void)rdna3_dma_free(&ivars->core, i);
            }
        } else {
            rdna3_core_shutdown(&ivars->core);
        }
        ivars->coreReady = false;
    }

    /* Invalidate stale engine state. */
    ivars->gmc.ready = 0;
    ivars->gfx.ring_slot = 0xFFFFFFFFu;
    ivars->gfx.ring_gpu = 0;
    ivars->gfx.wb_gpu = 0;
    ivars->gfx_ring_gart = 0;
    ivars->gfx_ring_gart_pages = 0;
    ivars->gfx_ring.core = nullptr;
    ivars->gfx_ring.gfx = nullptr;
    ivars->sdma_emit.core = nullptr;
    ivars->sdma_emit.sdma = nullptr;
    for (uint32_t i = 0; i < RDNA3_SDMA_MAX_INSTANCES; i++) {
        ivars->sdma.ring[i].ring_gpu = 0;
        ivars->sdma.ring[i].wb_gpu = 0;
        ivars->sdma.ring[i].enabled = 0;
    }
    ivars->sdma_ring_gart = 0;
    ivars->sdma_ring_gart_pages = 0;
    ivars->mes.ready = 0;
    ivars->mes.running = 0;
    ivars->mes.booted = 0;
    ivars->mes.kiq_booted = 0;

    ivars->ringsCreated = false;
    ivars->recovering = false;
    ivars->ihLogBudget = RDNA3_IH_LOG_BUDGET;

    if (ivars->pci) {
        for (int i = 0; i < 6; i++) {
            if (ivars->barMap[i]) { ivars->barMap[i]->release(); ivars->barMap[i] = nullptr; }
        }
        if (ivars->opened) { ivars->pci->close(this); ivars->opened = false; }
        OSSafeReleaseNULL(ivars->pci);
    }
    OSSafeReleaseNULL(ivars->workLoop);
    DriverUnlock(ivars);
    PMstop();
    IOService::stop(provider);
}

IOReturn RDNA3Driver::newUserClient(task_t owningTask, void* securityID, UInt32 type,
                                    OSDictionary* properties, IOUserClient** handler)
{
    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;
    if (!DriverReady(ivars)) return kIOReturnNotReady;

    IOUserClient* client = nullptr;
    if (type == N48N_UC_TYPE)
        client = OSTypeAlloc(RDNA3NativeClient);
    else
        client = OSTypeAlloc(RDNA3UserClient);
    if (!client) return kIOReturnNoMemory;

    if (!client->initWithTask(owningTask, securityID, type, properties)) {
        client->release();
        return kIOReturnBadArgument;
    }
    if (!client->attach(this)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        return kIOReturnError;
    }
    *handler = client;
    return kIOReturnSuccess;
}
// ---------- LOCALONLY API for RDNA3UserClient ----------
kern_return_t RDNA3Driver::GetInfo(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    *(RDNA3Info*)out = ivars->core.info;
    return kIOReturnSuccess;
}
kern_return_t RDNA3Driver::ReadReg(uint32_t o, uint32_t* v)
{
    if (!DriverReady(ivars) || !v) return kIOReturnNotReady;
    return K(rdna3_reg_read(&ivars->core, o, v));
}
kern_return_t RDNA3Driver::AllocDMA(uint64_t size, uint32_t* slot, uint64_t* iova)
{
    if (!DriverReady(ivars) || !slot || !iova) return kIOReturnNotReady;
    return K(rdna3_dma_alloc(&ivars->core, size, slot, iova));
}
kern_return_t RDNA3Driver::FreeDMA(uint32_t slot)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    return K(rdna3_dma_free(&ivars->core, slot));
}

// RADV's client. The submission ring is wired when GFX bring-up has a mapped ring;
// emit() refuses while CP is not enabled, so firmware can be loaded after open.
kern_return_t RDNA3Driver::OpenNative(void* server)
{
    if (!DriverReady(ivars) || !server) return kIOReturnNotReady;
    if (!ivars->gmc.ready) return kIOReturnNotReady;
    if (ivars->gfx.ring_slot != 0xFFFFFFFFu)
        (void)rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
    rdna3_n48n_ring_t ring = {};
    ring.ctx = &ivars->gfx_ring;
    ring.emit = rdna3_gfx_ring_emit;
    int rc = rdna3_n48n_open((rdna3_n48n_t*)server, &ivars->core, &ivars->gmc, &ring);
    if (rc) return K(rc);
    if (ivars->sdma.num_instances > 0 && ivars->sdma.ring[0].ring_slot != 0xFFFFFFFFu) {
        (void)rdna3_sdma_emit_init(&ivars->sdma_emit, &ivars->core, &ivars->sdma, 0);
        rdna3_n48n_ring_t sdma = {};
        sdma.ctx = &ivars->sdma_emit;
        sdma.emit = rdna3_sdma_ring_emit;
        (void)rdna3_n48n_set_queue((rdna3_n48n_t*)server, N48N_HW_IP_SDMA, 0, 0, &sdma);
    }
    return K(RDNA3_OK);
}

kern_return_t RDNA3Driver::CopyNativeMemory(void* dmaHandle, IOMemoryDescriptor** mem)
{
    if (!DriverReady(ivars) || !dmaHandle || !mem) return kIOReturnNotReady;
    IOBufferMemoryDescriptor* m = ((DmaObj*)dmaHandle)->mem;
    if (!m) return kIOReturnNotReady;
    m->retain();
    *mem = m;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::CopyDMAMemory(uint32_t slot, IOMemoryDescriptor** mem)
{
    if (!DriverReady(ivars) || !mem) return kIOReturnNotReady;
    void* op = nullptr;
    int rc = rdna3_dma_get(&ivars->core, slot, &op);
    if (rc) return K(rc);
    if (!op) return kIOReturnNotReady;
    IOBufferMemoryDescriptor* m = ((DmaObj*)op)->mem;
    if (!m) return kIOReturnNotReady;
    m->retain();
    *mem = m;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetIPSummary(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    if (!ivars->core.ip_valid) return kIOReturnNotReady;
    *(RDNA3IPSummary*)out = ivars->core.ip_info;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetIPEntry(uint32_t index, void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    const RDNA3IPEntry* e = nullptr;
    int rc = rdna3_ip_get(&ivars->core, index, &e);
    if (rc) return K(rc);
    *(RDNA3IPEntry*)out = *e;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetSMUInfo(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    if (!ivars->core.smu_valid) return kIOReturnNotReady;
    *(RDNA3SMUInfo*)out = ivars->core.smu_info;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetGMCInfo(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    if (!ivars->gmc.ready) return kIOReturnNotReady;
    *(RDNA3GMCInfo*)out = ivars->gmc.info;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetPSPInfo(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    if (!ivars->core.psp_valid) return kIOReturnNotReady;
    *(RDNA3PSPInfo*)out = ivars->core.psp_info;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetRingInfo(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    RDNA3RingSummary sum = {};
    for (uint32_t i = 0; i < ivars->core.nrings && sum.count < RDNA3_MAX_RINGS; i++) {
        RDNA3Ring r;
        if (rdna3_ring_get(&ivars->core, i, &r) != RDNA3_OK) continue;
        sum.rings[sum.count++] = r;
    }
    *(RDNA3RingSummary*)out = sum;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::AllocRing(uint32_t nslots, uint32_t* index)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!index || nslots == 0 || nslots > 0xFFFF) return kIOReturnBadArgument;
    return K(rdna3_ring_create(&ivars->core, -1, nslots, index));
}

kern_return_t RDNA3Driver::FreeRing(uint32_t index)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    rdna3_ring_destroy(&ivars->core, index);
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::BindRingVmid(uint32_t index, uint32_t vmid)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    /* VMID isolation: only kernel VMID 0 or a registered GMC VMID (1..7) may be bound. */
    if (ivars->gmc.ready) {
        if (vmid != 0) {
            if (vmid < RDNA3_VMID_FIRST || vmid >= RDNA3_VMID_FIRST + RDNA3_VMID_COUNT)
                return kIOReturnBadArgument;
            const rdna3_vm_t* vm = &ivars->gmc.vm[vmid - RDNA3_VMID_FIRST];
            if (!vm->used || !vm->tables[0].cpu) return kIOReturnBadArgument;
        }
    } else if (vmid > 15u) {
        return kIOReturnBadArgument;
    }
    int rc = rdna3_ring_bind_vmid(&ivars->core, index, vmid);
    return rc ? K(rc) : kIOReturnSuccess;
}

// Submit PM4 dwords held in a DMA slot to a ring: enqueues {slot, dwordCount}, advances the
// write pointer and rings the doorbell (a hardware write, so bring-up mode only).
// kIOReturnNotReady if the ring has no VMID bound yet.
kern_return_t RDNA3Driver::Submit(uint32_t ringIndex, uint32_t slot, uint32_t dwordCount)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_ring_submit(&ivars->core, ringIndex, slot, dwordCount);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetRingHead(uint32_t ringIndex, uint32_t* wptr)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!wptr) return kIOReturnBadArgument;
    int rc = rdna3_ring_head(&ivars->core, ringIndex, wptr);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesMapQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                       uint32_t doorbell, uint64_t mqd,
                                       uint64_t wptr, uint64_t pt, uint32_t vmid,
                                       uint64_t owner)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (owner == 0) return kIOReturnBadArgument;
    rdna3_mes_queue_t q = {};
    q.queue_type = (rdna3_mes_queue_type_t)type;
    q.pipe_id = pipe;
    q.queue_id = queue;
    q.doorbell_index = doorbell;
    q.mqd_iova = mqd;
    q.wptr_iova = wptr;
    q.page_table_iova = pt;
    q.vmid = vmid;
    q.pasid = (uint32_t)owner;
    int rc = rdna3_mes_queue_map(&ivars->core, &ivars->mes, &ivars->gmc, &q, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesRemoveQueue(uint32_t type, uint32_t pipe, uint32_t queue, uint64_t owner)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (owner == 0) return kIOReturnBadArgument;
    int rc = rdna3_mes_queue_unmap(&ivars->core, &ivars->mes,
                                   (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    if (!rc)
        (void)rdna3_mes_queue_destroy(&ivars->core, &ivars->mes,
                                      (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesCreateQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                          uint32_t vmid, uint64_t owner)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_mes_queue_create(&ivars->mes, (rdna3_mes_queue_type_t)type,
                                    pipe, queue, vmid, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesDestroyQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                           uint64_t owner)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_mes_queue_destroy(&ivars->core, &ivars->mes,
                                     (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesSuspendQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                           uint64_t owner)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_mes_queue_suspend(&ivars->core, &ivars->mes,
                                     (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesResumeQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                          uint64_t owner)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_mes_queue_resume(&ivars->core, &ivars->mes,
                                    (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesRemoveQueuesForOwner(uint64_t owner)
{
    if (!ivars || owner == 0) return kIOReturnBadArgument;
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    int rc = rdna3_mes_remove_queues_for_owner(&ivars->core, &ivars->mes, owner);
    if (rc == RDNA3_E_NOENT) return kIOReturnSuccess;
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetDCNInfo(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    rdna3_dcn_info_t info;
    int rc = rdna3_dcn_probe(&ivars->core, &info);
    if (rc) return K(rc);
    RDNA3DCNInfo shared = {};
    shared.major = info.major;
    shared.minor = info.minor;
    shared.revision = info.revision;
    shared.npipes = info.npipes;
    shared.activePipes = info.active_pipes;
    shared.base = info.base;
    for (uint32_t i = 0; i < sizeof(shared.pipe) / sizeof(shared.pipe[0]); i++) {
        const rdna3_dcn_pipe_t& p = info.pipe[i];
        RDNA3DCNPipe& o = shared.pipe[i];
        o.pipe = p.pipe;
        o.otgEnabled = p.otg_enabled;
        o.hubpActive = p.hubp_active;
        o.bpp = p.bpp;
        o.pixelFormat = p.pixel_format;
        o.hTotal = p.h_total; o.vTotal = p.v_total;
        o.hActive = p.h_active; o.vActive = p.v_active;
        o.pitchPixels = p.pitch_pixels;
        o.viewportW = p.viewport_w; o.viewportH = p.viewport_h;
        o.surfaceMc = p.surface_mc;
        o.vramOffset = p.vram_offset;
        o.inVram = p.in_vram;
        o.cpuVisible = p.cpu_visible;
        o.swMode = p.sw_mode;
        o.pipeAligned = p.pipe_aligned;
        o.numPipes = p.num_pipes;
        o.pipeInterleave = p.pipe_interleave;
        o.dccEnable = p.dcc_enable;
        o.dccIndBlk = p.dcc_ind_blk;
        o._padLayout = 0;
        o.metaSurfaceMc = p.meta_surface_mc;
    }
    *(RDNA3DCNInfo*)out = shared;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNSetScanout(uint32_t pipe, uint64_t mcAddr)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (pipe >= RDNA3_DCN_MAX_PIPES) return kIOReturnBadArgument;
    /* If the target lies in GART, require every page of the full current
     * scanout footprint to be mapped; mere aperture membership is insufficient. */
    if (ivars->core.gart_aperture_valid && mcAddr >= ivars->core.gart_start &&
        mcAddr <= ivars->core.gart_end) {
        rdna3_dcn_info_t info = {};
        int prc = rdna3_dcn_probe(&ivars->core, &info);
        if (prc) return K(prc);
        const rdna3_dcn_pipe_t& p = info.pipe[pipe];
        uint64_t rows = p.v_active ? p.v_active : p.viewport_h;
        uint64_t bpp = p.bpp / 8u;
        if (!p.hubp_active || !rows || !p.pitch_pixels || !bpp ||
            (uint64_t)p.pitch_pixels > UINT64_MAX / bpp) return kIOReturnBadArgument;
        uint64_t row = (uint64_t)p.pitch_pixels * bpp;
        if (rows > UINT64_MAX / row) return kIOReturnBadArgument;
        int grc = rdna3_gart_validate_range(&ivars->gmc, mcAddr, row * rows);
        if (grc) return K(grc);
    }
    int rc = rdna3_dcn_set_scanout(&ivars->core, pipe, mcAddr, nullptr);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNPageFlip(uint32_t pipe, uint64_t mcAddr, uint32_t waitVblank, void* out)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (pipe >= RDNA3_DCN_MAX_PIPES || !out) return kIOReturnBadArgument;
    rdna3_dcn_flip_status_t st = {};
    int rc = rdna3_dcn_page_flip(&ivars->core, pipe, mcAddr, waitVblank, &st);
    if (rc) return K(rc);
    RDNA3DCNFlipStatus shared = {};
    shared.pipe = st.pipe; shared.pending = st.pending; shared.locked = st.locked;
    shared.currentMc = st.current_mc; shared.requestedMc = st.requested_mc; shared.flipCount = st.flip_count;
    *(RDNA3DCNFlipStatus*)out = shared;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNGetFlipStatus(uint32_t pipe, void* out)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!out || pipe >= RDNA3_DCN_MAX_PIPES) return kIOReturnBadArgument;
    rdna3_dcn_flip_status_t st = {};
    int rc = rdna3_dcn_get_flip_status(&ivars->core, pipe, &st);
    if (rc) return K(rc);
    RDNA3DCNFlipStatus shared = {};
    shared.pipe = st.pipe; shared.pending = st.pending; shared.locked = st.locked;
    shared.currentMc = st.current_mc; shared.requestedMc = st.requested_mc; shared.flipCount = st.flip_count;
    *(RDNA3DCNFlipStatus*)out = shared;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNGetVblank(uint32_t pipe, void* out)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!out || pipe >= RDNA3_DCN_MAX_PIPES) return kIOReturnBadArgument;
    rdna3_dcn_vblank_t v = {};
    int rc = rdna3_dcn_get_vblank(&ivars->core, pipe, &v);
    if (rc) return K(rc);
    RDNA3DCNVblank shared = {};
    shared.pipe = v.pipe; shared.inVblank = v.in_vblank; shared.inActive = v.in_active;
    shared.vUpdatePending = v.v_update_pending; shared.vCount = v.v_count; shared.hCount = v.h_count;
    shared.vblankCount = v.vblank_count;
    *(RDNA3DCNVblank*)out = shared;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNWaitVblank(uint32_t pipe, uint32_t timeoutMs, void* out)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!out || pipe >= RDNA3_DCN_MAX_PIPES) return kIOReturnBadArgument;
    rdna3_dcn_vblank_t v = {};
    int rc = rdna3_dcn_wait_vblank(&ivars->core, pipe, timeoutMs, &v);
    RDNA3DCNVblank shared = {};
    shared.pipe = v.pipe; shared.inVblank = v.in_vblank; shared.inActive = v.in_active;
    shared.vUpdatePending = v.v_update_pending; shared.vCount = v.v_count; shared.hCount = v.h_count;
    shared.vblankCount = v.vblank_count;
    *(RDNA3DCNVblank*)out = shared;
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNSetMode(const void* in, void* outInfo)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (!in || !outInfo) return kIOReturnBadArgument;
    const RDNA3DCNModeSet& m = *(const RDNA3DCNModeSet*)in;
    rdna3_dcn_timing_t tm = {};
    tm.h_active = m.hActive; tm.v_active = m.vActive;
    tm.h_total = m.hTotal; tm.v_total = m.vTotal;
    tm.h_sync_start = m.hSyncStart; tm.h_sync_end = m.hSyncEnd;
    tm.v_sync_start = m.vSyncStart; tm.v_sync_end = m.vSyncEnd;
    tm.pixel_format = m.pixelFormat; tm.pitch_pixels = m.pitchPixels;
    rdna3_dcn_pipe_t p = {};
    int rc = rdna3_dcn_set_mode(&ivars->core, m.pipe, &tm, m.mcAddr, m.flags, &p);
    if (rc) return K(rc);
    /* Return refreshed full DCN info for convenience. */
    return GetDCNInfo(outInfo);
}

kern_return_t RDNA3Driver::DCNDisablePipe(uint32_t pipe, uint32_t flags)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_dcn_disable_pipe(&ivars->core, pipe, flags);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNHpdRead(uint32_t hpd, void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    rdna3_dcn_hpd_t h = {};
    int rc = rdna3_dcn_hpd_read(&ivars->core, hpd, &h);
    if (rc) return K(rc);
    RDNA3DCNHpd shared = {};
    shared.hpd = h.hpd; shared.connected = h.connected; shared.rxInt = h.rx_int; shared.enabled = h.enabled;
    shared.rawStatus = h.raw_status; shared.rawControl = h.raw_control;
    *(RDNA3DCNHpd*)out = shared;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNListOutputs(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    rdna3_dcn_outputs_t o = {};
    int rc = rdna3_dcn_list_outputs(&ivars->core, &o);
    if (rc) return K(rc);
    RDNA3DCNOutputs shared = {};
    shared.count = o.count;
    for (uint8_t i = 0; i < o.count && i < RDNA3_DCN_MAX_OUTPUTS; i++) {
        shared.out[i].id = o.out[i].id;
        shared.out[i].type = o.out[i].type;
        shared.out[i].auxInst = o.out[i].aux_inst;
        shared.out[i].hpdInst = o.out[i].hpd_inst;
        shared.out[i].pipe = o.out[i].pipe;
        shared.out[i].connected = o.out[i].connected;
    }
    *(RDNA3DCNOutputs*)out = shared;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNReadEdid(uint32_t auxInst, void* out128)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (!out128) return kIOReturnBadArgument;
    int rc = rdna3_dcn_edid_read(&ivars->core, auxInst, (uint8_t*)out128, RDNA3_DCN_BRINGUP_LINK);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetIHStats(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    if (!ivars->ih.valid) return kIOReturnNotReady;
    const rdna3_ih_stats_t& s = ivars->ih.stats;
    RDNA3IHStats shared = {};
    shared.batches = s.batches;
    shared.entries = s.entries;
    shared.unhandled = s.unhandled;
    shared.overflows = s.overflows;
    shared.cpEop = s.cp_eop;
    shared.cpFaults = s.cp_faults;
    shared.vmFaults = s.vm_faults;
    shared.lastVmFaultAddr = s.last_vm_fault_addr;
    shared.lastVmFaultPasid = s.last_vm_fault_pasid;
    shared.lastVmFaultVmid = s.last_vm_fault_vmid;
    shared.lastVmFaultHub = s.last_vm_fault_hub;
    shared.lastCpFaultSource = s.last_cp_fault_source;
    shared.sdmaIrqs = s.sdma_irqs;
    shared.mesIrqs = s.mes_irqs;
    shared.vmFaultRetries = s.vm_fault_retries;
    shared.storms = s.storms;
    shared.lastVmFaultStatus = s.last_vm_fault_status;
    shared.notifyDropped = s.notify_dropped ? s.notify_dropped : ivars->notifyDropped;
    shared.ring1Entries = s.ring1_entries;
    shared.ring1Overflows = s.ring1_overflows;
    shared.lastGfxhubFaultStatus = s.last_gfxhub_fault_status;
    shared.lastMmhubFaultStatus = s.last_mmhub_fault_status;
    shared.doorbellMode = s.doorbell_mode;
    shared.doorbellFallback = s.doorbell_fallback;
    shared.ring1DoorbellMode = s.ring1_doorbell_mode;
    shared.ring1DoorbellFallback = s.ring1_doorbell_fallback;
    shared.retryCamPending = s.retry_cam_pending;
    shared.retryCamServiced = s.retry_cam_serviced;
    shared.lastTimestamp = s.last_timestamp;
    *(RDNA3IHStats*)out = shared;
    return kIOReturnSuccess;
}

static void DumpEngineState(RDNA3Driver::IVars* ivars, const char* why);

kern_return_t RDNA3Driver::GfxSmoke(uint32_t timeoutMs, uint64_t* fenceOut)
{
    if (!fenceOut) return kIOReturnBadArgument;
    *fenceOut = 0;
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;

    /* Ensure ring backend is bound to current gfx state. */
    (void)rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);

    uint32_t timeout = timeoutMs ? timeoutMs : 2000u;
    uint64_t fence = 0;
    int rc = rdna3_gfx_smoke_submit(&ivars->core, &ivars->gfx, &ivars->gfx_ring, timeout, &fence);
    if (rc) {
        rdna3_gfx_status_t st = {};
        (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
        LOG("GFX smoke failed: rc=%d stage=%u fail=%u cp_stat=0x%x rb_active=0x%x rb_cntl=0x%x",
            rc, (unsigned)st.stage, (unsigned)st.fail_stage, st.cp_stat, st.rb_active, st.rb_cntl);
        DumpEngineState(ivars, "gfx.smoke.fail");
        return K(rc);
    }
    *fenceOut = fence;
    LOG("GFX smoke OK: fence=%llu", (unsigned long long)fence);
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetGfxStatus(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    rdna3_gfx_status_t st = {};
    (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
    RDNA3GfxStatus gs = {};
    gs.stage = (uint32_t)st.stage; gs.failStage = (uint32_t)st.fail_stage; gs.error = st.error;
    gs.cpStat = st.cp_stat; gs.rbActive = st.rb_active; gs.grbmSoftReset = st.grbm_soft_reset;
    gs.rlcCntl = st.rlc_cntl; gs.meCntl = st.me_cntl; gs.mecCntl = st.mec_cntl; gs.rbCntl = st.rb_cntl;
    gs.gfxEnabled = ivars->gfx.gfx_enabled; gs.rlcLoaded = ivars->gfx.rlc_loaded; gs.pfpLoaded = ivars->gfx.pfp_loaded;
    gs.meLoaded = ivars->gfx.me_loaded; gs.mecLoaded = ivars->gfx.mec_loaded; gs.ringSize = ivars->gfx.ring_size;
    gs.ringGpu = rdna3_gfx_ring_addr(&ivars->gfx); gs.wbGpu = rdna3_gfx_wb_addr(&ivars->gfx);
    *(RDNA3GfxStatus*)out = gs;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GfxReset()
{
    if (!BringupRequested()) return kIOReturnUnsupported;
    return GPUReset();
}

kern_return_t RDNA3Driver::SdmaSmoke(uint32_t instance, uint32_t timeoutMs, uint64_t* fenceOut)
{
    if (!fenceOut) return kIOReturnBadArgument;
    *fenceOut = 0;
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (ivars->sdma.num_instances == 0 || instance >= ivars->sdma.num_instances) return kIOReturnNotFound;
    uint32_t timeout = timeoutMs ? timeoutMs : 2000u;
    uint64_t fence = 0;
    int rc = rdna3_sdma_smoke_copy(&ivars->core, &ivars->sdma, instance, timeout, &fence);
    if (rc) {
        if (rc == RDNA3_E_TIMEDOUT || rc == RDNA3_E_IO) { (void)rdna3_sdma_recover(&ivars->core, &ivars->sdma, instance); }
        return K(rc);
    }
    *fenceOut = fence;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetMesStatus(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    RDNA3MesStatus ms = {};
    ms.ready = ivars->mes.ready; ms.booted = ivars->mes.booted; ms.running = ivars->mes.running; ms.hwResourcesSet = ivars->mes.hw_resources_set;
    ms.kiqReady = (ivars->mes.fw[RDNA3_MES_PIPE_KIQ].size != 0); ms.kiqBooted = ivars->mes.kiq_booted; ms.kiqRunning = ivars->mes.running;
    (void)rdna3_mes_queue_count(&ivars->mes, &ms.queueCount);
    ms.ucodeVersion = ivars->mes.fw[RDNA3_MES_PIPE_SCH].version; ms.dataVersion = ivars->mes.fw[RDNA3_MES_PIPE_SCH].data_version;
    ms.ringSize = ivars->mes.mes_ring_size; ms.ringIova = ivars->mes.mes_ring_iova; ms.wptr = ivars->mes.mes_wptr; ms.nextFence = ivars->mes.next_fence;
    ms.hwResources1Set = ivars->mes.hw_resources_1_set; ms.schedulingConfigSet = ivars->mes.scheduling_config_set;
    ms.logEnabled = ivars->mes.log_enabled; ms.logSize = ivars->mes.log_size;
    ms.kiqHwResourcesSet = 0; /* the KIQ takes PM4 only */ ms.schqInitialized = ivars->mes.schq_initialized;
    *(RDNA3MesStatus*)out = ms;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetSdmaStatus(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    RDNA3SdmaStatus st = {};
    st.numInstances = ivars->sdma.num_instances;
    st.error = ivars->sdma.last_error;
    for (uint32_t i = 0; i < ivars->sdma.num_instances && i < 2; i++) {
        st.enabled[i] = ivars->sdma.ring[i].enabled;
        st.ringSize[i] = ivars->sdma.ring[i].ring_size;
        st.ringGpu[i] = rdna3_sdma_ring_addr(&ivars->sdma, i);
        st.wbGpu[i] = rdna3_sdma_wb_addr(&ivars->sdma, i);
        st.wptr[i] = ivars->sdma.ring[i].wptr;
    }
    rdna3_sdma_status_t hw = {};
    if (rdna3_sdma_get_status(&ivars->core, &ivars->sdma, &hw) == RDNA3_OK) {
        for (uint32_t i = 0; i < hw.num_instances && i < 2; i++) {
            st.statusReg[i] = hw.status[i];
            st.rbCntl[i] = hw.rb_cntl[i];
            st.f32Cntl[i] = hw.f32_cntl[i];
        }
    }
    *(RDNA3SdmaStatus*)out = st;
    return kIOReturnSuccess;
}

// Engine reset of the GFX/CP block using GRBM_SOFT_RESET (same path as rdna3_gfx_soft_reset).
// This is a last-resort CP/GFX reset, not a full PSP/GMC reset; CP firmware must be reloaded.
kern_return_t RDNA3Driver::GPUReset()
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (!ivars->gfx.gc_base) {
        int prc = rdna3_gfx_probe(&ivars->core, &ivars->gfx);
        if (prc) return K(prc);
        SetGfxMapper(ivars);
    }
    int rc = rdna3_gfx_soft_reset(&ivars->core, &ivars->gfx);
    if (rc) {
        rdna3_gfx_status_t st = {};
        (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
        LOG("GFX: soft reset failed (err=%d) CP_STAT=0x%08x RB_ACTIVE=0x%08x GRBM_SOFT_RESET=0x%08x",
            rc, st.cp_stat, st.rb_active, st.grbm_soft_reset);
        messageClients(kRDNA3MessageEvent,
                       (void*)rdna3_event_pack(RDNA3_EVT_RESET, 1u, (uint64_t)ivars->ih.stats.cp_faults + 1));
        return K(rc);
    }
    LOG("GFX: soft reset complete (GRBM_SOFT_RESET=0x%08x)", ivars->gfx.last_grbm_soft_reset);
    messageClients(kRDNA3MessageEvent,
                   (void*)rdna3_event_pack(RDNA3_EVT_RESET, 0u, (uint64_t)ivars->ih.stats.cp_faults + 1));
    return kIOReturnSuccess;
}

// Source-specific recovery (best-effort). kind: 1=CP/GFX, 2=SDMA, 3=MES.
// Selects the faulting source, stops/resets only that path, and notifies interested clients.
kern_return_t RDNA3Driver::RecoverSource(uint32_t kind, uint32_t instance)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (ivars->recovering) return kIOReturnBusy;
    switch (kind) {
    case 1: {
        /* CP/GFX fault: targeted GFX soft reset only (no SDMA/MES/GMC reset). */
        LOG("RECOVERY: CP/GFX source recovery requested");
        kern_return_t r = GPUReset();
        messageClients(kRDNA3MessageEvent,
                       (void*)rdna3_event_pack(RDNA3_EVT_RECOVERY, r == kIOReturnSuccess ? 0u : 1u,
                                               (uint64_t)RDNA3_EVT_CP_FAULT));
        return r;
    }
    case 2: {
        /* SDMA instance reset/restart (engine-scoped). */
        if (instance >= RDNA3_SDMA_MAX_INSTANCES) return kIOReturnBadArgument;
        if (ivars->sdma.num_instances <= instance) return kIOReturnNotReady;
        LOG("RECOVERY: SDMA%u source recovery requested", instance);
        int rc = rdna3_sdma_soft_reset(&ivars->core, &ivars->sdma, instance);
        if (rc) LOG("SDMA%u: soft reset failed during source recovery: %d", instance, rc);
        rc = rdna3_sdma_start(&ivars->core, &ivars->sdma, instance);
        if (rc) {
            LOG("SDMA%u: restart failed during source recovery: %d", instance, rc);
            messageClients(kRDNA3MessageEvent,
                           (void*)rdna3_event_pack(RDNA3_EVT_RECOVERY, 2u, (uint64_t)instance + 1));
            return K(rc);
        }
        LOG("SDMA%u: source-specific recovery complete", instance);
        messageClients(kRDNA3MessageEvent,
                       (void*)rdna3_event_pack(RDNA3_EVT_RECOVERY, 0u, (uint64_t)instance + 1));
        return kIOReturnSuccess;
    }
    case 3: {
        /* MES: targeted stop/reset of MES scheduler path only (no GFX/SDMA/GMC reset). */
        LOG("RECOVERY: MES source recovery requested (instance=%u)", instance);
        int rc = rdna3_mes_stop(&ivars->core, &ivars->mes);
        if (rc) LOG("MES: stop failed during source recovery: %d", rc);
        ivars->mes.running = 0;
        ivars->mes.booted = 0;
        ivars->mes.kiq_booted = 0;
        ivars->mes.hw_resources_set = 0;
        ivars->mes.hw_resources_1_set = 0;
        ivars->mes.schq_initialized = 0;
        int restartRc = RDNA3_OK;
        if (ivars->pspFwLoaded) {
            const rdna3_psp_boot_info_t& b = ivars->pspBoot;
            restartRc = rdna3_mes_boot_psp(&ivars->core, &ivars->mes, b.mes_start, b.mes_kiq_start);
            if (!restartRc) {
                rdna3_gfx_mapper_t mapper = { ivars, MapGfxFw, UnmapGfxFw };
                restartRc = rdna3_mes_hw_init(&ivars->core, &ivars->mes, &mapper);
            }
            if (restartRc) LOG("MES: restart failed during source recovery: %d", restartRc);
            else LOG("MES: source-specific recovery complete (restarted)");
        } else {
            LOG("MES: stopped; PSP firmware not loaded so restart requires firmware reload");
        }
        uint8_t src = (restartRc == RDNA3_OK) ? 0u : 3u;
        messageClients(kRDNA3MessageEvent,
                       (void*)rdna3_event_pack(RDNA3_EVT_RECOVERY, src,
                                               (uint64_t)RDNA3_EVT_MES_IRQ));
        return restartRc ? K(restartRc) : kIOReturnSuccess;
    }
    default:
        return kIOReturnBadArgument;
    }
}

static void DumpEngineState(RDNA3Driver::IVars* ivars, const char* why)
{
    if (!ivars || !ivars->coreReady) return;
    rdna3_gfx_status_t st = {};
    (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
    LOG("DIAG(%s): CP_STAT=0x%08x RB_ACTIVE=0x%08x RB_CNTL=0x%08x GRBM_SOFT_RESET=0x%08x RLC_CNTL=0x%08x ME_CNTL=0x%08x MEC_CNTL=0x%08x",
        why ? why : "?", st.cp_stat, st.rb_active, st.rb_cntl, st.grbm_soft_reset, st.rlc_cntl, st.me_cntl, st.mec_cntl);
    if (ivars->ih.valid) {
        const rdna3_ih_stats_t& s = ivars->ih.stats;
        LOG("DIAG(%s): IH storms=%llu faults=%llu vm=%llu ovf=%llu eop=%llu last_vm=0x%llx vmid=%u pasid=%u hub=%u last_cp_src=%u",
            why ? why : "?", s.storms, s.cp_faults, s.vm_faults, s.overflows, s.cp_eop,
            s.last_vm_fault_addr, s.last_vm_fault_vmid, s.last_vm_fault_pasid, s.last_vm_fault_hub, s.last_cp_fault_source);
    }
}

// GPU recovery: after a reset the GMC and the rings must be rebuilt.
kern_return_t RDNA3Driver::GPURecovery()
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (ivars->recovering) return kIOReturnBusy;
    if (ivars->ihMemoryLeaked) return kIOReturnNotPermitted;

    ivars->recovering = true;
    DumpEngineState(ivars, "recovery.begin");

    /* Best-effort halt: keep going to reach a consistent quiesced state. */
    int firstErr = RDNA3_OK;
    int mesRc = rdna3_mes_stop(&ivars->core, &ivars->mes);
    if (mesRc) {
        LOG("MES stop failed during recovery: %d", mesRc);
        if (!firstErr) firstErr = mesRc;
    }
    /* MES state is not rebuilt here; user space must reload MES firmware. */
    ivars->mes.running = 0;
    ivars->mes.booted = 0;
    ivars->mes.kiq_booted = 0;
    int gfxRc = rdna3_gfx_stop(&ivars->core, &ivars->gfx);
    if (gfxRc) {
        LOG("GFX stop failed during recovery: %d", gfxRc);
        if (!firstErr) firstErr = gfxRc;
    }
    /* Best-effort hard reset of hung CP/GFX block before rebuilding rings. */
    if (!ivars->gfx.gc_base) (void)rdna3_gfx_probe(&ivars->core, &ivars->gfx);
    if (ivars->gfx.gc_base) {
        SetGfxMapper(ivars);
        int rst = rdna3_gfx_soft_reset(&ivars->core, &ivars->gfx);
        if (rst) LOG("GFX soft reset during recovery failed: %d", rst);
    }
    if (ivars->sdma.num_instances > 0) {
        int sRc = rdna3_sdma_stop(&ivars->core, &ivars->sdma, 0);
        if (sRc) LOG("SDMA stop failed during recovery: %d", sRc);
        (void)rdna3_sdma_soft_reset(&ivars->core, &ivars->sdma, 0);
    }

    StopIH();
    UnmapGfxRing(ivars);
    UnmapSdmaRing(ivars);

    /* Drop stale ring objects before rebuilding. core_shutdown is not used here because
     * the core/GMC may remain valid; destroy rings explicitly. */
    if (ivars->ringsCreated) {
        rdna3_ring_destroy_all(&ivars->core);
        ivars->ringsCreated = false;
    }

    /* Rebuild GMC only if it is not ready. If fini previously failed, keep memory as-is. */
    if (!ivars->gmc.ready) {
        int rc = rdna3_gmc_init(&ivars->core, &ivars->gmc, nullptr);
        if (rc) {
            LOG("GMC init failed during recovery: %d", rc);
            ivars->recovering = false;
            return K(rc);
        }
        ivars->core.gart_aperture_valid = 1;
        ivars->core.gart_start = ivars->gmc.info.gartStart;
        ivars->core.gart_end = ivars->gmc.info.gartEnd;
    }

    /* Recreate GFX ring (best-effort; firmware must be reloaded by user space). */
    if (rdna3_gfx_probe(&ivars->core, &ivars->gfx) == RDNA3_OK) {
        SetGfxMapper(ivars);
        if (rdna3_gfx_init_ring(&ivars->core, &ivars->gfx, RDNA3_GFX_RING_SIZE) == RDNA3_OK) {
            ivars->gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
            MapGfxRing(ivars);
            (void)rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
        } else {
            LOG("GFX ring reinit failed during recovery");
            if (!firstErr) firstErr = RDNA3_E_IO;
        }
    } else {
        LOG("GFX probe failed during recovery");
        if (!firstErr) firstErr = RDNA3_E_IO;
    }

    /* Recreate SDMA ring (best-effort). */
    if (rdna3_sdma_probe(&ivars->core, &ivars->sdma) == RDNA3_OK) {
        if (rdna3_sdma_ring_init(&ivars->core, &ivars->sdma, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK) {
            MapSdmaRing(ivars);
            (void)rdna3_sdma_emit_init(&ivars->sdma_emit, &ivars->core, &ivars->sdma, 0);
            int src = rdna3_sdma_start(&ivars->core, &ivars->sdma, 0);
            if (src) LOG("SDMA0 restart skipped/failed during recovery: %d", src);
        } else {
            LOG("SDMA ring reinit failed during recovery");
        }
    } else {
        LOG("SDMA probe failed during recovery");
    }

    int ringRc = rdna3_ring_create_all(&ivars->core, RDNA3_RING_DEFAULT_SLOTS);
    if (ringRc != RDNA3_OK) {
        LOG("ring recreate failed during recovery: %d", ringRc);
        ivars->recovering = false;
        return K(ringRc);
    }
    ivars->ringsCreated = true;

    ivars->ihLogBudget = RDNA3_IH_LOG_BUDGET;
    if (InitIH()) {                                   /* optional: rings stay polled without it */
        for (uint32_t i = 0; i < ivars->core.nrings; i++)
            rdna3_ring_irq_attach(&ivars->core, i);
    }

    /* Reload firmware and restart engines after reset (PSP path). */
    if (!firstErr && ivars->pspFwLoaded) {
        const rdna3_psp_boot_info_t& b = ivars->pspBoot;
        int rc = rdna3_nbio_doorbell_init(&ivars->core);
        if (rc) { LOG("RECOVERY: doorbell init failed: %d", rc); firstErr = rc; }

        if (!firstErr) {
            rc = rdna3_mes_boot_psp(&ivars->core, &ivars->mes, b.mes_start, b.mes_kiq_start);
            if (!rc) {
                rdna3_gfx_mapper_t mapper = { ivars, MapGfxFw, UnmapGfxFw };
                rc = rdna3_mes_hw_init(&ivars->core, &ivars->mes, &mapper);
            }
            if (rc) { LOG("RECOVERY: MES restart failed: %d", rc); firstErr = rc; }
            else LOG("RECOVERY: MES restarted, version 0x%x", ivars->mes.sched_version);
        }

        if (!firstErr && ivars->gfx.ring_slot < RDNA3_MAX_DMA) {
            rc = rdna3_gfx_adopt_psp(&ivars->core, &ivars->gfx, &b.pfp, &b.me, &b.mec);
            if (!rc) rc = rdna3_gfx_start(&ivars->core, &ivars->gfx);
            if (!rc) rc = rdna3_gfx_mec_start(&ivars->core, &ivars->gfx);
            if (rc) { LOG("RECOVERY: GFX/MEC restart failed: %d (stage %u)", rc, (unsigned)ivars->gfx.fail_stage); firstErr = rc; }
            else LOG("RECOVERY: GFX/MEC restarted");
        } else if (!firstErr) {
            LOG("RECOVERY: GFX ring not ready after rebuild");
            firstErr = RDNA3_E_NOTREADY;
        }

        /* MES queues were dropped by stop/reset; clients must remap. */
        if (!firstErr) {
            /* no-op: state is clean */
        }
    } else if (!firstErr && !ivars->pspFwLoaded) {
        /* Direct-load path: firmware must be reloaded by user space. */
        LOG("RECOVERY: direct-load firmware not auto-reloaded (reload required)");
    }

    DumpEngineState(ivars, firstErr ? "recovery.end.error" : "recovery.end.ok");
    ivars->recovering = false;
    {
        uint8_t src = firstErr ? 1u : 0u;
        messageClients(kRDNA3MessageEvent,
                       (void*)rdna3_event_pack(RDNA3_EVT_RECOVERY, src,
                                               (uint64_t)(ivars->ih.stats.batches + 1)));
    }
    if (firstErr) return K(firstErr);
    return kIOReturnSuccess;
}






kern_return_t RDNA3Driver::WaitFenceSlot(uint32_t slot, uint32_t offsetBytes, uint32_t want, uint32_t timeoutMs)
{
    if (!ivars || !ivars->coreReady) return kIOReturnNotReady;
    void* opaque = nullptr;
    if (rdna3_dma_get(&ivars->core, slot, &opaque) != RDNA3_OK) return kIOReturnBadArgument;
    if (!ivars->core.hal.dma_cpu) return kIOReturnUnsupported;
    uint8_t* cpu = (uint8_t*)ivars->core.hal.dma_cpu(ivars->core.hal.ctx, opaque);
    if (!cpu) return kIOReturnBadArgument;
    volatile uint32_t* p = (volatile uint32_t*)(cpu + (offsetBytes & ~3u));
    uint32_t loops = (timeoutMs == 0) ? 1 : timeoutMs;
    for (uint32_t i = 0; i < loops; i++) {
        if (*p == want) return kIOReturnSuccess;
        IOSleep(1);
    }
    return (*p == want) ? kIOReturnSuccess : kIOReturnTimeout;
}

kern_return_t RDNA3Driver::SignalFenceSlot(uint32_t slot, uint32_t offsetBytes, uint32_t value)
{
    if (!ivars || !ivars->coreReady) return kIOReturnNotReady;
    void* opaque = nullptr;
    if (rdna3_dma_get(&ivars->core, slot, &opaque) != RDNA3_OK) return kIOReturnBadArgument;
    if (!ivars->core.hal.dma_cpu) return kIOReturnUnsupported;
    uint8_t* cpu = (uint8_t*)ivars->core.hal.dma_cpu(ivars->core.hal.ctx, opaque);
    if (!cpu) return kIOReturnBadArgument;
    volatile uint32_t* p = (volatile uint32_t*)(cpu + (offsetBytes & ~3u));
    *p = value;
    return kIOReturnSuccess;
}
