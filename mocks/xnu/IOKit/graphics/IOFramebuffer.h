#pragma once
#include "../IOService.h"
#include "../IOMemoryDescriptor.h"
#include "IOGraphicsTypes.h"

// IODeviceMemory is defined by the PCI mock (mocks/xnu/IOKit/pci/IOPCIDevice.h).
// Forward declare here to avoid conflicting definitions.
class IODeviceMemory;

class IOFramebuffer;
typedef void (*IOFBInterruptProc)(OSObject* target, void* ref);
enum { kIOFBVBLInterruptType = 1 };

class IOFramebuffer : public IOService {
public:
    virtual IODeviceMemory* getApertureRange(IOPixelAperture aperture) { (void)aperture; return nullptr; }
    virtual const char* getPixelFormats() { return IO32BitDirectPixels; }
    virtual IOItemCount getDisplayModeCount() { return 0; }
    virtual IOReturn getDisplayModes(IODisplayModeID* modes) { (void)modes; return kIOReturnSuccess; }
    virtual IOReturn getInformationForDisplayMode(IODisplayModeID mode, IODisplayModeInformation* info) {
        (void)mode;
        if (info) { IODisplayModeInformation tmp = {}; *info = tmp; }
        return kIOReturnSuccess;
    }
    virtual UInt64 getPixelFormatsForDisplayMode(IODisplayModeID mode, IOIndex depth) { (void)mode; (void)depth; return 0; }
    virtual IOReturn setDisplayMode(IODisplayModeID mode, IOIndex depth) { (void)mode; (void)depth; return kIOReturnSuccess; }
    virtual IOReturn getCurrentDisplayMode(IODisplayModeID* mode, IOIndex* depth) { if (mode) *mode = 0; if (depth) *depth = 0; return kIOReturnSuccess; }
    virtual IOReturn getPixelInformation(IODisplayModeID mode, IOIndex depth, IOPixelAperture aperture, IOPixelInformation* info) {
        (void)mode; (void)depth; (void)aperture;
        if (info) { IOPixelInformation tmp = {}; *info = tmp; }
        return kIOReturnSuccess;
    }
    virtual IOReturn registerForInterruptType(IOSelect interruptType, IOFBInterruptProc proc, OSObject* target, void* ref, void** interruptRef) {
        (void)interruptType; (void)proc; (void)target; (void)ref; if (interruptRef) *interruptRef = (void*)1; return kIOReturnSuccess;
    }
    virtual IOReturn unregisterInterrupt(void* interruptRef) { (void)interruptRef; return kIOReturnSuccess; }
    virtual void handleEvent(IOIndex event, void* info) { (void)event; (void)info; }
};
