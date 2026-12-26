// Thin DriverKit shim: HAL on top of IOPCIDevice/IODMACommand, delegating to the C core.
#include <os/log.h>
#include <DriverKit/DriverKit.h>
#include <PCIDriverKit/PCIDriverKit.h>

#include "RDNA3Driver.h"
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
#include "rdna3_dcn.h"
#include "rdna3_sdma.h"

#define LOG(fmt, ...) os_log(OS_LOG_DEFAULT, "RDNA3: " fmt, ##__VA_ARGS__)

struct DmaObj {
    IOBufferMemoryDescriptor* mem;
    IODMACommand*             cmd;
};

struct RDNA3Driver_IVars {
    IOPCIDevice*  pci;
    bool          opened;
    rdna3_core_t  core;
    rdna3_gmc_t   gmc;
    rdna3_gfx_t   gfx;
    rdna3_gfx_ring_t gfx_ring;
    uint64_t      gfx_ring_gart;            // GART base of [ring][wb], 0 = not mapped
    uint32_t      gfx_ring_gart_pages;
    rdna3_sdma_t  sdma;
    rdna3_sdma_emit_t sdma_emit;
    uint64_t      sdma_ring_gart;
    uint32_t      sdma_ring_gart_pages;
    rdna3_ih_ring_t ih;
    rdna3_mes_t   mes;
    IOInterruptDispatchSource* irqSource;   // MSI vector the IH raises
    OSAction*     irqAction;
    bool          ihReady;                  // the IH ring is enabled and the handler may run
    uint32_t      ihLogBudget;              // rate limit for fault logging
};

// DriverKit exposes the PCI message-signalled interrupt type only through IOKit headers on
// some SDKs; the value is part of the IOKit interrupt-type ABI.
#ifndef kIOInterruptTypePCIMessaged
#define kIOInterruptTypePCIMessaged 0x00010000
#endif
#define RDNA3_IH_MAX_MSI_INDEX   16u    // how many interrupt indices to inspect
#define RDNA3_IH_MAX_DRAIN       16u    // process() batches per interrupt before yielding
#define RDNA3_IH_LOG_BUDGET      32u    // fault / overflow messages per driver instance
#define RDNA3_IH_IRQ_SOURCE      0u     // logical HAL source handle: the shared IH vector

// ---------- HAL ----------
static int hCfgRead16(void* c, uint16_t o, uint16_t* v)  { ((IOPCIDevice*)c)->ConfigurationRead16(o, v); return 0; }
static int hCfgWrite16(void* c, uint16_t o, uint16_t v)  { ((IOPCIDevice*)c)->ConfigurationWrite16(o, v); return 0; }
static int hCfgRead32(void* c, uint16_t o, uint32_t* v)  { ((IOPCIDevice*)c)->ConfigurationRead32(o, v); return 0; }
static int hCfgWrite32(void* c, uint16_t o, uint32_t v)  { ((IOPCIDevice*)c)->ConfigurationWrite32(o, v); return 0; }
static int hBarInfo(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t)
{
    return ((IOPCIDevice*)c)->GetBARInfo(i, idx, sz, t) == kIOReturnSuccess ? 0 : -1;
}
static int hMmioRead32(void* c, uint8_t bar, uint32_t o, uint32_t* v)  { ((IOPCIDevice*)c)->MemoryRead32(bar, o, v); return 0; }
static int hMmioWrite32(void* c, uint8_t bar, uint32_t o, uint32_t v)  { ((IOPCIDevice*)c)->MemoryWrite32(bar, o, v); return 0; }
static int hMmioWrite64(void* c, uint8_t bar, uint32_t o, uint64_t v)  { ((IOPCIDevice*)c)->MemoryWrite64(bar, o, v); return 0; }

static int hDmaAlloc(void* c, uint64_t size, void** opaque, uint64_t* iova)
{
    IOBufferMemoryDescriptor* buf = nullptr;
    if (IOBufferMemoryDescriptor::Create(kIOMemoryDirectionInOut, size, 4096, &buf) != kIOReturnSuccess)
        return RDNA3_E_NOMEM;
    buf->SetLength(size);

    IODMACommandSpecification spec = {};
    spec.options = kIODMACommandSpecificationNoOptions;
    spec.maxAddressBits = 48;

    IODMACommand* cmd = nullptr;
    if (IODMACommand::Create((IOPCIDevice*)c, kIODMACommandCreateNoOptions, &spec, &cmd) != kIOReturnSuccess) {
        buf->release(); return RDNA3_E_NOMEM;
    }
    uint64_t flags = 0; uint32_t segs = 1; IOAddressSegment seg = {};
    kern_return_t ret = cmd->PrepareForDMA(kIODMACommandPrepareForDMANoOptions, buf, 0, size, &flags, &segs, &seg);
    if (ret != kIOReturnSuccess || segs != 1) {            // a contiguous IOVA range is required
        if (ret == kIOReturnSuccess) cmd->CompleteDMA(kIODMACommandCompleteDMANoOptions);
        cmd->release(); buf->release();
        return RDNA3_E_NOSPC;
    }
    DmaObj* o = IONewZero(DmaObj, 1);
    if (!o) { cmd->CompleteDMA(kIODMACommandCompleteDMANoOptions); cmd->release(); buf->release(); return RDNA3_E_NOMEM; }
    o->mem = buf; o->cmd = cmd;
    *opaque = o; *iova = seg.address;
    return 0;
}

static void hDmaFree(void*, void* opaque)
{
    DmaObj* o = (DmaObj*)opaque;
    o->cmd->CompleteDMA(kIODMACommandCompleteDMANoOptions);
    o->cmd->release();
    o->mem->release();
    IODelete(o, DmaObj, 1);
}

