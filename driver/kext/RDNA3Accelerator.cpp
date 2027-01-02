#include "RDNA3Accelerator.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IORegistryEntry.h>

OSDefineMetaClassAndStructors(RDNA3Accelerator, RDNA3_ACCELERATOR_BASE_CLASS)

static constexpr UInt64 kRDNA3AccelPageSize = 4096;

bool RDNA3Accelerator::init(OSDictionary* dictionary)
{
    if (!RDNA3_ACCELERATOR_BASE_CLASS::init(dictionary)) {
        return false;
    }
    fProviderDriver = nullptr;
    fRegistryID = 0;
    fSharedMemoryLock = IOLockAlloc();
    if (!fSharedMemoryLock) {
        return false;
    }
    for (UInt32 i = 0; i < kSharedMemoryTypeCount; i++) {
        fSharedMemory[i].memory = nullptr;
        fSharedMemory[i].size = 0;
    }
    return true;
}

void RDNA3Accelerator::free()
{
    if (fSharedMemoryLock) {
        IOLockLock(fSharedMemoryLock);
        releaseSharedMemoryLocked();
        IOLockUnlock(fSharedMemoryLock);
        IOLockFree(fSharedMemoryLock);
        fSharedMemoryLock = nullptr;
    }
    if (fProviderDriver) {
        fProviderDriver->release();
        fProviderDriver = nullptr;
    }
    RDNA3_ACCELERATOR_BASE_CLASS::free();
}

bool RDNA3Accelerator::start(IOService* provider)
{
    if (!provider || provider->getProperty("RDNA3AcceleratorReady") != kOSBooleanTrue)
        return false;
    IOLog("RDNA3Accelerator::start provider=%s\n", provider ? provider->getName() : "(null)");

    if (!RDNA3_ACCELERATOR_BASE_CLASS::start(provider)) {
        IOLog("RDNA3Accelerator::start super::start failed\n");
        return false;
    }

    fProviderDriver = provider;
    if (fProviderDriver) {
        fProviderDriver->retain();
        // Keep a stable registry ID for Metal plugin/client matching.
        fRegistryID = fProviderDriver->getRegistryEntryID();
    }

    publishAcceleratorProperties();
    publishMetalCapabilities();

    registerService();
    IOLog("RDNA3Accelerator::start registerService done (registryID=0x%llx)\n",
          (unsigned long long)fRegistryID);
    return true;
}

void RDNA3Accelerator::stop(IOService* provider)
{
    IOLog("RDNA3Accelerator::stop\n");
    if (fSharedMemoryLock) {
        IOLockLock(fSharedMemoryLock);
        releaseSharedMemoryLocked();
        IOLockUnlock(fSharedMemoryLock);
    }
    if (fProviderDriver) {
        fProviderDriver->release();
        fProviderDriver = nullptr;
    }
    RDNA3_ACCELERATOR_BASE_CLASS::stop(provider);
}

IOReturn RDNA3Accelerator::newUserClient(task_t /*owningTask*/, void* /*securityID*/, UInt32 /*type*/,
                                         OSDictionary* /*properties*/, IOUserClient** handler)
{
    // No IOAccel/IOGraphics user client is implemented yet. Returning unsupported
    // is safer than exposing a non-conforming client.
    if (handler) {
        *handler = nullptr;
    }
    return kIOReturnUnsupported;
}

IOReturn RDNA3Accelerator::setProperties(OSObject* /*properties*/)
{
    // Do not allow arbitrary property mutation from user space.
    return kIOReturnUnsupported;
}

void RDNA3Accelerator::releaseSharedMemoryLocked()
{
    for (UInt32 i = 0; i < kSharedMemoryTypeCount; i++) {
        if (fSharedMemory[i].memory) {
            fSharedMemory[i].memory->release();
            fSharedMemory[i].memory = nullptr;
        }
        fSharedMemory[i].size = 0;
    }
}

