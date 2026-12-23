/* RDNA 3 MES scheduler API and submission transport. */
#ifndef RDNA3_MES_H
#define RDNA3_MES_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_gmc.h"
#include "rdna3_gfx.h"   /* rdna3_gfx_mapper_t */

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_MES_API_FRAME_DWORDS 64u
#define RDNA3_MES_MAX_QUEUES 64u
#define RDNA3_MES_WB_SIZE 4096u
#define RDNA3_MES_WB_RPTR_OFF 0u
#define RDNA3_MES_WB_WPTR_OFF 8u
#define RDNA3_MES_WB_API_FENCE_OFF 16u
#define RDNA3_MES_WB_RING_FENCE_OFF 24u
/* Backwards-compatible name for the API completion fence. */
#define RDNA3_MES_WB_FENCE_OFF RDNA3_MES_WB_API_FENCE_OFF
/* Software-owned: wptr of the last completed submission. */
#define RDNA3_MES_WB_RETIRED_OFF 32u
#define RDNA3_MES_WB_SUSPEND_FENCE_OFF 40u
#define RDNA3_MES_DEFAULT_TIMEOUT_MS 2100u

/* MES v11 scheduler opcodes (mes_v11_api_def.h). */
#define RDNA3_MES_SCH_API_SET_HW_RESOURCES 0u
#define RDNA3_MES_SCH_API_SET_SCHEDULING_CONFIG 1u
#define RDNA3_MES_SCH_API_ADD_QUEUE        2u
#define RDNA3_MES_SCH_API_REMOVE_QUEUE     3u
#define RDNA3_MES_SCH_API_PERFORM_YIELD    4u
#define RDNA3_MES_SCH_API_SUSPEND          5u
#define RDNA3_MES_SCH_API_RESUME           6u
#define RDNA3_MES_SCH_API_SET_LOG_BUFFER   9u
#define RDNA3_MES_SCH_API_CHANGE_GANG_PRIORITY 10u
#define RDNA3_MES_SCH_API_QUERY_SCHEDULER_STATUS 11u
#define RDNA3_MES_SCH_API_SET_HW_RESOURCES_1 19u

/* MES API completion status (MES_API_STATUS.api_completion_fence_value low semantics are
 * firmware-defined; 0 means not completed, non-zero written by MES on completion). */
#define RDNA3_MES_API_STATUS_OK             1u
#define RDNA3_MES_API_STATUS_TIMEOUT        2u
#define RDNA3_MES_API_STATUS_ERROR          3u

/* Bounds for queue parameters that come from user space (see rdna3_mes_add_queue()). */
#define RDNA3_MES_MAX_PIPES      4u
#define RDNA3_MES_MAX_HW_QUEUES  8u
#define RDNA3_MES_MQD_SIZE       4096u  /* conservative cap; v11_gfx_mqd is 512 dwords (2 KiB) */
#define RDNA3_MES_PT_SIZE        4096u  /* page-table root */

/* Queue lifecycle state (software-tracked, tied to process/VMID ownership). */
#define RDNA3_MES_QSTATE_FREE      0u
#define RDNA3_MES_QSTATE_CREATED   1u  /* reserved by owner, not mapped to HW */
#define RDNA3_MES_QSTATE_MAPPED    2u  /* ADD_QUEUE submitted successfully */
#define RDNA3_MES_QSTATE_SUSPENDED 3u  /* SUSPEND submitted successfully */

/* Doorbell: AMDGPU_NAVI10_DOORBELL_MES_RING0 is 0x00B (64-bit slots); amdgpu
 * uses the dword index (<< 1). Byte offset inside BAR2 = index * 4. */
#define RDNA3_MES_DOORBELL_INDEX (0x00Bu << 1)
#define RDNA3_MES_DOORBELL_OFFSET (RDNA3_MES_DOORBELL_INDEX * 4u)
/* KIQ (pipe 1) doorbell: AMDGPU_NAVI10_DOORBELL_MES_RING1 is 0x00C (64-bit slots). */
#define RDNA3_MES_KIQ_DOORBELL_INDEX (0x00Cu << 1)
#define RDNA3_MES_KIQ_DOORBELL_OFFSET (RDNA3_MES_KIQ_DOORBELL_INDEX * 4u)

