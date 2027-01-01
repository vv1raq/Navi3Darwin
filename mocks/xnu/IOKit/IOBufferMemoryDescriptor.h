#pragma once
#include "IOMemoryDescriptor.h"
#include "tests/mock_dma_alloc.h"
#include <stdlib.h>
#include <string.h>

class IOBufferMemoryDescriptor : public IOMemoryDescriptor {
    void* buf = nullptr; uint64_t size = 0; IOPhysicalAddress phys = 0; bool owner = true;
public:
    IOBufferMemoryDescriptor() = default;
    ~IOBufferMemoryDescriptor() override { if(owner && buf) { ::mock_page_free(buf); buf = nullptr; } }
    static IOBufferMemoryDescriptor* inTaskWithOptions(task_t /*task*/, IOOptionBits /*options*/, vm_size_t capacity, vm_offset_t /*alignment*/ = 0) {
        auto* d = new IOBufferMemoryDescriptor();
        d->size = capacity;
        d->buf = mock_page_alloc((capacity + 4095ull) & ~4095ull);
        if(!d->buf) { delete d; return nullptr; }
        memset(d->buf, 0, (size_t)((capacity + 4095ull) & ~4095ull));
        d->phys = (IOPhysicalAddress)(uintptr_t)d->buf; // host-backed "DMA" for mock
        return d;
    }
    static IOBufferMemoryDescriptor* withBytes(const void* bytes, vm_size_t withLength, IOOptionBits /*options*/ = 0) {
        auto* d = inTaskWithOptions(0,0,withLength); if(!d) return nullptr; memcpy(d->buf, bytes, (size_t)withLength); return d;
    }
    void* getBytesNoCopy() { return buf; }
    uint64_t getLength() const override { return size; }
    virtual void setLength(uint64_t l) { if(l <= ((size + 4095ull) & ~4095ull)) size = l; }
    IOPhysicalAddress getPhysicalAddress() override { return phys; }
    void* getVirtualSegment(uint64_t offset, uint64_t* len) override { if(offset >= size) return nullptr; if(len) *len = size-offset; return (uint8_t*)buf + offset; }
};
