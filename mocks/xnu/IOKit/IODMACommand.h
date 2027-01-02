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
    inline static bool failPrepare = false, shortSegment = false, highAddress = false;
    inline static int active = 0, attached = 0;
    IOReturn setMemoryDescriptor(IOMemoryDescriptor* m, bool autoPrepare=true) {
        if (!m || md) return kIOReturnBadArgument;
        md = m;
        md->retain();
        ++attached;
        return autoPrepare ? prepare() : kIOReturnSuccess;
    }
    IOReturn prepare(uint64_t=0,uint64_t=0) {
        if (failPrepare) return kIOReturnBadArgument;
        ++active;
        return kIOReturnSuccess;
    }
    IOReturn complete(uint64_t=0,uint64_t=0) { --active; return kIOReturnSuccess; }
    IOReturn clearMemoryDescriptor(bool autoComplete=true) {
        if (md) {
            if (autoComplete) complete();
            md->release();
            md = nullptr;
            --attached;
        }
        return kIOReturnSuccess;
    }
    IOReturn gen64IOVMSegments(uint64_t* offset, Segment64* seg, uint32_t* numSegs) {
        (void)offset;
        if(!md || !seg || !numSegs || *numSegs < 1) return kIOReturnBadArgument;
        seg[0].fIOVMAddr = highAddress ? (1ULL << 48) - 1 : md->getPhysicalAddress();
        seg[0].fLength = md->getLength() - (shortSegment ? 1 : 0);
        *numSegs = 1;
        return kIOReturnSuccess;
    }
};
