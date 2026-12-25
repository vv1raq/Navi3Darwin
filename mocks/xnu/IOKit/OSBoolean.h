#pragma once
#include "../libkern/c++/OSObject.h"
class OSBoolean : public OSObject {
    bool v;
public:
    explicit OSBoolean(bool x=false): v(x) {}
    bool getValue() const { return v; }
    bool isTrue() const { return v; }
    bool isFalse() const { return !v; }
};
extern OSBoolean* const kOSBooleanTrue;
extern OSBoolean* const kOSBooleanFalse;
