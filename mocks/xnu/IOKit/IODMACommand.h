#pragma once
#include "IOMemoryDescriptor.h"
#define kIODMACommandOutputHost64 1
class IODMACommand : public OSObject {
    IOMemoryDescriptor* md = nullptr;
public:
    struct Segment64 { uint64_t fIOVMAddr; uint64_t fLength; };
    enum MappingOptions { kMapped = 0 };
    static IODMACommand* withSpecification(uint32_t, uint32_t, uint64_t, uint32_t, uint64_t, uint32_t) { return new IODMACommand(); }
    static IODMACommand* withSpecification(uint32_t, uint32_t, uint64_t, uint64_t, uint64_t, uint32_t, void*, void*) { return new IODMACommand(); }
    IOReturn setMemoryDescriptor(IOMemoryDescriptor* m) { md = m; if(md) md->retain(); return kIOReturnSuccess; }
    IOReturn prepare(uint64_t=0,uint64_t=0) { return kIOReturnSuccess; }
    IOReturn complete(uint64_t=0,uint64_t=0) { return kIOReturnSuccess; }
    void clearMemoryDescriptor() { if(md){ md->release(); md=nullptr; } }
    IOReturn gen64IOVMSegments(uint64_t* offset, Segment64* seg, uint32_t* numSegs) {
        (void)offset;
        if(!md || !seg || !numSegs || *numSegs < 1) return kIOReturnBadArgument;
        seg[0].fIOVMAddr = md->getPhysicalAddress();
        seg[0].fLength = md->getLength();
        *numSegs = 1;
        return kIOReturnSuccess;
    }
};
