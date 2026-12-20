/* Rings (GFX, SDMA, IH) and the doorbell BAR (BAR2).
 *
 * The firmware exposes ring hardware for a subset of the discovered IP blocks
 * (GFX = hw id 11, SDMA0/1 = hw ids 42/43). Each ring is a ring buffer in
 * system DMA memory with 8-byte slots (a u32 slot index + a u32 parameter),
 * consumed/produced through wptr/rptr. Progress is published through the
 * doorbell BAR (BAR2): after each enqueue the ring's doorbell register on
 * that BAR is written with the new write index, which orders the GPU's view
 * of the ring buffer. Fencing is a write to a fence register on the same
 * BAR.
 *
 * Interrupts: when the HAL provides irq_create/irq_destroy/irq_dispatch
 * (DriverKit IOInterruptDispatchSource/OSAction, MSI-X), a ring can attach
 * an interrupt source; an interrupt then identifies the ring (the IH ring
 * parse) and marks it.
 *
 * All functions are plain C with no DriverKit dependencies, so the module
 * is compiled into the dext and can be tested on a host with a mock HAL. */
#ifndef RDNA3_RING_H
#define RDNA3_RING_H

#include <stdint.h>
#include "rdna3_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Ring/engine IP hardware IDs (soc15_hw_ip.h). */
#define RDNA3_RING_HW_GC     11
#define RDNA3_RING_HW_SDMA0  42
#define RDNA3_RING_HW_SDMA1  43

/* Ring slot: one 32-bit index and one 32-bit parameter. */
#define RDNA3_RING_SLOT_SIZE 8u

/* The doorbell BAR is the 2 MB BAR (BAR2). */
#define RDNA3_DOORBELL_BAR_SIZE (2ull << 20)

/* Default ring geometry used by rdna3_ring_create_all(). */
#define RDNA3_RING_DEFAULT_SLOTS 16u

/* Offsets inside the doorbell BAR: the ring doorbell register and the fence. */
#define RDNA3_DOORBELL_REG_OFF   0x0000u
#define RDNA3_DOORBELL_FENCE_OFF 0x0FFCu

/* Find the doorbell BAR (the one that is exactly 2 MB, BAR2 on Navi 3x) and return its
 * BAR index in *bar_index. RDNA3_E_UNSUPP if there is none, RDNA3_E_INVAL on bad args. */
int rdna3_ring_find_doorbell_bar(const rdna3_core_t* c, uint8_t* bar_index);

/* Find the index of the first ring-capable IP entry, or -1. */
int rdna3_ring_find_ip(const rdna3_core_t* c);

/* Create a ring with nslots 8-byte slots for the first ring-capable IP
 * (or for ip_index when ip_index >= 0). On success *index_out receives
 * the ring index. Returns RDNA3_OK, RDNA3_E_INVAL (bad args), RDNA3_E_NOENT
 * (no ring-capable IP or bad ip_index) or RDNA3_E_NOSPC (no DMA slot). */
int rdna3_ring_create(rdna3_core_t* c, int32_t ip_index, uint32_t nslots, uint32_t* index_out);

/* Create a ring for every directly submit-capable IP entry (GFX only), up to
 * RDNA3_MAX_RINGS. nslots is the ring geometry. Returns RDNA3_OK or
 * RDNA3_E_INVAL for bad arguments. */
int rdna3_ring_create_all(rdna3_core_t* c, uint32_t nslots);

/* Get ring index `index` into *out (a copy). Returns RDNA3_OK or
 * RDNA3_E_NOENT when there is no such ring. */
int rdna3_ring_get(rdna3_core_t* c, uint32_t index, RDNA3Ring* out);

/* Ring buffer address (GPU address) of slot `slot`; slot must be < nslots.
 * Returns 0 on a bad ring/slot. */
uint64_t rdna3_ring_slot_addr(const RDNA3Ring* r, uint32_t slot);

/* Enqueue: write {slot, param} at the ring buffer and advance wptr, then
 * notify the doorbell (write the ring's doorbell register on the doorbell BAR).
 * Returns RDNA3_OK, RDNA3_E_INVAL (slot >= nslots) or RDNA3_E_NOSPC (ring full). */
