#pragma once
#include <stdint.h>

/* Zero means empty or unrepresentable in the Vulkan dispatch ABI. */
static inline uint32_t navi3_group_count(uint64_t threads, uint64_t local)
{
    if (!threads || !local || local > UINT32_MAX) return 0;
    uint64_t groups = 1 + (threads - 1) / local;
    return groups <= UINT32_MAX ? (uint32_t)groups : 0;
}