static void hDelayMs(void*, uint32_t ms) { IOSleep(ms); }

static void* hDmaCpu(void*, void* opaque)
{
    IOAddressSegment seg = {};
    if (((DmaObj*)opaque)->mem->GetAddressRange(&seg) != kIOReturnSuccess) return nullptr;
    return (void*)seg.address;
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
        default:            return kIOReturnIOError;
    }
}

// ---------- IOService ----------
bool RDNA3Driver::init()
{
    if (!super::init()) return false;
    ivars = IONewZero(RDNA3Driver_IVars, 1);
    if (ivars) {
        ivars->gfx.ring_slot = 0xFFFFFFFFu;
        ivars->ihLogBudget = RDNA3_IH_LOG_BUDGET;
        ivars->mes.fw[0].slot = ivars->mes.fw[0].data_slot = 0xFFFFFFFFu;
        ivars->mes.fw[1].slot = ivars->mes.fw[1].data_slot = 0xFFFFFFFFu;
        ivars->mes.mes_ring_slot = 0xFFFFFFFFu;
    }
    return ivars != nullptr;
}

void RDNA3Driver::free()
{
    IOSafeDeleteNULL(ivars, RDNA3Driver_IVars, 1);
    super::free();
}

kern_return_t IMPL(RDNA3Driver, Start)
{
    kern_return_t ret = Start(provider, SUPERDISPATCH);
    if (ret != kIOReturnSuccess) return ret;

    ivars->pci = OSDynamicCast(IOPCIDevice, provider);
    if (!ivars->pci) return kIOReturnNoDevice;
    ivars->pci->retain();

    ret = ivars->pci->Open(this, 0);
    if (ret != kIOReturnSuccess) { LOG("Open failed 0x%x", ret); return ret; }
    ivars->opened = true;

    rdna3_hal_t hal = { ivars->pci, hCfgRead16, hCfgWrite16, hBarInfo,
                        hMmioRead32, hMmioWrite32, hDmaAlloc, hDmaFree, hDelayMs,
                        hCfgRead32, hCfgWrite32,
                        nullptr,        // bar_reassign: PCIDriverKit cannot move a BAR
                        hDmaCpu,
                        hIrqCreate, hIrqDestroy,
                        nullptr,        // irq_dispatch: the IH handlers do the dispatch
                        hMmioWrite64 };
    int rc = rdna3_core_init(&ivars->core, &hal);
    if (!rc) rc = rdna3_core_probe(&ivars->core);
    if (rc) {
        LOG("probe failed %d", rc);
        if (ivars->opened) { ivars->pci->Close(this, 0); ivars->opened = false; }
        OSSafeReleaseNULL(ivars->pci);
        return K(rc);
    }
    LOG("GPU %04x:%04x rev %02x, MMIO BAR %u",
        ivars->core.info.vendorID, ivars->core.info.deviceID,
        ivars->core.info.revision, ivars->core.mmio_bar);

    rdna3_rebar_t rebar;
    if (!rdna3_rebar_query(&ivars->core, &rebar))
        LOG("BAR0: %llu MB, resizable (supported size mask 0x%x)",
            1ull << rebar.current_code, rebar.supported);
    else
        LOG("BAR0: %llu MB, no resizable BAR capability", ivars->core.info.barSize[0] >> 20);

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
            ProbeSMU();
        } else {
            LOG("PSP SOS is not running; upload card-specific PSP SOS blob with kRDNA3LoadFirmwareVram / "
                "kRDNA3LoadFirmware; GMC/SMU bring-up deferred");
        }
    } else {
        LOG("PSP, SMU and GMC skipped (read-only mode)");
    }

    // Rings (GFX, SDMA, IH) and the doorbell BAR (BAR2) mapping. Hardware writes,
    // so this only happens in bring-up mode.
    if (BringupRequested())
        InitRings();

    // Firmware and queue initialization are driven by user-space uploads (kRDNA3LoadFirmware /
    // kRDNA3LoadFirmwareVram / kRDNA3LoadGCFirmware) once bring-up mode is enabled.

    // Expose Metal plugin discovery properties dynamically as well (Info.plist also declares them).
    {
        OSDictionary* props = OSDictionary::withCapacity(4);
        if (props) {
            OSString* plugin = OSString::withCString("Navi3MetalPlugin");
            OSString* cls = OSString::withCString("Navi3MetalDevice");
            OSBoolean* accel = kOSBooleanTrue;
            if (plugin) { props->setObject("MetalPluginName", plugin); props->setObject("MetalPlugin", plugin); plugin->release(); }
            if (cls) { props->setObject("MetalPluginClassName", cls); cls->release(); }
            if (accel) { props->setObject("IOAcceleratorFamily", accel); }
            (void)SetProperties(props);
            props->release();
        }
    }

    return RegisterService();
}

static void UnmapGfxRing(RDNA3Driver_IVars* ivars)
{
    if (!ivars || !ivars->gfx_ring_gart || !ivars->gmc.ready) return;
    if (rdna3_gart_unmap(&ivars->core, &ivars->gmc, ivars->gfx_ring_gart, ivars->gfx_ring_gart_pages))
        LOG("GFX ring GART unmap failed");
    ivars->gfx_ring_gart = 0;
    ivars->gfx_ring_gart_pages = 0;
    ivars->gfx.ring_gpu = 0;
    ivars->gfx.wb_gpu = 0;
}

static void UnmapSdmaRing(RDNA3Driver_IVars* ivars)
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

static void MapGfxRing(RDNA3Driver_IVars* ivars)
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

