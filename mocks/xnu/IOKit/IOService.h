#include <stdint.h>
#pragma once
#define RDNA3_MOCK_IOKIT 1
#define IOPMAckImplied 0
#define kIOPMAckImplied 0
#define kIOPMCapabilityOff 0
#define kIOPMPowerOn 0x00000002
#define kIOPMLowPower 0x00010000
#define kIOPMDeviceUsable 0x00008000
#define kIOPMPowerStateVersion1 1
struct IOPMPowerState { uint32_t version; uint32_t capabilityFlags; uint32_t outputPowerCharacter; uint32_t inputPowerRequirement; uint32_t staticPower; uint32_t stateOrder; uint32_t powerToAttain; uint32_t timeToAttain; uint32_t settleUpTime; uint32_t timeToLower; uint32_t settleDownTime; uint32_t powerDomainBudget; };
#include "../mach/mach_types.h"
#include "../libkern/c++/OSObject.h"
#include "IOWorkLoop.h"
#include "IOInterruptEventSource.h"
#include "OSDictionary.h"
#include "OSString.h"
#include "OSArray.h"
#include "IOTypes.h"
#include <map>
#include <string>

class IOService : public OSObject {
protected:
    OSDictionary* properties = nullptr;
    IOService* provider = nullptr;
public:
    using OSObject::init;
    IOService() { properties = OSDictionary::withCapacity(4); }
    ~IOService() override { if(properties) properties->release(); }
    virtual bool init(OSDictionary* dict = nullptr) {
        if(dict) { dict->retain(); if(properties) properties->release(); properties = dict; }
        return OSObject::init();
    }
    virtual void free() override { if(properties){ properties->release(); properties=nullptr; } OSObject::free(); }
    virtual bool start(IOService* prov) { provider = prov; if(provider) provider->retain(); return true; }
    virtual void stop(IOService* prov) { (void)prov; if(provider){ provider->release(); provider=nullptr; } }
    virtual bool attach(IOService* prov) { provider = prov; if(provider) provider->retain(); return true; }
    virtual void detach(IOService* prov) { (void)prov; if(provider){ provider->release(); provider=nullptr; } }
    virtual void registerService() {}
    virtual const char* getName() const { return "IOService"; }
    virtual IOWorkLoop* getWorkLoop() const { return nullptr; }
    virtual IOReturn setProperties(OSObject*) { return kIOReturnUnsupported; }
    virtual IOReturn newUserClient(task_t, void*, UInt32, OSDictionary*, class IOUserClient**) { return kIOReturnUnsupported; }
    virtual IOReturn setPowerState(unsigned long, IOService*) { return kIOReturnSuccess; }
    virtual void registerPowerDriver(IOService*, IOPMPowerState* /*states*/, unsigned long /*n*/) {}
    virtual void joinPMtree(IOService*) {}
    virtual void PMinit() {}
    virtual void PMstop() {}
    IOService* openClient = nullptr;
    virtual bool isOpen(const IOService* client = nullptr) const {
        return openClient && (!client || client == openClient);
    }
    virtual bool open(IOService* client, IOOptionBits = 0) {
        if (openClient && openClient != client) return false;
        openClient = client;
        return true;
    }
    virtual void close(IOService* client, IOOptionBits = 0) {
        if (openClient == client) openClient = nullptr;
    }
    void removeProperty(const char* key) { if (properties) properties->removeObject(key); }
    virtual void retain() override { OSObject::retain(); }
    virtual void release() override { OSObject::release(); }
    OSObject* getProperty(const char* key) const { return properties ? properties->getObject(key) : nullptr; }
    virtual bool setProperty(const char* key, OSObject* v) { if(!properties) properties = OSDictionary::withCapacity(4); return properties->setObject(key, v); }
    bool setProperty(const char* key, bool v) {
        // Must not store a stack OSObject in the dictionary (retained/released).
        return setProperty(key, v ? static_cast<OSObject*>(kOSBooleanTrue) : static_cast<OSObject*>(kOSBooleanFalse));
    }
    // Added for A1: real IOKit has setProperty(const char*, const char*).
    // Needed by RDNA3Driver.cpp / RDNA3Accelerator.cpp mock build.
    bool setProperty(const char* key, const char* v) {
        if (!key || !v) return false;
        OSString* s = OSString::withCString(v);
        if (!s) return false;
        bool ok = setProperty(key, static_cast<OSObject*>(s));
        s->release();
        return ok;
    }
    // Added for A1: real IOKit has setProperty(const char*, uint64_t, int).
    bool setProperty(const char* key, uint64_t v, int /*bits*/) {
        if (!key) return false;
        OSNumber* n = OSNumber::withNumber(v, 64);
        if (!n) return false;
        bool ok = setProperty(key, static_cast<OSObject*>(n));
        n->release();
        return ok;
    }
    // Added for A1: real IOKit has getRegistryEntryID().
    uint64_t getRegistryEntryID(void) { return registryID; }
    void setRegistryEntryID(uint64_t id) { registryID = id; }
    // Added for A1: real IOKit has copyProperty().
    OSObject* copyProperty(const char* key) { return getProperty(key); }
    virtual IOReturn messageClients(UInt32 type, void* argument = nullptr, uint32_t argumentSize = 0) { (void)type; (void)argument; (void)argumentSize; return kIOReturnSuccess; }
private:
    uint64_t registryID = 0;
};

#define OSTypeAlloc(cls) new cls()
