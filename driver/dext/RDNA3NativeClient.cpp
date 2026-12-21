// Thin DriverKit shim over driver/native/rdna3_n48n.c. NOT COMPILED YET (needs Xcode).
#include <os/log.h>
#include <DriverKit/DriverKit.h>

#include "RDNA3NativeClient.h"
#include "RDNA3Driver.h"
#include "rdna3_n48n.h"

struct RDNA3NativeClient_IVars {
    RDNA3Driver*  driver;
    rdna3_n48n_t* srv;
};

bool RDNA3NativeClient::init()
{
    if (!super::init()) return false;
    ivars = IONewZero(RDNA3NativeClient_IVars, 1);
    return ivars != nullptr;
}

void RDNA3NativeClient::free()
{
    if (ivars) IOSafeDeleteNULL(ivars->srv, rdna3_n48n_t, 1);
    IOSafeDeleteNULL(ivars, RDNA3NativeClient_IVars, 1);
    super::free();
}

kern_return_t IMPL(RDNA3NativeClient, Start)
{
    kern_return_t ret = Start(provider, SUPERDISPATCH);
    if (ret != kIOReturnSuccess) return ret;
    ivars->driver = OSDynamicCast(RDNA3Driver, provider);
    if (!ivars->driver) return kIOReturnBadArgument;
    ivars->driver->retain();
    ivars->srv = IONewZero(rdna3_n48n_t, 1);
    if (!ivars->srv) return kIOReturnNoMemory;
    return ivars->driver->OpenNative(ivars->srv);
}

kern_return_t IMPL(RDNA3NativeClient, Stop)
{
    if (ivars->srv && ivars->srv->vmid) {
        int rc = rdna3_n48n_close(ivars->srv);
        if (rc) {
            os_log(OS_LOG_DEFAULT, "RDNA3: N48N close failed %d, memory leaked on purpose", rc);
            ivars->srv = nullptr;       // the GPU may still use what it describes
        }
    }
    OSSafeReleaseNULL(ivars->driver);
    return Stop(provider, SUPERDISPATCH);
}

kern_return_t RDNA3NativeClient::ExternalMethod(uint64_t selector,
                                                IOUserClientMethodArguments* a,
                                                const IOUserClientMethodDispatch*,
                                                OSObject*, void*)
{
    if (!ivars || !ivars->srv || !ivars->driver || selector > UINT32_MAX)
        return kIOReturnNotReady;

    // Every input of this ABI is at most 4096 bytes, so it arrives inline.
    if (a->structureInputDescriptor) return kIOReturnBadArgument;
    const void* in = a->structureInput ? a->structureInput->getBytesNoCopy() : nullptr;
    size_t inSize = a->structureInput ? a->structureInput->getLength() : 0;

    uint8_t out[sizeof(n48n_info)];
    size_t outSize = a->structureOutputMaximumSize < sizeof(out)
                         ? (size_t)a->structureOutputMaximumSize : sizeof(out);
    uint32_t nout = a->scalarOutput ? a->scalarOutputCount : 0;

    uint32_t kr = rdna3_n48n_call(ivars->srv, (uint32_t)selector,
                                  a->scalarInput, a->scalarInputCount, in, inSize,
                                  a->scalarOutput, &nout, out, &outSize);
    if (kr != RDNA3_KR_SUCCESS) return (kern_return_t)kr;

    a->scalarOutputCount = nout;
    if (outSize) {
        a->structureOutput = OSData::withBytes(out, outSize);
        if (!a->structureOutput) return kIOReturnNoMemory;
    }
    return kIOReturnSuccess;
}

kern_return_t IMPL(RDMA3NativeClient, CopyClientMemoryForType)
{
    if (!ivars || !ivars->srv || !ivars->driver || !memory)
        return kIOReturnNotReady;
    const rdna3_n48n_bo_t* bo = rdna3_n48n_bo(ivars->srv, type);
    void* opaque = bo ? bo->opaque : nullptr;
    kern_return_t ret = opaque ? ivars->driver->CopyNativeMemory(opaque, memory)
                               : kIOReturnNotFound;
    if (ret == kIOReturnSuccess && options) *options = 0;
    return ret;
}
