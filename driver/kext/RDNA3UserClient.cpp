#include <IOKit/IOLib.h>
#include "RDNA3UserClient.h"
#include "RDNA3Shared.h"

OSDefineMetaClassAndStructors(RDNA3UserClient, IOUserClient)

bool RDNA3UserClient::initWithTask(task_t owningTask, void* securityID, UInt32 type,
                                   OSDictionary* properties)
{
    if (!IOUserClient::initWithTask(owningTask, securityID, type, properties))
        return false;
    fTask = owningTask;
    return true;
}

bool RDNA3UserClient::start(IOService* provider)
{
    if (!IOUserClient::start(provider)) return false;
    fDriver = OSDynamicCast(RDNA3Driver, provider);
    if (!fDriver) return false;
    fDriver->retain();
    return true;
}

void RDNA3UserClient::stop(IOService* provider)
{
    if (fDriver) {
        uint64_t owner = (uint64_t)(uintptr_t)fTask;
        if (owner == 0) owner = (uint64_t)(uintptr_t)this;
        (void)fDriver->MesRemoveQueuesForOwner(owner);
    }
    OSSafeReleaseNULL(fDriver);
    IOUserClient::stop(provider);
}

static IOReturn sGetInfo(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3Info info = {};
    IOReturn ret = uc->driver()->GetInfo(&info);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(info)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &info, sizeof(info));
    a->structureOutputSize = sizeof(info);
    return kIOReturnSuccess;
}

static IOReturn sReadReg(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    uint32_t v = 0;
    IOReturn ret = uc->driver()->ReadReg((uint32_t)a->scalarInput[0], &v);
    a->scalarOutput[0] = v;
    a->scalarOutputCount = 1;
    return ret;
}

static IOReturn sAllocDMA(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    uint32_t slot = 0; uint64_t iova = 0;
    IOReturn ret = uc->driver()->AllocDMA(a->scalarInput[0], &slot, &iova);
    if (ret == kIOReturnSuccess) {
        a->scalarOutput[0] = slot;
        a->scalarOutput[1] = iova;
        a->scalarOutputCount = 2;
    }
    return ret;
}

static IOReturn sFreeDMA(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->FreeDMA((uint32_t)a->scalarInput[0]);
}

static IOReturn sGetIPSummary(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3IPSummary sum = {};
    IOReturn ret = uc->driver()->GetIPSummary(&sum);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(sum)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &sum, sizeof(sum));
    a->structureOutputSize = sizeof(sum);
    return kIOReturnSuccess;
}

static IOReturn sGetIPEntry(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3IPEntry e = {};
    IOReturn ret = uc->driver()->GetIPEntry((uint32_t)a->scalarInput[0], &e);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(e)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &e, sizeof(e));
    a->structureOutputSize = sizeof(e);
    return kIOReturnSuccess;
}

static IOReturn sGetSMUInfo(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3SMUInfo info = {};
    IOReturn ret = uc->driver()->GetSMUInfo(&info);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(info)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &info, sizeof(info));
    a->structureOutputSize = sizeof(info);
    return kIOReturnSuccess;
}

static IOReturn sGetGMCInfo(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3GMCInfo info = {};
    IOReturn ret = uc->driver()->GetGMCInfo(&info);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(info)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &info, sizeof(info));
    a->structureOutputSize = sizeof(info);
    return kIOReturnSuccess;
}

static IOReturn sGetPSPInfo(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3PSPInfo info = {};
    IOReturn ret = uc->driver()->GetPSPInfo(&info);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(info)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &info, sizeof(info));
    a->structureOutputSize = sizeof(info);
    return kIOReturnSuccess;
}

static IOReturn sLoadFirmware(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->LoadFirmware((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1]);
}

static IOReturn sLoadFirmwareVram(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->LoadFirmwareVram((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1],
                                           (uint64_t)a->scalarInput[2]);
}

static IOReturn sGetRingInfo(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3RingSummary sum = {};
    IOReturn ret = uc->driver()->GetRingInfo(&sum);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(sum)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &sum, sizeof(sum));
    a->structureOutputSize = sizeof(sum);
    return kIOReturnSuccess;
}

