#pragma once
#include "../IOService.h"
#include "../IOMemoryDescriptor.h"
#include <map>
#include <vector>

#define kIOPCIConfigCommand 0x04
#define kIOPCIConfigBaseAddress0 0x10
#define kIOPCIConfigBaseAddress1 0x14
#define kIOPCIConfigBaseAddress2 0x18
#define kIOPCIConfigBaseAddress5 0x24
#define kIOPCIMemorySpace 0
#define kIOPCIIOSpace 1

class IODeviceMemory : public OSObject {
    void* vaddr; uint64_t len;
public:
    IODeviceMemory(void* v, uint64_t l): vaddr(v), len(l) {}
    uint64_t getLength() const { return len; }
    IOMemoryMap* map(IOOptionBits = 0) { return new IOMemoryMap(vaddr, (size_t)len); }
};

class IOPCIDevice : public IOService {
public:
    struct Bar { uint64_t size=0; uint8_t space=kIOPCIMemorySpace; std::vector<uint8_t> mem; };
    std::map<uint16_t, uint32_t> cfg32;
    std::map<uint16_t, uint16_t> cfg16;
    std::map<uint8_t, Bar> bars;
    bool busMaster=false, memoryEnable=false;
    uint16_t vendor=0x1002, device=0x7550; uint8_t revision=0;

    virtual uint16_t configRead16(uint16_t offset) { auto it=cfg16.find(offset); return it==cfg16.end()?0:it->second; }
    virtual void configWrite16(uint16_t offset, uint16_t v) { cfg16[offset]=v; }
    virtual uint32_t configRead32(uint16_t offset) { auto it=cfg32.find(offset); return it==cfg32.end()?0:it->second; }
    virtual void configWrite32(uint16_t offset, uint32_t v) { cfg32[offset]=v; }
    virtual void setBusMasterEnable(bool v) {
        busMaster = v;
        auto& command = cfg16[kIOPCIConfigCommand];
        command = v ? command | 4u : command & ~4u;
    }
    virtual void setMemoryEnable(bool v) {
        memoryEnable = v;
        auto& command = cfg16[kIOPCIConfigCommand];
        command = v ? command | 2u : command & ~2u;
    }

    virtual IODeviceMemory* getDeviceMemoryWithRegister(uint8_t reg, IOOptionBits = 0) {
        auto it = bars.find(reg);
        if (it == bars.end()) return nullptr;
        return new IODeviceMemory(it->second.mem.data(), it->second.mem.size());
    }
    IOMemoryMap* mapDeviceMemoryWithRegister(uint8_t reg, IOOptionBits = 0) {
        auto* dm = getDeviceMemoryWithRegister(reg);
        if (!dm) return nullptr;
        auto* m = dm->map();
        dm->release();
        return m;
    }
    Bar& addBar(uint8_t reg, uint64_t size, uint8_t space=kIOPCIMemorySpace) {
        Bar b; b.size=size; b.space=space; b.mem.assign((size_t)size, 0); bars[reg]=std::move(b); return bars[reg];
    }
};