#define RDNA3_MES_PIPE_SCH 0u
#define RDNA3_MES_PIPE_KIQ 1u

#define RDNA3_MES_LOG_DEFAULT_SIZE 4096u
#define RDNA3_MES_SCHQ_MQD_SIZE 512u
#define RDNA3_MES_LOG_EVENT_CAP 64u

typedef enum {
    RDNA3_MES_QUEUE_GFX = 0,
    RDNA3_MES_QUEUE_COMPUTE = 1,
    RDNA3_MES_QUEUE_SDMA = 2
} rdna3_mes_queue_type_t;

typedef struct {
    uint32_t seqnum;
    uint32_t operation;
    uint32_t result;        /* 0=success on firmware side, non-zero error */
    uint64_t timestamp;
    uint64_t context;
} rdna3_mes_log_event_t;

typedef struct {
    uint8_t ready;       /* firmware image parsed and validated */
    uint8_t running;     /* set only after MINSTRET proves the MES core executes */
    uint8_t booted;      /* CP_MES pipe 0 boot completed and was observed */
    uint32_t gc_base1;   /* GC register aperture base index 1 (GC 11.0) */
    uint8_t gfx_mapped;
    uint8_t compute_mapped;
    uint8_t sdma_mapped;
    struct {
        uint32_t slot, data_slot;      /* staged instruction / data images (DMA slots) */
        uint64_t iova, data_iova;
        uint32_t size, data_size;
        uint64_t uc_start, data_start;
        uint32_t version, data_version;
        uint64_t gpu, data_gpu;        /* GART addresses, set by rdna3_mes_start() */
        uint64_t data_map;             /* unaligned base of the data mapping */
        uint32_t pages, data_pages;
    } fw[2];                           /* indexed by RDNA3_MES_PIPE_* */
    uint32_t mes_ring_slot;
    uint64_t mes_ring_iova;
    uint32_t mes_ring_size;
    uint64_t mes_wptr;   /* free-running dword pointer; MES ring uses 64-bit pointers */
    uint64_t next_fence;
    uint64_t mes_sch_ctx_iova; /* driver-owned scheduler context (inside ring DMA) */
    uint8_t hw_resources_set;  /* SET_HW_RESOURCES accepted by MES */
    uint8_t doorbell_bar;
    uint32_t doorbell_offset; /* byte offset in doorbell BAR, not an index */
    uint8_t doorbell_configured;

    uint8_t  kiq_booted;

    /* Scheduler MQD (driver-owned). Used for pipe 0 scheduler context bring-up. */
    uint32_t schq_mqd_slot;
    uint64_t schq_mqd_iova;
    uint64_t schq_mqd_gpu;  /* GART/identity-mapped address used in MES packets */
    uint32_t schq_mqd_size;
    uint8_t  schq_initialized;

    /* Set by rdna3_mes_hw_init(). */
    uint64_t mes_ring_gpu;
    rdna3_gfx_mapper_t mapper;
    uint32_t mapped_pages;
    uint32_t sched_version;     /* CP_MES_GP3_LO of pipe 0 */

    /* MES event/log buffer (driver-owned DMA). */
    uint32_t log_slot;
    uint64_t log_iova;
    uint64_t log_gpu;         /* GART/identity-mapped address used in MES packets */
    uint32_t log_size;
    uint8_t  log_enabled;
    uint32_t log_seqnum;      /* last parsed log sequence number (async drain cursor) */
    uint32_t log_rptr;        /* software read cursor in entries (async drain) */
    uint32_t log_wraparound_seen;
    uint32_t log_evt_head;
    uint32_t log_evt_tail;
    uint32_t log_evt_count;
    rdna3_mes_log_event_t log_evt[RDNA3_MES_LOG_EVENT_CAP];

    /* HW resources configuration (programmed into SET_HW_RESOURCES). */
    uint32_t vmid_mask_mmhub;
    uint32_t vmid_mask_gfxhub;
    uint32_t gds_size;
    uint32_t paging_vmid;
    uint8_t  hw_resources_1_set;
    uint8_t  scheduling_config_set;

    /* Optional GMC for MES-VMID TLB invalidation (VMID 8..15). */
    rdna3_gmc_t* gmc;

    struct {
        uint8_t  state;             /* RDNA3_MES_QSTATE_* */
        uint8_t  used;              /* mapped to HW (compat with existing code) */
        rdna3_mes_queue_type_t type;
        uint32_t pipe;
        uint32_t queue;
        uint32_t vmid;              /* registered GPUVM context (GMC VMID) */
        uint64_t owner;             /* userspace/process ownership tag (0 = kernel) */
        uint32_t pasid;             /* PASID/process id hint (0 = kernel/internal) */
        uint32_t doorbell_offset;
        uint32_t mqd_slot, wptr_slot;
        uint64_t page_table_iova;   /* must match the registered VM root */
        uint64_t mqd_iova;
        uint64_t wptr_iova;
        uint32_t gang_id;           /* returned/used for suspend/resume when available */
        uint32_t reserved0;
        uint64_t mqd_gart, wptr_gart;      /* GART mappings held while MAPPED */
        uint32_t mqd_pages, wptr_pages;
    } queues[RDNA3_MES_MAX_QUEUES];
} rdna3_mes_t;

