#include "rdna3_gfx.h"
#include "rdna3_fw.h"
#include "rdna3_discovery.h"
#include "rdna3_ring.h"

#include <string.h>

/* GC 11 register offsets (dword indices within a GC base). Values/BASE_IDX from
 * gc_11_0_0_offset.h / gc_11_0_0_sh_mask.h (Linux amdgpu). */
#define GC_REG(off) ((off) * 4u)

/* BASE_IDX 0 */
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
#define GC_CP_STAT                 0x0f40u
#define GC_GRBM_SOFT_RESET         0x0da8u

/* BASE_IDX 1 */
#define GC_CP_MEC_CNTL             0x0802u
#define GC_CP_ME_CNTL              0x0803u
#define GC_GRBM_GFX_CNTL           0x0900u
#define GC_CP_PFP_UCODE_ADDR       0x5814u
#define GC_CP_PFP_UCODE_DATA       0x5815u
#define GC_CP_ME_UCODE_ADDR        0x5816u /* HYP alias exists; use ME */
#define GC_CP_ME_UCODE_DATA        0x5817u
#define GC_CP_MEC_ME1_UCODE_ADDR   0x581au
#define GC_CP_MEC_ME1_UCODE_DATA   0x581bu
#define GC_RLC_GPM_UCODE_ADDR      0x5b60u
#define GC_RLC_GPM_UCODE_DATA      0x5b61u

/* CP_RB0_CNTL */
#define CP_RB0_CNTL_RB_BUFSZ_MASK  0x0000003Fu
#define CP_RB0_CNTL_RB_BLKSZ_SHIFT 8u
#define CP_RB0_CNTL_RB_BLKSZ_MASK  0x00003F00u
#define CP_RB0_CNTL_KMD_QUEUE      0x20000000u

/* CP_RB_DOORBELL_CONTROL / RANGE */
#define CP_RB_DOORBELL_CONTROL__DOORBELL_OFFSET_MASK  0x0FFFFFFCu
#define CP_RB_DOORBELL_CONTROL__DOORBELL_EN_MASK      0x40000000u
#define CP_RB_DOORBELL_RANGE_LOWER__MASK              0x00000FFCu
#define CP_RB_DOORBELL_RANGE_UPPER__MASK              0x00000FFCu

/* CP_ME_CNTL / CP_MEC_CNTL */
#define CP_ME_CNTL__PFP_HALT_MASK   0x04000000u
#define CP_ME_CNTL__ME_HALT_MASK    0x10000000u
#define CP_MEC_CNTL__MEC_ME2_HALT_MASK 0x10000000u
#define CP_MEC_CNTL__MEC_ME1_HALT_MASK 0x40000000u

/* GRBM_GFX_CNTL */
#define GRBM_GFX_CNTL__PIPEID_MASK  0x00000003u

/* CP_RB0_RPTR_ADDR_HI */
#define CP_RB0_RPTR_ADDR_HI__RB_RPTR_ADDR_HI_MASK 0x0000FFFFu

/* GRBM_SOFT_RESET: SOFT_RESET_CP | _GFX | _CPF | _CPC | _CPG (gc_11_0_0_sh_mask.h) */
#define GRBM_SOFT_RESET_GFX_CP     0x000F0001u

#define GFX11_MAX_HW_CONTEXTS      8u
#define RLCG_UCODE_LOADING_START_ADDRESS 0x2000u

static uint32_t gc_reg0(const rdna3_gfx_t* gfx, uint32_t off)
{
    return (gfx->gc_base + off) * 4u;
}

static uint32_t gc_reg1(const rdna3_gfx_t* gfx, uint32_t off)
{
    return (gfx->gc_base1 + off) * 4u;
}

static int gc_has_base1(const rdna3_gfx_t* gfx)
{
    return gfx->gc_num_base >= 2;
}

static int gfx_write_reg(rdna3_core_t* c, uint32_t reg, uint32_t v)
{
    return rdna3_reg_write(c, reg, v) ? RDNA3_E_IO : RDNA3_OK;
}

static int gfx_read_reg(rdna3_core_t* c, uint32_t reg, uint32_t* v)
{
    return rdna3_reg_read(c, reg, v) ? RDNA3_E_IO : RDNA3_OK;
}

