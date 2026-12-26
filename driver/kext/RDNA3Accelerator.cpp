#include "RDNA3Accelerator.h"

#include <IOKit/IOLib.h>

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
    IOAccelerator::free();
}

bool RDNA3Accelerator::start(IOService* provider)
{
    if (!IOAccelerator::start(provider)) {
        IOLog("RDNA3Accel: IOAccelerator::start failed\n");
        return false;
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
    IOAccelerator::stop(provider);
}