typedef struct {
    rdna3_mes_queue_type_t queue_type;
    uint32_t pipe_id;
    uint32_t queue_id;
    uint32_t doorbell_index; /* byte offset in the doorbell BAR */
    uint64_t mqd_iova;
    uint64_t wptr_iova;
    uint64_t page_table_iova;
    uint32_t vmid;
    uint32_t pasid; /* optional; 0 = kernel/internal */
    uint32_t reserved0;
} rdna3_mes_queue_t;

/* What MES itself is told about a queue; resolved by the driver, never taken from user space. */
typedef struct {
    uint64_t mqd_gpu;           /* GART */
    uint64_t wptr_gpu;          /* GART */
    uint64_t page_table_base;   /* physical address of the VM root with PTE flags */
    uint64_t process_ctx_gpu;   /* GART, one page per VMID */
    uint64_t gang_ctx_gpu;      /* GART, one page per queue */
    uint64_t va_end;            /* last page number of the VM */
    uint32_t vm_context_cntl;
} rdna3_mes_queue_hw_t;

int rdna3_mes_probe(rdna3_core_t* c, rdna3_mes_t* mes);
/* Stage one image for direct loading: RDNA3_MES_PIPE_SCH takes gc_*_mes_2.bin,
 * RDNA3_MES_PIPE_KIQ takes gc_*_mes1.bin. Rejected while the engine holds mappings. */
int rdna3_mes_load_fw(rdna3_core_t* c, rdna3_mes_t* mes, uint32_t pipe,
                      uint32_t dma_slot, uint32_t blob_size);
/* Start MES pipes 0/1 on firmware the PSP loaded. Byte start addresses come from the mes_2 and
 * mes1 headers. Sets booted/kiq_booted only; rdna3_mes_hw_init() creates the queues. */
int rdna3_mes_boot_psp(rdna3_core_t* c, rdna3_mes_t* mes, uint64_t sch_start, uint64_t kiq_start);

/* After rdna3_mes_boot_psp(): create the command queues and initialise the scheduler
 * (mes_v11_0_hw_init): KIQ HQD by registers, scheduler queue through MAP_QUEUES,
 * SET_HW_RESOURCES(_1), QUERY_SCHEDULER_STATUS. Needs the doorbell aperture enabled.
 * Sets running on success. rdna3_mes_stop() releases everything. */
int rdna3_mes_hw_init(rdna3_core_t* c, rdna3_mes_t* mes, const rdna3_gfx_mapper_t* mapper);
/* NBIO 4.3: enable the doorbell aperture and route GC and SDMA doorbells. */
int rdna3_nbio_doorbell_init(rdna3_core_t* c);

/* Direct (non-PSP) bring-up with both images staged: map them into GART, program the
 * CP_MES instruction/data windows, start both pipes, then rdna3_mes_hw_init().
 * On failure everything, including the staged images, is released. */