static int gfx_ring_cpu(rdna3_core_t* c, const rdna3_gfx_t* gfx,
                        uint8_t** ring_cpu, uint8_t** wb_cpu);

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
    gfx->gc_base1 = (gc->numBase >= 2) ? gc->base[1] : 0;
    gfx->gc_num_base = gc->numBase;
    gfx->gc_major = gc->major;
    gfx->gc_minor = gc->minor;
    gfx->gc_revision = gc->revision;
    gfx->stage = RDNA3_GFX_STAGE_RLC;
    return RDNA3_OK;
}

static int poll_cp_stat_zero(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    uint32_t stat = 0;
    for (uint32_t i = 0; i < 1000u; i++) {
        int rc = gfx_read_reg(c, gc_reg0(gfx, GC_CP_STAT), &stat);
        if (rc) return rc;
        if (stat == 0) return RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

static int write_ucode_words(rdna3_core_t* c,
                             uint32_t addr_reg, uint32_t data_reg,
                             const uint8_t* payload, uint32_t n_dwords,
                             uint32_t addr_value)
{
    int rc = gfx_write_reg(c, addr_reg, addr_value);
    if (rc) return rc;
    for (uint32_t i = 0; i < n_dwords; i++) {
        uint32_t v = 0;
        const uint8_t* p = payload + (uint32_t)i * 4u;
        v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        rc = gfx_write_reg(c, data_reg, v);
        if (rc) return rc;
    }
    return RDNA3_OK;
}

static int load_gfx_v1_jt(rdna3_core_t* c, rdna3_gfx_t* gfx,
                          uint32_t addr_off, uint32_t data_off,
                          const uint8_t* ucode, const rdna3_fw_info_t* fw)
{
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    if (fw->header_major != 1) return RDNA3_E_UNSUPP;
    if (fw->jt_size == 0) return RDNA3_E_DATA;
    if ((fw->ucode_size & 3u) != 0) return RDNA3_E_DATA;
    uint64_t start = (uint64_t)fw->jt_offset * 4u;
    uint64_t bytes = (uint64_t)fw->jt_size * 4u;
    if (start > fw->ucode_size || bytes > fw->ucode_size - start) return RDNA3_E_DATA;

    const uint8_t* jt = ucode + (uint32_t)start;
    int rc = write_ucode_words(c, gc_reg1(gfx, addr_off), gc_reg1(gfx, data_off),
                               jt, fw->jt_size, 0);
    if (rc) return rc;
    /* amdgpu writes the firmware version back to the address register. */
    return gfx_write_reg(c, gc_reg1(gfx, addr_off), fw->ucode_version);
}

static int load_rlc_v2(rdna3_core_t* c, rdna3_gfx_t* gfx,
                       const uint8_t* ucode, const rdna3_fw_info_t* fw)
{
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    if (fw->header_major != 2) return RDNA3_E_UNSUPP;
    if ((fw->ucode_size & 3u) != 0) return RDNA3_E_DATA;
    uint32_t n_dwords = fw->ucode_size / 4u;
    int rc = write_ucode_words(c, gc_reg1(gfx, GC_RLC_GPM_UCODE_ADDR),
                               gc_reg1(gfx, GC_RLC_GPM_UCODE_DATA),
                               ucode, n_dwords, RLCG_UCODE_LOADING_START_ADDRESS);
    if (rc) return rc;
    return gfx_write_reg(c, gc_reg1(gfx, GC_RLC_GPM_UCODE_ADDR), fw->ucode_version);
}

static int halt_cp_gfx(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    uint32_t v = 0;
    int rc = gfx_read_reg(c, gc_reg1(gfx, GC_CP_ME_CNTL), &v);
    if (rc) return rc;
    v |= CP_ME_CNTL__ME_HALT_MASK | CP_ME_CNTL__PFP_HALT_MASK;
    rc = gfx_write_reg(c, gc_reg1(gfx, GC_CP_ME_CNTL), v);
    if (rc) return rc;
    return poll_cp_stat_zero(c, gfx);
}

static int halt_mec(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    uint32_t v = 0;
    int rc = gfx_read_reg(c, gc_reg1(gfx, GC_CP_MEC_CNTL), &v);
    if (rc) return rc;
    v |= CP_MEC_CNTL__MEC_ME1_HALT_MASK | CP_MEC_CNTL__MEC_ME2_HALT_MASK;
    return gfx_write_reg(c, gc_reg1(gfx, GC_CP_MEC_CNTL), v);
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

    switch (kind) {
        case RDNA3_FW_RLC:
            rc = load_rlc_v2(c, gfx, payload, &fw);
            if (rc) return rc;
            gfx->rlc_loaded = 1;
            gfx->stage = RDNA3_GFX_STAGE_PFP;
            return RDNA3_OK;
        case RDNA3_FW_PFP:
            rc = halt_cp_gfx(c, gfx);
            if (rc) return rc;
            rc = load_gfx_v1_jt(c, gfx, GC_CP_PFP_UCODE_ADDR, GC_CP_PFP_UCODE_DATA, payload, &fw);
            if (rc) return rc;
            gfx->pfp_loaded = 1;
            gfx->stage = RDNA3_GFX_STAGE_ME;
            return RDNA3_OK;
        case RDNA3_FW_ME:
            rc = halt_cp_gfx(c, gfx);
            if (rc) return rc;
            rc = load_gfx_v1_jt(c, gfx, GC_CP_ME_UCODE_ADDR, GC_CP_ME_UCODE_DATA, payload, &fw);
            if (rc) return rc;
            gfx->me_loaded = 1;
            gfx->stage = RDNA3_GFX_STAGE_MEC;
            return RDNA3_OK;
        case RDNA3_FW_MEC:
            rc = halt_mec(c, gfx);
            if (rc) return rc;
            rc = load_gfx_v1_jt(c, gfx, GC_CP_MEC_ME1_UCODE_ADDR, GC_CP_MEC_ME1_UCODE_DATA, payload, &fw);
            if (rc) return rc;
            gfx->mec_loaded = 1;
            gfx->stage = RDNA3_GFX_STAGE_RING;
            return RDNA3_OK;
        default:
            return RDNA3_E_UNSUPP;
    }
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

static int gfx_set_doorbell(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!gfx->doorbell_index) return RDNA3_OK;
    uint32_t ctl = 0;
    int rc = gfx_read_reg(c, gc_reg0(gfx, GC_CP_RB_DOORBELL_CONTROL), &ctl);
    if (rc) return rc;
    ctl &= ~CP_RB_DOORBELL_CONTROL__DOORBELL_OFFSET_MASK;
    ctl |= (gfx->doorbell_index << 2) & CP_RB_DOORBELL_CONTROL__DOORBELL_OFFSET_MASK;
    ctl |= CP_RB_DOORBELL_CONTROL__DOORBELL_EN_MASK;
    rc = gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_DOORBELL_CONTROL), ctl);
    if (rc) return rc;
    rc = gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_DOORBELL_RANGE_LOWER),
                       (gfx->doorbell_index << 2) & CP_RB_DOORBELL_RANGE_LOWER__MASK);
    if (rc) return rc;
    return gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_DOORBELL_RANGE_UPPER),
                         CP_RB_DOORBELL_RANGE_UPPER__MASK);
}

