/* GFX11/RDNA3 graphics bring-up state and firmware sequencing. */
#ifndef RDNA3_GFX_H
#define RDNA3_GFX_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_fw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_GFX_RING_SIZE (64u << 10)
#define RDNA3_GFX_RLC_LOAD_ADDR 0x2000u

/* The ring is followed by one writeback page the CP writes into / polls:
 *   +0x00  u32  rptr    (CP -> CPU, CP_RB0_RPTR_ADDR)
 *   +0x08  u64  wptr    (CPU -> CP, CP_RB_WPTR_POLL_ADDR; written before the doorbell)
 *   +0x10  u64  fence   (RELEASE_MEM target, see rdna3_submit.h) */
#define RDNA3_GFX_WB_SIZE       4096u
#define RDNA3_GFX_WB_RPTR_OFF   0x00u
#define RDNA3_GFX_WB_WPTR_OFF   0x08u
#define RDNA3_GFX_WB_FENCE_OFF  0x10u

/* Doorbell: AMDGPU_NAVI10_DOORBELL_GFX_RING0 is 0x8B (64-bit slots); the CP and
 * amdgpu use the dword index (<< 1). Byte offset inside BAR2 = index * 4. */
#define RDNA3_GFX_DOORBELL_INDEX (0x8Bu << 1)

typedef enum {
    RDNA3_GFX_STAGE_NONE = 0,
    RDNA3_GFX_STAGE_RLC,
    RDNA3_GFX_STAGE_PFP,
    RDNA3_GFX_STAGE_ME,
    RDNA3_GFX_STAGE_MEC,
    RDNA3_GFX_STAGE_MES,
    RDNA3_GFX_STAGE_RING,
    RDNA3_GFX_STAGE_READY
} rdna3_gfx_stage_t;

typedef struct {
    rdna3_gfx_stage_t stage;
    uint32_t gc_base;
    uint32_t gc_major;
    uint32_t gc_minor;
    uint32_t gc_revision;
    uint32_t ring_slot;
    uint32_t ring_index;
    uint64_t ring_iova;
    uint32_t ring_size;
    uint32_t rlc_loaded;
    uint32_t pfp_loaded;
    uint32_t me_loaded;
    uint32_t mec_loaded;
    uint32_t mes_loaded;
    uint32_t gfx_enabled;
    uint64_t wb_iova;          /* writeback page, bus address */
    uint64_t ring_gpu;         /* address the CP uses for the ring (GART); 0 = ring_iova */
    uint64_t wb_gpu;           /* address the CP uses for the writeback page; 0 = wb_iova */
    uint32_t doorbell_index;   /* dword index in BAR2; 0 = no doorbell */
} rdna3_gfx_t;

int rdna3_gfx_probe(rdna3_core_t* c, rdna3_gfx_t* gfx);
int rdna3_gfx_load_ucode(rdna3_core_t* c, rdna3_gfx_t* gfx,
                         rdna3_fw_kind_t kind, uint32_t dma_slot,
                         uint32_t blob_size);
int rdna3_gfx_init_ring(rdna3_core_t* c, rdna3_gfx_t* gfx,
                        uint32_t ring_size);
/* Address of the ring / writeback page as the CP sees it (GART once mapped, else bus). */
uint64_t rdna3_gfx_ring_addr(const rdna3_gfx_t* gfx);
uint64_t rdna3_gfx_wb_addr(const rdna3_gfx_t* gfx);
int rdna3_gfx_start(rdna3_core_t* c, rdna3_gfx_t* gfx);
void rdna3_gfx_stop(rdna3_core_t* c, rdna3_gfx_t* gfx);

/* GRBM soft reset of GFX/CP (see gfx_v11_0_soft_reset). Disables the ring, pulses the reset
 * bits, clears the *_loaded flags (the microcode must be loaded again). The ring memory is
 * kept. RDNA3_E_NODEV if the register reads as all ones, RDNA3_E_IO on a HAL failure. */
int rdna3_gfx_soft_reset(rdna3_core_t* c, rdna3_gfx_t* gfx);

#ifdef __cplusplus
}
#endif
#endif