static IOReturn sAllocRing(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    uint32_t index = 0;
    IOReturn ret = uc->driver()->AllocRing((uint32_t)a->scalarInput[0], &index);
    if (ret == kIOReturnSuccess) { a->scalarOutput[0] = index; a->scalarOutputCount = 1; }
    return ret;
}

static IOReturn sFreeRing(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->FreeRing((uint32_t)a->scalarInput[0]);
}

static IOReturn sBindRingVmid(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->BindRingVmid((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1]);
}

static IOReturn sLoadGCFirmware(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->LoadGCFirmware((uint32_t)a->scalarInput[0],
                                        (uint32_t)a->scalarInput[1],
                                        (uint32_t)a->scalarInput[2]);
}

static uint64_t mesOwnerFromClient(RDNA3UserClient* uc)
{
    if (!uc) return 0;
    task_t t = uc->task();
    if (t) return (uint64_t)(uintptr_t)t;
    /* Fallback: stable non-zero owner derived from client pointer. */
    return (uint64_t)(uintptr_t)uc;
}

static IOReturn sMesMapQueue(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->MesMapQueue((uint32_t)a->scalarInput[0],
                                     (uint32_t)a->scalarInput[1],
                                     (uint32_t)a->scalarInput[2],
                                     (uint32_t)a->scalarInput[3],
                                     (uint64_t)a->scalarInput[4],
                                     (uint64_t)a->scalarInput[5],
                                     (uint64_t)a->scalarInput[6],
                                     (uint32_t)a->scalarInput[7],
                                     mesOwnerFromClient(uc));
}

static IOReturn sMesRemoveQueue(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->MesRemoveQueue((uint32_t)a->scalarInput[0],
                                        (uint32_t)a->scalarInput[1],
                                        (uint32_t)a->scalarInput[2],
                                        mesOwnerFromClient(uc));
}

static IOReturn sMesCreateQueue(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->MesCreateQueue((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1],
                                        (uint32_t)a->scalarInput[2], (uint32_t)a->scalarInput[3],
                                        (uint64_t)a->scalarInput[4]);
}

static IOReturn sMesDestroyQueue(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->MesDestroyQueue((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1],
                                         (uint32_t)a->scalarInput[2], (uint64_t)a->scalarInput[3]);
}

static IOReturn sMesSuspendQueue(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->MesSuspendQueue((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1],
                                         (uint32_t)a->scalarInput[2], (uint64_t)a->scalarInput[3]);
}

static IOReturn sMesResumeQueue(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->MesResumeQueue((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1],
                                        (uint32_t)a->scalarInput[2], (uint64_t)a->scalarInput[3]);
}

static IOReturn sSubmit(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->Submit((uint32_t)a->scalarInput[0],
                                (uint32_t)a->scalarInput[1],
                                (uint32_t)a->scalarInput[2]);
}

static IOReturn sGetRingHead(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    uint32_t wptr = 0;
    IOReturn ret = uc->driver()->GetRingHead((uint32_t)a->scalarInput[0], &wptr);
    if (ret == kIOReturnSuccess) { a->scalarOutput[0] = wptr; a->scalarOutputCount = 1; }
    return ret;
}

static IOReturn sGetDCNInfo(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3DCNInfo info = {};
    IOReturn ret = uc->driver()->GetDCNInfo(&info);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(info)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &info, sizeof(info));
    a->structureOutputSize = sizeof(info);
    return kIOReturnSuccess;
}

static IOReturn sDCNSetScanout(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->DCNSetScanout((uint32_t)a->scalarInput[0],
                                       (uint64_t)a->scalarInput[1]);
}

static IOReturn sGetIHStats(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3IHStats stats = {};
    IOReturn ret = uc->driver()->GetIHStats(&stats);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(stats)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &stats, sizeof(stats));
    a->structureOutputSize = sizeof(stats);
    return kIOReturnSuccess;
}

static IOReturn sGfxSmoke(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    uint64_t fence = 0;
    IOReturn ret = uc->driver()->GfxSmoke((uint32_t)a->scalarInput[0], &fence);
    if (ret != kIOReturnSuccess) return ret;
    a->scalarOutput[0] = fence;
    a->scalarOutputCount = 1;
    return kIOReturnSuccess;
}

