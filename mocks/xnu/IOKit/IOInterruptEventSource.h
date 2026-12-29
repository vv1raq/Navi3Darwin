#pragma once
#include "../libkern/c++/OSObject.h"
#include "IOWorkLoop.h"
class IOService;
class IOEventSource : public OSObject { public:
    typedef void (*Action)(OSObject* owner, IOEventSource* sender, int count);
    virtual ~IOEventSource()=default;
};
class IOInterruptEventSource : public IOEventSource {
public:
    typedef void (*Action)(OSObject* owner, IOInterruptEventSource* sender, int count);
    OSObject* owner = nullptr; Action action = nullptr; bool enabled = true; void* mockCookie = nullptr;
    static IOInterruptEventSource* interruptEventSource(OSObject* owner, Action action, IOService* /*provider*/, int /*intIndex*/ = 0) {
        auto* s = new IOInterruptEventSource(); s->owner = owner; s->action = action; return s;
    }
    void enable() { enabled = true; }
    void disable() { enabled = false; }
    void trigger() { if(enabled && action) action(owner, this, 1); }
};
