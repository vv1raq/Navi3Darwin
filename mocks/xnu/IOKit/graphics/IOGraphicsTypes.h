#pragma once
#include <stdint.h>
#include "../../libkern/OSTypes.h"
typedef uint32_t IODisplayModeID;
typedef uint32_t IOIndex;
typedef uint32_t IOSelect;
struct IODisplayModeInformation { uint32_t maxDepthIndex; uint32_t flags; uint32_t imageWidth; uint32_t imageHeight; uint32_t refreshRate; };
struct IOPixelInformation { uint32_t activeWidth; uint32_t activeHeight; uint32_t bytesPerRow; uint32_t pixelFormat; uint32_t flags; };