int rdna3_mes_start(rdna3_core_t* c, rdna3_mes_t* mes, const rdna3_gfx_mapper_t* mapper);
/* Stop the hardware scheduler before releasing its DMA buffers. */
int rdna3_mes_hw_stop(rdna3_core_t* c, rdna3_mes_t* mes);

/* Program VMID masks/GART-related HW resource fields from GMC state.
 * The masks are applied to the next SET_HW_RESOURCES submission. */
int rdna3_mes_configure_vmid_masks(rdna3_mes_t* mes, const rdna3_gmc_t* gmc);

/* Scheduler MQD initialization (driver-owned DMA buffer). */
int rdna3_mes_init_scheduler_mqd(rdna3_core_t* c, rdna3_mes_t* mes);

/* MES logging buffer (driver-owned DMA). */
int rdna3_mes_init_log_buffer(rdna3_core_t* c, rdna3_mes_t* mes, uint32_t size);
int rdna3_mes_build_set_log_buffer(const rdna3_mes_t* mes,
                                   uint32_t packet[RDNA3_MES_API_FRAME_DWORDS]);
int rdna3_mes_set_log_buffer(rdna3_core_t* c, rdna3_mes_t* mes);
int rdna3_mes_read_log(const rdna3_core_t* c, const rdna3_mes_t* mes,
                       void* dst, uint32_t dst_size, uint32_t* out_size);

/* SET_HW_RESOURCES_1 (MES v11 opcode 19). */
int rdna3_mes_build_set_hw_resources_1(rdna3_core_t* c,
                                       const rdna3_mes_t* mes,
                                       uint32_t packet[RDNA3_MES_API_FRAME_DWORDS]);
int rdna3_mes_set_hw_resources_1(rdna3_core_t* c, rdna3_mes_t* mes);

/* SET_SCHEDULING_CONFIG (MES v11 opcode 1). */
int rdna3_mes_build_set_scheduling_config(const rdna3_mes_t* mes,
                                          uint32_t packet[RDNA3_MES_API_FRAME_DWORDS]);
int rdna3_mes_set_scheduling_config(rdna3_core_t* c, rdna3_mes_t* mes);
/* Compatibility guard: callers cannot mark MES running without a verified boot. */
int rdna3_mes_set_running(rdna3_mes_t* mes, int running);
/* Build MES v11 SET_HW_RESOURCES (opcode 0) from verified driver state only.
 * GC/MMHUB/OSSSYS bases are read from IP discovery; missing blocks are zeroed.
 * No userspace-supplied addresses or IDs are accepted. */
int rdna3_mes_build_set_hw_resources(rdna3_core_t* c,
                                     const rdna3_mes_t* mes,
                                     uint32_t packet[RDNA3_MES_API_FRAME_DWORDS]);
/* Submit SET_HW_RESOURCES on the booted MES pipe-0 ring and wait for completion.
 * Requires a booted/running MES with ring+doorbell configured. */
int rdna3_mes_set_hw_resources(rdna3_core_t* c, rdna3_mes_t* mes);
int rdna3_mes_build_add_queue(rdna3_mes_t* mes,
                              const rdna3_mes_queue_t* queue,
                              const rdna3_mes_queue_hw_t* hw,
                              uint32_t packet[RDNA3_MES_API_FRAME_DWORDS]);
/* The queue fields are untrusted. Rejected with RDNA3_E_INVAL unless: type/pipe/queue are in
 * range, doorbell_index is an 8-byte aligned slot inside the doorbell BAR, and
 * mqd/wptr each lie wholly inside a user DMA slot (not the MES/ring buffers) and, with the
 * page-table root, do not overlap each other. The VMID must be a registered GMC GPUVM context (VMID 1..7, in-use),
 * and page_table_iova must equal that VMID's registered root page-table IOVA. A doorbell already
 * in use (or the MES ring's) or a duplicate (type,pipe,queue) is RDNA3_E_REJECT. */