static void MapSdmaRing(RDNA3Driver_IVars* ivars)
{
    if (!ivars || !ivars->gmc.ready || ivars->sdma.num_instances == 0) return;
    rdna3_sdma_ring_t* r = &ivars->sdma.ring[0];
    if (r->ring_slot >= RDNA3_MAX_DMA || r->ring_iova == 0 || r->ring_size == 0) return;
    if (ivars->sdma_ring_gart) return;

    uint64_t total = (uint64_t)r->ring_size + RDNA3_SDMA_WB_SIZE;
    uint32_t npages = (uint32_t)((total + RDNA3_GPU_PAGE_SIZE - 1) / RDNA3_GPU_PAGE_SIZE);
    uint64_t pages[(RDNA3_SDMA_RING_SIZE + RDNA3_SDMA_WB_SIZE) / RDNA3_GPU_PAGE_SIZE];
    if (npages > (uint32_t)(sizeof(pages) / sizeof(pages[0]))) return;
    for (uint32_t i = 0; i < npages; i++)
        pages[i] = r->ring_iova + (uint64_t)i * RDNA3_GPU_PAGE_SIZE;
    uint64_t gpu = 0;
    int rc = rdna3_gart_map(&ivars->core, &ivars->gmc, pages, npages, &gpu);
    if (rc) {
        LOG("SDMA ring GART map failed: %d", rc);
        return;
    }
    ivars->sdma_ring_gart = gpu;
    ivars->sdma_ring_gart_pages = npages;
    r->ring_gpu = gpu;
    r->wb_gpu = gpu + r->ring_size;
}

// GART window for the RS64 CP firmware buffers (rdna3_gfx_mapper_t).
static int MapGfxFw(void* ctx, uint64_t iova, uint32_t npages, uint64_t* gpu)
{
    RDNA3Driver_IVars* iv = (RDNA3Driver_IVars*)ctx;
    if (!iv->gmc.ready) return RDNA3_E_NOTREADY;
    uint64_t* pages = IONew(uint64_t, npages);
    if (!pages) return RDNA3_E_NOMEM;
    for (uint32_t i = 0; i < npages; i++)
        pages[i] = iova + (uint64_t)i * RDNA3_GPU_PAGE_SIZE;
    int rc = rdna3_gart_map(&iv->core, &iv->gmc, pages, npages, gpu);
    IODelete(pages, uint64_t, npages);
    return rc;
}

static void UnmapGfxFw(void* ctx, uint64_t gpu, uint32_t npages)
{
    RDNA3Driver_IVars* iv = (RDNA3Driver_IVars*)ctx;
    if (iv->gmc.ready && rdna3_gart_unmap(&iv->core, &iv->gmc, gpu, npages))
        LOG("GFX firmware GART unmap failed");
}

// rdna3_gfx_probe() clears the structure, so this follows every probe.
static void SetGfxMapper(RDNA3Driver_IVars* ivars)
{
    ivars->gfx.mapper.ctx = ivars;
    ivars->gfx.mapper.map = MapGfxFw;
    ivars->gfx.mapper.unmap = UnmapGfxFw;
}

