/* RDNA 3 interrupt handler (OSSSYS IH v6): ring setup, vector decoding and dispatch.
 *
 * Programming sequence follows amdgpu ih_v6_0.c and nbio_v4_3.c; register offsets and bit
 * positions come from osssys_6_0_0 / nbio_4_3_0. Ring 0 and ring 1 (retry) are supported.
 * Doorbell RPTR, basic retry-page-fault ack, and storm throttling are implemented.
 *
 * Lifecycle:
 *     rdna3_ih_init()      allocate ring + writeback + dummy page, look up OSSSYS/NBIF.
 *                          Writes no registers.
 *     (optional)           map ring_slot into the GART and set ih->ring_gpu (see below)
 *     rdna3_ih_register()  add handlers (or rdna3_ih_install_default_handlers())
 *     (host)               arm the MSI source, THEN
 *     rdna3_ih_enable()    program and enable the ring (hardware writes)
 *     rdna3_ih_process()   call from the MSI handler: drains the ring, calls the handlers
 *     rdna3_ih_stop()      disable the ring and free the memory
 *
 * Ring addressing. By default the IH reads/writes the ring through its bus (DMA) address
 * (MC_SPACE 2), which needs IH_CHICKEN.MC_SPACE_GPA_ENABLE; enable() sets it. amdgpu only
 * does that when the firmware was loaded directly, because with PSP loading the PSP
 * bootloader owns the bit. In that case map the pages into the GART (rdna3_gart_map(),
 * RDNA3_IH_TOTAL_SIZE(ring_size) / 4096 pages starting at ring_iova) and set ring_gpu to
 * the GPU address before rdna3_ih_enable(); the IH then uses MC_SPACE 4 (VMID 0).
 *
 * Ring 1 is supported for retry page faults (init/program/drain/teardown). The same
 * GART-vs-bus rule applies via ring1_gpu. Doorbell mode is supported for both rings.
 *
 * Threading: nothing here is thread safe. The caller serialises init/enable/process/stop
 * (the dext runs all of them on its default dispatch queue). Handlers run inside
 * rdna3_ih_process() and must not call back into this module.
 *
 * Plain C, no DriverKit dependencies. */
#ifndef RDNA3_IH_H
#define RDNA3_IH_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_mes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_IH_ENTRY_DWORDS 8u
#define RDNA3_IH_ENTRY_SIZE (RDNA3_IH_ENTRY_DWORDS * 4u)
#define RDNA3_IH_RING_SIZE (256u << 10)

/* Writeback page appended to the ring in the same DMA allocation: the IH stores its write
 * pointer at +0 (bit 0 = overflow flag). +4 is reserved for a software rptr copy. */
#define RDNA3_IH_WB_SIZE      4096u
#define RDNA3_IH_WB_WPTR_OFF  0u
#define RDNA3_IH_WB_RPTR_OFF  4u
#define RDNA3_IH_TOTAL_SIZE(ring_size) ((uint64_t)(ring_size) + RDNA3_IH_WB_SIZE)

/* Entries handled per rdna3_ih_process() call. A flooding source cannot keep the caller
 * in the loop forever; when the limit is hit the return value equals this constant. */
#define RDNA3_IH_MAX_BATCH     1024u
#define RDNA3_IH_MAX_HANDLERS  32u

/* Basic storm throttling: if a single process() call drains this many entries, the
 * interrupt is considered storming and the caller may back off (see stats). */
#define RDNA3_IH_STORM_THRESHOLD 512u

/* SOC21 IH client ids (soc15_ih_clientid.h) used by RDNA 3. */
enum {
    RDNA3_IH_CLIENT_IH       = 0x00,
    RDNA3_IH_CLIENT_SDMA0    = 0x01,
    RDNA3_IH_CLIENT_SDMA1    = 0x02,
    RDNA3_IH_CLIENT_SDMA2    = 0x03,
    RDNA3_IH_CLIENT_SDMA3    = 0x04,
    RDNA3_IH_CLIENT_GFX      = 0x0a,   /* GFXHUB (UTCL2) page faults */
    RDNA3_IH_CLIENT_VMC      = 0x12,   /* MMHUB page faults */
    RDNA3_IH_CLIENT_MES      = 0x13,   /* MES */
    RDNA3_IH_CLIENT_GRBM_CP  = 0x14    /* command processor */
};

