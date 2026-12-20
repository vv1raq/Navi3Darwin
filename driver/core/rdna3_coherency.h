/* DMA coherency / ownership model for RDNA3 buffers.
 *
 * Target platform assumption (Darwin/DriverKit PCIe dGPU, x86_64/arm64 host):
 * - DMA buffers allocated by the HAL (IOMemoryDescriptor) are mapped as coherent
 *   system memory for CPU accesses unless the HAL states otherwise.
 * - GPU accesses to "system" memory use PCIe; page-table/GART entries mark system
 *   pages with SYSTEM|SNOOPED and MTYPE as selected by the caller.
 * - CPU writes must be ordered before notifying the GPU (doorbell/ring pointer/MMIO).
 * - GPU writes (writeback/ring status) must be observed by CPU with an acquire/load.
 *
 * Ownership:
 * - CPU_OWNED: CPU may write; GPU must not read/write until published.
 * - GPU_OWNED: GPU may write/read; CPU must not modify until reclaimed.
 * - SHARED: both may read; writes require explicit synchronization.
 *
 * This header provides explicit barriers; it does NOT perform cache maintenance.
 * If a future HAL provides non-coherent DMA mappings, add dma_sync callbacks there.
 */
#ifndef RDNA3_COHERENCY_H
#define RDNA3_COHERENCY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RDNA3_DMA_OWN_CPU = 0,
    RDNA3_DMA_OWN_GPU = 1,
    RDNA3_DMA_OWN_SHARED = 2
} rdna3_dma_ownership_t;

typedef enum {
    RDNA3_DMA_BUF_PAGE_TABLE = 1, /* GPU page tables / GART */
    RDNA3_DMA_BUF_RING,           /* command ring */
    RDNA3_DMA_BUF_WRITEBACK,      /* GPU writeback/status */
    RDNA3_DMA_BUF_FIRMWARE,       /* firmware image / PSP staging */
    RDNA3_DMA_BUF_SCRATCH         /* scratch/default page */
} rdna3_dma_buffer_kind_t;

/* CPU wrote buffer contents -> publish to GPU. */
static inline void rdna3_dma_sync_for_device(void)
{
    __atomic_thread_fence(__ATOMIC_RELEASE);
}

/* GPU wrote buffer contents -> CPU reads it. */
static inline void rdna3_dma_sync_for_cpu(void)
{
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
}

/* Full barrier for MMIO doorbell / ownership transfer boundaries. */
static inline void rdna3_dma_mb(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

#ifdef __cplusplus
}
#endif
#endif