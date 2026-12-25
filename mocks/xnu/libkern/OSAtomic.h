#pragma once
#include <stdint.h>
static inline int32_t OSIncrementAtomic(volatile int32_t *v){ return __sync_add_and_fetch(v,1); }
static inline int32_t OSDecrementAtomic(volatile int32_t *v){ return __sync_sub_and_fetch(v,1); }
