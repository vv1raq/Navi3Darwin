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
    if (ivars && ivars->driver)
        (void)ivars->driver->MesRemoveQueuesForOwner((uint64_t)(uintptr_t)this);
    OSSafeReleaseNULL(ivars->driver);
    return Stop(provider, SUPERDISPATCH);
}

static RDNA3Driver* D(OSObject* t)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, t);
    return (uc && uc->ivars) ? uc->ivars->driver : nullptr;
}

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

static uint64_t mesOwnerFromClient(OSObject* t)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, t);
    return (uint64_t)(uintptr_t)uc;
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
                             (uint32_t)a->scalarInput[7],
                             mesOwnerFromClient(t));
}

static kern_return_t sMesRemoveQueue(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->MesRemoveQueue((uint32_t)a->scalarInput[0],
                                (uint32_t)a->scalarInput[1],
                                (uint32_t)a->scalarInput[2],
                                mesOwnerFromClient(t));
}

static kern_return_t sMesCreateQueue(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->MesCreateQueue((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1],
                                (uint32_t)a->scalarInput[2], (uint32_t)a->scalarInput[3],
                                (uint64_t)a->scalarInput[4]);
}

static kern_return_t sMesDestroyQueue(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->MesDestroyQueue((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1],
                                 (uint32_t)a->scalarInput[2], (uint64_t)a->scalarInput[3]);
}

static kern_return_t sMesSuspendQueue(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->MesSuspendQueue((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1],
                                 (uint32_t)a->scalarInput[2], (uint64_t)a->scalarInput[3]);
}

static kern_return_t sMesResumeQueue(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->MesResumeQueue((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1],
                                (uint32_t)a->scalarInput[2], (uint64_t)a->scalarInput[3]);
}

static kern_return_t sSubmit(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->Submit((uint32_t)a->scalarInput[0],
                        (uint32_t)a->scalarInput[1],
                        (uint32_t)a->scalarInput[2]);
}

static kern_return_t sGetRingHead(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    uint32_t wptr = 0;
    kern_return_t ret = D(t)->GetRingHead((uint32_t)a->scalarInput[0], &wptr);
    if (ret == kIOReturnSuccess) a->scalarOutput[0] = wptr;
    return ret;
}

static kern_return_t sGetDCNInfo(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3DCNInfo info = {};
    kern_return_t ret = D(t)->GetDCNInfo(&info);
    if (ret != kIOReturnSuccess) return ret;
    a->structureOutput = OSData::withBytes(&info, sizeof(info));
    return a->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
}

static kern_return_t sDCNSetScanout(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->DCNSetScanout((uint32_t)a->scalarInput[0],
                               (uint64_t)a->scalarInput[1]);
}

static kern_return_t sGetIHStats(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3IHStats stats = {};
    kern_return_t ret = D(t)->GetIHStats(&stats);
    if (ret != kIOReturnSuccess) return ret;
    a->structureOutput = OSData::withBytes(&stats, sizeof(stats));
    return a->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
}

static kern_return_t sGfxSmoke(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    uint64_t fence = 0;
    kern_return_t ret = D(t)->GfxSmoke((uint32_t)a->scalarInput[0], &fence);
    if (ret != kIOReturnSuccess) return ret;
    a->scalarOutput[0] = fence;
    a->scalarOutputCount = 1;
    return kIOReturnSuccess;
}

static kern_return_t sGetGfxStatus(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3GfxStatus st = {};
    kern_return_t ret = D(t)->GetGfxStatus(&st);
    if (ret != kIOReturnSuccess) return ret;
    a->structureOutput = OSData::withBytes(&st, sizeof(st));
    return a->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
}

static kern_return_t sGfxReset(OSObject* t, void*, IOUserClientMethodArguments*)
{
    return D(t)->GfxReset();
}

static kern_return_t sSdmaSmoke(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    uint64_t fence = 0;
    kern_return_t ret = D(t)->SdmaSmoke((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1], &fence);
    if (ret != kIOReturnSuccess) return ret;
    a->scalarOutput[0] = fence;
    a->scalarOutputCount = 1;
    return kIOReturnSuccess;
}

