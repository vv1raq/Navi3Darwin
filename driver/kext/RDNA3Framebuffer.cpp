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

IODeviceMemory* RDNA3Framebuffer::getApertureRange(IOPixelAperture aperture) {
    (void)aperture;
    return nullptr;
}

const char* RDNA3Framebuffer::getPixelFormats() {
    return IO32BitDirectPixels;
}

IOItemCount RDNA3Framebuffer::getDisplayModeCount() {
    return 1;
}

UInt64 RDNA3Framebuffer::getPixelFormatsForDisplayMode(IODisplayModeID mode, IOIndex depth) {
    (void)mode; (void)depth;
    return 0;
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

IOReturn RDNA3Framebuffer::setDisplayMode(IODisplayModeID mode, IOIndex depth) {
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

IOReturn RDNA3Framebuffer::getPixelInformation(IODisplayModeID mode, IOIndex depth, IOPixelAperture aperture, IOPixelInformation* info) {
    (void)depth; (void)aperture;
    if (!info || mode != 1) return kIOReturnBadArgument;
    memset(info, 0, sizeof(*info));
    info->activeWidth = fWidth;
    info->activeHeight = fHeight;
    info->bytesPerRow = fPitch;
    info->bytesPerPlane = fPitch * fHeight;
    info->bitsPerPixel = 32;
    info->pixelType = kIORGBDirectPixels;
    info->componentCount = 3;
    info->bitsPerComponent = 8;
    info->componentMasks[0] = 0x00ff0000;
    info->componentMasks[1] = 0x0000ff00;
    info->componentMasks[2] = 0x000000ff;
    strncpy(info->pixelFormat, IO32BitDirectPixels, sizeof(info->pixelFormat));
    info->pixelFormat[sizeof(info->pixelFormat) - 1] = '\0';
    info->flags = 0;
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

IOReturn RDNA3Framebuffer::unregisterInterrupt(void* interruptRef) {
    (void)interruptRef;
    fVblProc = nullptr;
    fVblTarget = nullptr;
    fVblRef = nullptr;
    return kIOReturnSuccess;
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
