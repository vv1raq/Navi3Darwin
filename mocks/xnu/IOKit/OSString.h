#pragma once
#include "../libkern/c++/OSObject.h"
#include <string>

class OSString : public OSObject {
    std::string value_;
public:
    explicit OSString(const char* s = "") : value_(s ? s : "") {}
    const char* getCStringNoCopy() const { return value_.c_str(); }
    static OSString* withCString(const char* s) { return new OSString(s ? s : ""); }
};