/* Source ids (irqsrcs_gfx_11_0_0.h, irqsrcs_vmc_1_0.h; UTCL2_1_0__SRCID__FAULT is 0 too). */
enum {
    RDNA3_IH_SRC_VM_FAULT        = 0,
    RDNA3_IH_SRC_CP_EOP          = 181,
    RDNA3_IH_SRC_CP_BAD_OPCODE   = 183,
    RDNA3_IH_SRC_CP_PRIV_REG     = 184,
    RDNA3_IH_SRC_CP_PRIV_INSTR   = 185,
    RDNA3_IH_SRC_SDMA_TRAP       = 0,      /* SDMA trap (client-specific) */
    RDNA3_IH_SRC_MES_QUEUE       = 0       /* MES queue interrupt (client-specific) */
};

/* Match every source id of a client. */
#define RDNA3_IH_SRC_ANY 0xFFFFu

/* Maximum outstanding retry-CAM page faults tracked in software. */
#define RDNA3_IH_RETRY_CAM_MAX 16u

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

/* Software view of one retry page fault (CAM-style tracking). The hardware CAM is
 * ASIC-specific; this record captures the fault so the driver can service/replay it and
 * expose diagnostics.
 *
 * Lifecycle (software model, no HW CAM programming):
 *  - record/ack: fault observed on ring1 -> fault status snapshot+W1C clear, CAM entry
 *    recorded as valid+acked (deduped by hub/vmid/pasid/addr/node).
 *  - replay: software has fixed the mapping and requests replay bookkeeping -> replayed=1.
 *  - clear: remove entry (or all) after replay or on reset.
 * Repeated delivery of the same fault does not create duplicate pending CAM work. */
typedef struct {
    uint8_t  valid;
    uint8_t  acked;         /* fault status snapshot/W1C clear performed */
    uint8_t  replayed;      /* replay/mapping-fix bookkeeping completed */
    uint8_t  hub;           /* 0 = GFXHUB, 1 = MMHUB */
    uint8_t  vmid;
    uint16_t pasid;
    uint8_t  client_id;
    uint8_t  source_id;
    uint8_t  node_id;
    uint8_t  _pad[3];
    uint64_t addr;          /* faulting page address (48-bit) */
    uint32_t status;        /* VM_L2_PROTECTION_FAULT_STATUS snapshot */
    uint32_t context[4];    /* raw IH context dwords */
    uint64_t timestamp;
} rdna3_ih_retry_cam_t;

/* Decode one little-endian IH v6 entry. */
int rdna3_ih_decode(const uint8_t* data, uint32_t size, RDNA3IHEntry* out);

/* Handler: called once per matching entry. `ctx` is the pointer given to register. */
typedef void (*rdna3_ih_handler_fn)(rdna3_core_t* c, void* ctx, const RDNA3IHEntry* e);

typedef struct {
    uint16_t client;
    uint16_t source;            /* source id or RDNA3_IH_SRC_ANY */
    rdna3_ih_handler_fn fn;
    void* ctx;
} rdna3_ih_handler_t;

/* Counters. Written only by rdna3_ih_process(); other threads may read them (naturally
 * aligned 64-bit loads), the values are statistics, not synchronisation. */