// Allocate GFX ring storage and bring up the interrupt handler.
void RDNA3Driver::InitRings()
{
    if (rdna3_gfx_probe(&ivars->core, &ivars->gfx) == RDNA3_OK) {
        SetGfxMapper(ivars);
        if (rdna3_gfx_init_ring(&ivars->core, &ivars->gfx, RDNA3_GFX_RING_SIZE) == RDNA3_OK) {
            ivars->gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
            MapGfxRing(ivars);
            (void)rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
        }
    }
    if (rdna3_sdma_probe(&ivars->core, &ivars->sdma) == RDNA3_OK) {
        if (rdna3_sdma_ring_init(&ivars->core, &ivars->sdma, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK) {
            MapSdmaRing(ivars);
            (void)rdna3_sdma_emit_init(&ivars->sdma_emit, &ivars->core, &ivars->sdma, 0);
            int src = rdna3_sdma_start(&ivars->core, &ivars->sdma, 0);
            if (src) LOG("SDMA0 start skipped/failed: %d (firmware/hw bring-up may be required)", src);
            else LOG("SDMA0 ring started");
        }
    }
    InitIH();
    rdna3_mes_probe(&ivars->core, &ivars->mes);

    if (rdna3_ring_create_all(&ivars->core, RDNA3_RING_DEFAULT_SLOTS) != RDNA3_OK) {
        LOG("ring setup failed");
        return;
    }
    if (!ivars->ihReady) return;        // no interrupt vector: rings stay polled
    for (uint32_t i = 0; i < ivars->core.nrings; i++) {
        if (rdna3_ring_irq_attach(&ivars->core, i) == RDNA3_OK)
            LOG("ring %u attached to interrupt source", i);
    }
}

// Interrupt handler bring-up. Order matters: the MSI source is armed first, so that the vector
// the IH raises as soon as it is enabled cannot be lost; the ring is enabled last. Not fatal:
// without it the driver still works, rings are just not interrupt driven. Needs bring-up mode
// (rdna3_ih_enable() writes OSSSYS/NBIF registers). Runs on the default dispatch queue, the same
// queue InterruptOccurred() runs on, so the IH state needs no locking.
bool RDNA3Driver::InitIH()
{
    if (ivars->ihReady) return true;

    // 1. Find a message-signalled vector. INTx is not supported: the IH relies on MSI re-arming
    //    through the read pointer.
    uint32_t index = 0;
    bool found = false;
    for (uint32_t i = 0; i < RDNA3_IH_MAX_MSI_INDEX; i++) {
        uint64_t type = 0;
        if (IOInterruptDispatchSource::GetInterruptType(ivars->pci, i, &type) != kIOReturnSuccess)
            break;
        if (type & kIOInterruptTypePCIMessaged) { index = i; found = true; break; }
    }
    if (!found) {
        LOG("IH: no MSI/MSI-X vector on this device; interrupts disabled");
        return false;
    }

    // 2. Ring memory, dummy page, default handlers.
    int rc = rdna3_ih_init(&ivars->core, &ivars->ih, RDNA3_IH_RING_SIZE, 0);
    if (rc) { LOG("IH: init failed: %d", rc); return false; }
    /* Ring 1 (retry page faults) - best effort. */
    int r1 = rdna3_ih_init_ring1(&ivars->core, &ivars->ih, RDNA3_IH_RING_SIZE, 0);
    if (r1) LOG("IH: ring1 init skipped/failed: %d", r1);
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
                for (uint32_t i = 0; i < np1; i++) pages[i] = ivars->ih.ring1_iova + (uint64_t)i * RDNA3_GPU_PAGE_SIZE;
                rc = rdna3_gart_map(&ivars->core, &ivars->gmc, pages, np1, &gpu1);
                if (rc == RDNA3_OK) ivars->ih.ring1_gpu = gpu1;
                else LOG("IH: ring1 GART mapping failed: %d (continuing)", rc);
            }
        }
    }

    // 4. Arm the MSI source on the default queue.
    IODispatchQueue* queue = nullptr;
    kern_return_t kr = CopyDispatchQueue(kIOServiceDefaultQueueName, &queue);
    if (kr == kIOReturnSuccess)
        kr = IOInterruptDispatchSource::Create(ivars->pci, index, queue, &ivars->irqSource);
    OSSafeReleaseNULL(queue);
    if (kr == kIOReturnSuccess) kr = CreateActionInterruptOccurred(0, &ivars->irqAction);
    if (kr == kIOReturnSuccess) kr = ivars->irqSource->SetHandler(ivars->irqAction);
    if (kr == kIOReturnSuccess) kr = ivars->irqSource->SetEnable(true);
    if (kr != kIOReturnSuccess) {
        LOG("IH: interrupt source setup failed 0x%x (index %u)", kr, index);
        StopIH();
        return false;
    }

    // 5. Enable the ring and its interrupt.
    rc = rdna3_ih_enable(&ivars->core, &ivars->ih);
    if (rc) { LOG("IH: enable failed: %d", rc); StopIH(); return false; }
    ivars->ihReady = true;
    uint32_t cntl0 = 0, cntl1 = 0, st0 = 0, st1 = 0;
    (void)rdna3_ih_selftest(&ivars->core, &ivars->ih, &cntl0, &cntl1, &st0, &st1);
    LOG("IH: ring0 %u KB at %s 0x%llx (db=%u%s), ring1 %s %s (db=%u%s), MSI vec=%u cntl0=0x%08x cntl1=0x%08x",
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
    rdna3_ih_ring_t* ih = &ivars->ih;
    ivars->ihReady = false;                     // InterruptOccurred() ignores what is still queued
    if (ih->valid && ih->programmed && rdna3_ih_disable(&ivars->core, ih) != RDNA3_OK) {
        LOG("IH: could not disable the ring; keeping its memory");
        return;
    }
    if (ivars->irqSource) {
        ivars->irqSource->SetEnable(false);
        ivars->irqSource->Cancel(^{ });
        OSSafeReleaseNULL(ivars->irqSource);
    }
    OSSafeReleaseNULL(ivars->irqAction);
    if (ih->valid && ih->ring1_gpu && ivars->gmc.ready) {
        uint32_t npages = (uint32_t)(RDNA3_IH_TOTAL_SIZE(ih->ring1_size) / RDNA3_GPU_PAGE_SIZE);
        if (rdna3_gart_unmap(&ivars->core, &ivars->gmc, ih->ring1_gpu, npages))
            LOG("IH: ring1 GART unmap failed");
    }
    ih->ring1_gpu = 0;
    if (ih->valid && ih->ring_gpu && ivars->gmc.ready) {
        uint32_t npages = (uint32_t)(RDNA3_IH_TOTAL_SIZE(ih->ring_size) / RDNA3_GPU_PAGE_SIZE);
        if (rdna3_gart_unmap(&ivars->core, &ivars->gmc, ih->ring_gpu, npages))
            LOG("IH: GART unmap failed");
    }
    ih->ring_gpu = 0;
    if (!ih->valid) return;                     // read-only mode: the IH was never set up
    LOG("IH: %llu vectors, %llu unhandled, %llu overflows, %llu EOP, %llu CP faults, %llu page faults",
        ih->stats.entries, ih->stats.unhandled, ih->stats.overflows,
        ih->stats.cp_eop, ih->stats.cp_faults, ih->stats.vm_faults);
    if (rdna3_ih_stop(&ivars->core, ih)) LOG("IH: stop failed; memory kept");
}

// MSI handler: drain the IH ring. count/time (interrupt count and timestamp) are not needed:
// the ring itself carries the vectors and their timestamps.
void IMPL(RDNA3Driver, InterruptOccurred)
{
    if (!ivars->ihReady) return;

    const rdna3_ih_stats_t before = ivars->ih.stats;
    int n = 0;
    for (uint32_t i = 0; i < RDNA3_IH_MAX_DRAIN; i++) {
        n = rdna3_ih_process(&ivars->core, &ivars->ih);
        if (n != (int)RDNA3_IH_MAX_BATCH) break;    // fewer than a full batch: drained
    }
    if (n < 0) { LOG("IH: process failed: %d", n); return; }

    // Report what matters, rate limited: a faulting shader can raise thousands of these.
    const rdna3_ih_stats_t& s = ivars->ih.stats;
    if (!ivars->ihLogBudget) return;
    if (s.vm_faults != before.vm_faults) {
        ivars->ihLogBudget--;
        LOG("IH: %s page fault at 0x%llx (vmid %u, pasid %u), %llu so far",
            s.last_vm_fault_hub ? "mmhub" : "gfxhub", s.last_vm_fault_addr,
            s.last_vm_fault_vmid, s.last_vm_fault_pasid, s.vm_faults);
    }
    if (s.cp_faults != before.cp_faults) {
        ivars->ihLogBudget--;
        LOG("IH: CP fault (source %u), %llu so far; graphics ring marked hung",
            s.last_cp_fault_source, s.cp_faults);
    }
    if (s.overflows != before.overflows) {
        ivars->ihLogBudget--;
        LOG("IH: ring overflow, vectors were lost (%llu so far)", s.overflows);
    }
}

