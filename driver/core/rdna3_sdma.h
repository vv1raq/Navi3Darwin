/* RDNA 3 SDMA v6.0 bring-up (GFX ring / queue 0). */
#ifndef RDNA3_SDMA_H
#define RDNA3_SDMA_H

#include <stdint.h>
#include "rdna3_core.h"

#ifdef __cplusplus
extern "C" {
#endif

struct rdna3_gmc;

#define RDNA3_SDMA_RING_SIZE (64u << 10)
#define RDNA3_SDMA_WB_SIZE   4096u
#define RDNA3_SDMA_MAX_INSTANCES 2u

/* Writeback page layout (SDMA): rptr is a 64-bit byte counter written by HW.
 * Software reads it as dword rptr by shifting >> 2. wptr shadow is written as
 * dword wptr << 2. Fence/scratch are used by tests and fence packets. */
#define RDNA3_SDMA_WB_RPTR_OFF    0x00u
#define RDNA3_SDMA_WB_WPTR_OFF    0x08u
#define RDNA3_SDMA_WB_FENCE_OFF   0x10u
#define RDNA3_SDMA_WB_SCRATCH_OFF 0x20u
#define RDNA3_SDMA_WB_SMOKE_IB_OFF 0x100u

/* SDMA doorbell dword indices (soc21 / sdma_v6_0): engine0=0x100, engine1=0x10A;
 * ring doorbell index is (engine<<1), so 0x200/0x214. Byte offset = index*4. */
#define RDNA3_SDMA_DOORBELL_INDEX0 (0x100u << 1)
#define RDNA3_SDMA_DOORBELL_INDEX1 (0x10Au << 1)

#define RDNA3_SDMA_MAX_QUEUES 2u

/* Queue state flags. */
#define RDNA3_SDMA_Q_IDLE      0u
#define RDNA3_SDMA_Q_READY     1u
#define RDNA3_SDMA_Q_ERROR     2u
#define RDNA3_SDMA_Q_RESETTING 3u

typedef struct {
    uint32_t hw_id;
    uint32_t instance;
    uint32_t queue;
    uint32_t gc_base;
    uint32_t gc_base1;
    uint32_t ring_slot;
    uint32_t ring_size;
    uint32_t doorbell_index;  /* dword index */
    uint32_t wptr;            /* software wptr in dwords (free-running) */
    uint64_t ring_iova;
    uint64_t wb_iova;
    uint64_t ring_gpu;
    uint64_t wb_gpu;
    uint8_t  doorbell_bar;
    uint8_t  doorbell_bar_valid;
    uint8_t  enabled;
    uint8_t  state;
    uint32_t vmid;
    uint64_t ptb;             /* page table base (GPU/system address) for VM context */
    uint64_t next_fence;
    uint64_t last_fence_completed;
    uint32_t irq_count;
    uint32_t err_count;
    uint32_t last_irq_status;
    int32_t  last_err;
    uint8_t  fw_loaded;
    uint8_t  smoke_ib_pending;
    uint8_t  reserved[2];
} rdna3_sdma_ring_t;

/* Backward-compatible alias: original code used ring as queue0. */
typedef rdna3_sdma_ring_t rdna3_sdma_queue_t;

typedef struct {
    uint32_t gc_base;
    uint32_t gc_base1;
    uint32_t gc_num_base;
    uint32_t gc_major;
    uint32_t num_instances;
    rdna3_sdma_ring_t ring[2]; /* queue0 per instance (compat) */
    /* multi-queue: additional queues per instance (queue1..). */
    rdna3_sdma_ring_t queues[RDNA3_SDMA_MAX_INSTANCES][RDNA3_SDMA_MAX_QUEUES];
    uint8_t  fw_loaded[RDNA3_SDMA_MAX_INSTANCES];
    uint8_t  ctx_switch_enabled;
    uint8_t  _pad2[3];
    /* last diagnostics */
    int32_t  last_error;
    uint32_t last_status;
    uint32_t last_rb_cntl;
    uint32_t last_f32_cntl;
} rdna3_sdma_t;

typedef struct {
    uint32_t num_instances;
    int32_t  error;
    uint32_t status[2];
    uint32_t rb_cntl[2];
    uint32_t f32_cntl[2];
} rdna3_sdma_status_t;

/* Emit backend (like rdna3_gfx_ring_t) for rdna3_n48n_ring_t. */
typedef struct {
    rdna3_core_t* core;
    rdna3_sdma_t* sdma;
    uint32_t instance;
    uint32_t _pad;
} rdna3_sdma_emit_t;

int rdna3_sdma_probe(rdna3_core_t* c, rdna3_sdma_t* sdma);
int rdna3_sdma_ring_init(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t ring_size);
uint64_t rdna3_sdma_ring_addr(const rdna3_sdma_t* sdma, uint32_t instance);
uint64_t rdna3_sdma_wb_addr(const rdna3_sdma_t* sdma, uint32_t instance);

int rdna3_sdma_start(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance);
int rdna3_sdma_stop(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance);
int rdna3_sdma_soft_reset(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance);
int rdna3_sdma_get_status(rdna3_core_t* c, rdna3_sdma_t* sdma, rdna3_sdma_status_t* out);

/* Queue helpers */
int rdna3_sdma_emit_init(rdna3_sdma_emit_t* e, rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance);
int rdna3_sdma_ring_emit(void* ctx, const uint32_t* dw, uint32_t ndw);
void rdna3_sdma_emit_fini(rdna3_sdma_emit_t* e);
int rdna3_sdma_ring_active(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance);

/* Packet builders. All append to dw[] at *p and advance *p. Callers ensure capacity.
 * SDMA IB/ring submissions must be padded to 8 DW boundaries. */
uint32_t* rdna3_sdma_pkt_nop(uint32_t* p, uint32_t count_dw);
uint32_t* rdna3_sdma_pkt_copy_linear(uint32_t* p, uint64_t src, uint64_t dst, uint32_t bytes);
uint32_t* rdna3_sdma_pkt_write(uint32_t* p, uint64_t dst, uint32_t value);
uint32_t* rdna3_sdma_pkt_fence(uint32_t* p, uint64_t addr, uint32_t value);
uint32_t* rdna3_sdma_pkt_fence64(uint32_t* p, uint64_t addr, uint64_t value);
uint32_t* rdna3_sdma_pkt_trap(uint32_t* p, uint32_t int_ctx);
uint32_t* rdna3_sdma_pkt_indirect(uint32_t* p, uint64_t ib_addr, uint32_t ib_dw, uint32_t vmid);
uint32_t* rdna3_sdma_pkt_poll_regmem32(uint32_t* p, uint64_t addr, uint32_t value, uint32_t mask,
                                       uint32_t func, uint32_t mem_poll, uint32_t interval, uint32_t retry);
uint32_t* rdna3_sdma_pkt_srbm_write(uint32_t* p, uint32_t reg, uint32_t value);
uint32_t* rdna3_sdma_pkt_gcr_req(uint32_t* p);
uint32_t* rdna3_sdma_pkt_const_fill(uint32_t* p, uint64_t dst, uint32_t value, uint32_t dword_count);
uint32_t* rdna3_sdma_pkt_cond_exec(uint32_t* p, uint64_t cond_addr, uint32_t ref, uint32_t exec_dw);

/* Pad packet buffer to 8-dword boundary with NOPs. Returns new p. */
uint32_t* rdna3_sdma_pkt_pad8(uint32_t* p, uint32_t* start);

/* Read ring pointers for diagnostics. rptr is returned as dword counter (HW byte counter >> 2). */
int rdna3_sdma_read_rptr(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t* rptr_out);
int rdna3_sdma_read_wptr(const rdna3_sdma_t* sdma, uint32_t instance, uint32_t* wptr_out);

/* Submit a linear copy (bytes) followed by a 64-bit fence to the WB fence page.
 * Polls for completion. Returns RDNA3_E_TIMEDOUT and snapshots diagnostics on timeout. */
int rdna3_sdma_copy(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                    uint64_t src_gpu, uint64_t dst_gpu, uint32_t bytes,
                    uint32_t timeout_ms, uint64_t* fence_out);

/* Smoke: submit WRITE to WB scratch + FENCE to WB fence, poll for completion. */
int rdna3_sdma_smoke_copy(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                          uint32_t timeout_ms, uint64_t* fence_out);

/* Smoke IB path: allocates a temporary DMA IB, submits INDIRECT -> IB(WRITE+FENCE), polls. */
int rdna3_sdma_smoke_ib(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                        uint32_t timeout_ms, uint64_t* fence_out);

/* Wait for SDMA WB fence (64-bit at fence_off) to become value. */
int rdna3_sdma_wait_fence(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                          uint64_t value, uint32_t timeout_ms);

/* Wait until SDMA ring is idle (rptr == wptr). */
int rdna3_sdma_wait_idle(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t timeout_ms);
/* Read/ack SDMA interrupt status (best-effort). Returns status value in *status_out. */
int rdna3_sdma_irq_status(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t* status_out);

/* Load SDMA microcode from a common-header firmware image (sdma_*.bin).
 * Direct hardware path: halts F32, writes UCODE_ADDR/DATA, then unhalts.
 * Should be called before ring start. On some Navi3 setups SDMA FW is PSP-loaded;
 * this path is for bring-up / when PSP loading is not available. */
int rdna3_sdma_load_ucode(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                          const uint8_t* data, uint32_t len);
int rdna3_sdma_load_ucode_slot(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                               uint32_t slot, uint32_t blob_size);

/* Boot: optionally load firmware, then start queue0 and verify status. */
int rdna3_sdma_boot(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                    const uint8_t* fw_data, uint32_t fw_len);

/* Set VM context (VMID/PTB) for a queue. PTB is the GPU address of the page table root. */
int rdna3_sdma_set_vmid(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                        uint32_t queue, uint32_t vmid, uint64_t ptb);

/* Emit GCR_REQ + fence to invalidate VM/TLB paths for this queue's VMID. */
int rdna3_sdma_vm_invalidate(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                             uint32_t queue, uint32_t timeout_ms);

/* Fill dst with a constant 32-bit value for dword_count dwords (4 bytes each). */
int rdna3_sdma_fill(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                    uint64_t dst_gpu, uint32_t value, uint32_t dword_count,
                    uint32_t timeout_ms, uint64_t* fence_out);

/* IRQ/completion handling: reads status, acknowledges/tracks completion, returns status. */
int rdna3_sdma_process_irq(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t* status_out);

/* Recovery: soft reset + restart queue0 (and selected queue state). */
int rdna3_sdma_recover(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance);

/* Multi-queue: initialize/start/stop a software-managed queue context. Queue 0 maps to HW queue0.
 * Additional queues are context-switched onto HW queue0 (mock-HAL safe). */
int rdna3_sdma_queue_init(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t queue, uint32_t ring_size);
int rdna3_sdma_queue_start(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t queue);
int rdna3_sdma_queue_stop(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t queue);
int rdna3_sdma_queue_submit(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t queue,
                            const uint32_t* dw, uint32_t ndw);
int rdna3_sdma_queue_switch(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t queue);
int rdna3_sdma_queue_fini(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t queue);

/* Cleanup all queues/instances resources allocated by this SDMA context. */
void rdna3_sdma_fini(rdna3_core_t* c, rdna3_sdma_t* sdma);

#ifdef __cplusplus
}
#endif
#endif
