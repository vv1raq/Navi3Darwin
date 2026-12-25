#pragma once
#include "IOTypes.h"
#include "../libkern/c++/OSObject.h"
#include <vector>
#include <stdlib.h>
#include <string.h>

class IOMemoryMap : public OSObject {
    void* vaddr = nullptr; size_t len = 0;
public:
    IOMemoryMap(void* v, size_t l): vaddr(v), len(l) {}
    virtual IOVirtualAddress getVirtualAddress() const { return (IOVirtualAddress)(uintptr_t)vaddr; }
    virtual uint64_t getLength() const { return len; }
    void* getAddress() const { return vaddr; }
};

struct IOPhysicalRange { IOPhysicalAddress address; IOPhysicalLength length; };

class IOMemoryDescriptor : public OSObject {
protected:
    IOOptionBits opts = 0;
public:
    virtual IOReturn prepare() { return kIOReturnSuccess; }
    virtual IOReturn complete() { return kIOReturnSuccess; }
    virtual uint64_t getLength() const { return _len; }
    virtual bool getPhysicalAddressSegment(void* /*cursor*/, IOAddressSegment* /*seg*/, IOByteCount64* /*len*/ ) { return false; }
    virtual void* getVirtualSegment(uint64_t offset, uint64_t* len) { (void)offset; (void)len; return nullptr; }
    virtual IOPhysicalAddress getPhysicalAddress() { return _phys; }
    virtual IOByteCount64 readBytes(uint64_t offset, void* bytes, IOByteCount64 length) {
        uint64_t l = 0; void* p = getVirtualSegment(offset, &l); if(!p) return 0;
        if(length > l) { length = l; }
        memcpy(bytes, p, (size_t)length);
        return length;
    }
    virtual IOByteCount64 writeBytes(uint64_t offset, const void* bytes, IOByteCount64 length) {
        uint64_t l = 0; void* p = getVirtualSegment(offset, &l); if(!p) return 0;
        if(length > l) { length = l; }
        memcpy(p, bytes, (size_t)length);
        return length;
    }
    static IOMemoryDescriptor* withPhysicalAddress(IOPhysicalAddress address, IOPhysicalLength length, IOOptionBits direction) {
        (void)direction;
        auto* d = new IOMemoryDescriptor();
        d->_phys = address; d->_len = length; d->_ext = true;
        return d;
    }
    IOPhysicalAddress _phys = 0; IOPhysicalLength _len = 0; bool _ext = false;
};