static int gfx_enable_cp(rdna3_core_t* c, rdna3_gfx_t* gfx, int enable)
{
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    uint32_t v = 0;
    int rc = gfx_read_reg(c, gc_reg1(gfx, GC_CP_ME_CNTL), &v);
    if (rc) return rc;
    if (enable) {
        v &= ~(CP_ME_CNTL__ME_HALT_MASK | CP_ME_CNTL__PFP_HALT_MASK);
    } else {
        v |= CP_ME_CNTL__ME_HALT_MASK | CP_ME_CNTL__PFP_HALT_MASK;
    }
    rc = gfx_write_reg(c, gc_reg1(gfx, GC_CP_ME_CNTL), v);
    if (rc) return rc;

    /* amdgpu polls CP_STAT==0 when halting; on unhalt it also polls but the
     * ring may start fetching immediately - keep the same bounded poll. */
    for (uint32_t i = 0; i < 1000u; i++) {
        uint32_t stat = 0;
        rc = gfx_read_reg(c, gc_reg0(gfx, GC_CP_STAT), &stat);
        if (rc) return rc;
        if (stat == 0) return RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

/* Sequence of gfx_v11_0_cp_gfx_resume() + gfx_v11_0_cp_gfx_start() (direct load,
 * single graphics ring, no KIQ/KCQ). */
int rdna3_gfx_start(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    if (gfx->ring_slot >= RDNA3_MAX_DMA || gfx->ring_iova == 0)
        return RDNA3_E_NOENT;
    if (!gfx->rlc_loaded || !gfx->pfp_loaded || !gfx->me_loaded || !gfx->mec_loaded)
        return RDNA3_E_UNSUPP;

    uint64_t ring = rdna3_gfx_ring_addr(gfx);
    uint64_t wb = rdna3_gfx_wb_addr(gfx);
    if ((ring & 0xFFu) || (wb & 0x7u)) return RDNA3_E_INVAL;     /* 256 B / qword aligned */
    uint64_t rb_addr = ring >> 8;
    if (rb_addr > 0xFFFFFFFFFFull) return RDNA3_E_INVAL;          /* 48-bit address space */

    /* Reset writeback pointers so a restarted ring starts clean. */
    {
        uint8_t *ring_cpu = NULL, *wb_cpu = NULL;
        if (gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu) == RDNA3_OK) {
            memset(wb_cpu, 0, RDNA3_GFX_WB_SIZE);
        }
    }

    /* RB_BUFSZ = log2(size / 8), RB_BLKSZ = RB_BUFSZ - 2 */
    uint32_t bufsz = 0;
    while ((8u << bufsz) < gfx->ring_size) bufsz++;
    uint32_t cntl = (bufsz & CP_RB0_CNTL_RB_BUFSZ_MASK) |
                    (((bufsz - 2u) << CP_RB0_CNTL_RB_BLKSZ_SHIFT) & CP_RB0_CNTL_RB_BLKSZ_MASK) |
                    CP_RB0_CNTL_KMD_QUEUE;

    uint64_t rptr_addr = wb + RDNA3_GFX_WB_RPTR_OFF;
    uint64_t wptr_addr = wb + RDNA3_GFX_WB_WPTR_OFF;

#define W0(off, val) do { int _rc = gfx_write_reg(c, gc_reg0(gfx, (off)), (val)); if (_rc) return _rc; } while (0)
#define W1(off, val) do { int _rc = gfx_write_reg(c, gc_reg1(gfx, (off)), (val)); if (_rc) return _rc; } while (0)
#define R0(off, pv)  do { int _rc = gfx_read_reg(c, gc_reg0(gfx, (off)), (pv)); if (_rc) return _rc; } while (0)
#define R1(off, pv)  do { int _rc = gfx_read_reg(c, gc_reg1(gfx, (off)), (pv)); if (_rc) return _rc; } while (0)

    W0(GC_CP_RB_WPTR_DELAY, 0);
    W0(GC_CP_RB_VMID, 0);

    /* gfx_v11_0_cp_gfx_switch_pipe(PIPE_ID0) */
    {
        uint32_t tmp = 0;
        R1(GC_GRBM_GFX_CNTL, &tmp);
        tmp = (tmp & ~GRBM_GFX_CNTL__PIPEID_MASK) | 0u;
        W1(GC_GRBM_GFX_CNTL, tmp);
    }

    W0(GC_CP_RB0_CNTL, cntl);
    W0(GC_CP_RB0_WPTR, 0);
    W0(GC_CP_RB0_WPTR_HI, 0);
    W0(GC_CP_RB0_RPTR_ADDR, (uint32_t)rptr_addr & ~3u);
    W0(GC_CP_RB0_RPTR_ADDR_HI,
       ((uint32_t)(rptr_addr >> 32)) & CP_RB0_RPTR_ADDR_HI__RB_RPTR_ADDR_HI_MASK);
    W0(GC_CP_RB_WPTR_POLL_ADDR_LO, (uint32_t)wptr_addr);
    W0(GC_CP_RB_WPTR_POLL_ADDR_HI, (uint32_t)(wptr_addr >> 32));

    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    W0(GC_CP_RB0_CNTL, cntl);
    W0(GC_CP_RB0_BASE, (uint32_t)rb_addr);
    W0(GC_CP_RB0_BASE_HI, (uint32_t)(rb_addr >> 32));
    W0(GC_CP_RB_ACTIVE, 1);

    {
        int rc = gfx_set_doorbell(c, gfx);
        if (rc) return rc;
    }

    /* gfx_v11_0_cp_gfx_start(): set max context/device id, then unhalt CP. */
    W0(GC_CP_MAX_CONTEXT, GFX11_MAX_HW_CONTEXTS - 1u);
    W0(GC_CP_DEVICE_ID, 1);
    {
        int rc = gfx_enable_cp(c, gfx, 1);
        if (rc) return rc;
    }

    /* Confirm the ring is active. Do not report success on a stuck/disabled CP. */
    {
        uint32_t active = 0;
        int armed = 0;
        for (uint32_t i = 0; i < 100u; i++) {
            R0(GC_CP_RB_ACTIVE, &active);
            if (active == 0xFFFFFFFFu) return RDNA3_E_NODEV;
            if (active & 1u) { armed = 1; break; }
            if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
        }
        if (!armed) {
            gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), 0);
            gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB0_CNTL), 0);
            return RDNA3_E_TIMEDOUT;
        }
    }

