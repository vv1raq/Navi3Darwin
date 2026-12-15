#include "rdna3_gfx.h"
#include "rdna3_fw.h"
#include "rdna3_discovery.h"

#include <string.h>

/* GC 11 CP/RLC register offsets, relative to the GC base in dwords.
 * Taken from gc_11_0_0_offset.h / gfx_v11_0.c. */
#define GC_CP_RB_WPTR_DELAY     0x0f61u
#define GC_CP_RB0_CNTL          0x8001u
#define GC_CP_RB0_BASE          0x8004u
#define GC_CP_RB0_BASE_HI       0x8005u
#define GC_CP_RB0_RPTR          0x0f60u
#define GC_CP_RB0_WPTR          0x800cu
#define GC_CP_RB0_RPTR_ADDR_LO  0x800au
#define GC_CP_RB0_RPTR_ADDR_HI  0x800bu
#define GC_CP_RB_VMID           0x0f69u
#define GC_CP_RB_DOORBELL_CTL   0x0f70u
#define GC_CP_RB_DOORBELL_LO    0x0f71u
#define GC_CP_RB_DOORBELL_HI    0x0f72u
#define GC_CP_MAX_CONTEXT       0x0c1fu
#define GC_CP_DEVICE_ID         0x0c20u
#define GC_CP_ME_CNTL           0x0c20u

#define GC_RLC_GPM_UCODE_ADDR   0x3000u
#define GC_RLC_GPM_UCODE_DATA   0x3001u
#define GC_RLC_UCODE_ADDR       0x3004u
#define GC_RLC_UCODE_DATA       0x3005u

#define GC_CP_PFP_UCODE_ADDR    0x0c38u
#define GC_CP_PFP_UCODE_DATA    0x0c39u
#define GC_CP_ME_UCODE_ADDR     0x0c58u
#define GC_CP_ME_UCODE_DATA     0x0c59u
#define GC_CP_MEC_ME1_UCODE_ADDR 0x0cb8u
#define GC_CP_MEC_ME1_UCODE_DATA 0x0cb9u
#define GC_CP_MEC_ME2_UCODE_ADDR 0x0cccu
#define GC_CP_MEC_ME2_UCODE_DATA 0x0ccdu

static uint32_t gc_reg(rdna3_gfx_t* gfx, uint32_t off)
{
    return (gfx->gc_base + off) * 4u;
}

int rdna3_gfx_probe(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    const RDNA3IPEntry* gc = NULL;
    if (!c || !gfx) return RDNA3_E_INVAL;
    memset(gfx, 0, sizeof(*gfx));
    gfx->stage = RDNA3_GFX_STAGE_NONE;
    gfx->ring_slot = 0xFFFFFFFFu;
    gfx->ring_index = 0xFFFFFFFFu;

    int rc = rdna3_ip_find(c, RDNA3_HWID_GC, 0, &gc);
    if (rc) return rc;
    if (!gc->numBase) return RDNA3_E_DATA;
    if (gc->major != 11) return RDNA3_E_UNSUPP;

    gfx->gc_base = gc->base[0];
    gfx->gc_major = gc->major;
    gfx->gc_minor = gc->minor;
    gfx->gc_revision = gc->revision;
    gfx->stage = RDNA3_GFX_STAGE_RLC;
    return RDNA3_OK;
}

static int write_ucode(rdna3_core_t* c, rdna3_gfx_t* gfx,
                       uint32_t addr_off, uint32_t data_off,
                       const uint8_t* payload, uint32_t size)
{
    if (!c->hal.mmio_write32) return RDNA3_E_UNSUPP;
    if (rdna3_reg_write(c, gc_reg(gfx, addr_off), 0))
        return RDNA3_E_IO;
    for (uint32_t i = 0; i < size; i += 4) {
        uint32_t v = 0;
        for (uint32_t k = 0; k < 4 && i + k < size; k++)
            v |= (uint32_t)payload[i + k] << (8 * k);
        if (rdna3_reg_write(c, gc_reg(gfx, data_off), v))
            return RDNA3_E_IO;
    }
    return RDNA3_OK;
}