static kern_return_t sGetMesStatus(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3MesStatus st = {};
    kern_return_t ret = D(t)->GetMesStatus(&st);
    if (ret != kIOReturnSuccess) return ret;
    a->structureOutput = OSData::withBytes(&st, sizeof(st));
    return a->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
}

static kern_return_t sGetSdmaStatus(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3SdmaStatus st = {};
    kern_return_t ret = D(t)->GetSdmaStatus(&st);
    if (ret != kIOReturnSuccess) return ret;
    a->structureOutput = OSData::withBytes(&st, sizeof(st));
    return a->structureOutput ? kIOReturnSuccess : kIOReturnNoMemory;
}

// IOUserClientMethodDispatch has six fields: function, checkCompletionExists,
// checkScalarInputCount, checkStructureInputSize, checkScalarOutputCount,
// checkStructureOutputSize. Named initializers keep the counts from shifting.
#define RDNA3_METHOD(fn, scIn, stIn, scOut, stOut)                       \
    { .function = (fn), .checkCompletionExists = 0,                      \
      .checkScalarInputCount = (scIn), .checkStructureInputSize = (stIn), \
      .checkScalarOutputCount = (scOut), .checkStructureOutputSize = (stOut) }

// Indexed by RDNA3Selector; one entry per selector (checked by the static_assert below).
static kern_return_t sDCNPageFlip(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3DCNFlipStatus st = {};
    kern_return_t ret = D(t)->DCNPageFlip((uint32_t)a->scalarInput[0], (uint64_t)a->scalarInput[1], (uint32_t)a->scalarInput[2], &st);
    if (ret == kIOReturnSuccess) { memcpy(a->structureOutput, &st, sizeof(st)); a->structureOutputSize = sizeof(st); }
    return ret;
}
static kern_return_t sDCNGetFlipStatus(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3DCNFlipStatus st = {};
    kern_return_t ret = D(t)->DCNGetFlipStatus((uint32_t)a->scalarInput[0], &st);
    if (ret == kIOReturnSuccess) { memcpy(a->structureOutput, &st, sizeof(st)); a->structureOutputSize = sizeof(st); }
    return ret;
}
static kern_return_t sDCNGetVblank(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3DCNVblank v = {};
    kern_return_t ret = D(t)->DCNGetVblank((uint32_t)a->scalarInput[0], &v);
    if (ret == kIOReturnSuccess) { memcpy(a->structureOutput, &v, sizeof(v)); a->structureOutputSize = sizeof(v); }
    return ret;
}
static kern_return_t sDCNWaitVblank(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3DCNVblank v = {};
    kern_return_t ret = D(t)->DCNWaitVblank((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1], &v);
    if (ret == kIOReturnSuccess) { memcpy(a->structureOutput, &v, sizeof(v)); a->structureOutputSize = sizeof(v); }
    return ret;
}
static kern_return_t sDCNSetMode(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    if (a->structureInputSize < sizeof(RDNA3DCNModeSet)) return kIOReturnBadArgument;
    RDNA3DCNInfo info = {};
    kern_return_t ret = D(t)->DCNSetMode(a->structureInput, &info);
    if (ret == kIOReturnSuccess) { memcpy(a->structureOutput, &info, sizeof(info)); a->structureOutputSize = sizeof(info); }
    return ret;
}
static kern_return_t sDCNDisablePipe(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->DCNDisablePipe((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1]);
}
static kern_return_t sDCNHpdRead(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3DCNHpd h = {};
    kern_return_t ret = D(t)->DCNHpdRead((uint32_t)a->scalarInput[0], &h);
    if (ret == kIOReturnSuccess) { memcpy(a->structureOutput, &h, sizeof(h)); a->structureOutputSize = sizeof(h); }
    return ret;
}
static kern_return_t sDCNListOutputs(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    RDNA3DCNOutputs o = {};
    kern_return_t ret = D(t)->DCNListOutputs(&o);
    if (ret == kIOReturnSuccess) { memcpy(a->structureOutput, &o, sizeof(o)); a->structureOutputSize = sizeof(o); }
    return ret;
}
static kern_return_t sDCNReadEdid(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    uint8_t edid[128] = {};
    kern_return_t ret = D(t)->DCNReadEdid((uint32_t)a->scalarInput[0], edid);
    if (ret == kIOReturnSuccess) { memcpy(a->structureOutput, edid, sizeof(edid)); a->structureOutputSize = sizeof(edid); }
    return ret;
}
static kern_return_t sGPUReset(OSObject* t, void*, IOUserClientMethodArguments*) { return D(t)->GPUReset(); }
static kern_return_t sGPURecovery(OSObject* t, void*, IOUserClientMethodArguments*) { return D(t)->GPURecovery(); }
static kern_return_t sRecoverSource(OSObject* t, void*, IOUserClientMethodArguments* a)
{
    return D(t)->RecoverSource((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1]);
}

