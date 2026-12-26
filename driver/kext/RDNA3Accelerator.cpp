#include "RDNA3Accelerator.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>

// TODO: verify base class name matches IOGraphics on target macOS (IOAccelerator).
OSDefineMetaClassAndStructors(RDNA3Accelerator, IOAccelerator)

bool RDNA3Accelerator::init(OSDictionary* dictionary)
{
    if (!IOAccelerator::init(dictionary)) {
        return false;
    }
    return true;
}

void RDNA3Accelerator::free()
{
    if (fSharedMemory) {
        fSharedMemory->release();
        fSharedMemory = nullptr;
    }
    IOAccelerator::free();
}

bool RDNA3Accelerator::start(IOService* provider)
{
    if (!IOAccelerator::start(provider)) {
        IOLog("RDNA3Accel: IOAccelerator::start failed\n");
        return false;
    }

    // Minimal shared-memory backing for future IOAccel user-client wiring.
    // Not exposed as IOAccelerationUserClient by default (see Info.plist).
    if (!fSharedMemory) {
        fSharedMemory = IOBufferMemoryDescriptor::withOptions(kIOMemoryKernelUserShared, 4096);
        if (fSharedMemory) {
            bzero(fSharedMemory->getBytesNoCopy(), fSharedMemory->getLength());
            setProperty("IOAccelSharedMemorySize", (UInt64)fSharedMemory->getLength(), 64);
        }
    }

    // IMPORTANT: set properties BEFORE registerService().
    // registerService() publishes this node and triggers IORegistry matching.
    // Metal/IOGraphics read MetalPluginName/ClassName at match time.
    setProperty("MetalPluginName", "Navi3MetalPlugin");
    setProperty("MetalPluginClassName", "Navi3MetalDevice");
    setProperty("IOAcceleratorFamily", true);

    // Compatibility / discovery hints seen on various macOS GPU stacks.
    // TODO: verify which keys are actually required on target macOS by comparing
    // a working accelerator node (AMD/Intel/Apple as available):
    //   ioreg -r -c IOAccelerator -l -w0 | grep -B30 -A160 MetalPluginName
    //   ioreg -r -c IOAcceleratorES -l -w0 | grep -B30 -A160 MetalPluginName
    setProperty("MetalPlugin", "Navi3MetalPlugin");
    setProperty("IOGVABundleName", "Navi3MetalPlugin");      // TODO: verify
    setProperty("IOAccelTypes", "0x0");                      // TODO: verify (some stacks expect IOAccelTypes)
    setProperty("IOAccelIndex", (UInt64)0, 32);              // TODO: verify

    registerService();
    IOLog("RDNA3Accel: registered (provider=%s, MetalPluginName=Navi3MetalPlugin, MetalPluginClassName=Navi3MetalDevice)\n",
          provider ? provider->getName() : "(null)");
    return true;
}

void RDNA3Accelerator::stop(IOService* provider)
{
    IOLog("RDNA3Accel: stop\n");
    if (fSharedMemory) {
        fSharedMemory->release();
        fSharedMemory = nullptr;
    }
    IOAccelerator::stop(provider);
}

IOMemoryDescriptor* RDNA3Accelerator::getSharedMemoryDescriptor()
{
    return fSharedMemory;
}
