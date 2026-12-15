/* RDNA 3 IH v6 interrupt-vector decoding. */
#ifndef RDNA3_IH_H
#define RDNA3_IH_H

#include <stdint.h>
#include "rdna3_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_IH_ENTRY_DWORDS 8u
#define RDNA3_IH_ENTRY_SIZE (RDNA3_IH_ENTRY_DWORDS * 4u)
#define RDNA3_IH_RING_SIZE (256u << 10)

typedef struct {
    uint8_t client_id;
    uint8_t source_id;
    uint8_t ring_id;
    uint8_t vmid;
    uint8_t vmid_type;
    uint8_t timestamp_type;
    uint16_t pasid;
    uint8_t node_id;
    uint64_t timestamp;
    uint32_t context[4];
} RDNA3IHEntry;

/* Decode one little-endian IH v6 entry. */
int rdna3_ih_decode(const uint8_t* data, uint32_t size, RDNA3IHEntry* out);

typedef struct {
    uint32_t osssys_base;
    uint32_t ring_slot;
    uint32_t ring_size;
    uint64_t ring_iova;
    uint32_t rptr_slot;
    uint64_t rptr_iova;
    uint32_t wptr_slot;
    uint64_t wptr_iova;
    uint32_t doorbell_index;
    uint8_t enabled;
} rdna3_ih_ring_t;

int rdna3_ih_init(rdna3_core_t* c, rdna3_ih_ring_t* ih,
                  uint32_t ring_size, uint32_t doorbell_index);
int rdna3_ih_process(rdna3_core_t* c, rdna3_ih_ring_t* ih);
void rdna3_ih_stop(rdna3_core_t* c, rdna3_ih_ring_t* ih);

#ifdef __cplusplus
}
#endif
#endif