typedef struct {
    uint64_t batches;           /* process() calls that found work */
    uint64_t entries;           /* vectors consumed (ring0 + ring1) */
    uint64_t unhandled;         /* vectors no handler matched */
    uint64_t overflows;         /* ring overflows (entries were lost), ring0 + ring1 */
    uint64_t cp_eop;            /* CP end-of-pipe interrupts */
    uint64_t cp_faults;         /* CP bad opcode / privileged register / instruction faults */
    uint64_t vm_faults;         /* GPUVM page faults, both hubs */
    uint64_t last_vm_fault_addr;    /* page address of the last fault */
    uint16_t last_vm_fault_pasid;
    uint8_t  last_vm_fault_vmid;
    uint8_t  last_vm_fault_hub;     /* 0 = GFXHUB, 1 = MMHUB */
    uint8_t  last_cp_fault_source;  /* RDNA3_IH_SRC_CP_* of the last CP fault */
    uint8_t  _pad[3];
    uint64_t sdma_irqs;         /* SDMA interrupts */
    uint64_t mes_irqs;          /* MES interrupts */
    uint64_t vm_fault_retries;  /* retry page faults (ring1 / retry CAM path) */
    uint64_t storms;            /* process() calls that hit storm threshold */
    uint32_t last_vm_fault_status;  /* VM_L2_PROTECTION_FAULT_STATUS snapshot */
    uint32_t notify_dropped;    /* coalesced/dropped userspace notifications (backpressure) */
    /* Ring1 / retry diagnostics */
    uint64_t ring1_entries;     /* vectors consumed from ring1 */
    uint64_t ring1_overflows;   /* ring1 overflows */
    /* MMHUB/GFXHUB fault-status snapshots (last read/clear). */
    uint32_t last_gfxhub_fault_status;
    uint32_t last_mmhub_fault_status;
    /* Doorbell RPTR diagnostics */
    uint8_t  doorbell_mode;     /* 1 if ring0 RPTR doorbell was requested */
    uint8_t  doorbell_fallback; /* 1 if BAR2 doorbell unavailable and MMIO RPTR is used */
    uint8_t  ring1_doorbell_mode;
    uint8_t  ring1_doorbell_fallback;
    uint32_t retry_cam_pending; /* outstanding retry CAM entries */
    uint32_t retry_cam_serviced;/* total serviced retry CAM entries */
    uint64_t last_timestamp;    /* last IH timestamp seen */
    /* Internal-only diagnostics (not part of the shared ABI). */
    uint8_t  last_sdma_client;  /* RDNA3_IH_CLIENT_SDMA* of last SDMA IRQ */
    uint8_t  last_mes_source;   /* source id of last MES IRQ */
    uint16_t _pad2;
} rdna3_ih_stats_t;

typedef struct {
    uint32_t osssys_base;       /* OSSSYS register base, dwords */
    uint32_t nbif_base;         /* NBIF register base for base index 2, dwords */
    /* Ring 0 */
    uint32_t ring_slot;         /* DMA slot: ring followed by the writeback page */
    uint32_t ring_size;         /* bytes of ring (power of two), without the writeback page */
    uint64_t ring_iova;         /* bus address of the ring */
    uint64_t wptr_iova;         /* bus address of the wptr writeback (ring_iova + ring_size) */
    uint64_t ring_gpu;          /* GART address of the same pages, 0 = use the bus address */
    uint32_t dummy_slot;        /* page for NBIF INTERRUPT_CNTL2 (dummy read target) */
    uint64_t dummy_iova;
    uint32_t doorbell_index;    /* 0 = RPTR via MMIO register; non-zero = RPTR via doorbell */
    uint32_t rptr;              /* software read pointer, bytes */
    uint32_t ptr_mask;          /* ring_size - 1 */
    uint8_t valid;              /* init() succeeded and the memory is allocated */
    uint8_t programmed;         /* enable() wrote registers at least once: stop() must undo it */
    uint8_t enabled;
    uint8_t doorbell_use_mmio;  /* 1 if doorbell RPTR BAR2 mapping unavailable; MMIO used */
    uint8_t* ring_cpu;          /* CPU view of the ring */
    volatile uint32_t* wptr_cpu;
    /* Ring 1 (retry page faults) */
    uint32_t ring1_slot;
    uint32_t ring1_size;
    uint64_t ring1_iova;
    uint64_t ring1_wptr_iova;
    uint64_t ring1_gpu;
    uint32_t ring1_doorbell_index;
    uint32_t ring1_rptr;
    uint32_t ring1_ptr_mask;
    uint8_t ring1_valid;
    uint8_t ring1_programmed;
    uint8_t ring1_enabled;
    uint8_t ring1_doorbell_use_mmio;
    uint8_t* ring1_cpu;
    volatile uint32_t* ring1_wptr_cpu;
    /* Shared */
    uint32_t nhandlers;
    rdna3_ih_handler_t handlers[RDNA3_IH_MAX_HANDLERS];
    rdna3_ih_stats_t stats;
    /* Retry CAM software tracking (ring1 page faults). */
    rdna3_ih_retry_cam_t retry_cam[RDNA3_IH_RETRY_CAM_MAX];
    uint32_t retry_cam_head;    /* next slot to overwrite when full */
    void* mes;                  /* optional MES context */
    void (*mes_drain)(rdna3_core_t* c, void* mes);
} rdna3_ih_ring_t;

