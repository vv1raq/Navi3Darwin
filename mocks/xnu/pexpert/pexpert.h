// Mock pexpert/pexpert.h for host tests
#ifndef MOCK_PEXPERT_H
#define MOCK_PEXPERT_H

#include <stdint.h>

// Kernel uptime functions (mock for host tests)
// clock_get_uptime is defined in mocks/xnu/kern/clock.h; do not redefine here.
// IOSleep mock
static inline void IOSleep(uint32_t ms) { (void)ms; }

#endif
