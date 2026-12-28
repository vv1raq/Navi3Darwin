#ifndef RDNA3_MES_INTERNAL_H
#define RDNA3_MES_INTERNAL_H

#include "rdna3_mes.h"
#include "rdna3_gmc.h"
#include "rdna3_ring.h"
#include <string.h>

static inline int mes_map_image(rdna3_mes_t* mes, uint64_t iova, uint64_t bytes,
                                uint64_t* gpu, uint32_t* pages)
{
    const uint32_t n = (uint32_t)((bytes + 4095u) / 4096u);
    int rc = mes->mapper.map(mes->mapper.ctx, iova, n, gpu);
    if (!rc) *pages = n;
    return rc;
}

static inline int mes_ring_cpu_for(rdna3_core_t* c, uint32_t slot, uint32_t ring_size,
                                   uint8_t** ring, uint8_t** wb)
{
    void* opaque = NULL;
    int rc;
    if (!c || !ring || !wb || slot >= RDNA3_MAX_DMA)
        return RDNA3_E_INVAL;
    rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) return rc;
    *ring = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!*ring) return RDNA3_E_UNSUPP;
    *wb = *ring + ring_size;
    return RDNA3_OK;
}

static inline int mes_dma_cpu(rdna3_core_t* c, uint32_t slot, uint8_t** cpu)
{
    void* opaque = NULL;
    int rc;
    if (!c || !cpu || slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) return rc;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    *cpu = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!*cpu) return RDNA3_E_UNSUPP;
    return RDNA3_OK;
}

void mes_log_reset_cursors(rdna3_mes_t* mes);


static inline void put64(uint32_t* p, uint32_t dword, uint64_t value)
{
    p[dword] = (uint32_t)value;
    p[dword + 1] = (uint32_t)(value >> 32);
}

static inline uint32_t get_le32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int mes_find_queue(const rdna3_mes_t* mes, rdna3_mes_queue_type_t type,
                  uint32_t pipe_id, uint32_t queue_id);
int mes_find_slot_any(const rdna3_mes_t* mes, rdna3_mes_queue_type_t type,
                      uint32_t pipe_id, uint32_t queue_id);

#endif
