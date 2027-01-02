#ifndef RDNA3DRIVER_INTERNAL_H
#define RDNA3DRIVER_INTERNAL_H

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
#include "RDNA3Power.h"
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
#include "rdna3_vcn.h"
#include "rdna3_rt.h"
#include "rdna3_audio.h"
#include <libkern/OSKextLib.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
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
    bool          irqAttached;
    const char*   bootStage; // string literal, never a caller-owned buffer
    uint32_t      bootSequence;
    int           bootError;
    IOLock*       lock;                     // serializes driver state / userclient calls
    bool          opened;
    bool          hardwareEnabled;          // validated IP catalog and explicit bring-up
    bool          enabledMemory;
    bool          enabledMaster;
    bool          started;                  // start() completed and service is live
    bool          stopping;                 // stop() in progress; reject new work
    bool          recovering;               // recovery/reset in progress
    RDNA3Power    power;
    bool          clientsExposed;
    bool          acceleratorPublished;
    bool          vcnFirmware;
    bool          enginesReady;
    bool          cleanupFailed;
    bool          sdmaVerified;
    uint32_t      resumeMask;
    bool          pmInitialized;             // PMinit() succeeded; PMstop() must mirror it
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
    rdna3_vcn_t*  vcn;                     // optional VCN encode/decode
    rdna3_rt_device_t* rt;                 // optional RT/Mesh/Tile
    rdna3_azalia_t* azalia;                // optional AZALIA (HD Audio)
    rdna3_acp_t* acp;                      // optional ACP (Audio Co-Processor)
    rdna3_dcn_dmub_t dmub;                  // ready only after LoadDMUB()
    rdna3_psp_ring_t psp_ring;              // KM ring + TMR, created on first PSP load
    bool          pspOwnsFirmware;          // LoadAllFirmware() ran: no direct loads
    bool          pspFwLoaded;              // ...and succeeded: pspBoot is valid
    bool          dmubAttempted;            // LoadDMUB() ran once for this load
    rdna3_psp_boot_info_t pspBoot;
    uint32_t      bringupFlags;             // RDNA3_DCN_BRINGUP_* flags from personality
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

static inline bool PciCommandReady(IOPCIDevice* pci, bool requireMaster)
{
    const uint16_t command = pci->configRead16(kIOPCIConfigCommand);
    const uint16_t mask = requireMaster ? 6u : 2u;
    return command != 0xffff && (command & mask) == mask;
}

static inline IOMemoryMap* BarMap(RDNA3Driver::IVars* iv, uint8_t bar)
{
    if (!iv || !iv->opened || !iv->pci || bar >= 6) return nullptr;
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
    if (!v || !map || !map->getVirtualAddress() ||
        !rdna3_mmio_range_valid(map->getLength(), o, 4)) return RDNA3_E_IO;
    volatile uint32_t* base = (volatile uint32_t*)(uintptr_t)map->getVirtualAddress();
    *v = base[o / 4];
    return 0;
}
static int hMmioWrite32(void* c, uint8_t bar, uint32_t o, uint32_t v)
{
    auto* iv = (RDNA3Driver::IVars*)c;
    IOMemoryMap* map = BarMap(iv, bar);
    if (!map || !map->getVirtualAddress() ||
        !rdna3_mmio_range_valid(map->getLength(), o, 4)) return RDNA3_E_IO;
    volatile uint32_t* base = (volatile uint32_t*)(uintptr_t)map->getVirtualAddress();
    base[o / 4] = v;
    OSSynchronizeIO();
    return 0;
}
static int hMmioWrite64(void* c, uint8_t bar, uint32_t o, uint64_t v)
{
    auto* iv = (RDNA3Driver::IVars*)c;
    IOMemoryMap* map = BarMap(iv, bar);
    if (!map || !map->getVirtualAddress() ||
        !rdna3_mmio_range_valid(map->getLength(), o, 8)) return RDNA3_E_IO;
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

    // A base aligned to the new size does not prove that the PCI bridge
    // assigned that window. Require the host descriptor before committing.
    IODeviceMemory* window = iv->pci->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!window || window->getLength() != size) return RDNA3_E_NOSPC;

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
    if (!opaque || !iova) return RDNA3_E_INVAL;
    *opaque = nullptr;
    *iova = 0;
    constexpr uint64_t dmaLimit = 1ULL << 48;
    if (!size || size >= dmaLimit) return RDNA3_E_INVAL;
    auto* iv = (RDNA3Driver::IVars*)c;
    if (!iv || !iv->opened || !iv->hardwareEnabled) return RDNA3_E_NOTREADY;
    IOBufferMemoryDescriptor* buf = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous | kIOMemoryKernelUserShared,
        size, 4096);
    if (!buf) return RDNA3_E_NOMEM;
    buf->setLength(size);
    void* cpu = buf->getBytesNoCopy();
    if (!cpu || buf->getLength() != size) {
        buf->release();
        return RDNA3_E_NOMEM;
    }
    memset(cpu, 0, (size_t)size);

    IODMACommand* cmd = IODMACommand::withSpecification(
        kIODMACommandOutputHost64, 48, 0x000FFFFFFFFFF000ULL,
        IODMACommand::kMapped, 0, 1);
    if (!cmd) { buf->release(); return RDNA3_E_NOMEM; }
    // Let IODMACommand pair automatic preparation with completion on clear.
    if (cmd->setMemoryDescriptor(buf, true) != kIOReturnSuccess) {
        cmd->clearMemoryDescriptor(false);
        cmd->release();
        buf->release();
        return RDNA3_E_NOMEM;
    }

    IODMACommand::Segment64 seg = {};
    UInt64 offset = 0;
    UInt32 numSegs = 1;
    // The core accesses the entire allocation through a single GPU address.
    if (cmd->gen64IOVMSegments(&offset, &seg, &numSegs) != kIOReturnSuccess ||
        numSegs != 1 || seg.fLength != size || seg.fIOVMAddr > dmaLimit - size) {
        cmd->clearMemoryDescriptor();
        cmd->release();
        buf->release();
        return RDNA3_E_NOSPC;
    }

    DmaObj* o = (DmaObj*)IOMallocZero(sizeof(DmaObj));
    if (!o) {
        cmd->clearMemoryDescriptor();
        cmd->release();
        buf->release();
        return RDNA3_E_NOMEM;
    }
    memset(o, 0, sizeof(*o));
    o->mem = buf;
    o->cmd = cmd;
    o->cpuAddr = (mach_vm_address_t)cpu;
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
    return iv && iv->coreReady && iv->started && !iv->stopping &&
           !iv->cleanupFailed && !iv->ihMemoryLeaked && RDNA3PowerActive(iv->power);
}

