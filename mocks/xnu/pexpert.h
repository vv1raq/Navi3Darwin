// Mock pexpert/pexpert.h for host tests
#ifndef MOCK_PEXPERT_H
#define MOCK_PEXPERT_H

#include <stdint.h>

// Kernel uptime functions (mock for host tests)
static inline void clock_get_uptime(uint64_t *t) { if (t) *t = 0; }
static inline void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { if (ns) *ns = t * 1000ull; }

// IOSleep mock
static inline void IOSleep(uint32_t ms) { (void)ms; }

#endif