#undef W0
#undef W1
#undef R0
#undef R1

    gfx->gfx_enabled = 1;
    gfx->stage = RDNA3_GFX_STAGE_READY;
    return RDNA3_OK;
}
void rdna3_gfx_stop(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return;
    if (gfx->gfx_enabled && c->hal.mmio_write32) {
        rdna3_reg_write(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), 0);
        rdna3_reg_write(c, gc_reg0(gfx, GC_CP_RB0_CNTL), 0);
        if (gfx->doorbell_index)
            rdna3_reg_write(c, gc_reg0(gfx, GC_CP_RB_DOORBELL_CONTROL), 0);
        /* Halt CP so it does not fetch stale ring contents after restart. */
        if (gc_has_base1(gfx)) {
            uint32_t v = 0;
            if (rdna3_reg_read(c, gc_reg1(gfx, GC_CP_ME_CNTL), &v) == RDNA3_OK) {
                v |= CP_ME_CNTL__ME_HALT_MASK | CP_ME_CNTL__PFP_HALT_MASK;
                (void)rdna3_reg_write(c, gc_reg1(gfx, GC_CP_ME_CNTL), v);
            }
        }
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
    int rc = gfx_read_reg(c, gc_reg0(gfx, GC_GRBM_SOFT_RESET), &v);
    if (rc) return rc;
    if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV;          /* the device fell off the bus */

    /* stop fetching from the ring first */
    if (gfx->gfx_enabled) {
        (void)gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), 0);
        (void)gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB0_CNTL), 0);
        if (gfx->doorbell_index)
            (void)gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_DOORBELL_CONTROL), 0);
    }

    rc = gfx_write_reg(c, gc_reg0(gfx, GC_GRBM_SOFT_RESET), v | GRBM_SOFT_RESET_GFX_CP);
    if (rc) return rc;
    rc = gfx_read_reg(c, gc_reg0(gfx, GC_GRBM_SOFT_RESET), &v);   /* post the write */
    if (rc) return rc;
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    rc = gfx_write_reg(c, gc_reg0(gfx, GC_GRBM_SOFT_RESET), v & ~GRBM_SOFT_RESET_GFX_CP);
    if (rc) return rc;
    rc = gfx_read_reg(c, gc_reg0(gfx, GC_GRBM_SOFT_RESET), &v);
    if (rc) return rc;
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);

    gfx->gfx_enabled = 0;
    gfx->rlc_loaded = gfx->pfp_loaded = gfx->me_loaded = gfx->mec_loaded = 0;
    gfx->stage = RDNA3_GFX_STAGE_RLC;
    return RDNA3_OK;
}