static inline bool DriverBringupReady(RDNA3Driver::IVars* iv)
{
    return DriverReady(iv) && !iv->recovering;
}

// ---------- IOService ----------
static void RDNA3Lock(void* ctx) { if (ctx) IOLockLock((IOLock*)ctx); }
static void RDNA3Unlock(void* ctx) { if (ctx) IOLockUnlock((IOLock*)ctx); }

static inline void DriverLock(RDNA3Driver::IVars* iv) { if (iv && iv->lock) IOLockLock(iv->lock); }
static inline void DriverUnlock(RDNA3Driver::IVars* iv) { if (iv && iv->lock) IOLockUnlock(iv->lock); }

static void UnmapGfxRing(RDNA3Driver::IVars* ivars)
{
    if (!ivars || !ivars->gfx_ring_gart) return;
    if (!ivars->gmc.ready || rdna3_gart_unmap(&ivars->core, &ivars->gmc, ivars->gfx_ring_gart, ivars->gfx_ring_gart_pages)) {
        LOG("GFX ring GART unmap failed");
        ivars->cleanupFailed = true;
        return;
    }
    ivars->gfx_ring_gart = 0;
    ivars->gfx_ring_gart_pages = 0;
    ivars->gfx.ring_gpu = 0;
    ivars->gfx.wb_gpu = 0;
}

static int StopMappedGfx(RDNA3Driver::IVars* ivars)
{
    int rc = rdna3_gfx_quiesce(&ivars->core, &ivars->gfx);
    if (!rc) {
        UnmapGfxRing(ivars);
        if (ivars->gfx_ring_gart) rc = RDNA3_E_IO;
    }
    if (!rc) rc = rdna3_gfx_release_stopped(&ivars->core, &ivars->gfx);
    if (rc) ivars->cleanupFailed = true;
    return rc;
}

static void UnmapSdmaRing(RDNA3Driver::IVars* ivars)
{
    if (!ivars || !ivars->sdma_ring_gart) return;
    if (!ivars->gmc.ready || rdna3_gart_unmap(&ivars->core, &ivars->gmc, ivars->sdma_ring_gart, ivars->sdma_ring_gart_pages)) {
        LOG("SDMA ring GART unmap failed");
        ivars->cleanupFailed = true;
        return;
    }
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

static inline void ResetSdmaState(rdna3_sdma_t* sdma)
{
    if (!sdma) return;
    memset(sdma, 0, sizeof(*sdma));
    for (uint32_t i = 0; i < RDNA3_SDMA_MAX_INSTANCES; i++) {
        sdma->ring[i].ring_slot = 0xFFFFFFFFu;
        for (uint32_t q = 0; q < RDNA3_SDMA_MAX_QUEUES; q++) {
            sdma->queues[i][q].ring_slot = 0xFFFFFFFFu;
            sdma->queues[i][q].instance = i;
            sdma->queues[i][q].queue = q;
        }
    }
}

static inline void ResetGfxState(rdna3_gfx_t* gfx)
{
    if (!gfx) return;
    memset(gfx, 0, sizeof(*gfx));
    gfx->stage = RDNA3_GFX_STAGE_NONE;
    gfx->ring_slot = 0xFFFFFFFFu;
    gfx->ring_index = 0xFFFFFFFFu;
    gfx->csib_slot = 0xFFFFFFFFu;
}

static inline void ResetMesState(rdna3_mes_t* mes)
{
    if (!mes) return;
    memset(mes, 0, sizeof(*mes));
    mes->fw[0].slot = mes->fw[0].data_slot = 0xFFFFFFFFu;
    mes->fw[1].slot = mes->fw[1].data_slot = 0xFFFFFFFFu;
    mes->mes_ring_slot = 0xFFFFFFFFu;
    mes->schq_mqd_slot = 0xFFFFFFFFu;
    mes->log_slot = 0xFFFFFFFFu;
}

static inline void ResetIhState(rdna3_ih_ring_t* ih)
{
    if (!ih) return;
    memset(ih, 0, sizeof(*ih));
    ih->ring_slot = 0xFFFFFFFFu;
    ih->dummy_slot = 0xFFFFFFFFu;
    ih->ring1_slot = 0xFFFFFFFFu;
}

#endif
