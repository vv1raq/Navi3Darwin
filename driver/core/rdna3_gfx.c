#include "rdna3_gfx.h"
#include "rdna3_fw.h"
#include "rdna3_discovery.h"

#include <string.h>

/* GC 11 CP/RLC register offsets, in dwords relative to the GC base (BASE_IDX 0).
 * Taken from gc_11_0_0_offset.h (Linux amdgpu); sequence from gfx_v11_0_cp_gfx_resume(). */
#define GC_CP_RB_WPTR_DELAY        0x0f61u
#define GC_CP_RB0_BASE             0x1de0u
#define GC_CP_RB0_CNTL             0x1de1u
#define GC_CP_RB0_RPTR_ADDR        0x1de3u
#define GC_CP_RB0_RPTR_ADDR_HI     0x1de4u
#define GC_CP_DEVICE_ID            0x1debu
#define GC_CP_RB_VMID              0x1df1u
#define GC_CP_RB0_WPTR             0x1df4u
#define GC_CP_RB0_WPTR_HI          0x1df5u
#define GC_CP_RB_DOORBELL_RANGE_LOWER 0x1dfau
#define GC_CP_RB_DOORBELL_RANGE_UPPER 0x1dfbu
#define GC_CP_MAX_CONTEXT          0x1e4eu
#define GC_CP_RB0_BASE_HI          0x1e51u
#define GC_CP_RB_WPTR_POLL_ADDR_LO 0x1e8bu
#define GC_CP_RB_WPTR_POLL_ADDR_HI 0x1e8cu
#define GC_CP_RB_DOORBELL_CONTROL  0x1e8du
#define GC_CP_RB_ACTIVE            0x1f40u
#define GC_GRBM_SOFT_RESET         0x0da8u
/* GRBM_SOFT_RESET: SOFT_RESET_CP | _GFX | _CPF | _CPC | _CPG (gc_11_0_0_sh_mask.h) */
#define GRBM_SOFT_RESET_GFX_CP     0x000F0001u

#define CP_RB0_CNTL_BLKSZ_SHIFT    8u
#define CP_DOORBELL_OFFSET_MASK    0x0FFFFFFCu   /* [27:2] */
#define CP_DOORBELL_EN             (1u << 30)
#define GFX11_MAX_HW_CONTEXTS      8u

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

    if (fw.ucode_size & 3u) return RDNA3_E_DATA;
    rc = write_ucode(c, gfx, addr_off, data_off, payload, fw.ucode_size);
    if (rc) return rc;
    /* GC 11 exposes two MEC instruction memories.  The same MEC image is
     * loaded into both ME1 and ME2 before MEC is considered ready. */
    if (kind == RDNA3_FW_MEC) {
        rc = write_ucode(c, gfx, GC_CP_MEC_ME2_UCODE_ADDR,
                         GC_CP_MEC_ME2_UCODE_DATA, payload, fw.ucode_size);
        if (rc) return rc;
    }

    if (kind == RDNA3_FW_RLC) { gfx->rlc_loaded = 1; gfx->stage = RDNA3_GFX_STAGE_PFP; }
    if (kind == RDNA3_FW_PFP) { gfx->pfp_loaded = 1; gfx->stage = RDNA3_GFX_STAGE_ME; }
    if (kind == RDNA3_FW_ME) { gfx->me_loaded = 1; gfx->stage = RDNA3_GFX_STAGE_MEC; }
    if (kind == RDNA3_FW_MEC) { gfx->mec_loaded = 1; gfx->stage = RDNA3_GFX_STAGE_RING; }
    return RDNA3_OK;
}

int rdna3_gfx_init_ring(rdna3_core_t* c, rdna3_gfx_t* gfx,
                        uint32_t ring_size)
{
    /* The ring size must be a power of two: the CP wraps by masking. */
    if (!c || !gfx || ring_size < 4096u || ring_size > 0x100000u ||
        (ring_size & (ring_size - 1u)))
        return RDNA3_E_INVAL;
    if (!c->hal.dma_alloc || !c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    /* One DMA allocation: the ring, followed by the writeback page (rptr, wptr, fence). */
    uint32_t slot = 0;
    uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, (uint64_t)ring_size + RDNA3_GFX_WB_SIZE, &slot, &iova);
    if (rc) return rc;

    void* opaque = NULL;
    uint8_t* cpu = NULL;
    if (rdna3_dma_get(c, slot, &opaque) == RDNA3_OK)
        cpu = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) {
        rdna3_dma_free(c, slot);
        return RDNA3_E_UNSUPP;
    }
    memset(cpu, 0, (size_t)ring_size + RDNA3_GFX_WB_SIZE);   /* never run stale data */

    gfx->ring_slot = slot;
    gfx->ring_iova = iova;
    gfx->ring_size = ring_size;
    gfx->wb_iova = iova + ring_size;
    gfx->ring_gpu = 0;
    gfx->wb_gpu = 0;
    gfx->stage = RDNA3_GFX_STAGE_RING;
    return RDNA3_OK;
}