// PSP status probe. Read-only: resolves MP0 from IP discovery and reads the mailbox/sign-of-life
// registers. Returns true when the secure OS is already running. Runs before RegisterService(),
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
// After a successful boot the GMC and SMU stages that Start() deferred are run once.
kern_return_t RDNA3Driver::LoadFirmware(uint32_t slot, uint32_t size)
{
    if (!BringupRequested()) return kIOReturnUnsupported;

    int rc = rdna3_psp_load_slot(&ivars->core, slot, size);
    if (rc) {
        LOG("PSP firmware load failed: %d (slot %u, %u bytes)", rc, slot, size);
        return K(rc);
    }

    const RDNA3PSPInfo& p = ivars->core.psp_info;
    LOG("PSP: SOS booted from 0x%llx (%u bytes), version 0x%08x",
        p.fwMcAddr, p.fwSize, p.sosVersion);

    if (!ivars->gmc.ready) InitGMC();
    if (!ivars->core.smu_valid) ProbeSMU();
    return kIOReturnSuccess;
}

// Preferred firmware path: the host fills a DMA slot with the complete .bin, the dext copies the
// validated SOS payload into VRAM through BAR0 at `vram_offset`, and boots from the matching MC
// address. Requires the read-only aperture probe done in Start() to have succeeded.
kern_return_t RDNA3Driver::LoadFirmwareVram(uint32_t slot, uint32_t size, uint64_t vramOffset)
{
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

    if (!ivars->gmc.ready) InitGMC();
    if (!ivars->core.smu_valid) ProbeSMU();
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::LoadGCFirmware(uint32_t slot, uint32_t size, uint32_t kind)
{
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (kind >= RDNA3_FW_KIND_COUNT) return kIOReturnBadArgument;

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
            int db = rdna3_nbio_doorbell_init(&ivars->core);
            if (db) LOG("MES: doorbell routing not programmed: %d", db);
            rdna3_gfx_mapper_t mapper = { ivars, MapGfxFw, UnmapGfxFw };
            rc = rdna3_mes_start(&ivars->core, &ivars->mes, &mapper);
            if (rc) LOG("MES: direct start failed: %d", rc);
            else LOG("MES: scheduler ready, version 0x%x", ivars->mes.sched_version);
        }
    } else {
        rc = rdna3_gfx_load_ucode(&ivars->core, &ivars->gfx,
                                  fwKind, slot, size);
    }
    if (!rc && fwKind == RDNA3_FW_MEC) {
        ivars->gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
        MapGfxRing(ivars);
        (void)rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
        rc = rdna3_gfx_start(&ivars->core, &ivars->gfx);
        if (!rc) {
            /* MEC was loaded but left halted during RS64 load. Unhalt it so MES/compute
             * can program queues on top. Failure is reported but GFX may still work. */
            int mrc = rdna3_gfx_mec_start(&ivars->core, &ivars->gfx);
            if (mrc) {
                LOG("GFX: MEC unhalt failed: %d (GFX ring still active)", mrc);
            } else {
                LOG("GFX: MEC unhalted (RS64 loaded)");
            }
        }
    }
    return rc ? K(rc) : kIOReturnSuccess;
}

