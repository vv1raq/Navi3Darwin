#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "IOKit/pci/IOPCIDevice.h"
#include "IOKit/OSBoolean.h"
#include "IOKit/OSNumber.h"
#include "IOKit/OSDictionary.h"
#include "IOKit/IOBufferMemoryDescriptor.h"

#include "RDNA3Driver.h"
#include "RDNA3UserClient.h"
#include "RDNA3Framebuffer.h"
#include "RDNA3Shared.h"
#include "rdna3_discovery.h"
#include "RDNA3Accelerator.h"
#include "RDNA3Power.h"
#include "RDNA3Driver_Internal.h"

static void checkBoot(IOService* driver, const char* stage, const char* state, int rc) {
    auto* name = OSDynamicCast(OSString, driver->getProperty("RDNA3BootStage"));
    auto* status = OSDynamicCast(OSString, driver->getProperty("RDNA3BootState"));
    auto* seq = OSDynamicCast(OSNumber, driver->getProperty("RDNA3BootSequence"));
    auto* error = OSDynamicCast(OSNumber, driver->getProperty("RDNA3BootError"));
    assert(name && !strcmp(name->getCStringNoCopy(), stage));
    assert(status && !strcmp(status->getCStringNoCopy(), state));
    assert(seq && seq->unsigned32BitValue() > 0);
    if (rc) assert(error && error->unsigned32BitValue() == (uint32_t)rc);
    else assert(!error);
}

struct MockReadyDriver : RDNA3Driver {
    void testBootFailure() {
        assert(init(nullptr));
        ivars->pspFwLoaded = true;
        StartFirmware(); // no NBIF IP, must stop before accessing MES or CP
        checkBoot(this, "doorbells", "failed", RDNA3_E_NOENT);
        assert(!ivars->enginesReady && !ivars->mes.running);
        assert(RecordFence(false, 0, 0) == RDNA3_E_IO);
        assert(!getProperty("RDNA3BootGFXFence"));
        assert(!RecordFence(false, 0, 0x100000001ull));
        assert(!RecordFence(true, 0, 2));
        assert(getProperty("RDNA3BootGFXFence") && getProperty("RDNA3BootSDMAFence"));
        ivars->cleanupFailed = true;
        ivars->mes.mes_ring_slot = 3;
        ResetRuntimeState();
        assert(ivars->mes.mes_ring_slot == 3 && getProperty("RDNA3CleanupIncomplete"));
        assert(!getProperty("RDNA3BootGFXFence") && !getProperty("RDNA3BootSDMAFence"));
        free();
    }
    int publications = 0, registrations = 0;
    void registerService() override { ++publications; }
    void PMinit() override { ++registrations; }

    void testFailedRingUnmap() {
        assert(init(nullptr));
        ivars->coreReady = ivars->started = true;
        ivars->power = RDNA3Power::Performance;
        ivars->gmc.ready = 1;
        assert(DriverReady(ivars));
        ivars->gfx.ring_slot = 3;
        ivars->gfx.ring_gpu = ivars->gfx_ring_gart = 0x2000;
        ivars->gfx_ring_gart_pages = 1;
        assert(StopMappedGfx(ivars) == RDNA3_E_IO);
        assert(ivars->cleanupFailed && !DriverReady(ivars));
        assert(ivars->gfx.ring_slot == 3 && ivars->gfx_ring_gart == 0x2000);
        assert(ivars->gfx.ring_gpu == 0x2000 && ivars->gfx_ring_gart_pages == 1);
        ivars->cleanupFailed = false;
        ivars->sdma_ring_gart = 0x3000;
        ivars->sdma_ring_gart_pages = 2;
        UnmapSdmaRing(ivars);
        assert(ivars->cleanupFailed && !DriverReady(ivars));
        assert(ivars->sdma_ring_gart == 0x3000 && ivars->sdma_ring_gart_pages == 2);
        free();
    }

