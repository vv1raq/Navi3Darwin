#pragma once
#include "../libkern/OSTypes.h"
#include "IOReturn.h"
typedef uint64_t IOPhysicalAddress;
typedef uint64_t IOPhysicalLength;
typedef uint64_t IOVirtualAddress;
typedef uint32_t IOByteCount32;
typedef uint64_t IOByteCount64;
typedef uint64_t IOAddressSegment;
#define kIOMemoryDirectionOut  0x1
#define kIOMemoryDirectionIn   0x2
#define kIOMemoryDirectionOutIn (kIOMemoryDirectionOut|kIOMemoryDirectionIn)
#ifndef kIOMemoryPhysicallyContiguous
#define kIOMemoryPhysicallyContiguous 0x00000010
#endif
#ifndef kIODirectionInOut
#define kIODirectionInOut 0x00000003
#endif
#ifndef kIOMemoryKernelUserShared
#define kIOMemoryKernelUserShared 0x00000040
#endif
typedef uint64_t vm_size_t;
typedef uint64_t vm_offset_t;
extern task_t kernel_task;