int rdna3_mes_add_queue(rdna3_core_t* c, rdna3_mes_t* mes,
                        const rdna3_gmc_t* gmc,
                        const rdna3_mes_queue_t* queue);
int rdna3_mes_remove_queue(rdna3_core_t* c, rdna3_mes_t* mes,
                           rdna3_mes_queue_type_t queue_type,
                           uint32_t pipe_id, uint32_t queue_id);

/* Per-process queue management helpers. */
int rdna3_mes_remove_queues_for_vmid(rdna3_core_t* c, rdna3_mes_t* mes, uint32_t vmid);
int rdna3_mes_remove_queues_for_owner(rdna3_core_t* c, rdna3_mes_t* mes, uint64_t owner);
int rdna3_mes_queue_count(const rdna3_mes_t* mes, uint32_t* out);
int rdna3_mes_stop(rdna3_core_t* c, rdna3_mes_t* mes);

/* Read basic MES HW status (CP_MES_CNTL/MINSTRET) for pipe0. Does not submit packets.
 * Returns RDNA3_OK if registers are readable; sets cntl_out/minstret_out when non-NULL. */
int rdna3_mes_hw_status(rdna3_core_t* c, const rdna3_mes_t* mes,
                        uint32_t* cntl_out, uint32_t* minstret_out);

/* SET_HW_RESOURCES_1 gating/capability. Returns 1 if supported/should be sent. */
int rdna3_mes_hw_resources_1_supported(const rdna3_mes_t* mes);

/* MES log parsing (async-friendly). log_read copies raw bytes; log_drain parses
 * newly written MES log entries from the ring buffer header. */


int rdna3_mes_log_drain(rdna3_core_t* c, rdna3_mes_t* mes,
                        rdna3_mes_log_event_t* out, uint32_t max_events,
                        uint32_t* out_count);
/* Interrupt-driven hook: call from IH/MES interrupt context to drain pending log
 * entries into an optional caller buffer (best-effort, non-blocking). */
int rdna3_mes_irq_handle(rdna3_core_t* c, rdna3_mes_t* mes);

/* Queue lifecycle (userspace-facing, tied to process/VMID ownership).
 * owner is an opaque client/process tag (0 reserved for kernel). */
int rdna3_mes_queue_create(rdna3_mes_t* mes, rdna3_mes_queue_type_t type,
                           uint32_t pipe_id, uint32_t queue_id,
                           uint32_t vmid, uint64_t owner);
int rdna3_mes_queue_destroy(rdna3_core_t* c, rdna3_mes_t* mes,
                            rdna3_mes_queue_type_t type,
                            uint32_t pipe_id, uint32_t queue_id,
                            uint64_t owner);
int rdna3_mes_queue_map(rdna3_core_t* c, rdna3_mes_t* mes,
                        const rdna3_gmc_t* gmc,
                        const rdna3_mes_queue_t* q, uint64_t owner);
int rdna3_mes_queue_unmap(rdna3_core_t* c, rdna3_mes_t* mes,
                          rdna3_mes_queue_type_t type,
                          uint32_t pipe_id, uint32_t queue_id,
                          uint64_t owner);
int rdna3_mes_queue_suspend(rdna3_core_t* c, rdna3_mes_t* mes,
                            rdna3_mes_queue_type_t type,
                            uint32_t pipe_id, uint32_t queue_id,
                            uint64_t owner);
int rdna3_mes_queue_resume(rdna3_core_t* c, rdna3_mes_t* mes,
                           rdna3_mes_queue_type_t type,
                           uint32_t pipe_id, uint32_t queue_id,
                           uint64_t owner);
int rdna3_mes_queue_lookup(const rdna3_mes_t* mes,
                           rdna3_mes_queue_type_t type,
                           uint32_t pipe_id, uint32_t queue_id,
                           uint32_t* out_vmid, uint64_t* out_owner,
                           uint32_t* out_state);

/* ---------- compute queue (MQD + ring + WB + doorbell) ---------- */

