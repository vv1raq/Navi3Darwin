#pragma once
#include "../libkern/c++/OSObject.h"
#include <vector>
class OSData : public OSObject {
    std::vector<uint8_t> d;
public:
    OSData() = default;
    explicit OSData(const void* p, unsigned len): d((const uint8_t*)p,(const uint8_t*)p+len) {}
    unsigned getLength() const { return (unsigned)d.size(); }
    const void* getBytesNoCopy() const { return d.data(); }
    static OSData* withBytes(const void* p, unsigned len) { return new OSData(p,len); }
    static OSData* withBytesNoCopy(const void* p, unsigned len) { return new OSData(p,len); }
};
