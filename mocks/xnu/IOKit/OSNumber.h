#pragma once
#include "../libkern/c++/OSObject.h"
class OSNumber : public OSObject {
    uint64_t v; unsigned bits;
public:
    OSNumber(uint64_t x=0, unsigned b=64): v(x), bits(b) {}
    uint64_t unsigned64BitValue() const { return v; }
    uint32_t unsigned32BitValue() const { return (uint32_t)v; }
    unsigned numberOfBits() const { return bits; }
    static OSNumber* withNumber(uint64_t v, unsigned bits) { return new OSNumber(v,bits); }
    static OSNumber* withNumber(const char*, unsigned) { return new OSNumber(0,64); }
};