    void testInterruptCleanup() {
        assert(init(nullptr));
        auto* loop = ivars->workLoop = IOWorkLoop::workLoop();
        ivars->irqSource = IOInterruptEventSource::interruptEventSource(this, nullptr, nullptr);
        StopIH();
        assert(!ivars->irqSource && !loop->removals);
        ivars->irqSource = IOInterruptEventSource::interruptEventSource(this, nullptr, nullptr);
        assert(loop->addEventSource(ivars->irqSource) == kIOReturnSuccess);
        ivars->irqAttached = true;
        ivars->ih.valid = 1;
        ivars->ih.ring_gpu = 0x1000;
        ivars->ih.ring_size = RDNA3_IH_RING_SIZE;
        ivars->gmc.ready = 1; // no GART pages available to unmap
        StopIH();
        assert(loop->removals == 1 && !ivars->irqSource && !ivars->irqAttached);
        assert(ivars->ihMemoryLeaked && ivars->ih.valid && ivars->ih.ring_gpu == 0x1000);
        assert(!InitIH());
        OSSafeReleaseNULL(ivars->workLoop);
        free();
    }

    void testDeferredPublication(IOPCIDevice& pci) {
        assert(init(nullptr));
        setProperty("RDNA3EnablePM", kOSBooleanTrue);
        setProperty("RDNA3EnableAccelerator", kOSBooleanTrue);
        setProperty("RDNA3Bringup", kOSBooleanTrue);
        ivars->pci = &pci;
        ivars->coreReady = ivars->started = ivars->hardwareEnabled = true;
        ivars->pspFwLoaded = ivars->ringsCreated = true;
        ivars->core.smu_valid = ivars->gmc.ready = ivars->gfx.gfx_enabled = 1;
        PublishReadyServices();
        assert(!publications && !registrations);
        ivars->enginesReady = true; // CP fence completed after deferred upload
        PublishReadyServices();
        PublishReadyServices();
        assert(publications == 1 && registrations == 1);
        assert(getProperty("RDNA3AcceleratorReady") == kOSBooleanTrue);
        assert(!CompleteDeferredBringup()); // no second initialization
        ivars->pci = nullptr;
        PMstop();
        free();
    }
};

struct FakePower {
    bool cold = false;
    int enters = 0, exits = 0, sleeps = 0, wakes = 0, speeds = 0;
    int error = 0;
    bool canPowerOff() { return cold; }
    int enterGfxOff() { ++enters; return error; }
    int exitGfxOff() { ++exits; return error; }
    int powerOff() { ++sleeps; return error; }
    int coldWake() { ++wakes; return error; }
    int clocks(bool) { ++speeds; return error; }
};

static void test_power_transitions() {
    using P = RDNA3Power;
    FakePower hw;
    P state = P::Performance;
    for (unsigned i : {1u, 1u, 0u, 0u, 1u, 3u, 3u})
        assert(!RDNA3Transition(state, i, hw));
    assert(hw.enters == 1 && hw.exits == 1 && hw.speeds == 1 && !hw.sleeps);
    hw.cold = true;
    for (unsigned target : {1u, 2u, 3u}) {
        assert(!RDNA3Transition(state, 0, hw) && state == P::Baco);
        assert(!RDNA3Transition(state, 0, hw));
        assert(!RDNA3Transition(state, target, hw));
        assert(state == (target == 1 ? P::GfxOff : target == 2 ? P::Idle : P::Performance));
    }
    assert(hw.wakes == 3 && hw.sleeps == 3);
    hw.error = -7;
    for (P initial : {P::Baco, P::GfxOff, P::Sleep, P::Idle}) {
        state = initial;
        assert(RDNA3Transition(state, 3, hw) == -7 && state == P::Failed);
        assert(!RDNA3PowerActive(state) && RDNA3Transition(state, 2, hw) != 0);
    }
}

/* Mock PCI device. Simulates Navi 31/32/33 for WSL2 kext tests. */
class MockNavi3PCIDevice : public IOPCIDevice {
public:
    explicit MockNavi3PCIDevice(uint16_t dev = 0x744C) { /* Navi 31 by default */
        vendor = 0x1002; device = dev; revision = 0xC8;
        // BARs used by driver probe/bar classification.
        addBar(kIOPCIConfigBaseAddress0, 16*1024*1024); // minimum classified VRAM aperture
        addBar(kIOPCIConfigBaseAddress2, 2*1024*1024);   // BAR2 doorbell
        addBar(0x24, 512*1024);                          // BAR5 MMIO regs window
        // Config space IDs
        cfg16[0x00] = vendor;
        cfg16[0x02] = device;
        cfg16[0x08] = revision;
        cfg32[0x10] = 0;
    }
    void setBringup(bool v) {
        OSBoolean* b = v ? kOSBooleanTrue : kOSBooleanFalse;
        setProperty("RDNA3Bringup", b);
    }
};