static IOReturn sGetGfxStatus(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3GfxStatus st = {};
    IOReturn ret = uc->driver()->GetGfxStatus(&st);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(st)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &st, sizeof(st));
    a->structureOutputSize = sizeof(st);
    return kIOReturnSuccess;
}

static IOReturn sGfxReset(OSObject* target, void*, IOExternalMethodArguments*)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->GfxReset();
}

static IOReturn sSdmaSmoke(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    uint64_t fence = 0;
    IOReturn ret = uc->driver()->SdmaSmoke((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1], &fence);
    if (ret != kIOReturnSuccess) return ret;
    a->scalarOutput[0] = fence;
    a->scalarOutputCount = 1;
    return kIOReturnSuccess;
}

static IOReturn sGetMesStatus(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3MesStatus st = {};
    IOReturn ret = uc->driver()->GetMesStatus(&st);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(st)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &st, sizeof(st));
    a->structureOutputSize = sizeof(st);
    return kIOReturnSuccess;
}

static IOReturn sGetSdmaStatus(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3SdmaStatus st = {};
    IOReturn ret = uc->driver()->GetSdmaStatus(&st);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(st)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &st, sizeof(st));
    a->structureOutputSize = sizeof(st);
    return kIOReturnSuccess;
}

static IOReturn sDCNPageFlip(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3DCNFlipStatus st = {};
    IOReturn ret = uc->driver()->DCNPageFlip((uint32_t)a->scalarInput[0], (uint64_t)a->scalarInput[1], (uint32_t)a->scalarInput[2], &st);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(st)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &st, sizeof(st));
    a->structureOutputSize = sizeof(st);
    return kIOReturnSuccess;
}
static IOReturn sDCNGetFlipStatus(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3DCNFlipStatus st = {};
    IOReturn ret = uc->driver()->DCNGetFlipStatus((uint32_t)a->scalarInput[0], &st);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(st)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &st, sizeof(st));
    a->structureOutputSize = sizeof(st);
    return kIOReturnSuccess;
}
static IOReturn sDCNGetVblank(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3DCNVblank v = {};
    IOReturn ret = uc->driver()->DCNGetVblank((uint32_t)a->scalarInput[0], &v);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(v)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &v, sizeof(v));
    a->structureOutputSize = sizeof(v);
    return kIOReturnSuccess;
}
static IOReturn sDCNWaitVblank(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3DCNVblank v = {};
    IOReturn ret = uc->driver()->DCNWaitVblank((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1], &v);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(v)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &v, sizeof(v));
    a->structureOutputSize = sizeof(v);
    return kIOReturnSuccess;
}
static IOReturn sDCNSetMode(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    if (a->structureInputSize < sizeof(RDNA3DCNModeSet)) return kIOReturnBadArgument;
    RDNA3DCNInfo info = {};
    IOReturn ret = uc->driver()->DCNSetMode(a->structureInput, &info);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(info)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &info, sizeof(info));
    a->structureOutputSize = sizeof(info);
    return kIOReturnSuccess;
}
static IOReturn sDCNDisablePipe(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->DCNDisablePipe((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1]);
}
static IOReturn sDCNHpdRead(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3DCNHpd h = {};
    IOReturn ret = uc->driver()->DCNHpdRead((uint32_t)a->scalarInput[0], &h);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(h)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &h, sizeof(h));
    a->structureOutputSize = sizeof(h);
    return kIOReturnSuccess;
}
static IOReturn sDCNListOutputs(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    RDNA3DCNOutputs o = {};
    IOReturn ret = uc->driver()->DCNListOutputs(&o);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(o)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, &o, sizeof(o));
    a->structureOutputSize = sizeof(o);
    return kIOReturnSuccess;
}
static IOReturn sDCNReadEdid(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    uint8_t edid[128] = {};
    IOReturn ret = uc->driver()->DCNReadEdid((uint32_t)a->scalarInput[0], edid);
    if (ret != kIOReturnSuccess) return ret;
    if (a->structureOutputSize < sizeof(edid)) return kIOReturnBadArgument;
    memcpy(a->structureOutput, edid, sizeof(edid));
    a->structureOutputSize = sizeof(edid);
    return kIOReturnSuccess;
}

