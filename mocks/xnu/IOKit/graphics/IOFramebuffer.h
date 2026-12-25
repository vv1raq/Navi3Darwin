#pragma once
#include "../IOService.h"
#include "../IOMemoryDescriptor.h"
#include "IOGraphicsTypes.h"

class IOFramebuffer;
typedef void (*IOFBInterruptProc)(OSObject* target, void* ref);
enum { kIOFBVBLInterruptType = 1 };
typedef uint32_t IOSelect;

class IOFramebuffer : public IOService {
public:
    virtual IOReturn getDisplayModeCount(IOItemCount* count) { if(count)*count=0; return kIOReturnSuccess; }
    virtual IOReturn getDisplayModes(IODisplayModeID* modes) { (void)modes; return kIOReturnSuccess; }
    virtual IOReturn getInformationForDisplayMode(IODisplayModeID mode, IODisplayModeInformation* info) { (void)mode; if(info) *info = IODisplayModeInformation{}; return kIOReturnSuccess; }
    virtual IOReturn setCurrentDisplayMode(IODisplayModeID mode, IOIndex depth) { (void)mode; (void)depth; return kIOReturnSuccess; }
    virtual IOReturn getCurrentDisplayMode(IODisplayModeID* mode, IOIndex* depth) { if(mode)*mode=0; if(depth)*depth=0; return kIOReturnSuccess; }
    virtual IOReturn getPixelInformation(IODisplayModeID mode, IOIndex depth, IOOptionBits aperture, IOPixelInformation* info) { (void)mode; (void)depth; (void)aperture; if(info) *info=IOPixelInformation{}; return kIOReturnSuccess; }
    virtual IOReturn registerForInterruptType(IOSelect interruptType, IOFBInterruptProc proc, OSObject* target, void* ref, void** interruptRef) { (void)interruptType; (void)proc; (void)target; (void)ref; if(interruptRef)*interruptRef=(void*)1; return kIOReturnSuccess; }
    virtual void unregisterInterrupt(void* interruptRef) { (void)interruptRef; }
    virtual void handleEvent(IOIndex event, void* info) { (void)event; (void)info; }
};
