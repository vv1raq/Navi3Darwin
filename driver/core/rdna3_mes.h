/* RDNA 3 MES scheduler packets and queue state.
 *
 * Compute and SDMA queues are never programmed directly. This module builds
 * MES ADD_QUEUE packets and exposes a HAL submission ring contract.
 */
#ifndef RDNA3_MES_H
#define RDNA3_MES_H

#include <stdint.h>
#include "rdna3_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_MES_API_FRAME_DWORDS 64u

typedef enum {
    RDNA3_MES_QUEUE_GFX = 0,
    RDNA3_MES_QUEUE_COMPUTE = 1,
    RDNA3_MES_QUEUE_SDMA = 2
} rdna3_mes_queue_type_t;

typedef struct {
    uint8_t ready;
    uint8_t gfx_mapped;
    uint8_t compute_mapped;
    uint8_t sdma_mapped;
    uint32_t mes_fw_slot;
    uint64_t mes_fw_iova;
    uint32_t mes_ring_slot;
    uint64_t mes_ring_iova;
    uint32_t mes_ring_size;
} rdna3_mes_t;

typedef struct {
    rdna3_mes_queue_type_t queue_type;
    uint32_t pipe_id;
    uint32_t queue_id;
    uint32_t doorbell_index;
    uint64_t mqd_iova;
    uint64_t wptr_iova;
    uint64_t page_table_iova;
    uint32_t vmid;
} rdna3_mes_queue_t;

int rdna3_mes_probe(rdna3_core_t* c, rdna3_mes_t* mes);
int rdna3_mes_load_fw(rdna3_core_t* c, rdna3_mes_t* mes,
                      uint32_t dma_slot, uint32_t blob_size);
int rdna3_mes_init_ring(rdna3_core_t* c, rdna3_mes_t* mes,
                        uint32_t ring_size);
int rdna3_mes_build_add_queue(rdna3_mes_t* mes,
                              const rdna3_mes_queue_t* queue,
                              uint32_t packet[RDNA3_MES_API_FRAME_DWORDS]);
int rdna3_mes_add_queue(rdna3_core_t* c, rdna3_mes_t* mes,
                        const rdna3_mes_queue_t* queue);
int rdna3_mes_remove_queue(rdna3_core_t* c, rdna3_mes_t* mes,
                           rdna3_mes_queue_type_t queue_type,
                           uint32_t pipe_id, uint32_t queue_id);
void rdna3_mes_stop(rdna3_core_t* c, rdna3_mes_t* mes);

#ifdef __cplusplus
}
#endif
#endif