int rdna3_gfx_load_ucode(rdna3_core_t* c, rdna3_gfx_t* gfx,
                         rdna3_fw_kind_t kind, uint32_t dma_slot,
                         uint32_t blob_size)
{
    if (!c || !gfx || dma_slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (!c->dma[dma_slot].used) return RDNA3_E_NOENT;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, dma_slot, &opaque);
    if (rc) return rc;
    uint8_t* data = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!data || blob_size > c->dma[dma_slot].size) return RDNA3_E_INVAL;

    rdna3_fw_info_t fw;
    rc = rdna3_fw_parse_ucode(data, blob_size, &fw);
    if (rc) return rc;
    const uint8_t* payload = data + fw.ucode_offset;

    uint32_t addr_off, data_off;
    switch (kind) {
        case RDNA3_FW_RLC:
            addr_off = GC_RLC_GPM_UCODE_ADDR;
            data_off = GC_RLC_GPM_UCODE_DATA;
            break;
        case RDNA3_FW_PFP:
            addr_off = GC_CP_PFP_UCODE_ADDR;
            data_off = GC_CP_PFP_UCODE_DATA;
            break;
        case RDNA3_FW_ME:
            addr_off = GC_CP_ME_UCODE_ADDR;
            data_off = GC_CP_ME_UCODE_DATA;
            break;
        case RDNA3_FW_MEC:
            addr_off = GC_CP_MEC_ME1_UCODE_ADDR;
            data_off = GC_CP_MEC_ME1_UCODE_DATA;
            break;
        default:
            return RDNA3_E_UNSUPP;
    }

    rc = write_ucode(c, gfx, addr_off, data_off, payload, fw.ucode_size);
    if (rc) return rc;

    if (kind == RDNA3_FW_RLC) { gfx->rlc_loaded = 1; gfx->stage = RDNA3_GFX_STAGE_PFP; }
    if (kind == RDNA3_FW_PFP) { gfx->pfp_loaded = 1; gfx->stage = RDNA3_GFX_STAGE_ME; }
    if (kind == RDNA3_FW_ME) { gfx->me_loaded = 1; gfx->stage = RDNA3_GFX_STAGE_MEC; }
    if (kind == RDNA3_FW_MEC) { gfx->mec_loaded = 1; gfx->stage = RDNA3_GFX_STAGE_RING; }
    return RDNA3_OK;
}

int rdna3_gfx_init_ring(rdna3_core_t* c, rdna3_gfx_t* gfx,
                        uint32_t ring_size)
{
    if (!c || !gfx || ring_size == 0 || ring_size > 0x100000u)
        return RDNA3_E_INVAL;
    if (!c->hal.dma_alloc || !c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    uint32_t slot = 0;
    uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, ring_size, &slot, &iova);
    if (rc) return rc;

    gfx->ring_slot = slot;
    gfx->ring_iova = iova;
    gfx->ring_size = ring_size;
    gfx->stage = RDNA3_GFX_STAGE_RING;
    return RDNA3_OK;
}

int rdna3_gfx_start(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (gfx->ring_slot >= RDNA3_MAX_DMA || gfx->ring_iova == 0)
        return RDNA3_E_NOENT;
    if (!gfx->rlc_loaded || !gfx->pfp_loaded || !gfx->me_loaded)
        return RDNA3_E_UNSUPP;

    uint64_t rb_addr = gfx->ring_iova >> 8;
    if (rb_addr > 0xFFFFFFFFFULL)
        return RDNA3_E_INVAL;

    if (rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB_WPTR_DELAY), 0))
        return RDNA3_E_IO;
    if (rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB_VMID), 0))
        return RDNA3_E_IO;
    if (rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB0_BASE), (uint32_t)rb_addr))
        return RDNA3_E_IO;
    if (rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB0_BASE_HI),
                        (uint32_t)(rb_addr >> 32)))
        return RDNA3_E_IO;

    uint32_t rb_size = 0;
    for (uint32_t n = gfx->ring_size / 8u, i = 0; n; n >>= 1, i++)
        rb_size = i;
    if (rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB0_CNTL),
                        rb_size & 0x3Fu))
        return RDNA3_E_IO;
    if (rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB0_RPTR), 0))
        return RDNA3_E_IO;
    if (rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB0_WPTR), 0))
        return RDNA3_E_IO;
    if (rdna3_reg_write(c, gc_reg(gfx, GC_CP_MAX_CONTEXT),
                        0xFFu))
        return RDNA3_E_IO;
    if (rdna3_reg_write(c, gc_reg(gfx, GC_CP_DEVICE_ID), 1))
        return RDNA3_E_IO;

    gfx->gfx_enabled = 1;
    gfx->stage = RDNA3_GFX_STAGE_READY;
    return RDNA3_OK;
}

void rdna3_gfx_stop(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return;
    if (gfx->gfx_enabled && c->hal.mmio_write32)
        rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB0_CNTL), 0);
    if (gfx->ring_slot < RDNA3_MAX_DMA)
        rdna3_dma_free(c, gfx->ring_slot);
    gfx->ring_slot = 0xFFFFFFFFu;
    gfx->ring_iova = 0;
    gfx->gfx_enabled = 0;
    gfx->stage = RDNA3_GFX_STAGE_NONE;
}
