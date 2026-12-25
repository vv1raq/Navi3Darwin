#pragma once
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
static inline void IOLog(const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
}
static inline void IOSleep(unsigned ms) { (void)ms; }
#define kprintf IOLog
#ifndef NULL
#define NULL nullptr
#endif

static inline void IOFree(void* p, size_t) { ::free(p); }
static inline void* IOMalloc(size_t s) { return ::malloc(s); }
static inline void* IOMallocZero(size_t s) { void* p=::malloc(s); if(p) memset(p,0,s); return p; }


static inline void OSSynchronizeIO(void) {}