uint64_t rdna3_gfx_ring_addr(const rdna3_gfx_t* gfx)
{
    return gfx->ring_gpu ? gfx->ring_gpu : gfx->ring_iova;
}

uint64_t rdna3_gfx_wb_addr(const rdna3_gfx_t* gfx)
{
    return gfx->wb_gpu ? gfx->wb_gpu : gfx->wb_iova;
}

/* Sequence of gfx_v11_0_cp_gfx_resume() / gfx_v11_0_cp_gfx_set_doorbell(). */
int rdna3_gfx_start(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (gfx->ring_slot >= RDNA3_MAX_DMA || gfx->ring_iova == 0)
        return RDNA3_E_NOENT;
    if (!gfx->rlc_loaded || !gfx->pfp_loaded || !gfx->me_loaded)
        return RDNA3_E_UNSUPP;

    uint64_t ring = rdna3_gfx_ring_addr(gfx);
    uint64_t wb = rdna3_gfx_wb_addr(gfx);
    if ((ring & 0xFFu) || (wb & 0x7u)) return RDNA3_E_INVAL;     /* 256 B / qword aligned */
    uint64_t rb_addr = ring >> 8;
    if (rb_addr > 0xFFFFFFFFFFull) return RDNA3_E_INVAL;          /* 48-bit address space */

    /* RB_BUFSZ = log2(size / 8), RB_BLKSZ = RB_BUFSZ - 2 */
    uint32_t bufsz = 0;
    while ((8u << bufsz) < gfx->ring_size) bufsz++;
    uint32_t cntl = bufsz | ((bufsz - 2u) << CP_RB0_CNTL_BLKSZ_SHIFT);

    uint64_t rptr_addr = wb + RDNA3_GFX_WB_RPTR_OFF;
    uint64_t wptr_addr = wb + RDNA3_GFX_WB_WPTR_OFF;

#define W(off, val) do { if (rdna3_reg_write(c, gc_reg(gfx, (off)), (val))) return RDNA3_E_IO; } while (0)
    W(GC_CP_RB_WPTR_DELAY, 0);
    W(GC_CP_RB_VMID, 0);
    W(GC_CP_RB0_CNTL, cntl);
    W(GC_CP_RB0_WPTR, 0);
    W(GC_CP_RB0_WPTR_HI, 0);
    W(GC_CP_RB0_RPTR_ADDR, (uint32_t)rptr_addr & ~3u);
    W(GC_CP_RB0_RPTR_ADDR_HI, (uint32_t)(rptr_addr >> 32));
    W(GC_CP_RB_WPTR_POLL_ADDR_LO, (uint32_t)wptr_addr);
    W(GC_CP_RB_WPTR_POLL_ADDR_HI, (uint32_t)(wptr_addr >> 32));
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    W(GC_CP_RB0_CNTL, cntl);
    W(GC_CP_RB0_BASE, (uint32_t)rb_addr);
    W(GC_CP_RB0_BASE_HI, (uint32_t)(rb_addr >> 32));
    W(GC_CP_RB_ACTIVE, 1);

    /* Do not report a successful CP start merely because the register writes
     * were accepted by the host bridge.  GC 11 exposes the active bit here;
     * poll it with a finite timeout and fail closed if the engine never arms. */
    {
        uint32_t active = 0;
        int armed = 0;
        for (uint32_t i = 0; i < 100u; i++) {
            if (rdna3_reg_read(c, gc_reg(gfx, GC_CP_RB_ACTIVE), &active))
                return RDNA3_E_IO;
            if (active == 0xFFFFFFFFu) return RDNA3_E_NODEV;
            if (active & 1u) { armed = 1; break; }
            if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
        }
        if (!armed) {
            rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB_ACTIVE), 0);
            rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB0_CNTL), 0);
            return RDNA3_E_TIMEDOUT;
        }
    }

    /* doorbell: the CP watches this dword index inside the doorbell BAR */
    if (gfx->doorbell_index) {
        uint32_t off = (gfx->doorbell_index << 2) & CP_DOORBELL_OFFSET_MASK;
        uint32_t ctl = 0;
        if (rdna3_reg_read(c, gc_reg(gfx, GC_CP_RB_DOORBELL_CONTROL), &ctl)) return RDNA3_E_IO;
        ctl = (ctl & ~CP_DOORBELL_OFFSET_MASK) | off | CP_DOORBELL_EN;
        W(GC_CP_RB_DOORBELL_CONTROL, ctl);
        W(GC_CP_RB_DOORBELL_RANGE_LOWER, off);
        W(GC_CP_RB_DOORBELL_RANGE_UPPER, CP_DOORBELL_OFFSET_MASK);
    }

    /* gfx_v11_0_cp_gfx_start() */
    W(GC_CP_MAX_CONTEXT, GFX11_MAX_HW_CONTEXTS - 1u);
    W(GC_CP_DEVICE_ID, 1);