int rdna3_gfx_ring_init(rdna3_gfx_ring_t* r, rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!r || !c || !gfx) return RDNA3_E_INVAL;
    uint32_t wptr = (r->core == c && r->gfx == gfx && gfx->gfx_enabled) ? r->wptr : 0;
    memset(r, 0, sizeof(*r));
    r->core = c;
    r->gfx = gfx;
    r->wptr = wptr;

    uint8_t bar = 0;
    int rc = rdna3_ring_find_doorbell_bar(c, &bar);
    if (rc == RDNA3_OK) {
        r->doorbell_bar = bar;
        r->doorbell_bar_valid = 1;
    }
    /* No doorbell BAR is not fatal here; emit() will fail if a doorbell is needed. */
    return RDNA3_OK;
}

void rdna3_gfx_ring_fini(rdna3_gfx_ring_t* r)
{
    if (!r) return;
    memset(r, 0, sizeof(*r));
}

static int gfx_ring_cpu(rdna3_core_t* c, const rdna3_gfx_t* gfx,
                        uint8_t** ring_cpu, uint8_t** wb_cpu)
{
    if (!c || !gfx || gfx->ring_slot >= RDNA3_MAX_DMA) return RDNA3_E_NOENT;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, gfx->ring_slot, &opaque);
    if (rc) return rc;
    uint8_t* base = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!base) return RDNA3_E_UNSUPP;
    *ring_cpu = base;
    *wb_cpu = base + gfx->ring_size;
    return RDNA3_OK;
}