// IP discovery. Not fatal: without it the driver still loads, it just cannot look up register bases.
// Runs before RegisterService(), so no user client can touch MM_INDEX/MM_DATA concurrently.
void RDNA3Driver::DiscoverIPs()
{
    uint8_t* buf = IONewZero(uint8_t, RDNA3_DISCOVERY_BUF_SIZE);
    if (!buf) { LOG("IP discovery: out of memory"); return; }
    int rc = rdna3_discovery_load(&ivars->core, buf, RDNA3_DISCOVERY_BUF_SIZE);
    IODelete(buf, uint8_t, RDNA3_DISCOVERY_BUF_SIZE);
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
// DriverKit cannot read boot-args, so this is the switch that gates every optional hardware write.
bool RDNA3Driver::BringupRequested()
{
    OSDictionary* props = nullptr;
    bool on = false;
    if (CopyProperties(&props) == kIOReturnSuccess && props) {
        OSBoolean* b = OSDynamicCast(OSBoolean, props->getObject("RDNA3Bringup"));
        on = (b == kOSBooleanTrue);
    }
    OSSafeReleaseNULL(props);
    return on;
}

// SMU v13 probe (read-only queries over the MP1 mailbox). Not fatal. Needs IP discovery, because the
// MP1 register base comes from it. Runs before RegisterService(), so it cannot race with user clients.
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
// so it only runs in bring-up mode; before RegisterService(), so nothing else touches the hubs.
void RDNA3Driver::InitGMC()
{
    int rc = rdna3_gmc_init(&ivars->core, &ivars->gmc, nullptr);
    if (rc) { LOG("GMC init failed: %d", rc); return; }

    const RDNA3GMCInfo& i = ivars->gmc.info;
    ivars->core.gart_aperture_valid = 1;
    ivars->core.gart_start = i.gartStart;
    ivars->core.gart_end = i.gartEnd;
    LOG("GMC: VRAM 0x%llx-0x%llx (%llu MB CPU visible%s), GART 0x%llx-0x%llx",
        i.fbStart, i.fbEnd, i.visibleVramSize >> 20,
        (i.flags & kRDNA3GMCFlagLargeBAR) ? ", large BAR" : "", i.gartStart, i.gartEnd);
}

kern_return_t IMPL(RDNA3Driver, Stop)
{
    /* Teardown is best-effort: a failed engine halt must not leave the driver half-stopped
     * (the system unloads the dext and releases its memory regardless). */
    int mesRc = rdna3_mes_stop(&ivars->core, &ivars->mes);
    if (mesRc) LOG("MES stop failed during teardown: %d", mesRc);
    int gfxRc = rdna3_gfx_stop(&ivars->core, &ivars->gfx);
    if (gfxRc) LOG("GFX stop failed during teardown: %d", gfxRc);
    if (ivars->sdma.num_instances > 0) {
        int sRc = rdna3_sdma_stop(&ivars->core, &ivars->sdma, 0);
        if (sRc) LOG("SDMA stop failed during teardown: %d", sRc);
    }
    StopIH();                       // before the GMC: the ring may be mapped in the GART
    UnmapGfxRing(ivars);            // CP is halted before its GART mapping is removed
    UnmapSdmaRing(ivars);
    int rc = rdna3_gmc_fini(&ivars->core, &ivars->gmc);
    if (rc) LOG("GMC teardown failed: %d", rc);
    rdna3_core_shutdown(&ivars->core);
    if (ivars->pci) {
        if (ivars->opened) ivars->pci->Close(this, 0);
        OSSafeReleaseNULL(ivars->pci);
    }
    return Stop(provider, SUPERDISPATCH);
}

kern_return_t IMPL(RDNA3Driver, NewUserClient)
{
    IOService* client = nullptr;
    kern_return_t ret = Create(this, type == N48N_UC_TYPE ? "N48NClientProperties"
                                                          : "UserClientProperties", &client);
    if (ret != kIOReturnSuccess) return ret;
    *userClient = OSDynamicCast(IOUserClient, client);
    if (!*userClient) {
        OSSafeReleaseNULL(client);
        return kIOReturnError;
    }
    return kIOReturnSuccess;
}

// ---------- LOCALONLY API for RDNA3UserClient ----------
kern_return_t RDNA3Driver::GetInfo(void* out)        { *(RDNA3Info*)out = ivars->core.info; return kIOReturnSuccess; }
kern_return_t RDNA3Driver::ReadReg(uint32_t o, uint32_t* v)  { return K(rdna3_reg_read(&ivars->core, o, v)); }
kern_return_t RDNA3Driver::AllocDMA(uint64_t size, uint32_t* slot, uint64_t* iova) { return K(rdna3_dma_alloc(&ivars->core, size, slot, iova)); }
kern_return_t RDNA3Driver::FreeDMA(uint32_t slot)    { return K(rdna3_dma_free(&ivars->core, slot)); }

// RADV's client. The submission ring is wired when GFX bring-up has a mapped ring;
// emit() refuses while CP is not enabled, so firmware can be loaded after open.
kern_return_t RDNA3Driver::OpenNative(void* server)
{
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
    if (!dmaHandle || !mem) return kIOReturnBadArgument;
    auto* obj = (DmaObj*)dmaHandle;
    IOBufferMemoryDescriptor* m = obj->mem;
    if (!m) return kIOReturnNotFound;
    m->retain();
    *mem = m;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::CopyDMAMemory(uint32_t slot, IOMemoryDescriptor** mem)
{
    void* op = nullptr;
    int rc = rdna3_dma_get(&ivars->core, slot, &op);
    if (rc) return K(rc);
    IOBufferMemoryDescriptor* m = ((DmaObj*)op)->mem;
    m->retain();
    *mem = m;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetIPSummary(void* out)
{
    if (!ivars->core.ip_valid) return kIOReturnNotReady;
    *(RDNA3IPSummary*)out = ivars->core.ip_info;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetIPEntry(uint32_t index, void* out)
{
    const RDNA3IPEntry* e = nullptr;
    int rc = rdna3_ip_get(&ivars->core, index, &e);
    if (rc) return K(rc);
    *(RDNA3IPEntry*)out = *e;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetSMUInfo(void* out)
{
    if (!ivars->core.smu_valid) return kIOReturnNotReady;
    *(RDNA3SMUInfo*)out = ivars->core.smu_info;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetGMCInfo(void* out)
{
    if (!ivars->gmc.ready) return kIOReturnNotReady;
    *(RDNA3GMCInfo*)out = ivars->gmc.info;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetPSPInfo(void* out)
{
    if (!ivars->core.psp_valid) return kIOReturnNotReady;
    *(RDNA3PSPInfo*)out = ivars->core.psp_info;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetRingInfo(void* out)
{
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
    if (!index || nslots == 0 || nslots > 0xFFFF) return kIOReturnBadArgument;
    return K(rdna3_ring_create(&ivars->core, -1, nslots, index));
}

kern_return_t RDNA3Driver::FreeRing(uint32_t index)
{
    rdna3_ring_destroy(&ivars->core, index);
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::BindRingVmid(uint32_t index, uint32_t vmid)
{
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
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_ring_submit(&ivars->core, ringIndex, slot, dwordCount);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetRingHead(uint32_t ringIndex, uint32_t* wptr)
{
    if (!wptr) return kIOReturnBadArgument;
    int rc = rdna3_ring_head(&ivars->core, ringIndex, wptr);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesMapQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                       uint32_t doorbell, uint64_t mqd,
                                       uint64_t wptr, uint64_t pt, uint32_t vmid,
                                       uint64_t owner)
{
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
    if (owner == 0) return kIOReturnBadArgument;
    int rc = rdna3_mes_queue_unmap(&ivars->core, &ivars->mes,
                                   (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    if (!rc)
        (void)rdna3_mes_queue_destroy(&ivars->core, &ivars->mes,
                                      (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesRemoveQueuesForOwner(uint64_t owner)
{
    if (!ivars || owner == 0) return kIOReturnBadArgument;
    int rc = rdna3_mes_remove_queues_for_owner(&ivars->core, &ivars->mes, owner);
    if (rc == RDNA3_E_NOENT) return kIOReturnSuccess;
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesCreateQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                          uint32_t vmid, uint64_t owner)
{
    int rc = rdna3_mes_queue_create(&ivars->mes, (rdna3_mes_queue_type_t)type,
                                    pipe, queue, vmid, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesDestroyQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                           uint64_t owner)
{
    int rc = rdna3_mes_queue_destroy(&ivars->core, &ivars->mes,
                                     (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesSuspendQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                           uint64_t owner)
{
    int rc = rdna3_mes_queue_suspend(&ivars->core, &ivars->mes,
                                     (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesResumeQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                          uint64_t owner)
{
    int rc = rdna3_mes_queue_resume(&ivars->core, &ivars->mes,
                                    (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetDCNInfo(void* out)
{
    if (!out) return kIOReturnBadArgument;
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
    return GetDCNInfo(outInfo);
}
kern_return_t RDNA3Driver::DCNDisablePipe(uint32_t pipe, uint32_t flags)
{
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_dcn_disable_pipe(&ivars->core, pipe, flags);
    return rc ? K(rc) : kIOReturnSuccess;
}
kern_return_t RDNA3Driver::DCNHpdRead(uint32_t hpd, void* out)
{
    if (!out) return kIOReturnBadArgument;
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
    if (!out) return kIOReturnBadArgument;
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
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (!out128) return kIOReturnBadArgument;
    int rc = rdna3_dcn_edid_read(&ivars->core, auxInst, (uint8_t*)out128, RDNA3_DCN_BRINGUP_LINK);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetIHStats(void* out)
{
    if (!out) return kIOReturnBadArgument;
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
    shared.notifyDropped = s.notify_dropped;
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

kern_return_t RDNA3Driver::GfxSmoke(uint32_t timeoutMs, uint64_t* fenceOut)
{
    if (!fenceOut) return kIOReturnBadArgument;
    *fenceOut = 0;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (!ivars || !ivars->mmioMapped) return kIOReturnNotReady;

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
        return K(rc);
    }
    *fenceOut = fence;
    LOG("GFX smoke OK: fence=%llu", (unsigned long long)fence);
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetGfxStatus(void* out)
{
    if (!out) return kIOReturnBadArgument;
    rdna3_gfx_status_t st = {};
    (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
    RDNA3GfxStatus gs = {};
    gs.stage = (uint32_t)st.stage;
    gs.failStage = (uint32_t)st.fail_stage;
    gs.error = st.error;
    gs.cpStat = st.cp_stat;
    gs.rbActive = st.rb_active;
    gs.grbmSoftReset = st.grbm_soft_reset;
    gs.rlcCntl = st.rlc_cntl;
    gs.meCntl = st.me_cntl;
    gs.mecCntl = st.mec_cntl;
    gs.rbCntl = st.rb_cntl;
    gs.gfxEnabled = ivars->gfx.gfx_enabled;
    gs.rlcLoaded = ivars->gfx.rlc_loaded;
    gs.pfpLoaded = ivars->gfx.pfp_loaded;
    gs.meLoaded = ivars->gfx.me_loaded;
    gs.mecLoaded = ivars->gfx.mec_loaded;
    gs.ringSize = ivars->gfx.ring_size;
    gs.ringGpu = rdna3_gfx_ring_addr(&ivars->gfx);
    gs.wbGpu = rdna3_gfx_wb_addr(&ivars->gfx);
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
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (!ivars) return kIOReturnNotReady;
    if (ivars->sdma.num_instances == 0) return kIOReturnNotFound;
    if (instance >= ivars->sdma.num_instances) return kIOReturnBadArgument;

    uint32_t timeout = timeoutMs ? timeoutMs : 2000u;
    uint64_t fence = 0;
    int rc = rdna3_sdma_smoke_copy(&ivars->core, &ivars->sdma, instance, timeout, &fence);
    if (rc) {
        rdna3_sdma_status_t st = {};
        (void)rdna3_sdma_get_status(&ivars->core, &ivars->sdma, &st);
        LOG("SDMA%u smoke failed: rc=%d status=0x%x rb_cntl=0x%x f32=0x%x",
            instance, rc, st.status[instance & 1], st.rb_cntl[instance & 1], st.f32_cntl[instance & 1]);
        /* Timeout/hang recovery hint: attempt soft reset on timeout. */
        if (rc == RDNA3_E_TIMEDOUT) {
            int rrc = rdna3_sdma_soft_reset(&ivars->core, &ivars->sdma, instance);
            LOG("SDMA%u soft reset after timeout: %d", instance, rrc);
            (void)rdna3_sdma_start(&ivars->core, &ivars->sdma, instance);
        }
        return K(rc);
    }
    *fenceOut = fence;
    LOG("SDMA%u smoke OK: fence=%llu", instance, (unsigned long long)fence);
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetMesStatus(void* out)
{
    if (!out) return kIOReturnBadArgument;
    RDNA3MesStatus ms = {};
    ms.ready = ivars->mes.ready;
    ms.booted = ivars->mes.booted;
    ms.running = ivars->mes.running;
    ms.hwResourcesSet = ivars->mes.hw_resources_set;
    ms.kiqReady = (ivars->mes.fw[RDNA3_MES_PIPE_KIQ].size != 0);
    ms.kiqBooted = ivars->mes.kiq_booted;
    ms.kiqRunning = ivars->mes.running;
    (void)rdna3_mes_queue_count(&ivars->mes, &ms.queueCount);
    ms.ucodeVersion = ivars->mes.fw[RDNA3_MES_PIPE_SCH].version;
    ms.dataVersion = ivars->mes.fw[RDNA3_MES_PIPE_SCH].data_version;
    ms.ringSize = ivars->mes.mes_ring_size;
    ms.ringIova = ivars->mes.mes_ring_iova;
    ms.wptr = ivars->mes.mes_wptr;
    ms.nextFence = ivars->mes.next_fence;
    ms.hwResources1Set = ivars->mes.hw_resources_1_set;
    ms.schedulingConfigSet = ivars->mes.scheduling_config_set;
    ms.logEnabled = ivars->mes.log_enabled;
    ms.logSize = ivars->mes.log_size;
    ms.kiqHwResourcesSet = 0; /* the KIQ takes PM4 only */
    ms.schqInitialized = ivars->mes.schq_initialized;
    *(RDNA3MesStatus*)out = ms;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetSdmaStatus(void* out)
{
    if (!out) return kIOReturnBadArgument;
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
    if (!ivars->gfx.gc_base) {
        int prc = rdna3_gfx_probe(&ivars->core, &ivars->gfx);
        if (prc) return K(prc);
        SetGfxMapper(ivars);
    }
    int rc = rdna3_gfx_soft_reset(&ivars->core, &ivars->gfx);
    if (rc) {
        LOG("GFX: soft reset failed: %d", rc);
        return K(rc);
    }
    LOG("GFX: soft reset complete");
    return kIOReturnSuccess;
}

// Source-specific recovery (best-effort). kind: 1=CP/GFX, 2=SDMA, 3=MES.
kern_return_t RDNA3Driver::RecoverSource(uint32_t kind, uint32_t instance)
{
    if (!BringupRequested()) return kIOReturnUnsupported;
    switch (kind) {
    case 1:
        return GPUReset();
    case 2: {
        if (instance >= RDNA3_SDMA_MAX_INSTANCES) return kIOReturnBadArgument;
        if (ivars->sdma.num_instances <= instance) return kIOReturnNotReady;
        int rc = rdna3_sdma_soft_reset(&ivars->core, &ivars->sdma, instance);
        if (rc) LOG("SDMA%u: soft reset failed during source recovery: %d", instance, rc);
        rc = rdna3_sdma_start(&ivars->core, &ivars->sdma, instance);
        if (rc) {
            LOG("SDMA%u: restart failed during source recovery: %d", instance, rc);
            return K(rc);
        }
        LOG("SDMA%u: source-specific recovery complete", instance);
        return kIOReturnSuccess;
    }
    case 3:
        LOG("MES: source-specific recovery requested (instance=%u), falling back to GPURecovery", instance);
        return GPURecovery();
    default:
        return kIOReturnBadArgument;
    }
}

// GPU recovery: after a reset the GMC and the rings must be rebuilt.
kern_return_t RDNA3Driver::GPURecovery()
{
    int mesRc = rdna3_mes_stop(&ivars->core, &ivars->mes);
    if (mesRc) { LOG("MES stop failed during recovery: %d", mesRc); return K(mesRc); }
    int gfxRc = rdna3_gfx_stop(&ivars->core, &ivars->gfx);
    if (gfxRc) { LOG("GFX stop failed during recovery: %d", gfxRc); return K(gfxRc); }
    if (ivars->sdma.num_instances > 0) {
        int sRc = rdna3_sdma_stop(&ivars->core, &ivars->sdma, 0);
        if (sRc) LOG("SDMA stop failed during recovery: %d", sRc);
    }
    StopIH();
    UnmapGfxRing(ivars);
    UnmapSdmaRing(ivars);
    if (!ivars->gmc.ready) {
        int rc = rdna3_gmc_init(&ivars->core, &ivars->gmc, nullptr);
        if (rc) return K(rc);
    }
    if (rdna3_gfx_probe(&ivars->core, &ivars->gfx) == RDNA3_OK) {
        SetGfxMapper(ivars);
        if (rdna3_gfx_init_ring(&ivars->core, &ivars->gfx, RDNA3_GFX_RING_SIZE) == RDNA3_OK) {
            ivars->gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
            MapGfxRing(ivars);
            (void)rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
        }
    }
    if (rdna3_sdma_probe(&ivars->core, &ivars->sdma) == RDNA3_OK) {
        if (rdna3_sdma_ring_init(&ivars->core, &ivars->sdma, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK) {
            MapSdmaRing(ivars);
            (void)rdna3_sdma_emit_init(&ivars->sdma_emit, &ivars->core, &ivars->sdma, 0);
            int sRc = rdna3_sdma_start(&ivars->core, &ivars->sdma, 0);
            if (sRc) LOG("SDMA restart after recovery failed: %d", sRc);
        }
    }
    /* Recreate software ring tracking. Destroy old rings first to avoid duplicates. */
    rdna3_ring_destroy_all(&ivars->core);
    if (rdna3_ring_create_all(&ivars->core, RDNA3_RING_DEFAULT_SLOTS) != RDNA3_OK)
        return K(RDNA3_E_NOSPC);
    if (InitIH()) {                                   /* optional: rings stay polled without it */
        for (uint32_t i = 0; i < ivars->core.nrings; i++)
            rdna3_ring_irq_attach(&ivars->core, i);
    }
    return kIOReturnSuccess;
}

