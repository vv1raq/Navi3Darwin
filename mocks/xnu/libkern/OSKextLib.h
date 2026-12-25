#pragma once
#define kOSKextReturnSuccess 0

#include <stdint.h>
typedef int OSReturn;
#define kOSReturnSuccess 0
#define kOSKextReturnNotFound 0x2c0
typedef void* OSKextRequestTag;
static inline OSReturn OSKextRequestResource(const char*, const char*, void (*callback)(OSKextRequestTag, OSReturn, const void*, uint32_t, void*), void*, OSKextRequestTag*) { (void)callback; return kOSKextReturnNotFound; }
static inline OSReturn OSKextCancelRequest(OSKextRequestTag, void*) { return kOSReturnSuccess; }

static inline const char* OSKextGetCurrentIdentifier(void) { return "com.rdna3.driver"; }
#define kSecondScale 1000
