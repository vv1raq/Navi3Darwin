#include "RDNA3Framebuffer.h"
#include "RDNA3Driver.h"
#include <string.h>

OSDefineMetaClassAndStructors(RDNA3Framebuffer, IOFramebuffer)

bool RDNA3Framebuffer::initWithDriver(RDNA3Driver* drv) {
    if (!IOService::init(nullptr)) return false;
    fDriver = drv;
    if (fDriver) fDriver->retain();
    return true;
}

bool RDNA3Framebuffer::start(IOService* provider) {
    if (!IOFramebuffer::start(provider)) return false;
    registerService();
    return true;
}

void RDNA3Framebuffer::stop(IOService* provider) {
    if (fDriver) { fDriver->release(); fDriver = nullptr; }
    IOFramebuffer::stop(provider);
}

IOReturn RDNA3Framebuffer::getDisplayModeCount(IOItemCount* count) {
    if (!count) return kIOReturnBadArgument;
    *count = 1;
    return kIOReturnSuccess;
}

IOReturn RDNA3Framebuffer::getDisplayModes(IODisplayModeID* modes) {
    if (!modes) return kIOReturnBadArgument;
    modes[0] = 1;
    return kIOReturnSuccess;
}

IOReturn RDNA3Framebuffer::getInformationForDisplayMode(IODisplayModeID mode, IODisplayModeInformation* info) {
    if (!info || mode != 1) return kIOReturnBadArgument;
    memset(info, 0, sizeof(*info));
    info->maxDepthIndex = 0;
    info->flags = 0;
    info->imageWidth = fWidth;
    info->imageHeight = fHeight;
    info->refreshRate = 60 << 16;
    return kIOReturnSuccess;
}

IOReturn RDNA3Framebuffer::setCurrentDisplayMode(IODisplayModeID mode, IOIndex depth) {
    if (mode != 1) return kIOReturnBadArgument;
    fCurrentMode = mode;
    fCurrentDepth = depth;
    return kIOReturnSuccess;
}

IOReturn RDNA3Framebuffer::getCurrentDisplayMode(IODisplayModeID* mode, IOIndex* depth) {
    if (mode) *mode = fCurrentMode;
    if (depth) *depth = fCurrentDepth;
    return kIOReturnSuccess;
}

IOReturn RDNA3Framebuffer::getPixelInformation(IODisplayModeID mode, IOIndex depth, IOOptionBits aperture, IOPixelInformation* info) {
    (void)depth; (void)aperture;
    if (!info || mode != 1) return kIOReturnBadArgument;
    memset(info, 0, sizeof(*info));
    info->activeWidth = fWidth;
    info->activeHeight = fHeight;
    info->bytesPerRow = fPitch;
    info->pixelFormat = fPixelFormat;
    return kIOReturnSuccess;
}

IOReturn RDNA3Framebuffer::registerForInterruptType(IOSelect interruptType, IOFBInterruptProc proc, OSObject* target, void* ref, void** interruptRef) {
    if (interruptType != kIOFBVBLInterruptType) return kIOReturnUnsupported;
    fVblProc = proc;
    fVblTarget = target;
    fVblRef = ref;
    if (interruptRef) *interruptRef = (void*)this;
    return kIOReturnSuccess;
}

void RDNA3Framebuffer::unregisterInterrupt(void* interruptRef) {
    (void)interruptRef;
    fVblProc = nullptr;
    fVblTarget = nullptr;
    fVblRef = nullptr;
}

IOReturn RDNA3Framebuffer::bindScanoutSurface(uint32_t pipe, uint64_t mcAddr, uint32_t width, uint32_t height,
                                             uint32_t pitchBytes, uint32_t pixelFormat) {
    (void)pipe;
    fScanoutAddr = mcAddr;
    fWidth = width;
    fHeight = height;
    fPitch = pitchBytes;
    fPixelFormat = pixelFormat;
    if (fDriver) {
        /* Best-effort: route to DCN scanout programming path. */
        (void)fDriver->DCNSetScanout(pipe, mcAddr);
    }
    return kIOReturnSuccess;
}

void RDNA3Framebuffer::deliverVBlank(uint32_t pipe) {
    (void)pipe;
    if (fVblProc && fVblTarget) {
        fVblProc(fVblTarget, fVblRef);
    }
}
