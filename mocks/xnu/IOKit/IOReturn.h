#pragma once
#include <stdint.h>
typedef int32_t IOReturn;
typedef IOReturn kern_return_t;
typedef IOReturn kern_return_t;
#define kIOReturnSuccess         0
#define kIOReturnError           0x2bc
#define kIOReturnNoMemory        0x2bd
#define kIOReturnNoResources     0x2be
#define kIOReturnIPCError        0x2bf
#define kIOReturnNoDevice        0x2c0
#define kIOReturnNotPrivileged   0x2c1
#define kIOReturnNotPermitted    0x2c1
#define kIOReturnBadArgument     0x2c2
#define kIOReturnLockedRead      0x2c3
#define kIOReturnExclusiveAccess  0x2c5
#define kIOReturnBadMessageID    0x2c6
#define kIOReturnUnsupported     0x2c7
#define kIOReturnVMError         0x2c8
#define kIOReturnIOError         0x2c9
#define kIOReturnNotReady        0x2ca
#define kIOReturnNotAttached     0x2d9
#define kIOReturnNotOpen         0x2cd
#define kIOReturnNotFound        0x2d5
#define kIOReturnTimeout         0x2d6
#define kIOReturnOffline         0x2d7
#define kIOReturnBusy            0x2d8