int rdna3_gfx_ring_emit(void* ctx, const uint32_t* dw, uint32_t ndw)
{
    rdna3_gfx_ring_t* r = (rdna3_gfx_ring_t*)ctx;
    if (!r || !r->core || !r->gfx || (!dw && ndw)) return RDNA3_E_INVAL;
    if (ndw == 0) return RDNA3_OK;

    rdna3_gfx_t* gfx = r->gfx;
    rdna3_core_t* c = r->core;
    if (!gfx->gfx_enabled) return RDNA3_E_NOTREADY;
    if (gfx->ring_slot >= RDNA3_MAX_DMA || gfx->ring_size < 16u) return RDNA3_E_NOTREADY;
    if ((gfx->ring_size & 3u) != 0) return RDNA3_E_INVAL;

    const uint32_t ring_dw = gfx->ring_size / 4u;
    if (ndw > ring_dw - 2u) return RDNA3_E_NOSPC; /* must leave room; rptr==wptr means empty */

    uint8_t* ring_cpu = NULL;
    uint8_t* wb_cpu = NULL;
    int rc = gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu);
    if (rc) return rc;

    /* rptr is a 32-bit dword counter written by the CP (free-running). */
    uint32_t rptr = *(volatile uint32_t*)(wb_cpu + RDNA3_GFX_WB_RPTR_OFF);
    uint32_t wptr = r->wptr;
    uint32_t used = wptr - rptr; /* unsigned wrap */
    if (used > ring_dw) return RDNA3_E_IO; /* corrupted/stale counters */
    uint32_t free_dw = ring_dw - used - 1u;
    if (ndw > free_dw) return RDNA3_E_NOSPC;

    uint32_t start = wptr % ring_dw;
    uint32_t first = ring_dw - start;
    if (first > ndw) first = ndw;
    memcpy(ring_cpu + (size_t)start * 4u, dw, (size_t)first * 4u);
    if (ndw > first)
        memcpy(ring_cpu, dw + first, (size_t)(ndw - first) * 4u);

    uint32_t new_wptr = wptr + ndw;
    /* Publish wptr to WB before ringing the doorbell (matches amdgpu). */
    volatile uint64_t* wb_wptr = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_WPTR_OFF);
    *wb_wptr = (uint64_t)new_wptr;

    if (gfx->doorbell_index) {
        if (!r->doorbell_bar_valid) return RDNA3_E_UNSUPP;
        rc = rdna3_bar_write64(c, r->doorbell_bar, gfx->doorbell_index * 4u, (uint64_t)new_wptr);
        if (rc) return rc;
    }

    r->wptr = new_wptr;
    return RDNA3_OK;
}