int rdna3_ring_enqueue(rdna3_core_t* c, uint32_t index, uint32_t slot, uint32_t param);

/* Submit `dword_count` PM4 dwords held in DMA slot `dma_slot` to ring `index`:
 * enqueues {dma_slot, dword_count}, advances wptr and rings the doorbell.
 * Returns RDNA3_OK, RDNA3_E_INVAL (bad args, unknown/too small DMA slot),
 * RDNA3_E_NOENT (no such ring), RDNA3_E_NOTREADY (no VMID bound to the ring yet)
 * or RDNA3_E_NOSPC (ring full). */
int rdna3_ring_submit(rdna3_core_t* c, uint32_t index, uint32_t dma_slot, uint32_t dword_count);

/* Current write pointer (free-running counter) of ring `index` into *wptr.
 * Returns RDNA3_OK, RDNA3_E_INVAL (bad args) or RDNA3_E_NOENT. */
int rdna3_ring_head(rdna3_core_t* c, uint32_t index, uint32_t* wptr);

/* Dequeue: wait up to timeout_ms for a new entry. Returns RDNA3_OK with
 * *slot and *param, RDNA3_E_NOENT if timeout_ms is 0 and the ring is empty,
 * RDNA3_E_TIMEDOUT if the producer never filled the ring in time
 * (hang detection: the ring gets kRDNA3RingFlagHung). */
int rdna3_ring_dequeue(rdna3_core_t* c, uint32_t index, uint32_t* slot, uint32_t* param, uint32_t timeout_ms);

/* Advance the software counters by n (bounded by wptr). Retires completed
 * submit refs for the consumed entries. */
void rdna3_ring_advance(rdna3_core_t* c, uint32_t index, uint32_t n);

/* Retire in-flight submit DMA refs for entries the consumer has already
 * completed (rptr advanced past them). Safe to call repeatedly. */
int rdna3_ring_retire(rdna3_core_t* c, uint32_t index);

/* Fence: write the doorbell BAR fence register of the ring's doorbell BAR.
 * Returns RDNA3_OK or a negative error. */
int rdna3_ring_fence(rdna3_core_t* c, uint32_t index);

/* Bind a VMID to a ring (PM4 indirect buffers of that VM). Returns RDNA3_OK
 * or RDNA3_E_NOENT for an unknown ring. */
int rdna3_ring_bind_vmid(rdna3_core_t* c, uint32_t index, uint32_t vmid);

/* Attach the ring's interrupt source through the HAL irq callbacks.
 * Returns RDNA3_OK or RDNA3_E_UNSUPP / a negative error. */
int rdna3_ring_irq_attach(rdna3_core_t* c, uint32_t index);

/* Detach the ring's interrupt source (irq_destroy). */
void rdna3_ring_irq_detach(rdna3_core_t* c, uint32_t index);

/* Interrupt dispatch: find the ring by source or irq_index (the IH ring
 * parse) and mark it. Called from the HAL irq_dispatch callback. */
void rdna3_ring_irq_dispatch(rdna3_core_t* c, uint32_t source, uint32_t irq_index);

/* Set kRDNA3RingFlag* bits on every ring that belongs to an IP block with hardware id
 * `hw_id` (e.g. RDNA3_RING_HW_GC). Used by the IH handlers (EOP -> kRDNA3RingFlagIrq,
 * CP fault -> kRDNA3RingFlagHung). The OR is atomic. Returns the number of rings touched. */
uint32_t rdna3_ring_flag_hw(rdna3_core_t* c, uint16_t hw_id, uint32_t flags);

/* Destroy ring `index`: free the DMA ring buffer and detach its interrupt.
 * The ring is removed from the ring table. */
void rdna3_ring_destroy(rdna3_core_t* c, uint32_t index);

/* Reset software pointers for an idle ring (no in-flight submits). */
int rdna3_ring_reset(rdna3_core_t* c, uint32_t index);

/* Destroy every ring (used on shutdown). */
void rdna3_ring_destroy_all(rdna3_core_t* c);

#ifdef __cplusplus
}
#endif
#endif