/* Allocate ring 0 (ring_size bytes, power of two, >= 4096) with its writeback page and the
 * dummy page, and resolve OSSSYS / NBIF from IP discovery. No register is written, so this
 * is safe in read-only mode. doorbell_index == 0 uses MMIO RPTR; non-zero uses the doorbell.
 * RDNA3_E_INVAL bad size, RDNA3_E_NOENT no OSSSYS/NBIF, RDNA3_E_DATA an IP block
 * without the needed base, RDNA3_E_UNSUPP the HAL has no dma_cpu, RDNA3_E_NOSPC / _NOMEM. */
int rdna3_ih_init(rdna3_core_t* c, rdna3_ih_ring_t* ih,
                  uint32_t ring_size, uint32_t doorbell_index);

/* Allocate/program ring 1 (retry page faults). Requires a successful rdna3_ih_init() first. */
int rdna3_ih_init_ring1(rdna3_core_t* c, rdna3_ih_ring_t* ih,
                        uint32_t ring_size, uint32_t doorbell_index);

/* Add a handler for (client, source); source may be RDNA3_IH_SRC_ANY. Every matching
 * handler runs. RDNA3_E_INVAL: bad args or the same (client, source) pair is already there,
 * RDNA3_E_NOSPC: table full. May be called before or after enable. */
int rdna3_ih_register(rdna3_ih_ring_t* ih, uint8_t client, uint16_t source,
                      rdna3_ih_handler_fn fn, void* ctx);

/* CP EOP, CP faults and GPUVM faults (see rdna3_ih.c for what each one does). */
int rdna3_ih_install_default_handlers(rdna3_ih_ring_t* ih);

/* Bind MES instance for interrupt-driven log drain (optional). */
void rdna3_ih_set_mes(rdna3_ih_ring_t* ih, void* mes,
                     void (*drain)(rdna3_core_t* c, void* mes));

/* Address the IH uses for the ring: ring_gpu if set, else the bus address. */
uint64_t rdna3_ih_ring_addr(const rdna3_ih_ring_t* ih);
uint64_t rdna3_ih_ring1_addr(const rdna3_ih_ring_t* ih);

/* Program the OSSSYS ring and the NBIF interrupt control, then enable the ring and its
 * interrupt. Hardware writes: bring-up mode only. The interrupt source (MSI) must already
 * be armed. Re-enabling an enabled ring disables it first.
 * RDNA3_E_INVAL (not initialised, or ring address not 256-byte aligned or above 48 bits),
 * RDNA3_E_IO (register access failed). */
int rdna3_ih_enable(rdna3_core_t* c, rdna3_ih_ring_t* ih);

/* Disable the ring and its interrupt and reset the pointers. The memory is kept. */
int rdna3_ih_disable(rdna3_core_t* c, rdna3_ih_ring_t* ih);

/* Drain ring 0 and ring 1 (if enabled): decode each vector, call the matching handlers,
 * then publish the new read pointer (this also re-arms the MSI). Handles ring overflow like
 * amdgpu (skip to the oldest surviving vector, clear the overflow flag).
 * Returns the number of vectors consumed (>= 0), or a negative RDNA3_E_* code. A return value
 * of RDNA3_IH_MAX_BATCH means more may be pending: call again. */
int rdna3_ih_process(rdna3_core_t* c, rdna3_ih_ring_t* ih);

/* Read and clear VM_L2_PROTECTION_FAULT_STATUS for a hub (0=GFXHUB, 1=MMHUB).
 * Returns the status value (0 on unsupported/unavailable). */
uint32_t rdna3_ih_read_l2_fault_status(rdna3_core_t* c, uint8_t hub);

/* Read and W1C-clear fault status for both hubs (GFXHUB then MMHUB).
 * Returns bit0 if GFXHUB had status, bit1 if MMHUB had status. */
