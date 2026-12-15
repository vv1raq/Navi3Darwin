#include <os/log.h>
#include <DriverKit/DriverKit.h>

#include "RDNA3UserClient.h"
#include "RDNA3Driver.h"
#include "RDNA3Shared.h"

struct RDNA3UserClient_IVars { RDNA3Driver* driver = nullptr; };

bool RDNA3UserClient::init()
{
    if (!super::init()) return false;
    ivars = IONewZero(RDNA3UserClient_IVars, 1);
    return ivars != nullptr;
}

void RDNA3UserClient::free()
{
    IOSafeDeleteNULL(ivars, RDNA3UserClient_IVars, 1);
    super::free();
}

kern_return_t IMPL(RDNA3UserClient, Start)
{
    kern_return_t ret = Start(provider, SUPERDISPATCH);
    if (ret != kIOReturnSuccess) return ret;
    ivars->driver = OSDynamicCast(RDNA3Driver, provider);
    if (!ivars->driver) return kIOReturnBadArgument;
    ivars->driver->retain();
    return kIOReturnSuccess;
}

kern_return_t IMPL(RDNA3UserClient, Stop)
{
    OSSafeReleaseNULL(ivars->driver);
    return Stop(provider, SUPERDISPATCH);
}

kern_return_t IMPL(RDNA3UserClient, ClientClose)
{
    return Terminate(0);
}

static RDNA3Driver* D(OSObject* t) { return ((RDNA3UserClient*)t)->ivars->driver; }

static kern_return_t sGetInfo(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3Info info = {};
    kern_return_t ret = D(t)->GetInfo(&info);
    if (ret != kIOReturnSuccess) return ret;
    a->structureOutput = OSData::withBytes(&info, sizeof(info));
    return a->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
}

static kern_return_t sReadReg(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    uint32_t v = 0;
    kern_return_t ret = D(t)->ReadReg((uint32_t)a->scalarInput[0], &v);
    a->scalarOutput[0] = v;
    return ret;
}

static kern_return_t sAllocDMA(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    uint32_t slot = 0; uint64_t iova = 0;
    kern_return_t ret = D(t)->AllocDMA(a->scalarInput[0], &slot, &iova);
    if (ret == kIOReturnSuccess) { a->scalarOutput[0] = slot; a->scalarOutput[1] = iova; }
    return ret;
}

static kern_return_t sFreeDMA(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->FreeDMA((uint32_t)a->scalarInput[0]);
}

static kern_return_t sGetIPSummary(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3IPSummary sum = {};
    kern_return_t ret = D(t)->GetIPSummary(&sum);
    if (ret != kIOReturnSuccess) return ret;
    a->structureOutput = OSData::withBytes(&sum, sizeof(sum));
    return a->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
}

static kern_return_t sGetIPEntry(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3IPEntry e = {};
    kern_return_t ret = D(t)->GetIPEntry((uint32_t)a->scalarInput[0], &e);
    if (ret != kIOReturnSuccess) return ret;
    a->structureOutput = OSData::withBytes(&e, sizeof(e));
    return a->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
}

static kern_return_t sGetSMUInfo(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3SMUInfo info = {};
    kern_return_t ret = D(t)->GetSMUInfo(&info);
    if (ret != kIOReturnSuccess) return ret;
    a->structureOutput = OSData::withBytes(&info, sizeof(info));
    return a->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
}

static kern_return_t sGetGMCInfo(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3GMCInfo info = {};
    kern_return_t ret = D(t)->GetGMCInfo(&info);
    if (ret != kIOReturnSuccess) return ret;
    a->structureOutput = OSData::withBytes(&info, sizeof(info));
    return a->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
}

static kern_return_t sGetPSPInfo(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3PSPInfo info = {};
    kern_return_t ret = D(t)->GetPSPInfo(&info);
    if (ret != kIOReturnSuccess) return ret;
    a->structureOutput = OSData::withBytes(&info, sizeof(info));
    return a->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
}

static kern_return_t sLoadFirmware(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->LoadFirmware((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1]);
}

static kern_return_t sLoadFirmwareVram(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->LoadFirmwareVram((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1],
                                  (uint64_t)a->scalarInput[2]);
}

