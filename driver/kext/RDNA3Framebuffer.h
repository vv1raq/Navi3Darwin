#ifndef RDNA3Framebuffer_h
#define RDNA3Framebuffer_h

#include <IOKit/graphics/IOFramebuffer.h>
#include "rdna3_dcn.h"

class RDNA3Driver;

class RDNA3Framebuffer : public IOFramebuffer {
    OSDeclareDefaultStructors(RDNA3Framebuffer)
public:
    bool initWithDriver(RDNA3Driver* drv);
    virtual bool start(IOService* provider) override;
    virtual void stop(IOService* provider) override;

    virtual IODeviceMemory* getApertureRange(IOPixelAperture aperture) override;
    virtual const char* getPixelFormats() override;
    virtual IOItemCount getDisplayModeCount() override;
    virtual IOReturn getDisplayModes(IODisplayModeID* modes) override;
    virtual IOReturn getInformationForDisplayMode(IODisplayModeID mode, IODisplayModeInformation* info) override;
    virtual UInt64 getPixelFormatsForDisplayMode(IODisplayModeID mode, IOIndex depth) override;
    virtual IOReturn setDisplayMode(IODisplayModeID mode, IOIndex depth) override;
    virtual IOReturn getCurrentDisplayMode(IODisplayModeID* mode, IOIndex* depth) override;
    virtual IOReturn getPixelInformation(IODisplayModeID mode, IOIndex depth, IOPixelAperture aperture, IOPixelInformation* info) override;
    virtual IOReturn registerForInterruptType(IOSelect interruptType, IOFBInterruptProc proc, OSObject* target, void* ref, void** interruptRef) override;
    virtual IOReturn unregisterInterrupt(void* interruptRef) override;

    /* Scanout surface binding (VRAM/GPUVM address + stride + format). */
    IOReturn bindScanoutSurface(uint32_t pipe, uint64_t mcAddr, uint32_t width, uint32_t height,
                                uint32_t pitchBytes, uint32_t pixelFormat);
    /* Called by driver/IH path when VBlank occurs. */
    void deliverVBlank(uint32_t pipe);

private:
    RDNA3Driver* fDriver = nullptr;
    IODisplayModeID fCurrentMode = 1;
    IOIndex fCurrentDepth = 0;
    uint64_t fScanoutAddr = 0;
    uint32_t fWidth = 1920;
    uint32_t fHeight = 1080;
    uint32_t fPitch = 1920 * 4;
    uint32_t fPixelFormat = 0;
    IOFBInterruptProc fVblProc = nullptr;
    OSObject* fVblTarget = nullptr;
    void* fVblRef = nullptr;
};

#endif