IOReturn RDNA3Accelerator::allocateSharedMemoryLocked(UInt32 type, IOOptionBits options,
                                                      UInt64 size, IOMemoryDescriptor** memory)
{
    if (memory) {
        *memory = nullptr;
    }
    if (type >= kSharedMemoryTypeCount) {
        return kIOReturnUnsupported;
    }
    if (size == 0) {
        size = kDefaultSharedMemorySize;
    }
    if (size > kMaxSharedMemorySize) {
        return kIOReturnBadArgument;
    }
    UInt64 alignedSize = (size + (kRDNA3AccelPageSize - 1)) & ~(kRDNA3AccelPageSize - 1);
    if (alignedSize == 0 || alignedSize > kMaxSharedMemorySize) {
        return kIOReturnBadArgument;
    }

    SharedMemorySlot& slot = fSharedMemory[type];
    if (slot.memory && slot.size >= alignedSize) {
        if (memory) {
            slot.memory->retain();
            *memory = slot.memory;
        }
        return kIOReturnSuccess;
    }
    // Bound kernel wired memory across all exported surfaces. Replacing a
    // descriptor can leave old mappings retained by clients, so do not grow
    // an existing slot while those clients may still hold it.
    UInt64 otherBytes = 0;
    for (UInt32 i = 0; i < kSharedMemoryTypeCount; ++i) {
        if (i == type) continue;
        if (fSharedMemory[i].size > kMaxTotalSharedMemorySize - otherBytes)
            return kIOReturnNoResources;
        otherBytes += fSharedMemory[i].size;
    }
    if (alignedSize > kMaxTotalSharedMemorySize - otherBytes)
        return kIOReturnNoResources;
    if (slot.memory) {
        return kIOReturnNoResources;
    }

    IOOptionBits allocOptions = kIOMemoryKernelUserShared | kIODirectionInOut | options;
    IOBufferMemoryDescriptor* buf = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, allocOptions, (vm_size_t)alignedSize, (vm_offset_t)kRDNA3AccelPageSize);
    if (!buf) {
        return kIOReturnNoMemory;
    }
    buf->setLength((vm_size_t)alignedSize);
    void* bytes = buf->getBytesNoCopy();
    if (!bytes) {
        buf->release();
        return kIOReturnNoMemory;
    }
    memset(bytes, 0, (size_t)alignedSize);

    IOMemoryDescriptor* previous = slot.memory;
    slot.memory = buf;
    slot.size = alignedSize;
    if (memory) {
        buf->retain();
        *memory = buf;
    }
    if (previous) {
        previous->release();
    }
    return kIOReturnSuccess;
}

IOReturn RDNA3Accelerator::createSharedMemory(UInt32 type, IOOptionBits options,
                                              UInt64 size, IOMemoryDescriptor** memory)
{
    if (!fSharedMemoryLock) {
        if (memory) {
            *memory = nullptr;
        }
        return kIOReturnNotReady;
    }
    if (type >= kSharedMemoryTypeCount) {
        if (memory) {
            *memory = nullptr;
        }
        return kIOReturnUnsupported;
    }

    IOLockLock(fSharedMemoryLock);
    IOReturn rc = allocateSharedMemoryLocked(type, options, size, memory);
    UInt64 type0Size = (rc == kIOReturnSuccess && fSharedMemory[0].memory) ? fSharedMemory[0].size : 0;
    IOLockUnlock(fSharedMemoryLock);

    if (type == 0 && type0Size != 0) {
        setProperty("IOAccelSharedMemorySize", type0Size, 64);
    }
    return rc;
}

IOReturn RDNA3Accelerator::getSharedMemory(UInt32 type, IOMemoryDescriptor** memory)
{
    if (!memory) {
        return kIOReturnBadArgument;
    }
    *memory = nullptr;
    if (!fSharedMemoryLock) {
        return kIOReturnNotReady;
    }
    if (type >= kSharedMemoryTypeCount) {
        return kIOReturnUnsupported;
    }

    IOLockLock(fSharedMemoryLock);
    IOReturn rc = allocateSharedMemoryLocked(type, 0, kDefaultSharedMemorySize, memory);
    UInt64 type0Size = (rc == kIOReturnSuccess && fSharedMemory[0].memory) ? fSharedMemory[0].size : 0;
    IOLockUnlock(fSharedMemoryLock);

    if (type == 0 && type0Size != 0) {
        setProperty("IOAccelSharedMemorySize", type0Size, 64);
    }
    return rc;
}

const char* RDNA3Accelerator::metalPluginName() const
{
    // Keep plugin name stable and aligned with Info.plist.
    return "Navi3MetalPlugin";
}

const char* RDNA3Accelerator::metalPluginClassName() const
{
    return "Navi3MetalDevice";
}