static kern_return_t sGetRingInfo(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3RingSummary sum = {};
    kern_return_t ret = D(t)->GetRingInfo(&sum);
    if (ret != kIOReturnSuccess) return ret;
    a->structureOutput = OSData::withBytes(&sum, sizeof(sum));
    return a->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
}

static kern_return_t sAllocRing(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    uint32_t nslots = (uint32_t)a->scalarInput[0];
    uint32_t index = 0;
    kern_return_t ret = D(t)->AllocRing(nslots, &index);
    if (ret == kIOReturnSuccess) a->scalarOutput[0] = index;
    return ret;
}

static kern_return_t sFreeRing(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->FreeRing((uint32_t)a->scalarInput[0]);
}

static kern_return_t sBindRingVmid(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->BindRingVmid((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1]);
}

static kern_return_t sLoadGCFirmware(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->LoadGCFirmware((uint32_t)a->scalarInput[0],
                                (uint32_t)a->scalarInput[1],
                                (uint32_t)a->scalarInput[2]);
}

static kern_return_t sMesMapQueue(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->MesMapQueue((uint32_t)a->scalarInput[0],
                             (uint32_t)a->scalarInput[1],
                             (uint32_t)a->scalarInput[2],
                             (uint32_t)a->scalarInput[3],
                             (uint64_t)a->scalarInput[4],
                             (uint64_t)a->scalarInput[5],
                             (uint64_t)a->scalarInput[6],
                             (uint32_t)a->scalarInput[7]);
}

static kern_return_t sMesRemoveQueue(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->MesRemoveQueue((uint32_t)a->scalarInput[0],
                                (uint32_t)a->scalarInput[1],
                                (uint32_t)a->scalarInput[2]);
}

static const IOUserClientMethodDispatch kMethods[kRDNA3SelectorCount] = {
    { sGetInfo,          0, 0, 0, 0, 0, sizeof(RDNA3Info) },
    { sReadReg,          0, 0, 1, 0, 1, 0 },
    { nullptr,           0, 0, 0, 0, 0, 0 }, // kRDNA3Reserved2
    { sAllocDMA,         0, 0, 1, 0, 2, 0 },
    { sFreeDMA,          0, 0, 1, 0, 0, 0 },
    { sGetIPSummary,     0, 0, 0, 0, 0, sizeof(RDNA3IPSummary) },
    { sGetIPEntry,       0, 0, 1, 0, 0, sizeof(RDNA3IPEntry) },
    { sGetSMUInfo,       0, 0, 0, 0, 0, sizeof(RDNA3SMUInfo) },
    { sGetGMCInfo,       0, 0, 0, 0, 0, sizeof(RDNA3GMCInfo) },
    { sGetPSPInfo,       0, 0, 0, 0, 0, sizeof(RDNA3PSPInfo) },
    { sLoadFirmware,     0, 0, 2, 0, 0, 0 },
    { sLoadFirmwareVram, 0, 0, 3, 0, 0, 0 },
    { sGetRingInfo,      0, 0, 0, 0, 0, sizeof(RDNA3RingSummary) },
    { sAllocRing,        0, 0, 1, 0, 1, 0 },
    { sFreeRing,         0, 0, 1, 0, 0, 0 },
    { sBindRingVmid,    0, 0, 2, 0, 0, 0 },
    { sLoadGCFirmware,   0, 0, 3, 0, 0, 0 },
    { sMesMapQueue,      0, 0, 8, 0, 0, 0 },
    { sMesRemoveQueue,   0, 0, 3, 0, 0, 0 },
};

kern_return_t RDNA3UserClient::ExternalMethod(uint64_t selector,
                                              IOUserClientMethodArguments* arguments,
                                              const IOUserClientMethodDispatch*,
                                              OSObject*, void*)
{
    if (selector >= kRDNA3SelectorCount || !kMethods[selector].function) return kIOReturnUnsupported;
    return super::ExternalMethod(selector, arguments, &kMethods[selector], this, nullptr);
}

kern_return_t IMPL(RDNA3UserClient, CopyClientMemoryForType)
{
    *options = 0;
    return ivars->driver->CopyDMAMemory((uint32_t)type, memory);
}
