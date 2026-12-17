/* RDNA 3 MES scheduler API and submission transport. */
#ifndef RDNA3_MES_H
#define RDNA3_MES_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_gmc.h"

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
#define RDNA3_MES_DEFAULT_TIMEOUT_MS 2100u

/* MES v11 scheduler opcodes (mes_v11_api_def.h). */
#define RDNA3_MES_SCH_API_SET_HW_RESOURCES 0u
#define RDNA3_MES_SCH_API_ADD_QUEUE        2u
#define RDNA3_MES_SCH_API_REMOVE_QUEUE     3u
#define RDNA3_MES_SCH_API_QUERY_SCHEDULER_STATUS 11u

/* Bounds for queue parameters that come from user space (see rdna3_mes_add_queue()). */
#define RDNA3_MES_MAX_PIPES      4u
#define RDNA3_MES_MAX_HW_QUEUES  8u
#define RDNA3_MES_MQD_SIZE       4096u  /* conservative cap; v11_gfx_mqd is 512 dwords (2 KiB) */
#define RDNA3_MES_PT_SIZE        4096u  /* page-table root */

/* Doorbell: AMDGPU_NAVI10_DOORBELL_MES_RING0 is 0x00B (64-bit slots); amdgpu
 * uses the dword index (<< 1). Byte offset inside BAR2 = index * 4. */
#define RDNA3_MES_DOORBELL_INDEX (0x00Bu << 1)
#define RDNA3_MES_DOORBELL_OFFSET (RDNA3_MES_DOORBELL_INDEX * 4u)

typedef enum {
    RDNA3_MES_QUEUE_GFX = 0,
    RDNA3_MES_QUEUE_COMPUTE = 1,
    RDNA3_MES_QUEUE_SDMA = 2
} rdna3_mes_queue_type_t;

typedef struct {
    uint8_t ready;       /* firmware image parsed and validated */
    uint8_t running;     /* set only after MINSTRET proves the MES core executes */
    uint8_t booted;      /* CP_MES pipe 0 boot completed and was observed */
    uint32_t gc_base1;   /* GC register aperture base index 1 (GC 11.0) */
    uint8_t gfx_mapped;
    uint8_t compute_mapped;
    uint8_t sdma_mapped;
    uint32_t mes_fw_slot;       /* staged instruction image DMA slot */
    uint64_t mes_fw_iova;       /* staged instruction image GPU address */
    uint32_t mes_fw_size;
    uint32_t mes_data_slot;
    uint64_t mes_data_iova;
    uint32_t mes_data_size;
    uint64_t mes_uc_start_addr;
    uint64_t mes_data_start_addr;
    uint32_t mes_ucode_version;
    uint32_t mes_data_version;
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
    struct {
        uint8_t used;
        rdna3_mes_queue_type_t type;
        uint32_t pipe;
        uint32_t queue;
        uint32_t vmid;              /* registered GPUVM context (GMC VMID) */
        uint32_t doorbell_offset;
        uint32_t mqd_slot, wptr_slot, page_table_slot;
        uint64_t page_table_iova;   /* must match the registered VM root */
    } queues[RDNA3_MES_MAX_QUEUES];
} rdna3_mes_t;

typedef struct {
    rdna3_mes_queue_type_t queue_type;
    uint32_t pipe_id;
    uint32_t queue_id;
    uint32_t doorbell_index; /* byte offset expected by MES API */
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
/* Configure the MES scheduler ring doorbell after platform doorbell discovery. */
int rdna3_mes_set_doorbell(rdna3_mes_t* mes, uint8_t bar, uint32_t byte_offset);
/* Backdoor-load the staged MES firmware through CP_MES instruction/data cache
 * windows, release MES pipe 0, and require MINSTRET to advance before returning OK.
 * Uses GC 11.0 register base index 1 and ME=3/pipe=0 selection. */
int rdna3_mes_start(rdna3_core_t* c, rdna3_mes_t* mes);
/* Stop the hardware scheduler before releasing its DMA buffers. */
int rdna3_mes_hw_stop(rdna3_core_t* c, rdna3_mes_t* mes);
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
                              uint32_t packet[RDNA3_MES_API_FRAME_DWORDS]);
/* The queue fields are untrusted. Rejected with RDNA3_E_INVAL unless: type/pipe/queue are in
 * range, doorbell_index is an 8-byte aligned slot inside the doorbell BAR, and
 * mqd/wptr/page_table each lie wholly inside a user DMA slot (not the MES/ring buffers) without
 * overlapping each other. The VMID must be a registered GMC GPUVM context (VMID 1..7, in-use),
 * and page_table_iova must equal that VMID's registered root page-table IOVA. A doorbell already
 * in use (or the MES ring's) or a duplicate (type,pipe,queue) is RDNA3_E_REJECT. */
int rdna3_mes_add_queue(rdna3_core_t* c, rdna3_mes_t* mes,
                        const rdna3_gmc_t* gmc,
                        const rdna3_mes_queue_t* queue);
int rdna3_mes_remove_queue(rdna3_core_t* c, rdna3_mes_t* mes,
                           rdna3_mes_queue_type_t queue_type,
                           uint32_t pipe_id, uint32_t queue_id);
int rdna3_mes_stop(rdna3_core_t* c, rdna3_mes_t* mes);

#ifdef __cplusplus
}
#endif
#endif
