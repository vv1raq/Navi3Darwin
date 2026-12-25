#pragma once
#include "../libkern/c++/OSObject.h"
class IOEventSource;
class IOWorkLoop : public OSObject {
public:
    static IOWorkLoop* workLoop() { return new IOWorkLoop(); }
    bool addEventSource(IOEventSource*) { return true; }
    void removeEventSource(IOEventSource*) {}
};