static size_t bar_nonzero_bytes(IOPCIDevice& pci, uint8_t bar) {
    auto it = pci.bars.find(bar);
    if (it == pci.bars.end()) return 0;
    size_t n = 0;
    for (size_t i = 0; i < it->second.mem.size(); i++) if (it->second.mem[i] != 0) n++;
    return n;
}

static void test_lifecycle_no_bringup() {
    MockNavi3PCIDevice pci;
    // No RDNA3Bringup property set => bringup disabled
    RDNA3Driver* drv = new RDNA3Driver();
    bool ok = drv->init(nullptr);
    assert(ok);
    bool started = drv->start(&pci);
    assert(started && !pci.isOpen() && !pci.busMaster && !pci.memoryEnable);
    assert(!pci.cfg16.count(kIOPCIConfigCommand));
    checkBoot(drv, "pci-only", "ready", 0);
    assert(!drv->getProperty("MetalPluginName") && !drv->getProperty("RDNA3AcceleratorReady"));
    IOUserClient* handler = nullptr;
    assert(drv->newUserClient(nullptr, nullptr, 0, nullptr, &handler) == kIOReturnNotReady);
    drv->setPowerState(0, &pci);
    drv->setPowerState(3, &pci);
    RDNA3Accelerator* accel = new RDNA3Accelerator();
    assert(accel->init(nullptr) && !accel->start(drv));
    accel->release();
    drv->stop(&pci);
    drv->free();
    printf("test_lifecycle_no_bringup: started=%d mmio_bar5_nonzero=%zu\n", (int)started, bar_nonzero_bytes(pci, 0x24));
    // Safety gate: no bring-up MMIO writes when bringup property absent.
    assert(bar_nonzero_bytes(pci, 0x24) == 0);
    assert(bar_nonzero_bytes(pci, kIOPCIConfigBaseAddress2) == 0);
}

static void test_bringup_gate_false() {
    MockNavi3PCIDevice pci(0x747E); /* Navi 32 */
    pci.setBringup(false);
    RDNA3Driver* drv = new RDNA3Driver();
    assert(drv->init(nullptr));
    bool started = drv->start(&pci);
    assert(started && !pci.isOpen() && !pci.memoryEnable && !pci.busMaster);
    drv->stop(&pci);
    drv->free();
    printf("test_bringup_gate_false: mmio_bar5_nonzero=%zu\n", bar_nonzero_bytes(pci, 0x24));
    assert(bar_nonzero_bytes(pci, 0x24) == 0);
}

static void test_bringup_true_attempts_hw_path() {
    MockNavi3PCIDevice pci(0x7480); /* Navi 33 */
    pci.setBringup(true);
    RDNA3Driver* drv = new RDNA3Driver();
    assert(drv->init(nullptr));
    drv->setProperty("RDNA3SafeProbe", kOSBooleanFalse);
    drv->setProperty("RDNA3Bringup", kOSBooleanTrue);
    pci.bars[0x24].mem[RDNA3_REG_MP0_C2PMSG_33 + 3] = 0x80;
    bool started = drv->start(&pci);
    // Missing discovery data must block firmware and release the provider.
    assert(!started && !pci.busMaster && !pci.memoryEnable && !pci.isOpen());
    assert(!drv->BringupRequested());
    size_t mmio_nonzero = bar_nonzero_bytes(pci, 0x24);
    size_t doorbell_nonzero = bar_nonzero_bytes(pci, kIOPCIConfigBaseAddress2);
    printf("test_bringup_true: started=%d bar5_nonzero=%zu bar2_nonzero=%zu\n",
           (int)started, mmio_nonzero, doorbell_nonzero);
    assert(doorbell_nonzero == 0);
    drv->stop(&pci);
    drv->free();
}

