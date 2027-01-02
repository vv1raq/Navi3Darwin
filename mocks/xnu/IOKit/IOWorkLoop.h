#pragma once
#include "../libkern/c++/OSObject.h"
#include "IOReturn.h"
class IOEventSource;
class IOWorkLoop : public OSObject {
public:
    static IOWorkLoop* workLoop() { return new IOWorkLoop(); }
    unsigned removals = 0;
    IOReturn addEventSource(IOEventSource*) { return kIOReturnSuccess; }
    void removeEventSource(IOEventSource*) { ++removals; }
};
