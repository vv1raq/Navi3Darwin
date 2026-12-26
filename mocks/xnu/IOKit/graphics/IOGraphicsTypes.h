#pragma once
#include <stdint.h>
#include "../../libkern/OSTypes.h"

typedef uint32_t IODisplayModeID;
typedef uint32_t IOIndex;
typedef uint32_t IOSelect;
typedef uint32_t IOPixelAperture;
/* IOOptionBits is defined in libkern/OSTypes.h */

#ifndef kIOFBSystemAperture
#define kIOFBSystemAperture 0
#endif

#ifndef kIORGBDirectPixels
#define kIORGBDirectPixels 0
#endif

#ifndef IO32BitDirectPixels
#define IO32BitDirectPixels "PPPPPPPP"
#endif

struct IODisplayModeInformation {
    uint32_t maxDepthIndex;
    uint32_t flags;
    uint32_t imageWidth;
    uint32_t imageHeight;
    uint32_t refreshRate; /* 16.16 fixed point */
};

struct IOPixelInformation {
    uint32_t activeWidth;
    uint32_t activeHeight;
    uint32_t bytesPerRow;
    uint32_t bytesPerPlane;
    uint32_t bitsPerPixel;
    uint32_t pixelType;
    uint32_t componentCount;
    uint32_t bitsPerComponent;
    uint32_t componentMasks[8];
    char     pixelFormat[16];
    uint32_t flags;
};
