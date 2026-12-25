#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
static inline void clock_get_uptime(uint64_t *t) { *t = 0; }
#ifdef __cplusplus
}
#endif
