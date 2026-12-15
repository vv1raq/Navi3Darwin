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
} rdna3_gfx_t;

int rdna3_gfx_probe(rdna3_core_t* c, rdna3_gfx_t* gfx);
int rdna3_gfx_load_ucode(rdna3_core_t* c, rdna3_gfx_t* gfx,
                         rdna3_fw_kind_t kind, uint32_t dma_slot,
                         uint32_t blob_size);
int rdna3_gfx_init_ring(rdna3_core_t* c, rdna3_gfx_t* gfx,
                        uint32_t ring_size);
int rdna3_gfx_start(rdna3_core_t* c, rdna3_gfx_t* gfx);
void rdna3_gfx_stop(rdna3_core_t* c, rdna3_gfx_t* gfx);

#ifdef __cplusplus
}
#endif
#endif