#undef W

    gfx->gfx_enabled = 1;
    gfx->stage = RDNA3_GFX_STAGE_READY;
    return RDNA3_OK;
}

void rdna3_gfx_stop(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return;
    if (gfx->gfx_enabled && c->hal.mmio_write32) {
        rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB_ACTIVE), 0);
        rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB0_CNTL), 0);
        if (gfx->doorbell_index)
            rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB_DOORBELL_CONTROL), 0);
    }
    if (gfx->ring_slot < RDNA3_MAX_DMA)
        rdna3_dma_free(c, gfx->ring_slot);
    gfx->ring_slot = 0xFFFFFFFFu;
    gfx->ring_iova = 0;
    gfx->wb_iova = 0;
    gfx->ring_gpu = 0;
    gfx->wb_gpu = 0;
    gfx->gfx_enabled = 0;
    gfx->stage = RDNA3_GFX_STAGE_NONE;
}

/* Engine reset of GFX/CP: the trigger/exit part of gfx_v11_0_soft_reset(). The amdgpu
 * version first quiesces the queues (RLC safe mode, HQD dequeue, CP_VMID_RESET); that is not
 * done here, so this is a last-resort reset for a hung ring. The CP microcode is lost
 * afterwards: the *_loaded flags are cleared and the firmware has to be loaded again. */
int rdna3_gfx_soft_reset(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (!c->hal.mmio_write32) return RDNA3_E_UNSUPP;

    uint32_t v = 0;
    if (rdna3_reg_read(c, gc_reg(gfx, GC_GRBM_SOFT_RESET), &v)) return RDNA3_E_IO;
    if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV;          /* the device fell off the bus */

    /* stop fetching from the ring first */
    if (gfx->gfx_enabled) {
        if (rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB_ACTIVE), 0)) return RDNA3_E_IO;
        if (rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB0_CNTL), 0)) return RDNA3_E_IO;
        if (gfx->doorbell_index &&
            rdna3_reg_write(c, gc_reg(gfx, GC_CP_RB_DOORBELL_CONTROL), 0)) return RDNA3_E_IO;
    }

    if (rdna3_reg_write(c, gc_reg(gfx, GC_GRBM_SOFT_RESET), v | GRBM_SOFT_RESET_GFX_CP)) return RDNA3_E_IO;
    if (rdna3_reg_read(c, gc_reg(gfx, GC_GRBM_SOFT_RESET), &v)) return RDNA3_E_IO;   /* post the write */
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    if (rdna3_reg_write(c, gc_reg(gfx, GC_GRBM_SOFT_RESET), v & ~GRBM_SOFT_RESET_GFX_CP)) return RDNA3_E_IO;
    if (rdna3_reg_read(c, gc_reg(gfx, GC_GRBM_SOFT_RESET), &v)) return RDNA3_E_IO;
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);

    gfx->gfx_enabled = 0;
    gfx->rlc_loaded = gfx->pfp_loaded = gfx->me_loaded = gfx->mec_loaded = 0;
    gfx->stage = RDNA3_GFX_STAGE_RLC;
    return RDNA3_OK;
}
