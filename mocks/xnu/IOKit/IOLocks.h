#pragma once
#include <pthread.h>
#include <stdlib.h>
typedef pthread_mutex_t IOLock;
static inline IOLock* IOLockAlloc(void){ auto* l=(IOLock*)malloc(sizeof(IOLock)); pthread_mutex_init(l,nullptr); return l; }
static inline void IOLockFree(IOLock* l){ if(l){ pthread_mutex_destroy(l); free(l);} }
static inline void IOLockLock(IOLock* l){ pthread_mutex_lock(l); }
static inline void IOLockUnlock(IOLock* l){ pthread_mutex_unlock(l); }
static inline void IOSimpleLockLock(pthread_mutex_t* l){ pthread_mutex_lock(l); }
static inline void IOSimpleLockUnlock(pthread_mutex_t* l){ pthread_mutex_unlock(l); }

#include <stdint.h>
typedef int thread_result_t;
#define THREAD_AWAKENED 0
#define THREAD_TIMED_OUT 1
#define THREAD_UNINT 2
typedef uint64_t AbsoluteTime;
static inline void clock_interval_to_deadline(uint32_t ms, uint32_t, AbsoluteTime* out){ *out = ms; }
static inline void clock_deadline_for_periodic_event(uint64_t interval, AbsoluteTime start, AbsoluteTime* deadline){ *deadline = start + interval; }
static inline void IOLockSleep(IOLock* l, void*, int) { (void)l; }
static inline void IOLockWakeup(IOLock* l, void*, bool=false) { (void)l; }
static inline int IOLockSleepDeadline(IOLock* l, void*, AbsoluteTime, int) { (void)l; return THREAD_AWAKENED; }

#ifndef kSecondScale
#define kSecondScale 1000
#endif