uint32_t rdna3_ih_read_clear_both_fault_status(rdna3_core_t* c, rdna3_ih_ring_t* ih);

/* Retry-fault handling (best-effort, no HW CAM programming):
 * - snapshots/clears VM_L2_PROTECTION_FAULT_STATUS for the reporting hub and also
 *   reads/clears the peer hub (MMHUB/GFXHUB both covered for diagnostics)
 * - records the fault in the software retry CAM as valid+acked (deduped)
 * - does NOT mark replayed; call rdna3_ih_retry_cam_replay_* after mapping fix
 * Safe to call from IH handler context; does not sleep. */
void rdna3_ih_ack_retry_fault(rdna3_core_t* c, rdna3_ih_ring_t* ih, const RDNA3IHEntry* e);

/* Return number of pending retry CAM entries (valid && !replayed). */
uint32_t rdna3_ih_retry_cam_pending(const rdna3_ih_ring_t* ih);

/* Copy out retry CAM entries (newest-first). Returns number copied. */
uint32_t rdna3_ih_retry_cam_snapshot(const rdna3_ih_ring_t* ih,
                                     rdna3_ih_retry_cam_t* out, uint32_t max_out);

/* Mark one pending CAM entry replayed (by snapshot index in newest-first order).
 * Returns 1 if an entry was replayed, 0 otherwise. */
uint32_t rdna3_ih_retry_cam_replay_one(rdna3_ih_ring_t* ih, uint32_t newest_index);

/* Mark all valid pending retry CAM entries as replayed. Returns count. */
uint32_t rdna3_ih_retry_cam_replay_all(rdna3_ih_ring_t* ih);

/* Clear one CAM entry (by newest-first index). Returns 1 if cleared. */
uint32_t rdna3_ih_retry_cam_clear_one(rdna3_ih_ring_t* ih, uint32_t newest_index);

/* Clear all CAM entries and reset pending counters. */
void rdna3_ih_retry_cam_clear_all(rdna3_ih_ring_t* ih);

/* ============================================================================
 * Hardware Retry CAM Programming (RDNA3 / GFX11)
 * ============================================================================
 *
 * The hardware retry CAM in MMHUB/GFXHUB handles retry page faults by latching
 * fault information and requiring software to service the mapping before
 * replaying the fault. This section provides direct hardware CAM programming.
 *
 * Hardware CAM registers (MMHUB/GFXHUB, from mmhub_v3_0_2_offset.h):
 *   VM_L2_CAM_* registers for CAM indexing, matching, and replay
 */

#define RDNA3_IH_HW_CAM_MAX_ENTRIES  32  /* hardware CAM entries per hub */

/* Hardware CAM entry structure (matches hardware CAM entry format) */
typedef struct {
    uint64_t addr;          /* faulting address (48-bit) */
    uint32_t vmid;          /* VMID (6 bits) */
    uint32_t pasid;         /* PASID (16 bits) */
    uint32_t node_id;       /* node ID */
    uint32_t client_id;     /* client ID */
    uint32_t source_id;     /* source ID */
    uint32_t status;        /* fault status */
    uint8_t  valid;
    uint8_t  acked;
    uint8_t  replayed;
    uint8_t  hub;           /* 0 = GFXHUB, 1 = MMHUB */
    uint8_t  _pad[3];
} rdna3_ih_hw_cam_entry_t;

/* Hardware CAM register offsets (per hub, from mmhub_v3_0_2_offset.h) */
#define RDNA3_IH_HW_CAM_BASE              0x0000  /* base offset in hub register space */
#define RDNA3_IH_HW_CAM_CNTL              0x00    /* CAM control */
#define RDNA3_IH_HW_CAM_INDEX             0x04    /* CAM index (read/write) */
#define RDNA3_IH_HW_CAM_ADDR_LO           0x08    /* fault address low */
#define RDNA3_IH_HW_CAM_ADDR_HI           0x0C    /* fault address high */
#define RDNA3_IH_HW_CAM_VMID_PASID        0x10    /* VMID[5:0] | PASID[21:6] */
#define RDNA3_IH_HW_CAM_NODE_CLIENT       0x14    /* NODE_ID[15:0] | CLIENT_ID[7:0] | SOURCE_ID[7:0] */
#define RDNA3_IH_HW_CAM_STATUS            0x18    /* fault status */
#define RDNA3_IH_HW_CAM_REPLAY            0x1C    /* replay control */