static const IOUserClientMethodDispatch kMethods[] = {
    /* kRDNA3GetInfo         */ RDNA3_METHOD(sGetInfo,          0, 0, 0, sizeof(RDNA3Info)),
    /* kRDNA3ReadReg         */ RDNA3_METHOD(sReadReg,          1, 0, 1, 0),
    /* kRDNA3Reserved2       */ RDNA3_METHOD(nullptr, 0, 0, 0, 0),
    /* kRDNA3AllocDMA        */ RDNA3_METHOD(sAllocDMA,         1, 0, 2, 0),
    /* kRDNA3FreeDMA         */ RDNA3_METHOD(sFreeDMA,          1, 0, 0, 0),
    /* kRDNA3GetIPSummary    */ RDNA3_METHOD(sGetIPSummary,     0, 0, 0, sizeof(RDNA3IPSummary)),
    /* kRDNA3GetIPEntry      */ RDNA3_METHOD(sGetIPEntry,       1, 0, 0, sizeof(RDNA3IPEntry)),
    /* kRDNA3GetSMUInfo      */ RDNA3_METHOD(sGetSMUInfo,       0, 0, 0, sizeof(RDNA3SMUInfo)),
    /* kRDNA3GetGMCInfo      */ RDNA3_METHOD(sGetGMCInfo,       0, 0, 0, sizeof(RDNA3GMCInfo)),
    /* kRDNA3GetPSPInfo      */ RDNA3_METHOD(sGetPSPInfo,       0, 0, 0, sizeof(RDNA3PSPInfo)),
    /* kRDNA3LoadFirmware    */ RDNA3_METHOD(sLoadFirmware,     2, 0, 0, 0),
    /* kRDNA3LoadFirmwareVram*/ RDNA3_METHOD(sLoadFirmwareVram, 3, 0, 0, 0),
    /* kRDNA3GetRingInfo     */ RDNA3_METHOD(sGetRingInfo,      0, 0, 0, sizeof(RDNA3RingSummary)),
    /* kRDNA3AllocRing       */ RDNA3_METHOD(sAllocRing,        1, 0, 1, 0),
    /* kRDNA3FreeRing        */ RDNA3_METHOD(sFreeRing,         1, 0, 0, 0),
    /* kRDNA3BindRingVmid    */ RDNA3_METHOD(sBindRingVmid,     2, 0, 0, 0),
    /* kRDNA3LoadGCFirmware  */ RDNA3_METHOD(sLoadGCFirmware,   3, 0, 0, 0),
    /* kRDNA3MesMapQueue     */ RDNA3_METHOD(sMesMapQueue,      8, 0, 0, 0),
    /* kRDNA3MesRemoveQueue  */ RDNA3_METHOD(sMesRemoveQueue,   3, 0, 0, 0),
    /* kRDNA3MesCreateQueue  */ RDNA3_METHOD(sMesCreateQueue,   5, 0, 0, 0),
    /* kRDNA3MesDestroyQueue */ RDNA3_METHOD(sMesDestroyQueue,  4, 0, 0, 0),
    /* kRDNA3MesSuspendQueue */ RDNA3_METHOD(sMesSuspendQueue,  4, 0, 0, 0),
    /* kRDNA3MesResumeQueue  */ RDNA3_METHOD(sMesResumeQueue,   4, 0, 0, 0),
    /* kRDNA3Submit          */ RDNA3_METHOD(sSubmit,           3, 0, 0, 0),
    /* kRDNA3GetRingHead     */ RDNA3_METHOD(sGetRingHead,      1, 0, 1, 0),
    /* kRDNA3GetDCNInfo      */ RDNA3_METHOD(sGetDCNInfo,       0, 0, 0, sizeof(RDNA3DCNInfo)),
    /* kRDNA3DCNSetScanout   */ RDNA3_METHOD(sDCNSetScanout,    2, 0, 0, 0),
    /* kRDNA3GetIHStats      */ RDNA3_METHOD(sGetIHStats,       0, 0, 0, sizeof(RDNA3IHStats)),
    /* kRDNA3GfxSmoke        */ RDNA3_METHOD(sGfxSmoke,         1, 0, 1, 0),
    /* kRDNA3GetGfxStatus    */ RDNA3_METHOD(sGetGfxStatus,     0, 0, 0, sizeof(RDNA3GfxStatus)),
    /* kRDNA3GfxReset        */ RDNA3_METHOD(sGfxReset,         0, 0, 0, 0),
    /* kRDNA3SdmaSmoke       */ RDNA3_METHOD(sSdmaSmoke,        2, 0, 1, 0),
    /* kRDNA3GetMesStatus    */ RDNA3_METHOD(sGetMesStatus,     0, 0, 0, sizeof(RDNA3MesStatus)),
    /* kRDNA3GetSdmaStatus   */ RDNA3_METHOD(sGetSdmaStatus,    0, 0, 0, sizeof(RDNA3SdmaStatus)),
    /* kRDNA3DCNPageFlip     */ RDNA3_METHOD(sDCNPageFlip,      3, 0, 0, sizeof(RDNA3DCNFlipStatus)),
    /* kRDNA3DCNGetFlipStatus*/ RDNA3_METHOD(sDCNGetFlipStatus, 1, 0, 0, sizeof(RDNA3DCNFlipStatus)),
    /* kRDNA3DCNGetVblank    */ RDNA3_METHOD(sDCNGetVblank,     1, 0, 0, sizeof(RDNA3DCNVblank)),
    /* kRDNA3DCNWaitVblank   */ RDNA3_METHOD(sDCNWaitVblank,    2, 0, 0, sizeof(RDNA3DCNVblank)),
    /* kRDNA3DCNSetMode      */ RDNA3_METHOD(sDCNSetMode,       0, sizeof(RDNA3DCNModeSet), 0, sizeof(RDNA3DCNInfo)),
    /* kRDNA3DCNDisablePipe  */ RDNA3_METHOD(sDCNDisablePipe,   2, 0, 0, 0),
    /* kRDNA3DCNHpdRead      */ RDNA3_METHOD(sDCNHpdRead,       1, 0, 0, sizeof(RDNA3DCNHpd)),
    /* kRDNA3DCNListOutputs  */ RDNA3_METHOD(sDCNListOutputs,   0, 0, 0, sizeof(RDNA3DCNOutputs)),
    /* kRDNA3DCNReadEdid     */ RDNA3_METHOD(sDCNReadEdid,      1, 0, 0, 128),
    /* kRDNA3GPUReset        */ RDNA3_METHOD(sGPUReset,         0, 0, 0, 0),
    /* kRDNA3GPURecovery     */ RDNA3_METHOD(sGPURecovery,      0, 0, 0, 0),
    /* kRDNA3RecoverSource   */ RDNA3_METHOD(sRecoverSource,    2, 0, 0, 0),
};

static_assert(sizeof(kMethods) / sizeof(kMethods[0]) == kRDNA3SelectorCount,
              "kMethods must have exactly one entry per RDNA3Selector");

kern_return_t RDNA3UserClient::ExternalMethod(uint64_t selector,
                                              IOUserClientMethodArguments* arguments,
                                              const IOUserClientMethodDispatch*,
                                              OSObject*, void*)
{
    if (!ivars || !ivars->driver) return kIOReturnNotAttached;
    if (selector >= kRDNA3SelectorCount || !kMethods[selector].function) return kIOReturnUnsupported;
    return super::ExternalMethod(selector, arguments, &kMethods[selector], this, nullptr);
}

kern_return_t IMPL(RDNA3UserClient, CopyClientMemoryForType)
{
    if (!ivars || !ivars->driver || !memory) return kIOReturnNotAttached;
    if (options) *options = 0;
    return ivars->driver->CopyDMAMemory((uint32_t)type, memory);
}