static IOReturn sGPUReset(OSObject* target, void*, IOExternalMethodArguments*)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->GPUReset();
}

static IOReturn sGPURecovery(OSObject* target, void*, IOExternalMethodArguments*)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->GPURecovery();
}

static IOReturn sRecoverSource(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    return uc->driver()->RecoverSource((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1]);
}

static IOReturn sSubmitIB(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    /* IB submission shares the same path as Submit (ring, dma slot, dword count). */
    return uc->driver()->Submit((uint32_t)a->scalarInput[0], (uint32_t)a->scalarInput[1], (uint32_t)a->scalarInput[2]);
}

static IOReturn sWaitFence(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    /* Minimal fence wait: poll DMA slot value through driver helper (best-effort). */
    uint32_t slot = (uint32_t)a->scalarInput[0];
    uint32_t off  = (uint32_t)a->scalarInput[1];
    uint32_t want = (uint32_t)a->scalarInput[2];
    uint32_t timeoutMs = (uint32_t)(a->scalarInputCount > 4 ? a->scalarInput[4] : 100);
    return uc->driver()->WaitFenceSlot(slot, off, want, timeoutMs);
}

static IOReturn sSignalFence(OSObject* target, void*, IOExternalMethodArguments* a)
{
    auto* uc = OSDynamicCast(RDNA3UserClient, target);
    if (!uc || !uc->driver()) return kIOReturnNotAttached;
    uint32_t slot = (uint32_t)a->scalarInput[0];
    uint32_t off  = (uint32_t)a->scalarInput[1];
    uint32_t val  = (uint32_t)a->scalarInput[2];
    return uc->driver()->SignalFenceSlot(slot, off, val);
}

// Kernel IOExternalMethodDispatch has 5 fields.
#define RDNA3_METHOD(fn, scIn, stIn, scOut, stOut) \
    { (fn), (scIn), (stIn), (scOut), (stOut) }

static const IOExternalMethodDispatch kMethods[] = {
    /* kRDNA3GetInfo         */ RDNA3_METHOD(sGetInfo,          0, 0, 0, sizeof(RDNA3Info)),
    /* kRDNA3ReadReg         */ RDNA3_METHOD(sReadReg,          1, 0, 1, 0),
    /* kRDNA3Reserved2       */ RDNA3_METHOD(nullptr,            0, 0, 0, 0),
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
    /* kRDNA3SubmitIB        */ RDNA3_METHOD(sSubmitIB,         4, 0, 0, 0),
    /* kRDNA3WaitFence       */ RDNA3_METHOD(sWaitFence,        5, 0, 0, 0),
    /* kRDNA3SignalFence     */ RDNA3_METHOD(sSignalFence,      4, 0, 0, 0),
};

static_assert(sizeof(kMethods) / sizeof(kMethods[0]) == kRDNA3SelectorCount,
              "kMethods must have exactly one entry per RDNA3Selector");

IOReturn RDNA3UserClient::externalMethod(uint32_t selector, IOExternalMethodArguments* arguments,
                                         IOExternalMethodDispatch* /*dispatch*/, OSObject* /*target*/,
                                         void* /*reference*/)
{
    if (selector >= kRDNA3SelectorCount || !kMethods[selector].function)
        return kIOReturnUnsupported;
    RDNA3Driver* d = fDriver;
    if (!d) return kIOReturnNotAttached;
    d->Lock();
    IOReturn ret = IOUserClient::externalMethod(selector, arguments,
                                        const_cast<IOExternalMethodDispatch*>(&kMethods[selector]),
                                        this, nullptr);
    d->Unlock();
    if (ret == kIOReturnSuccess &&
        (selector == kRDNA3LoadFirmware || selector == kRDNA3LoadFirmwareVram ||
         selector == kRDNA3LoadGCFirmware))
        d->PublishReadyServices();
    return ret;
}

IOReturn RDNA3UserClient::clientMemoryForType(UInt32 type, IOOptionBits* options,
                                              IOMemoryDescriptor** memory)
{
    RDNA3Driver* d = fDriver;
    if (!d) return kIOReturnNotAttached;
    if (options) *options = 0;
    d->Lock();
    IOReturn ret = d->CopyDMAMemory((uint32_t)type, memory);
    d->Unlock();
    return ret;
}