/* Hardware CAM control bits */
#define RDNA3_IH_HW_CAM_CNTL_EN           (1u << 0)  /* CAM enable */
#define RDNA3_IH_HW_CAM_CNTL_FLUSH        (1u << 1)  /* flush CAM */
#define RDNA3_IH_HW_CAM_CNTL_AUTO_REPLAY  (1u << 2)  /* auto-replay on mapping fix */

/* Hardware CAM replay control bits */
#define RDNA3_IH_HW_CAM_REPLAY_VALID      (1u << 0)  /* valid entry to replay */
#define RDNA3_IH_HW_CAM_REPLAY_INDEX_MASK 0x1F       /* 5-bit CAM index */

/* Initialize hardware retry CAM for a hub.
 * Returns RDNA3_OK on success, or negative error code. */
int rdna3_ih_hw_cam_init(rdna3_core_t* c, uint8_t hub);

/* Add or update a hardware CAM entry for a retry fault.
 * Returns RDNA3_OK on success, RDNA3_E_NOSPC if CAM is full. */
int rdna3_ih_hw_cam_add(rdna3_core_t* c, uint8_t hub,
                        const rdna3_ih_hw_cam_entry_t* entry,
                        uint32_t* out_index);

/* Replay a specific hardware CAM entry (trigger hardware to retry translation).
 * Returns RDNA3_OK on success. */
int rdna3_ih_hw_cam_replay(rdna3_core_t* c, uint8_t hub, uint32_t cam_index);

/* Clear a specific hardware CAM entry.
 * Returns RDNA3_OK on success, RDNA3_E_NOENT if entry not found. */
int rdna3_ih_hw_cam_clear(rdna3_core_t* c, uint8_t hub, uint32_t cam_index);

/* Clear all hardware CAM entries for a hub.
 * Returns number of entries cleared. */
uint32_t rdna3_ih_hw_cam_clear_all(rdna3_core_t* c, uint8_t hub);

/* Get hardware CAM status (number of valid/pending entries).
 * Returns RDNA3_OK on success, fills pending/valid counts. */
int rdna3_ih_hw_cam_get_status(rdna3_core_t* c, uint8_t hub,
                               uint32_t* pending, uint32_t* valid);

/* Read a specific hardware CAM entry.
 * Returns RDNA3_OK on success, RDNA3_E_NOENT if index invalid. */
int rdna3_ih_hw_cam_read_entry(rdna3_core_t* c, uint8_t hub,
                               uint32_t index, rdna3_ih_hw_cam_entry_t* out);

/* Migrate software CAM entries to hardware CAM.
 * Called after hardware CAM is initialized to sync existing software entries.
 * Returns number of entries migrated. */
uint32_t rdna3_ih_migrate_sw_to_hw_cam(rdna3_core_t* c, rdna3_ih_ring_t* ih, uint8_t hub);

/* Enable/disable hardware CAM for a hub. */
int rdna3_ih_hw_cam_enable(rdna3_core_t* c, uint8_t hub, uint8_t enable);

/* Flush hardware CAM for a hub (wait for all pending replays to complete). */
int rdna3_ih_hw_cam_flush(rdna3_core_t* c, uint8_t hub);

/* MSI/doorbell self-test diagnostics (no HW side effects except optional MMIO reads).
 * Returns 0 on success; fills out booleans/values when pointers are non-NULL. */
int rdna3_ih_selftest(rdna3_core_t* c, rdna3_ih_ring_t* ih,
                      uint32_t* ring0_cntl, uint32_t* ring1_cntl,
                      uint32_t* ring0_status, uint32_t* ring1_status);

/* disable + free. If the ring cannot be disabled the memory is deliberately kept (the IH
 * may still write to it) and RDNA3_E_IO is returned; a later call can retry. */
int rdna3_ih_stop(rdna3_core_t* c, rdna3_ih_ring_t* ih);

#ifdef __cplusplus
}
#endif
#endif
