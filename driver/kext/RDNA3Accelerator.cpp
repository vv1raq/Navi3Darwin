#include "RDNA3Accelerator.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IORegistryEntry.h>

OSDefineMetaClassAndStructors(RDNA3Accelerator, RDNA3_ACCELERATOR_BASE_CLASS)

static constexpr uint32_t kRDNA3AccelSharedMemoryType = 0;
static constexpr uint64_t kRDNA3AccelSharedMemorySize = 0x4000; // 16 KiB placeholder

bool RDNA3Accelerator::init(OSDictionary* dictionary)
{
    if (!RDNA3_ACCELERATOR_BASE_CLASS::init(dictionary)) {
        return false;
    }
    fProviderDriver = nullptr;
    fSharedMemory = nullptr;
    fRegistryID = 0;
    return true;
}

void RDNA3Accelerator::free()
{
    OSSafeReleaseNULL(fSharedMemory);
    fProviderDriver = nullptr;
    RDNA3_ACCELERATOR_BASE_CLASS::free();
}

bool RDNA3Accelerator::start(IOService* provider)
{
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

    // Pre-create a small shared memory descriptor so clients probing shared
    // memory types see a valid object. This is a conservative placeholder until
    // the target IOAccel shared-memory contract is fully implemented.
    (void)createSharedMemory(kRDNA3AccelSharedMemoryType, 0, kRDNA3AccelSharedMemorySize, nullptr);

    registerService();
    IOLog("RDNA3Accelerator::start registerService done (registryID=0x%llx)\n",
          (unsigned long long)fRegistryID);
    return true;
}

void RDNA3Accelerator::stop(IOService* provider)
{
    IOLog("RDNA3Accelerator::stop\n");
    OSSafeReleaseNULL(fSharedMemory);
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

IOReturn RDNA3Accelerator::createSharedMemory(UInt32 type, IOOptionBits /*options*/,
                                              UInt64 size, IOMemoryDescriptor** memory)
{
    if (type != kRDNA3AccelSharedMemoryType) {
        return kIOReturnUnsupported;
    }
    if (size == 0) {
        size = kRDNA3AccelSharedMemorySize;
    }
    if (!fSharedMemory) {
        IOBufferMemoryDescriptor* buf = IOBufferMemoryDescriptor::withOptions(
            kIOMemoryKernelUserShared | kIODirectionInOut, (vm_size_t)size);
        if (!buf) {
            return kIOReturnNoMemory;
        }
        // Zero memory for deterministic defaults.
        void* p = buf->getBytesNoCopy();
        if (p) {
            bzero(p, (size_t)buf->getLength());
        }
        fSharedMemory = buf;
    }
    if (memory) {
        fSharedMemory->retain();
        *memory = fSharedMemory;
    }
    return kIOReturnSuccess;
}

IOReturn RDNA3Accelerator::getSharedMemory(UInt32 type, IOMemoryDescriptor** memory)
{
    if (type != kRDNA3AccelSharedMemoryType || !fSharedMemory || !memory) {
        return kIOReturnUnsupported;
    }
    fSharedMemory->retain();
    *memory = fSharedMemory;
    return kIOReturnSuccess;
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