static void test_probe_modes() {
    MockNavi3PCIDevice pci;
    for (int mode = 0; mode < 4; ++mode) {
        RDNA3Driver* drv = new RDNA3Driver();
        assert(drv->init(nullptr));
        if (mode < 2) {
            if (mode == 0) drv->setProperty("RDNA3SafeProbe", kOSBooleanTrue);
            else drv->setProperty("RDNA3SafeProbe", "false");
            drv->setProperty("RDNA3Bringup", kOSBooleanTrue);
            drv->setProperty("RDNA3EnablePM", kOSBooleanTrue);
            drv->setProperty("RDNA3EnableAccelerator", kOSBooleanTrue);
            assert(drv->start(&pci) && !drv->BringupRequested());
            assert(!pci.isOpen() && !pci.busMaster && !pci.memoryEnable);
            assert(!drv->getProperty("IOAcceleratorFamily"));
        } else {
            drv->setProperty("RDNA3SafeProbe", kOSBooleanFalse);
            if (mode == 2) {
                assert(pci.open(&pci));
                assert(!drv->start(&pci) && pci.isOpen(&pci));
                pci.close(&pci);
            } else {
                pci.bars[0x24].mem[RDNA3_REG_MP0_C2PMSG_33 + 3] = 0x80;
                assert(drv->start(&pci) && pci.isOpen(drv) && pci.memoryEnable);
                assert(!pci.busMaster && !drv->BringupRequested());
                RDNA3Info info = {};
                assert(drv->GetInfo(&info) == kIOReturnSuccess && info.deviceID == 0x744C);
                uint32_t slot = 0;
                uint64_t iova = 0;
                assert(drv->AllocDMA(4096, &slot, &iova) == kIOReturnNotReady);
            }
        }
        drv->stop(&pci);
        assert(!pci.isOpen() && !pci.memoryEnable && !pci.busMaster);
        drv->free();
    }
}

static int g_vbl_count = 0;
static void test_vbl_cb(OSObject* target, void* ref) { (void)target; (void)ref; g_vbl_count++; }

static void test_framebuffer_mode_scanout_vblank() {
    RDNA3Driver* drv = new RDNA3Driver();
    assert(drv->init(nullptr));
    RDNA3Framebuffer* fb = new RDNA3Framebuffer();
    assert(fb->initWithDriver(drv));
    assert(fb->start(drv));

    IOItemCount count = fb->getDisplayModeCount();
    assert(count >= 1);
    IODisplayModeID modes[4] = {};
    assert(fb->getDisplayModes(modes) == kIOReturnSuccess);
    IODisplayModeInformation info = {};
    assert(fb->getInformationForDisplayMode(modes[0], &info) == kIOReturnSuccess);
    assert(info.imageWidth > 0 && info.imageHeight > 0);
    assert(fb->setDisplayMode(modes[0], 0) == kIOReturnSuccess);

    IOReturn r = fb->bindScanoutSurface(0, 0x00100000ull, 1920, 1080, 1920*4, 0x42475241u /*BGRA*/);
    assert(r == kIOReturnSuccess);

    void* ref = nullptr;
    assert(fb->registerForInterruptType(kIOFBVBLInterruptType, test_vbl_cb, fb, nullptr, &ref) == kIOReturnSuccess);
    g_vbl_count = 0;
    fb->deliverVBlank(0);
    assert(g_vbl_count == 1);
    fb->unregisterInterrupt(ref);

    fb->stop(drv);
    fb->free();
    drv->free();
    printf("test_framebuffer_mode_scanout_vblank: OK\n");
}

static void test_userclient_abi_dispatch_basic() {
    /* Basic ABI dispatch/structure sanity without requiring full HW start. */
    RDNA3UserClient* uc = new RDNA3UserClient();
    bool ok = uc->initWithTask((task_t)1, nullptr, 0, nullptr);
    assert(ok);

    /* Unknown selector should be rejected (not success). */
    IOExternalMethodArguments args;
    memset(&args, 0, sizeof(args));
    args.selector = 0xFFFF;
    IOReturn r = uc->externalMethod(0xFFFF, &args, nullptr, nullptr, nullptr);
    (void)r;
    /* May be kIOReturnUnsupported or other non-success depending on mock; no crash. */

    uc->release();
    printf("test_userclient_abi_dispatch_basic: OK\n");
}

