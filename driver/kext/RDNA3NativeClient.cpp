// KEXT shim over driver/native/rdna3_n48n.c. Ported from the DriverKit (DEXT) implementation.
#include <IOKit/IOLib.h>
#include "RDNA3NativeClient.h"
#include "rdna3_n48n.h"

OSDefineMetaClassAndStructors(RDNA3NativeClient, IOUserClient)

bool RDNA3NativeClient::initWithTask(task_t owningTask, void* securityID, UInt32 type,
                                     OSDictionary* properties)
{
    if (!IOUserClient::initWithTask(owningTask, securityID, type, properties))
        return false;
    fTask = owningTask;
    return true;
}

bool RDNA3NativeClient::start(IOService* provider)
{
    if (!IOUserClient::start(provider)) return false;
    fDriver = OSDynamicCast(RDNA3Driver, provider);
    if (!fDriver) return false;
    fDriver->retain();
    fSrv = (rdna3_n48n_t*)IOMallocZero(sizeof(rdna3_n48n_t));
    if (!fSrv) {
        OSSafeReleaseNULL(fDriver);
        return false;
    }
    kern_return_t kr = fDriver->OpenNative(fSrv);
    if (kr != kIOReturnSuccess) {
        IOFree(fSrv, sizeof(rdna3_n48n_t));
        fSrv = nullptr;
        OSSafeReleaseNULL(fDriver);
        return false;
    }
    return true;
}

void RDNA3NativeClient::stop(IOService* provider)
{
    if (fSrv && fSrv->vmid) {
        int rc = rdna3_n48n_close(fSrv);
        if (rc) {
            IOLog("RDNA3: N48N close failed %d, memory leaked on purpose\n", rc);
            fSrv = nullptr;       // the GPU may still use what it describes
        }
    }
    if (fSrv) {
        IOFree(fSrv, sizeof(rdna3_n48n_t));
        fSrv = nullptr;
    }
    OSSafeReleaseNULL(fDriver);
    IOUserClient::stop(provider);
}

IOReturn RDNA3NativeClient::externalMethod(uint32_t selector, IOExternalMethodArguments* a,
                                           IOExternalMethodDispatch* /*dispatch*/,
                                           OSObject* /*target*/, void* /*reference*/)
{
    if (!fSrv || !fDriver) return kIOReturnNotReady;

    // Every input of this ABI is at most 4096 bytes, so it arrives inline.
    if (a->structureInputDescriptor) return kIOReturnBadArgument;
    const void* in = a->structureInput;
    size_t inSize = a->structureInputSize;

    uint8_t out[sizeof(n48n_info)];
    size_t outSize = a->structureOutputDescriptor ? 0 :
                     ((a->structureOutputSize < sizeof(out)) ? (size_t)a->structureOutputSize : sizeof(out));
    uint32_t nout = a->scalarOutput ? a->scalarOutputCount : 0;

    fDriver->Lock();
    uint32_t kr = rdna3_n48n_call(fSrv, selector,
                                  a->scalarInput, a->scalarInputCount, in, inSize,
                                  a->scalarOutput, &nout, out, &outSize);
    fDriver->Unlock();
    if (kr != RDNA3_KR_SUCCESS) return (IOReturn)kr;

    a->scalarOutputCount = nout;
    if (outSize) {
        if (a->structureOutputDescriptor) return kIOReturnBadArgument;
        if (a->structureOutputSize < outSize) return kIOReturnBadArgument;
        memcpy(a->structureOutput, out, outSize);
        a->structureOutputSize = (uint32_t)outSize;
    }
    return kIOReturnSuccess;
}

IOReturn RDNA3NativeClient::clientMemoryForType(UInt32 type, IOOptionBits* options,
                                                IOMemoryDescriptor** memory)
{
    if (!fSrv || !fDriver) return kIOReturnNotAttached;
    fDriver->Lock();
    const rdna3_n48n_bo_t* bo = rdna3_n48n_bo(fSrv, type);
    void* opaque = bo ? bo->opaque : nullptr;
    IOReturn ret = opaque ? fDriver->CopyNativeMemory(opaque, memory) : kIOReturnNotFound;
    fDriver->Unlock();
    if (ret == kIOReturnSuccess && options) *options = 0;
    return ret;
}