#define RDNA3_MES_COMPUTE_RING_DEFAULT_DW 4096u
#define RDNA3_MES_COMPUTE_WB_SIZE         4096u
#define RDNA3_MES_COMPUTE_WB_RPTR_OFF     0x00u
#define RDNA3_MES_COMPUTE_WB_WPTR_OFF     0x08u
#define RDNA3_MES_COMPUTE_WB_FENCE_OFF    0x10u
#define RDNA3_MES_COMPUTE_WB_SCRATCH_OFF  0x20u
#define RDNA3_MES_COMPUTE_EOP_OFF         0x100u

typedef struct {
    uint32_t ring_slot;
    uint32_t mqd_slot;
    uint32_t wb_slot;
    uint64_t ring_iova;
    uint64_t mqd_iova;
    uint64_t wb_iova;
    uint64_t ring_gpu;
    uint64_t mqd_gpu;
    uint64_t wb_gpu;
    uint64_t wptr_gpu;    /* WB wptr poll address */
    uint64_t rptr_gpu;    /* WB rptr report address */
    uint32_t ring_size;   /* bytes */
    uint32_t wptr;        /* dwords, software shadow */
    uint32_t doorbell_offset; /* byte offset in doorbell BAR */
    uint32_t pipe;
    uint32_t queue;
    uint32_t vmid;
    uint64_t owner;
    uint32_t mapped;
    uint32_t initialized;
} rdna3_mes_computeq_t;

/* Initialize a compute queue MQD/ring/WB in DMA memory and map it through GART.
 * Does not submit ADD_QUEUE to MES. */
int rdna3_mes_computeq_init(rdna3_core_t* c, rdna3_mes_t* mes,
                            const rdna3_gfx_mapper_t* mapper,
                            uint32_t pipe, uint32_t queue, uint32_t vmid, uint64_t owner,
                            uint32_t doorbell_offset, uint32_t ring_dw,
                            rdna3_mes_computeq_t* q);
/* Free queue DMA/GART resources. Unmap from MES first if mapped. */
int rdna3_mes_computeq_fini(rdna3_core_t* c, rdna3_mes_t* mes, rdna3_mes_computeq_t* q);

/* Program/map the queue via MES ADD_QUEUE (creates HQD from MQD). */
int rdna3_mes_computeq_map(rdna3_core_t* c, rdna3_mes_t* mes,
                           const rdna3_gmc_t* gmc, rdna3_mes_computeq_t* q);
/* Remove/unmap queue via MES and keep local DMA for reuse. */
int rdna3_mes_computeq_unmap(rdna3_core_t* c, rdna3_mes_t* mes, rdna3_mes_computeq_t* q);

/* Emit raw PM4 dwords to the compute ring and ring the doorbell. */
int rdna3_mes_computeq_emit(rdna3_core_t* c, rdna3_mes_computeq_t* q,
                            const uint32_t* dw, uint32_t ndw);
/* Submit an IB + RELEASE_MEM fence to the compute queue WB and wait for completion. */
int rdna3_mes_computeq_submit_ib(rdna3_core_t* c, rdna3_mes_computeq_t* q,
                                 uint64_t ib_gpu, uint32_t ib_dw,
                                 uint32_t timeout_ms, uint64_t* fence_out);
int rdna3_mes_computeq_read_fence(rdna3_core_t* c, rdna3_mes_computeq_t* q, uint64_t* fence_out);
int rdna3_mes_computeq_wait_fence(rdna3_core_t* c, rdna3_mes_computeq_t* q,
                                  uint64_t value, uint32_t timeout_ms);

typedef struct {
    rdna3_core_t* core;
    rdna3_mes_computeq_t* q;
} rdna3_mes_computeq_emit_ctx_t;

/* rdna3_n48n_ring_t.emit-compatible adapter; ctx must be rdna3_mes_computeq_emit_ctx_t*. */
int rdna3_mes_computeq_emit_adapter(void* ctx, const uint32_t* dw, uint32_t ndw);

/* Full recovery helper: stop MES HW, clear queue/ring state, reload/restart is
 * performed by caller. Ensures no mapped queues remain tracked after a successful stop. */
int rdna3_mes_reset(rdna3_core_t* c, rdna3_mes_t* mes);


#ifdef __cplusplus
}
#endif
#endif