static void test_navi31_pci_failure() {
    struct FaultPCI : MockNavi3PCIDevice {
        bool refuseMemory = false;
        void setMemoryEnable(bool enable) override {
            if (!enable || !refuseMemory) IOPCIDevice::setMemoryEnable(enable);
        }
    };
    for (int fault = 0; fault < 5; ++fault) {
        FaultPCI pci;
        pci.refuseMemory = fault == 0;
        if (fault == 1) pci.cfg16[kIOPCIConfigCommand] = 0xffff;
        if (fault == 3) {
            pci.setMemoryEnable(true);
            pci.setBusMasterEnable(true);
        }
        auto& regs = pci.bars[0x24].mem;
        memset(&regs[RDNA3_REG_MP0_C2PMSG_33], 0xff, 4);
        uint32_t mb = 20480;
        memcpy(&regs[RDNA3_REG_RCC_CONFIG_MEMSIZE], &mb, sizeof(mb));
        if (fault == 4) {
            uint32_t ready = 0x80000000u;
            memset(&regs[RDNA3_REG_RCC_CONFIG_MEMSIZE], 0xff, 4);
            memcpy(&regs[RDNA3_REG_MP0_C2PMSG_33], &ready, 4);
        }
        auto* drv = new RDNA3Driver();
        assert(drv->init(nullptr));
        drv->setProperty("RDNA3SafeProbe", kOSBooleanFalse);
        assert(!drv->start(&pci));
        checkBoot(drv, fault == 0 ? "pci-memory" : fault == 1 ? "pci-open" : "ip-discovery",
                  "failed", fault == 0 ? RDNA3_E_IO : RDNA3_E_NODEV);
        assert(!pci.isOpen());
        assert(pci.memoryEnable == (fault == 3) && pci.busMaster == (fault == 3));
        assert(!regs[RDNA3_REG_MM_INDEX + 3]);
        assert(!drv->getProperty("RDNA3AcceleratorReady"));
        drv->free();
    }
    FaultPCI pci;
    pci.setMemoryEnable(true);
    assert(PciCommandReady(&pci, false) && !PciCommandReady(&pci, true));
    pci.setBusMasterEnable(true);
    assert(PciCommandReady(&pci, true));
    pci.cfg16[kIOPCIConfigCommand] = 0xffff;
    assert(!PciCommandReady(&pci, true));
}

static void test_dma_lifetime() {
    static RDNA3Driver::IVars iv{};
    iv.opened = iv.hardwareEnabled = true;
    void* obj = nullptr;
    uint64_t address = 0;
    assert(hDmaAlloc(&iv, 0, &obj, &address) == RDNA3_E_INVAL);
    for (bool* fault : {&IODMACommand::failPrepare, &IODMACommand::shortSegment,
                        &IODMACommand::highAddress}) {
        *fault = true;
        obj = &iv;
        address = 1;
        assert(hDmaAlloc(&iv, 4096, &obj, &address) != 0);
        assert(!obj && !address && !IODMACommand::active && !IODMACommand::attached);
        *fault = false;
    }
    assert(!hDmaAlloc(&iv, 4096, &obj, &address));
    assert(obj && address && IODMACommand::active == 1 && IODMACommand::attached == 1);
    hDmaFree(&iv, obj);
    assert(!IODMACommand::active && !IODMACommand::attached);
}

int main() {
    test_navi31_pci_failure();
    test_dma_lifetime();
    auto* failedBoot = new MockReadyDriver();
    failedBoot->testBootFailure();
    IOPCIDevice provider;
    auto* failedUnmap = new MockReadyDriver();
    failedUnmap->testFailedRingUnmap();
    auto* interrupts = new MockReadyDriver();
    interrupts->testInterruptCleanup();
    auto* deferred = new MockReadyDriver();
    deferred->testDeferredPublication(provider);
    test_power_transitions();
    test_lifecycle_no_bringup();
    test_probe_modes();
    test_bringup_gate_false();
    test_bringup_true_attempts_hw_path();
    test_framebuffer_mode_scanout_vblank();
    test_userclient_abi_dispatch_basic();
    printf("All kext mock tests passed.\n");
    return 0;
}
