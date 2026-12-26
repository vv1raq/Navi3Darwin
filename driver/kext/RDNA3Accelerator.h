#ifndef RDNA3Accelerator_h
#define RDNA3Accelerator_h

#include <IOKit/IOService.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>

// IOAccelerator is the IOGraphics base class matched by Metal/WindowServer.
// TODO: verify header path for your target SDK/KDK:
//   - Preferred (KDK): <IOKit/graphics/IOAccelerator.h>
//   - Some SDK layouts: <IOKit/IOAccelerator.h>
// Check:
//   find /Library/Developer/KDKs -name IOAccelerator.h
// "IOAcceleratorES" is NOT a C++ class name; use IOAccelerator (or IOGraphicsAccelerator2 on some stacks).
#include <IOKit/graphics/IOAccelerator.h>

/*
 * RDNA3Accelerator — lightweight accelerator nub (variant A1).
 *
 * Personality-based matching only:
 * - Info.plist declares IOProviderClass=RDNA3Driver, IOMatchCategory=IOAcceleratorES (TODO verify).
 * - IOKit instantiates this class after RDNA3Driver publishes registerService().
 * - No manual alloc/init/attach in RDNA3Driver.cpp (that would create a duplicate).
 *
 * This class does NOT own hardware; RDNA3Driver (PCI, IOService) does.
 *
 * === IOUserClient / IOAccel virtuals (TODO: verify on target macOS) ===
 * If you re-enable IOUserClientClass=IOAccelerationUserClient, IOGraphics/IOAccel
 * may require accelerator-side shared memory and method handlers. The exact set is
 * version-specific. Inspect KDK headers on the target macOS:
 *   grep -R "class IOAccelerator" /Library/Developer/KDKs/<KDK>/.../IOKit/graphics
 *   grep -R "class IOGraphicsAccelerator2" /Library/Developer/KDKs/<KDK>/.../IOKit/graphics
 *   grep -R "virtual" /Library/Developer/KDKs/<KDK>/.../IOKit/graphics/IOAccelerator.h
 *
 * Commonly relevant methods (signatures vary; DO NOT guess blindly):
 *   - createShared(info) / getShared() style shared-memory setup
 *   - IOAccel memory/context create/destroy handlers
 *   - getCurrentDisplayMode / framebuffer-related hooks (if subclassing IOGraphicsAccelerator2)
 *
 * For first bring-up (node visibility + Metal plugin discovery) keep
 * IOUserClientClass out of Info.plist and do not expose IOAccel user client.
 */
class RDNA3Accelerator : public IOAccelerator
{
    OSDeclareDefaultStructors(RDNA3Accelerator)

public:
    virtual bool init(OSDictionary* dictionary = nullptr) override;
    virtual void free() override;
    virtual bool start(IOService* provider) override;
    virtual void stop(IOService* provider) override;

    // Minimal shared-memory hook for future IOAccel/WindowServer user-client wiring.
    // Real IOAccelerationUserClient integration requires target-macOS KDK signatures.
    virtual IOMemoryDescriptor* getSharedMemoryDescriptor();

    // TODO: verify on target macOS/KDK whether IOAccelerator requires additional
    // pure/expected virtual methods for your OS version. Add stubs only with
    // signatures copied from the matching KDK headers.
    // Example checks:
    //   nm -gU <KDK>/System/Library/Extensions/IOGraphicsFamily.kext/IOGraphicsFamily | grep IOAccelerator | c++filt
    //   class-dump /System/Library/Extensions/AMDRadeonX6000.kext/... (reference)

private:
    IOBufferMemoryDescriptor* fSharedMemory = nullptr;
};

#endif /* RDNA3Accelerator_h */
