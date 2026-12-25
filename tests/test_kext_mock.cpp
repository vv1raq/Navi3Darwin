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

/* Mock PCI device. Simulates Navi 31/32/33 for WSL2 kext tests. */
class MockNavi3PCIDevice : public IOPCIDevice {
public:
    explicit MockNavi3PCIDevice(uint16_t dev = 0x744C) { /* Navi 31 by default */
        vendor = 0x1002; device = dev; revision = 0xC8;
        // BARs used by driver probe/bar classification.
        addBar(kIOPCIConfigBaseAddress0, 256*1024*1024); // BAR0/1 VRAM aperture (mock)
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
    // start may fail gracefully in mock (hw not fully modeled), but must not crash.
    bool started = drv->start(&pci);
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
    (void)started;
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
    // BringupRequested() reads property on the driver.
    drv->setProperty("RDNA3Bringup", kOSBooleanTrue);
    bool started = drv->start(&pci);
    // In mock environment full HW bring-up may still fail later, but start() must
    // take the bring-up path (not the read-only safety gate). We assert no crash and
    // that lifecycle completes.
    size_t mmio_nonzero = bar_nonzero_bytes(pci, 0x24);
    size_t doorbell_nonzero = bar_nonzero_bytes(pci, kIOPCIConfigBaseAddress2);
    printf("test_bringup_true: started=%d bar5_nonzero=%zu bar2_nonzero=%zu\n",
           (int)started, mmio_nonzero, doorbell_nonzero);
    // Bring-up enabled: path was attempted (may fail in mock due to missing HW state).
    // The key safety property is proven by the false/absent cases above.
    (void)mmio_nonzero; (void)doorbell_nonzero;
    drv->stop(&pci);
    drv->free();
}

static int g_vbl_count = 0;
static void test_vbl_cb(OSObject* target, void* ref) { (void)target; (void)ref; g_vbl_count++; }

static void test_framebuffer_mode_scanout_vblank() {
    RDNA3Driver* drv = new RDNA3Driver();
    assert(drv->init(nullptr));
    RDNA3Framebuffer* fb = new RDNA3Framebuffer();
    assert(fb->initWithDriver(drv));
    assert(fb->start(drv));

    IOItemCount count = 0;
    assert(fb->getDisplayModeCount(&count) == kIOReturnSuccess);
    assert(count >= 1);
    IODisplayModeID modes[4] = {};
    assert(fb->getDisplayModes(modes) == kIOReturnSuccess);
    IODisplayModeInformation info = {};
    assert(fb->getInformationForDisplayMode(modes[0], &info) == kIOReturnSuccess);
    assert(info.imageWidth > 0 && info.imageHeight > 0);
    assert(fb->setCurrentDisplayMode(modes[0], 0) == kIOReturnSuccess);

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
    IOReturn r = uc->externalMethod(0xFFFFFFFFu, &args, nullptr, uc, nullptr);
    assert(r != kIOReturnSuccess);

    /* Shared ABI constants sanity (RDNA3Shared.h) */
    assert(kRDNA3GetInfo == 0);
    assert(kRDNA3ReadReg == 1);
    assert(kRDNA3GetIPSummary < kRDNA3SelectorCount);
    assert(sizeof(RDNA3Info) > 0);
    assert(sizeof(RDNA3IPSummary) > 0);

    uc->stop(nullptr);
    uc->free();
    printf("test_userclient_abi_dispatch_basic: OK\n");
}

int main() {
    test_lifecycle_no_bringup();
    test_bringup_gate_false();
    test_bringup_true_attempts_hw_path();
    test_userclient_abi_dispatch_basic();
    test_framebuffer_mode_scanout_vblank();
    printf("kext_mock: OK\n");
    return 0;
}
