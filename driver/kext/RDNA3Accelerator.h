#ifndef RDNA3Accelerator_h
#define RDNA3Accelerator_h

#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLocks.h>

// NOTE: Target macOS may expect IOAccelerator or IOGraphicsAccelerator2.
// The real base class and required virtual signatures must be confirmed against
// the target KDK/IOGraphicsFamily headers. This implementation keeps the
// conservative IOAccelerator base and exposes the property/registry surface
// that IOGPU/WindowServer typically probes.
//
// If the target stack expects IOGraphicsAccelerator2, switch the base class and
// add the missing virtuals from the matching KDK headers.
#ifndef RDNA3_ACCELERATOR_BASE_CLASS
#define RDNA3_ACCELERATOR_BASE_CLASS IOService
#endif

// Forward declare; on systems where IOAccelerator is available the SDK header
// can be included instead. We keep IOService as the safe compile-time base and
// publish IOAccelerator-family properties explicitly.
class RDNA3Accelerator : public RDNA3_ACCELERATOR_BASE_CLASS
{
    OSDeclareDefaultStructors(RDNA3Accelerator)

public:
    virtual bool init(OSDictionary* dictionary = nullptr) override;
    virtual void free() override;
    virtual bool start(IOService* provider) override;
    virtual void stop(IOService* provider) override;

    // IOService overrides commonly probed by graphics stacks.
    virtual IOReturn newUserClient(task_t owningTask, void* securityID, UInt32 type,
                                   OSDictionary* properties,
                                   IOUserClient** handler) override;
    virtual IOReturn setProperties(OSObject* properties) override;

    // Shared memory / accelerator memory surface. Descriptors are allocated
    // lazily per type, page aligned, and retained by both the accelerator and
    // the caller until the caller releases its reference.
    static constexpr UInt32 kSharedMemoryTypeCount = 8;
    static constexpr UInt64 kDefaultSharedMemorySize = 0x4000;          // 16 KiB
    static constexpr UInt64 kMaxSharedMemorySize = 64ULL * 1024ULL * 1024ULL;
    static constexpr UInt64 kMaxTotalSharedMemorySize = 128ULL * 1024ULL * 1024ULL;
    virtual IOReturn createSharedMemory(UInt32 type, IOOptionBits options,
                                        UInt64 size, IOMemoryDescriptor** memory);
    virtual IOReturn getSharedMemory(UInt32 type, IOMemoryDescriptor** memory);

protected:
    struct SharedMemorySlot {
        IOMemoryDescriptor* memory = nullptr;
        UInt64 size = 0;
    };
    IOReturn allocateSharedMemoryLocked(UInt32 type, IOOptionBits options,
                                        UInt64 size, IOMemoryDescriptor** memory);
    void releaseSharedMemoryLocked();

    // Publishes static accelerator/Metal properties expected by Metal loader.
    virtual void publishAcceleratorProperties();
    virtual void publishMetalCapabilities();
    virtual const char* metalPluginName() const;
    virtual const char* metalPluginClassName() const;

private:
    IOService*          fProviderDriver = nullptr;
    SharedMemorySlot    fSharedMemory[kSharedMemoryTypeCount];
    IOLock*             fSharedMemoryLock = nullptr;
    uint64_t            fRegistryID = 0;
};

#endif /* RDNA3Accelerator_h */