void RDNA3Accelerator::publishAcceleratorProperties()
{
    // Core Metal plugin keys.
    setProperty("MetalPluginName", metalPluginName());
    setProperty("MetalPluginClassName", metalPluginClassName());

    // Common accelerator identity keys probed by graphics stacks.
    setProperty("IOAcceleratorFamily", true);
    setProperty("IOClass", "RDNA3Accelerator");
    setProperty("IOGVACodec", "Navi3");
    setProperty("IOGVABundleName", "Navi3MetalPlugin");

    // Conservative IOAccel identity values. Real values should be matched to
    // target macOS expectations (ioreg comparison against a working node).
    // Type 0 is used as a placeholder; do not treat as a validated Apple ID.
    OSArray* types = OSArray::withCapacity(1);
    if (types) {
        OSNumber* t0 = OSNumber::withNumber((uint64_t)0, 64);
        if (t0) {
            types->setObject(t0);
            t0->release();
        }
        setProperty("IOAccelTypes", types);
        types->release();
    }
    setProperty("IOAccelIndex", (uint64_t)0, 64);
    setProperty("IOAccelRevision", (uint64_t)1, 64);

    // Report registry ID under common key names used by Metal clients.
    if (fRegistryID == 0 && fProviderDriver) {
        fRegistryID = fProviderDriver->getRegistryEntryID();
    }
    if (fRegistryID != 0) {
        setProperty("registryID", fRegistryID, 64);
        setProperty("IORegistryEntryID", fRegistryID, 64);
    }

    // Mirror selected provider properties useful for diagnostics/matching.
    if (fProviderDriver) {
        OSObject* vendor = fProviderDriver->copyProperty("vendor-id");
        if (vendor) { setProperty("vendor-id", vendor); vendor->release(); }
        OSObject* device = fProviderDriver->copyProperty("device-id");
        if (device) { setProperty("device-id", device); device->release(); }
        OSObject* revision = fProviderDriver->copyProperty("revision-id");
        if (revision) { setProperty("revision-id", revision); revision->release(); }
        OSObject* name = fProviderDriver->copyProperty("IOName");
        if (name) { setProperty("IOName", name); name->release(); }
        OSObject* model = fProviderDriver->copyProperty("model");
        if (model) { setProperty("model", model); model->release(); }
    }

    // Minimal AGDC/Metal compatibility hints (safe defaults).
    setProperty("AGDCInfo", "Navi3Darwin");
    setProperty("MetalStatisticsName", "Navi3Darwin");
}

void RDNA3Accelerator::publishMetalCapabilities()
{
    // Capability dictionary exposed for diagnostics and for any client that
    // consults registry properties before talking to the Metal plugin.
    OSDictionary* caps = OSDictionary::withCapacity(16);
    if (!caps) {
        return;
    }

    auto setBool = [&](const char* k, bool v) {
        OSBoolean* b = v ? kOSBooleanTrue : kOSBooleanFalse;
        caps->setObject(k, b);
    };
    auto setNum = [&](const char* k, uint64_t v, unsigned bits) {
        OSNumber* n = OSNumber::withNumber(v, bits);
        if (n) { caps->setObject(k, n); n->release(); }
    };
    auto setStr = [&](const char* k, const char* v) {
        OSString* s = OSString::withCString(v);
        if (s) { caps->setObject(k, s); s->release(); }
    };

    setStr("GPUFamily", "AMD RDNA3");
    setStr("MetalPluginName", metalPluginName());
    setStr("MetalPluginClassName", metalPluginClassName());
    setBool("UnifiedMemory", false);
    setBool("Headless", false);
    setBool("LowPower", false);
    setBool("Removable", false);
    setBool("SupportsIOSurface", true);
    setBool("SupportsMetal", true);
    // Conservative feature claims. Real support depends on runtime/plugin/hardware.
    setBool("SupportsArgumentBuffersTier2", false);
    setBool("SupportsRaytracing", false);
    setBool("SupportsMeshShaders", false);
    setNum("MaxBufferLength", 256ULL * 1024ULL * 1024ULL, 64);
    setNum("RecommendedMaxWorkingSetSize", 8ULL * 1024ULL * 1024ULL * 1024ULL, 64);

    setProperty("Navi3MetalCapabilities", caps);
    caps->release();
}
