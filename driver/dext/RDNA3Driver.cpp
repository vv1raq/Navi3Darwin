// Thin DriverKit shim: HAL on top of IOPCIDevice/IODMACommand, delegating to the C core.
#include <os/log.h>
#include <DriverKit/DriverKit.h>
#include <PCIDriverKit/PCIDriverKit.h>

#include "RDNA3Driver.h"
#include "rdna3_core.h"
#include "rdna3_discovery.h"
#include "rdna3_gmc.h"
#include "rdna3_psp.h"
#include "rdna3_rebar.h"
#include "rdna3_smu.h"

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
};

// ---------- HAL ----------
static int hCfgRead16(void* c, uint16_t o, uint16_t* v)  { return ((IOPCIDevice*)c)->ConfigurationRead16(o, v) == kIOReturnSuccess ? 0 : -1; }
static int hCfgWrite16(void* c, uint16_t o, uint16_t v)  { ((IOPCIDevice*)c)->ConfigurationWrite16(o, v); return 0; }
static int hCfgRead32(void* c, uint16_t o, uint32_t* v)  { return ((IOPCIDevice*)c)->ConfigurationRead32(o, v) == kIOReturnSuccess ? 0 : -1; }
static int hCfgWrite32(void* c, uint16_t o, uint32_t v)  { ((IOPCIDevice*)c)->ConfigurationWrite32(o, v); return 0; }
static int hBarInfo(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t)
{
    return ((IOPCIDevice*)c)->GetBARInfo(i, idx, sz, t) == kIOReturnSuccess ? 0 : -1;
}
static int hMmioRead32(void* c, uint8_t bar, uint32_t o, uint32_t* v)  { ((IOPCIDevice*)c)->MemoryRead32(bar, o, v); return 0; }
static int hMmioWrite32(void* c, uint8_t bar, uint32_t o, uint32_t v)  { ((IOPCIDevice*)c)->MemoryWrite32(bar, o, v); return 0; }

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
        default:            return kIOReturnIOError;
    }
}

// ---------- IOService ----------
bool RDNA3Driver::init()
{
    if (!super::init()) return false;
    ivars = IONewZero(RDNA3Driver_IVars, 1);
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
                        hDmaCpu };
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
    // psp_13_0_0_sos.bin through kRDNA3LoadFirmwareVram / kRDNA3LoadFirmware.
    if (BringupRequested()) {
        if (InitPSP()) {
            InitGMC();
            ProbeSMU();
        } else {
            LOG("PSP SOS is not running; upload psp_13_0_0_sos.bin with kRDNA3LoadFirmwareVram / "
                "kRDNA3LoadFirmware; GMC/SMU bring-up deferred");
        }
    } else {
        LOG("PSP, SMU and GMC skipped (read-only mode)");
    }

    // TODO (stage 3): doorbell BAR2, IH/RLC/CP, rings.
    return RegisterService();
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
// .bin file (psp_13_0_0_sos.bin) and be at least 2 MB so a 1 MB aligned window can be found.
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
    LOG("GMC: VRAM 0x%llx-0x%llx (%llu MB CPU visible%s), GART 0x%llx-0x%llx",
        i.fbStart, i.fbEnd, i.visibleVramSize >> 20,
        (i.flags & kRDNA3GMCFlagLargeBAR) ? ", large BAR" : "", i.gartStart, i.gartEnd);
}

kern_return_t IMPL(RDNA3Driver, Stop)
{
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
    kern_return_t ret = Create(this, "UserClientProperties", &client);
    if (ret != kIOReturnSuccess) return ret;
    *userClient = OSDynamicCast(IOUserClient, client);
    return *userClient ? kIOReturnSuccess : kIOReturnError;
}

// ---------- LOCALONLY API for RDNA3UserClient ----------
kern_return_t RDNA3Driver::GetInfo(void* out)        { *(RDNA3Info*)out = ivars->core.info; return kIOReturnSuccess; }
kern_return_t RDNA3Driver::ReadReg(uint32_t o, uint32_t* v)  { return K(rdna3_reg_read(&ivars->core, o, v)); }
kern_return_t RDNA3Driver::AllocDMA(uint64_t size, uint32_t* slot, uint64_t* iova) { return K(rdna3_dma_alloc(&ivars->core, size, slot, iova)); }
kern_return_t RDNA3Driver::FreeDMA(uint32_t slot)    { return K(rdna3_dma_free(&ivars->core, slot)); }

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
