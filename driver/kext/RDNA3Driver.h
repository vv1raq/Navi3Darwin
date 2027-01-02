#ifndef RDNA3Driver_h
#define RDNA3Driver_h

#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOWorkLoop.h>

class RDNA3Driver : public IOService
{
    OSDeclareDefaultStructors(RDNA3Driver)

public:
    virtual bool init(OSDictionary* dictionary = nullptr) override;
    virtual void free() override;
    virtual bool start(IOService* provider) override;
    virtual void stop(IOService* provider) override;
    virtual IOReturn setPowerState(unsigned long powerStateOrdinal, IOService* whatDevice) override;
    virtual IOReturn newUserClient(task_t owningTask, void* securityID, UInt32 type,
                                   OSDictionary* properties, IOUserClient** handler) override;

    static void InterruptOccurred(OSObject* owner, IOInterruptEventSource* src, int count);

    // Internal API for user clients (in-kernel calls)
    int DiscoverIPs();
    void InitRings();
    bool InitIH();
    void StopIH();	
    bool BringupRequested();
    bool InitPSP();
    int  EnsurePSPRing();
    void ProbeSMU();
    void InitGMC();
    int CompleteDeferredBringup();
    void PublishReadyServices();
    void LoadAllFirmware();
    void StartFirmware();
    void LoadDMUB();
    kern_return_t OpenNative(void* server);
    kern_return_t CopyNativeMemory(void* dmaHandle, IOMemoryDescriptor** mem);
    kern_return_t LoadFirmware(uint32_t slot, uint32_t size);
    kern_return_t LoadFirmwareVram(uint32_t slot, uint32_t size, uint64_t vramOffset);
    kern_return_t GetInfo(void* outInfo);
    kern_return_t ReadReg(uint32_t offset, uint32_t* value);
    kern_return_t AllocDMA(uint64_t size, uint32_t* slot, uint64_t* iova);
    kern_return_t FreeDMA(uint32_t slot);
    kern_return_t GetIPSummary(void* out);
    kern_return_t GetIPEntry(uint32_t index, void* out);
    kern_return_t GetSMUInfo(void* out);
    kern_return_t GetGMCInfo(void* out);
    kern_return_t GetPSPInfo(void* out);
    kern_return_t CopyDMAMemory(uint32_t slot, IOMemoryDescriptor** mem);
    kern_return_t GetRingInfo(void* out);
    kern_return_t AllocRing(uint32_t nslots, uint32_t* index);
    kern_return_t FreeRing(uint32_t index);
    kern_return_t BindRingVmid(uint32_t index, uint32_t vmid);
    kern_return_t Submit(uint32_t ringIndex, uint32_t slot, uint32_t dwordCount);
    kern_return_t GetRingHead(uint32_t ringIndex, uint32_t* wptr);
    kern_return_t WaitFenceSlot(uint32_t slot, uint32_t offsetBytes, uint32_t want, uint32_t timeoutMs);
    kern_return_t SignalFenceSlot(uint32_t slot, uint32_t offsetBytes, uint32_t value);
    kern_return_t LoadGCFirmware(uint32_t slot, uint32_t size, uint32_t kind);
    bool PSPLoadRequested();
    kern_return_t LoadPSPFirmware(uint32_t slot, uint32_t size, uint32_t kind);
    kern_return_t MesMapQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                              uint32_t doorbell, uint64_t mqd, uint64_t wptr,
                              uint64_t pt, uint32_t vmid, uint64_t owner);
    kern_return_t MesRemoveQueue(uint32_t type, uint32_t pipe, uint32_t queue, uint64_t owner);
    kern_return_t MesCreateQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                 uint32_t vmid, uint64_t owner);
    kern_return_t MesDestroyQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                  uint64_t owner);
    kern_return_t MesSuspendQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                  uint64_t owner);
    kern_return_t MesResumeQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                 uint64_t owner);
    kern_return_t MesRemoveQueuesForOwner(uint64_t owner);
    kern_return_t GetDCNInfo(void* out);
    kern_return_t DCNSetScanout(uint32_t pipe, uint64_t mcAddr);
    kern_return_t DCNPageFlip(uint32_t pipe, uint64_t mcAddr, uint32_t waitVblank, void* out);
    kern_return_t DCNGetFlipStatus(uint32_t pipe, void* out);
    kern_return_t DCNGetVblank(uint32_t pipe, void* out);
    kern_return_t DCNWaitVblank(uint32_t pipe, uint32_t timeoutMs, void* out);
    kern_return_t DCNSetMode(const void* in, void* outInfo);
    kern_return_t DCNDisablePipe(uint32_t pipe, uint32_t flags);
    kern_return_t DCNHpdRead(uint32_t hpd, void* out);
    kern_return_t DCNListOutputs(void* out);
    kern_return_t DCNReadEdid(uint32_t auxInst, void* out128);
    kern_return_t GetIHStats(void* out);
    kern_return_t GfxSmoke(uint32_t timeoutMs, uint64_t* fenceOut);
    kern_return_t GetGfxStatus(void* out);
    kern_return_t GfxReset();
    kern_return_t SdmaSmoke(uint32_t instance, uint32_t timeoutMs, uint64_t* fenceOut);
    kern_return_t GetMesStatus(void* out);
    kern_return_t GetSdmaStatus(void* out);
    kern_return_t GPUReset();
    kern_return_t GPURecovery();
    kern_return_t RecoverSource(uint32_t kind, uint32_t instance);

    // Serialization for user-client / N48N entry points.
    void Lock();
    void Unlock();

    static void rdna3_notify_event(RDNA3Driver* self, uint8_t type, uint8_t source,
                                   uint64_t counter, uint64_t* last, bool coalesce);

public:
    struct IVars;
private:
    void BootEvent(const char* stage, const char* state = "begin", int rc = 0);
    int RecordFence(bool sdma, int rc, uint64_t fence);
    bool FailStart(int rc);
    int StopScheduler();
    friend struct RDNA3PowerHardware;
#ifdef RDNA3_MOCK_IOKIT
    friend struct MockReadyDriver;
#endif
    void StopOptionalEngines();
    void ResetRuntimeState();
    void TeardownHardware();
    void RollbackBringup(bool closeProviderResources);
    IVars* ivars = nullptr;
};

#endif

