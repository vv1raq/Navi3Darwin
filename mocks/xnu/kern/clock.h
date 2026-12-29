#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
static inline void clock_get_uptime(uint64_t *t) { *t = 0; }
static inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { if (ns) *ns = t * 1000ull; }
#ifdef __cplusplus
}
#endif
