#include "rdna3_gfx.h"
#include "rdna3_fw.h"
#include "rdna3_discovery.h"
#include "rdna3_ring.h"

#if __has_include(<stdio.h>)
#include <stdio.h>
#define RDNA3_GFX_LOG(...) fprintf(stderr, __VA_ARGS__)
#else
#include <libkern/libkern.h>
#define RDNA3_GFX_LOG(...) ((void)0)
#endif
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
#define GC_RLC_GPM_UCODE_ADDR      0x5b60u
#define GC_RLC_GPM_UCODE_DATA      0x5b61u

/* RS64 direct load (BASE_IDX 0) */
#define GC_CP_PFP_PRGRM_CNTR_START      0x1e44u
#define GC_CP_ME_PRGRM_CNTR_START       0x1e45u
#define GC_CP_PFP_PRGRM_CNTR_START_HI   0x1e59u
#define GC_CP_ME_PRGRM_CNTR_START_HI    0x1e79u
/* RS64 direct load (BASE_IDX 1) */
#define GC_CP_MEC_RS64_PRGRM_CNTR_START    0x2900u
#define GC_CP_MEC_RS64_CNTL                0x2904u
#define GC_CP_MEC_DC_BASE_CNTL             0x290bu
#define GC_CP_MEC_DC_OP_CNTL               0x290cu
#define GC_CP_MEC_RS64_PRGRM_CNTR_START_HI 0x2938u
#define GC_CP_CPC_IC_OP_CNTL               0x297au
#define GC_CP_GFX_RS64_DC_BASE_CNTL        0x2a08u
#define GC_CP_GFX_RS64_DC_OP_CNTL          0x2a09u
#define GC_CP_PFP_IC_BASE_LO               0x5840u
#define GC_CP_ME_IC_BASE_LO                0x5844u
#define GC_CP_CPC_IC_BASE_LO               0x584cu
/* each *_IC_BASE_LO is followed by HI, CNTL (and, for PFP/ME, OP_CNTL) */
#define IC_HI                              1u
#define IC_CNTL                            2u
#define IC_OP                              3u
#define GC_CP_GFX_RS64_DC_BASE0_LO         0x5863u
#define GC_CP_GFX_RS64_DC_BASE1_LO         0x5864u
#define GC_CP_GFX_RS64_DC_BASE0_HI         0x5865u
#define GC_CP_GFX_RS64_DC_BASE1_HI         0x5866u
#define GC_CP_MEC_MDBASE_LO                0x5870u
#define GC_CP_MEC_MDBASE_HI                0x5871u

#define IC_BASE_CNTL_CLEAR          0x0380000Fu /* VMID, EXE_DISABLE, CACHE_POLICY */
#define DC_BASE_CNTL_CLEAR          0x0300000Fu /* VMID, CACHE_POLICY */
#define IC_OP_INVALIDATE            0x00000001u
#define IC_OP_INVALIDATE_COMPLETE   0x00000002u
#define IC_OP_PRIME                 0x00000010u
#define IC_OP_PRIMED                0x00000020u
#define DC_OP_INVALIDATE            0x00000001u
#define DC_OP_INVALIDATE_COMPLETE   0x00000002u
#define CP_ME_CNTL__PFP_PIPE0_RESET_MASK 0x00040000u
#define CP_ME_CNTL__ME_PIPE0_RESET_MASK  0x00100000u
#define CP_ME_CNTL__PFP_RESET_BOTH_MASK  0x000C0000u
#define CP_ME_CNTL__ME_RESET_BOTH_MASK   0x00300000u
#define MEC_RS64_INVALIDATE_ICACHE  0x00000010u
#define MEC_RS64_PIPE_RESET_ALL     0x000F0000u
#define MEC_RS64_PIPE_ACTIVE_ALL    0x3C000000u
#define MEC_RS64_HALT               0x40000000u
#define GFX11_MEC_PIPES             4u
#define RS64_ALIGN                  0x10000u    /* amdgpu allocates CP firmware 64 KB aligned */
#define RS64_POLL_MS                50u

/* RLC (BASE_IDX 1) */
#define GC_RLC_GPU_IOV_F32_CNTL    0x5b46u
#define GC_RLC_GPU_IOV_UCODE_ADDR  0x5b48u
#define GC_RLC_GPU_IOV_UCODE_DATA  0x5b49u
#define GC_RLC_LX6_DRAM_ADDR       0x5b68u
#define GC_RLC_LX6_DRAM_DATA       0x5b69u
#define GC_RLC_LX6_IRAM_ADDR       0x5b6au
#define GC_RLC_LX6_IRAM_DATA       0x5b6bu
#define GC_RLC_PACE_UCODE_ADDR     0x5b6cu
#define GC_RLC_PACE_UCODE_DATA     0x5b6du
#define GC_RLC_CNTL                0x4c00u
#define GC_RLC_PG_CNTL             0x4c43u
#define GC_RLC_GPM_THREAD_ENABLE   0x4c45u
#define GC_RLC_CGCG_CGLS_CTRL      0x4c49u
#define GC_RLC_LX6_CNTL            0x4d80u
/* Clear-state indirect buffer (GC 11). Size is in dwords. */
#define GC_RLC_CSIB_ADDR_LO        0x4c5du
#define GC_RLC_CSIB_ADDR_HI        0x4c5eu
#define GC_RLC_CSIB_LENGTH         0x4c5fu
/* Optional v2.4 tap delay programming registers (RLC internal RAM windows). */
#define GC_RLC_GLOBAL_TAP_DELAYS_UCODE_ADDR  0x5b70u
#define GC_RLC_GLOBAL_TAP_DELAYS_UCODE_DATA  0x5b71u
#define GC_RLC_SE0_TAP_DELAYS_UCODE_ADDR     0x5b72u
#define GC_RLC_SE0_TAP_DELAYS_UCODE_DATA     0x5b73u
#define GC_RLC_SE1_TAP_DELAYS_UCODE_ADDR     0x5b74u
#define GC_RLC_SE1_TAP_DELAYS_UCODE_DATA     0x5b75u
#define GC_RLC_SE2_TAP_DELAYS_UCODE_ADDR     0x5b76u
#define GC_RLC_SE2_TAP_DELAYS_UCODE_DATA     0x5b77u
#define GC_RLC_SE3_TAP_DELAYS_UCODE_ADDR     0x5b78u
#define GC_RLC_SE3_TAP_DELAYS_UCODE_DATA     0x5b79u

#define RLC_CNTL_ENABLE_F32            0x00000001u
#define RLC_PG_CNTL_SMU_HANDSHAKE_OFF  0x00800000u
#define RLC_GPM_THREAD1_ENABLE         0x00000002u
#define RLC_LX6_BRESET                 0x00000001u
#define RLC_LX6_PDEBUG_ENABLE          0x00000004u
#define RLC_IOV_F32_ENABLE             0x00000001u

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

static void gfx_note_fail(rdna3_gfx_t* gfx, rdna3_gfx_stage_t stage, int err)
{
    if (!gfx) return;
    gfx->fail_stage = stage;
    gfx->last_error = err;
}

static void gfx_clear_diag(rdna3_gfx_t* gfx)
{
    if (!gfx) return;
    gfx->fail_stage = RDNA3_GFX_STAGE_NONE;
    gfx->last_error = RDNA3_OK;
    gfx->last_cp_stat = 0;
    gfx->last_rb_active = 0;
    gfx->last_grbm_soft_reset = 0;
    gfx->last_rlc_cntl = 0;
    gfx->last_me_cntl = 0;
    gfx->last_mec_cntl = 0;
    gfx->last_rb_cntl = 0;
}

static void gfx_read_reg_best_effort(rdna3_core_t* c, uint32_t reg, uint32_t* out)
{
    uint32_t v = 0;
    if (!c || !out) return;
    if (gfx_read_reg(c, reg, &v) == RDNA3_OK)
        *out = v;
}

static void gfx_snapshot(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx || !gfx->gc_num_base) return;
    gfx_read_reg_best_effort(c, gc_reg0(gfx, GC_CP_STAT), &gfx->last_cp_stat);
    gfx_read_reg_best_effort(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), &gfx->last_rb_active);
    gfx_read_reg_best_effort(c, gc_reg0(gfx, GC_GRBM_SOFT_RESET), &gfx->last_grbm_soft_reset);
    gfx_read_reg_best_effort(c, gc_reg0(gfx, GC_CP_RB0_CNTL), &gfx->last_rb_cntl);
    if (gc_has_base1(gfx)) {
        gfx_read_reg_best_effort(c, gc_reg1(gfx, GC_RLC_CNTL), &gfx->last_rlc_cntl);
        gfx_read_reg_best_effort(c, gc_reg1(gfx, GC_CP_ME_CNTL), &gfx->last_me_cntl);
        gfx_read_reg_best_effort(c, gc_reg1(gfx, GC_CP_MEC_CNTL), &gfx->last_mec_cntl);
    }
}

static int gfx_fail(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_stage_t stage, int err)
{
    gfx_note_fail(gfx, stage, err);
    gfx_snapshot(c, gfx);
    return err;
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
    gfx->csib_slot = 0xFFFFFFFFu;
    gfx_clear_diag(gfx);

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

int rdna3_gfx_get_status(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_status_t* out)
{
    if (!out) return RDNA3_E_INVAL;
    memset(out, 0, sizeof(*out));
    if (!c || !gfx) return RDNA3_E_INVAL;
    out->stage = gfx->stage;
    out->fail_stage = gfx->fail_stage;
    out->error = gfx->last_error;
    out->cp_stat = gfx->last_cp_stat;
    out->rb_active = gfx->last_rb_active;
    out->grbm_soft_reset = gfx->last_grbm_soft_reset;
    out->rlc_cntl = gfx->last_rlc_cntl;
    out->me_cntl = gfx->last_me_cntl;
    out->mec_cntl = gfx->last_mec_cntl;
    out->rb_cntl = gfx->last_rb_cntl;

    /* Refresh live values when possible (best effort). */
    if (gfx->gc_num_base) {
        gfx_read_reg_best_effort(c, gc_reg0(gfx, GC_CP_STAT), &out->cp_stat);
        gfx_read_reg_best_effort(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), &out->rb_active);
        gfx_read_reg_best_effort(c, gc_reg0(gfx, GC_GRBM_SOFT_RESET), &out->grbm_soft_reset);
        gfx_read_reg_best_effort(c, gc_reg0(gfx, GC_CP_RB0_CNTL), &out->rb_cntl);
        if (gc_has_base1(gfx)) {
            gfx_read_reg_best_effort(c, gc_reg1(gfx, GC_RLC_CNTL), &out->rlc_cntl);
            gfx_read_reg_best_effort(c, gc_reg1(gfx, GC_CP_ME_CNTL), &out->me_cntl);
            gfx_read_reg_best_effort(c, gc_reg1(gfx, GC_CP_MEC_CNTL), &out->mec_cntl);
        }
    }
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
    gfx->last_cp_stat = stat;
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

/* ---------- RS64 (gfx_firmware_header_v2_0) direct load ---------- */

static int rmw(rdna3_core_t* c, uint32_t reg, uint32_t clear, uint32_t set)
{
    uint32_t v = 0;
    int rc = gfx_read_reg(c, reg, &v);
    if (rc) return rc;
    if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    return gfx_write_reg(c, reg, (v & ~clear) | set);
}

static int poll_bits(rdna3_core_t* c, uint32_t reg, uint32_t mask)
{
    for (uint32_t i = 0; i <= RS64_POLL_MS; i++) {
        uint32_t v = 0;
        int rc = gfx_read_reg(c, reg, &v);
        if (rc) return rc;
        if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV;
        if (v & mask) return RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

/* soc21_grbm_select() with queue 0, VMID 0: PIPEID [1:0], MEID [3:2] */
static int grbm_select(rdna3_core_t* c, const rdna3_gfx_t* gfx, uint32_t me, uint32_t pipe)
{
    return gfx_write_reg(c, gc_reg1(gfx, GC_GRBM_GFX_CNTL), (pipe & 3u) | ((me & 3u) << 2));
}

static int write_addr(rdna3_core_t* c, uint32_t lo, uint32_t hi, uint64_t addr)
{
    int rc = gfx_write_reg(c, lo, (uint32_t)addr);
    return rc ? rc : gfx_write_reg(c, hi, (uint32_t)(addr >> 32));
}

/* The RS64 program counter registers hold the address >> 2. */
static int write_start(rdna3_core_t* c, uint32_t lo, uint32_t hi, uint64_t start)
{
    return write_addr(c, lo, hi, start >> 2);
}

static void rs64_release(rdna3_core_t* c, rdna3_gfx_t* gfx, uint32_t i)
{
    rdna3_gfx_fwbuf_t* b = &gfx->rs64[i];
    if (!b->gpu_addr) return;
    if (gfx->mapper.unmap) gfx->mapper.unmap(gfx->mapper.ctx, b->gpu_addr, b->npages);
    (void)rdna3_dma_unpin(c, b->slot);
    rdna3_dma_free(c, b->slot);
    memset(b, 0, sizeof(*b));
}

/* One DMA buffer holds both segments, each on a 64 KB GPU address boundary. The GPU address
 * returned by the mapper is only page aligned, hence the slack. The engine must be halted. */
static int rs64_stage(rdna3_core_t* c, rdna3_gfx_t* gfx, uint32_t i, const uint8_t* file,
                      const rdna3_fw_rs64_t* fw, uint64_t* code, uint64_t* data)
{
    uint64_t code_span = ((uint64_t)fw->ucode_size + RS64_ALIGN - 1u) & ~(uint64_t)(RS64_ALIGN - 1u);
    uint64_t total = (RS64_ALIGN + code_span + fw->data_size + 0xFFFu) & ~0xFFFull;

    rs64_release(c, gfx, i);

    uint32_t slot = 0;
    uint64_t iova = 0, gpu = 0;
    int rc = rdna3_dma_alloc(c, total, &slot, &iova);
    if (rc) return rc;
    void* opaque = NULL;
    uint8_t* cpu = NULL;
    if (rdna3_dma_get(c, slot, &opaque) == RDNA3_OK)
        cpu = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) {
        rdna3_dma_free(c, slot);
        return RDNA3_E_UNSUPP;
    }
    uint32_t npages = (uint32_t)(total >> 12);
    rc = gfx->mapper.map(gfx->mapper.ctx, iova, npages, &gpu);
    if (rc || !gpu || (gpu & 0xFFFu)) {
        rdna3_dma_free(c, slot);
        return rc ? rc : RDNA3_E_IO;
    }
    if (rdna3_dma_pin(c, slot)) { gfx->mapper.unmap(gfx->mapper.ctx, gpu, npages); rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }
    gfx->rs64[i].slot = slot;
    gfx->rs64[i].npages = npages;
    gfx->rs64[i].gpu_addr = gpu;

    uint64_t skew = (RS64_ALIGN - (gpu & (RS64_ALIGN - 1u))) & (RS64_ALIGN - 1u);
    memset(cpu, 0, (size_t)total);
    memcpy(cpu + skew, file + fw->ucode_offset, fw->ucode_size);
    memcpy(cpu + skew + code_span, file + fw->data_offset, fw->data_size);
    __sync_synchronize();               /* the image must land before the CP is pointed at it */

    *code = gpu + skew;
    *data = gpu + skew + code_span;
    RDNA3_GFX_LOG(
            "[rdna3_gfx] RS64 stage[%u]: gpu_base=0x%llx code_base=0x%llx data_base=0x%llx "
            "code_size=%u data_size=%u span=0x%llx total=0x%llx\n",
            i,
            (unsigned long long)gpu,
            (unsigned long long)(*code),
            (unsigned long long)(*data),
            fw->ucode_size, fw->data_size,
            (unsigned long long)code_span,
            (unsigned long long)total);
    return RDNA3_OK;
}

/* gfx_v11_0_cp_gfx_load_{pfp,me}_microcode_rs64(). Limitation (GC11 RS64): graphics pipe 0 only is programmed. */
static int load_gfx_rs64(rdna3_core_t* c, rdna3_gfx_t* gfx, int is_me,
                         const rdna3_fw_rs64_t* fw, uint64_t code, uint64_t data)
{
    uint32_t ic    = is_me ? GC_CP_ME_IC_BASE_LO : GC_CP_PFP_IC_BASE_LO;
    uint32_t op    = gc_reg1(gfx, ic + IC_OP);
    uint32_t start = is_me ? GC_CP_ME_PRGRM_CNTR_START : GC_CP_PFP_PRGRM_CNTR_START;
    uint32_t start_hi = is_me ? GC_CP_ME_PRGRM_CNTR_START_HI : GC_CP_PFP_PRGRM_CNTR_START_HI;
    uint32_t reset = is_me ? CP_ME_CNTL__ME_PIPE0_RESET_MASK : CP_ME_CNTL__PFP_PIPE0_RESET_MASK;
    uint32_t dc_lo = is_me ? GC_CP_GFX_RS64_DC_BASE1_LO : GC_CP_GFX_RS64_DC_BASE0_LO;
    uint32_t dc_hi = is_me ? GC_CP_GFX_RS64_DC_BASE1_HI : GC_CP_GFX_RS64_DC_BASE0_HI;
    int rc;
#define TRY(x) do { rc = (x); if (rc) goto out; } while (0)
    TRY(write_addr(c, gc_reg1(gfx, ic), gc_reg1(gfx, ic + IC_HI), code));
    TRY(rmw(c, gc_reg1(gfx, ic + IC_CNTL), IC_BASE_CNTL_CLEAR, 0));
    /* writing IC_BASE starts an invalidation */
    TRY(poll_bits(c, op, IC_OP_INVALIDATE_COMPLETE));
    TRY(rmw(c, op, 0, IC_OP_PRIME));
    TRY(poll_bits(c, op, IC_OP_PRIMED));

    TRY(grbm_select(c, gfx, 0, 0));
    TRY(write_start(c, gc_reg0(gfx, start), gc_reg0(gfx, start_hi), fw->start_addr));
    TRY(rmw(c, gc_reg1(gfx, GC_CP_ME_CNTL), 0, reset));   /* reset latches the start address */
    TRY(rmw(c, gc_reg1(gfx, GC_CP_ME_CNTL), reset, 0));
    TRY(write_addr(c, gc_reg1(gfx, dc_lo), gc_reg1(gfx, dc_hi), data));
    TRY(rmw(c, gc_reg1(gfx, GC_CP_GFX_RS64_DC_BASE_CNTL), DC_BASE_CNTL_CLEAR, 0));
    TRY(rmw(c, gc_reg1(gfx, GC_CP_GFX_RS64_DC_OP_CNTL), 0, DC_OP_INVALIDATE));
    TRY(poll_bits(c, gc_reg1(gfx, GC_CP_GFX_RS64_DC_OP_CNTL), DC_OP_INVALIDATE_COMPLETE));
out:
    (void)grbm_select(c, gfx, 0, 0);
    return rc;
}

/* gfx_v11_0_cp_compute_load_microcode_rs64(). Limitation (GC11 RS64): MEC is left halted; no compute queues are enabled here (compute bring-up out of scope). */
static int load_mec_rs64(rdna3_core_t* c, rdna3_gfx_t* gfx,
                         const rdna3_fw_rs64_t* fw, uint64_t code, uint64_t data)
{
    uint32_t ic = GC_CP_CPC_IC_BASE_LO;
    int rc;
    TRY(rmw(c, gc_reg1(gfx, ic + IC_CNTL), IC_BASE_CNTL_CLEAR, 0));
    TRY(rmw(c, gc_reg1(gfx, GC_CP_MEC_DC_BASE_CNTL), DC_BASE_CNTL_CLEAR, 0));
    for (uint32_t pipe = 0; pipe < GFX11_MEC_PIPES; pipe++) {
        TRY(grbm_select(c, gfx, 1, pipe));
        TRY(write_addr(c, gc_reg1(gfx, GC_CP_MEC_MDBASE_LO),
                       gc_reg1(gfx, GC_CP_MEC_MDBASE_HI), data));
        TRY(write_start(c, gc_reg1(gfx, GC_CP_MEC_RS64_PRGRM_CNTR_START),
                        gc_reg1(gfx, GC_CP_MEC_RS64_PRGRM_CNTR_START_HI), fw->start_addr));
        TRY(write_addr(c, gc_reg1(gfx, ic), gc_reg1(gfx, ic + IC_HI), code));
    }
    TRY(grbm_select(c, gfx, 0, 0));
    TRY(rmw(c, gc_reg1(gfx, GC_CP_MEC_DC_OP_CNTL), 0, DC_OP_INVALIDATE));
    TRY(poll_bits(c, gc_reg1(gfx, GC_CP_MEC_DC_OP_CNTL), DC_OP_INVALIDATE_COMPLETE));
    TRY(rmw(c, gc_reg1(gfx, GC_CP_CPC_IC_OP_CNTL), 0, IC_OP_INVALIDATE));
    TRY(poll_bits(c, gc_reg1(gfx, GC_CP_CPC_IC_OP_CNTL), IC_OP_INVALIDATE_COMPLETE));
out:
    (void)grbm_select(c, gfx, 0, 0);
    return rc;
#undef TRY
}

static int halt_mec_rs64(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    return rmw(c, gc_reg1(gfx, GC_CP_MEC_RS64_CNTL), MEC_RS64_PIPE_ACTIVE_ALL,
               MEC_RS64_INVALIDATE_ICACHE | MEC_RS64_PIPE_RESET_ALL | MEC_RS64_HALT);
}

static int load_rs64(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_fw_kind_t kind,
                     const uint8_t* file, uint32_t len)
{
    rdna3_fw_rs64_t fw;
    rdna3_gfx_stage_t stage = (kind == RDNA3_FW_PFP) ? RDNA3_GFX_STAGE_PFP :
                              (kind == RDNA3_FW_ME)  ? RDNA3_GFX_STAGE_ME :
                              (kind == RDNA3_FW_MEC) ? RDNA3_GFX_STAGE_MEC : RDNA3_GFX_STAGE_NONE;
    int rc = rdna3_fw_parse_rs64(file, len, &fw);
    if (rc) return gfx_fail(c, gfx, stage, rc);
    if (!gc_has_base1(gfx)) return gfx_fail(c, gfx, stage, RDNA3_E_UNSUPP);
    if (!gfx->mapper.map || !gfx->mapper.unmap) return gfx_fail(c, gfx, stage, RDNA3_E_NOTREADY);

    uint32_t i;
    uint32_t* loaded;
    rdna3_gfx_stage_t next;
    switch (kind) {
        case RDNA3_FW_PFP: i = 0; loaded = &gfx->pfp_loaded; next = RDNA3_GFX_STAGE_ME;   break;
        case RDNA3_FW_ME:  i = 1; loaded = &gfx->me_loaded;  next = RDNA3_GFX_STAGE_MEC;  break;
        case RDNA3_FW_MEC: i = 2; loaded = &gfx->mec_loaded; next = RDNA3_GFX_STAGE_RING; break;
        default: return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, RDNA3_E_UNSUPP);
    }

    RDNA3_GFX_LOG(
            "[rdna3_gfx] RS64 %s: start_pc=0x%llx ucode_ver=0x%x feat_ver=0x%x (code_off=%u code_sz=%u data_off=%u data_sz=%u)\n",
            (kind == RDNA3_FW_PFP) ? "PFP" : (kind == RDNA3_FW_ME) ? "ME" : "MEC",
            (unsigned long long)fw.start_addr,
            fw.ucode_version, fw.feature_version,
            fw.ucode_offset, fw.ucode_size, fw.data_offset, fw.data_size);

    /* halt first: a reload frees the buffer the engine may still be fetching from */
    rc = (kind == RDNA3_FW_MEC) ? halt_mec_rs64(c, gfx) : halt_cp_gfx(c, gfx);
    if (rc) return gfx_fail(c, gfx, stage, rc);
    if (kind != RDNA3_FW_MEC) gfx->gfx_enabled = 0;
    *loaded = 0;

    uint64_t code = 0, data = 0;
    rc = rs64_stage(c, gfx, i, file, &fw, &code, &data);
    if (rc) return gfx_fail(c, gfx, stage, rc);
    /* on failure the buffer stays owned by gfx: the registers may already point at it */
    rc = (kind == RDNA3_FW_MEC) ? load_mec_rs64(c, gfx, &fw, code, data)
                                : load_gfx_rs64(c, gfx, kind == RDNA3_FW_ME, &fw, code, data);
    if (rc) return gfx_fail(c, gfx, stage, rc);
    *loaded = 1;
    gfx->stage = next;
    gfx_clear_diag(gfx);
    return RDNA3_OK;
}

/* ---------- RLC ---------- */

static void gfx_csib_release(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return;
    if (gfx->csib_gpu && gfx->csib_npages && gfx->mapper.unmap)
        gfx->mapper.unmap(gfx->mapper.ctx, gfx->csib_gpu, gfx->csib_npages);
    if (gfx->csib_slot < RDNA3_MAX_DMA) {
        (void)rdna3_dma_unpin(c, gfx->csib_slot);
        (void)rdna3_dma_free(c, gfx->csib_slot);
    }
    gfx->csib_slot = 0xFFFFFFFFu;
    gfx->csib_gpu = 0;
    gfx->csib_dw = 0;
    gfx->csib_npages = 0;
    gfx->rlc_csib_loaded = 0;
}

/* Program RLC clear-state indirect buffer registers. The buffer must remain valid
 * while RLC/CP use it. `gpu_addr` is the GPU-visible address (GART/system). */
int rdna3_gfx_rlc_program_csib(rdna3_core_t* c, rdna3_gfx_t* gfx, uint64_t gpu_addr, uint32_t size_dw)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    if (!gpu_addr || size_dw == 0) return RDNA3_E_INVAL;
    int rc = gfx_write_reg(c, gc_reg1(gfx, GC_RLC_CSIB_ADDR_LO), (uint32_t)gpu_addr);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);
    rc = gfx_write_reg(c, gc_reg1(gfx, GC_RLC_CSIB_ADDR_HI), (uint32_t)(gpu_addr >> 32));
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);
    rc = gfx_write_reg(c, gc_reg1(gfx, GC_RLC_CSIB_LENGTH), size_dw);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);
    gfx->rlc_csib_loaded = 1;
    return RDNA3_OK;
}

/* Stage a CSIB buffer from a DMA slot and program RLC_CSIB_* registers.
 * The buffer is copied into a pinned/mapped DMA allocation owned by gfx. */
int rdna3_gfx_load_csib(rdna3_core_t* c, rdna3_gfx_t* gfx, uint32_t dma_slot, uint32_t size_bytes)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (dma_slot >= RDNA3_MAX_DMA || !c->dma[dma_slot].used) return RDNA3_E_NOENT;
    if (size_bytes == 0 || (size_bytes & 3u) || size_bytes > c->dma[dma_slot].size) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    if (!gfx->mapper.map || !gfx->mapper.unmap) return RDNA3_E_NOTREADY;

    void* opaque = NULL;
    int rc = rdna3_dma_get(c, dma_slot, &opaque);
    if (rc) return rc;
    uint8_t* src = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!src) return RDNA3_E_UNSUPP;

    gfx_csib_release(c, gfx);

    uint64_t total = ((uint64_t)size_bytes + 0xFFFu) & ~0xFFFull;
    uint32_t slot = 0;
    uint64_t iova = 0, gpu = 0;
    rc = rdna3_dma_alloc(c, total, &slot, &iova);
    if (rc) return rc;
    void* dst_opaque = NULL;
    uint8_t* dst = NULL;
    if (rdna3_dma_get(c, slot, &dst_opaque) == RDNA3_OK)
        dst = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, dst_opaque);
    if (!dst) { rdna3_dma_free(c, slot); return RDNA3_E_UNSUPP; }
    uint32_t npages = (uint32_t)(total >> 12);
    rc = gfx->mapper.map(gfx->mapper.ctx, iova, npages, &gpu);
    if (rc || !gpu) { rdna3_dma_free(c, slot); return rc ? rc : RDNA3_E_IO; }
    if (rdna3_dma_pin(c, slot)) { gfx->mapper.unmap(gfx->mapper.ctx, gpu, npages); rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }
    memset(dst, 0, (size_t)total);
    memcpy(dst, src, size_bytes);
    __sync_synchronize();

    gfx->csib_slot = slot;
    gfx->csib_gpu = gpu;
    gfx->csib_dw = size_bytes / 4u;
    gfx->csib_npages = npages;

    return rdna3_gfx_rlc_program_csib(c, gfx, gfx->csib_gpu, gfx->csib_dw);
}

static int rlc_stop(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    /* Disable RLC and mask PG/CG so the engine is in a known state for (re)load. */
    int rc = rmw(c, gc_reg1(gfx, GC_RLC_CNTL), RLC_CNTL_ENABLE_F32, 0);
    if (rc) return rc;
    gfx->rlc_running = 0;
    /* Best-effort: clear PG/CG while stopped (safe for bring-up without GFXOFF). */
    (void)gfx_write_reg(c, gc_reg1(gfx, GC_RLC_CGCG_CGLS_CTRL), 0);
    (void)gfx_write_reg(c, gc_reg1(gfx, GC_RLC_PG_CNTL), 0);
    return RDNA3_OK;
}

/* gfx_v11_0_rlc_load_microcode(): RLCG, then LX6 IRAM/DRAM (v2.2+), RLCP/RLCV (v2.3). */
static int rlc_load_images(rdna3_core_t* c, rdna3_gfx_t* gfx, const uint8_t* file,
                           const rdna3_fw_rlc_t* fw)
{
    const uint32_t ver = fw->ucode_version;
    int rc;
#define TRY(x) do { rc = (x); if (rc) return rc; } while (0)
#define UCODE(addr, data, seg, start) \
    TRY(write_ucode_words(c, gc_reg1(gfx, addr), gc_reg1(gfx, data), \
                          file + (seg).offset, (seg).size / 4u, (start)))

    UCODE(GC_RLC_GPM_UCODE_ADDR, GC_RLC_GPM_UCODE_DATA, fw->g, RLCG_UCODE_LOADING_START_ADDRESS);
    TRY(gfx_write_reg(c, gc_reg1(gfx, GC_RLC_GPM_UCODE_ADDR), ver));

    if (fw->iram.size) {
        UCODE(GC_RLC_LX6_IRAM_ADDR, GC_RLC_LX6_IRAM_DATA, fw->iram, 0);
        TRY(gfx_write_reg(c, gc_reg1(gfx, GC_RLC_LX6_IRAM_ADDR), ver));
        UCODE(GC_RLC_LX6_DRAM_ADDR, GC_RLC_LX6_DRAM_DATA, fw->dram, 0);
        /* amdgpu writes IRAM_ADDR here too, not DRAM_ADDR */
        TRY(gfx_write_reg(c, gc_reg1(gfx, GC_RLC_LX6_IRAM_ADDR), ver));
        TRY(rmw(c, gc_reg1(gfx, GC_RLC_LX6_CNTL), RLC_LX6_BRESET, RLC_LX6_PDEBUG_ENABLE));
    }
    if (fw->rlcp.size) {
        UCODE(GC_RLC_PACE_UCODE_ADDR, GC_RLC_PACE_UCODE_DATA, fw->rlcp, 0);
        TRY(gfx_write_reg(c, gc_reg1(gfx, GC_RLC_PACE_UCODE_ADDR), ver));
        TRY(rmw(c, gc_reg1(gfx, GC_RLC_GPM_THREAD_ENABLE), 0, RLC_GPM_THREAD1_ENABLE));
        UCODE(GC_RLC_GPU_IOV_UCODE_ADDR, GC_RLC_GPU_IOV_UCODE_DATA, fw->rlcv, 0);
        TRY(gfx_write_reg(c, gc_reg1(gfx, GC_RLC_GPU_IOV_UCODE_ADDR), ver));
        TRY(rmw(c, gc_reg1(gfx, GC_RLC_GPU_IOV_F32_CNTL), 0, RLC_IOV_F32_ENABLE));
    }
    /* v2.4+ tap delays (best-effort; only when segments are present). */
    if (fw->global_tap_delays.size) {
        UCODE(GC_RLC_GLOBAL_TAP_DELAYS_UCODE_ADDR, GC_RLC_GLOBAL_TAP_DELAYS_UCODE_DATA,
              fw->global_tap_delays, 0);
    }
    if (fw->se0_tap_delays.size) {
        UCODE(GC_RLC_SE0_TAP_DELAYS_UCODE_ADDR, GC_RLC_SE0_TAP_DELAYS_UCODE_DATA,
              fw->se0_tap_delays, 0);
    }
    if (fw->se1_tap_delays.size) {
        UCODE(GC_RLC_SE1_TAP_DELAYS_UCODE_ADDR, GC_RLC_SE1_TAP_DELAYS_UCODE_DATA,
              fw->se1_tap_delays, 0);
    }
    if (fw->se2_tap_delays.size) {
        UCODE(GC_RLC_SE2_TAP_DELAYS_UCODE_ADDR, GC_RLC_SE2_TAP_DELAYS_UCODE_DATA,
              fw->se2_tap_delays, 0);
    }
    if (fw->se3_tap_delays.size) {
        UCODE(GC_RLC_SE3_TAP_DELAYS_UCODE_ADDR, GC_RLC_SE3_TAP_DELAYS_UCODE_DATA,
              fw->se3_tap_delays, 0);
    }
    return RDNA3_OK;
#undef UCODE
}

static int load_rlc(rdna3_core_t* c, rdna3_gfx_t* gfx, const uint8_t* file, uint32_t len)
{
    rdna3_fw_rlc_t fw;
    int rc = rdna3_fw_parse_rlc(file, len, &fw);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);
    if (!gc_has_base1(gfx)) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, RDNA3_E_UNSUPP);

    if (gfx->gfx_enabled) {          /* no CP may run while its RLC is replaced */
        rc = halt_cp_gfx(c, gfx);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);
        gfx->gfx_enabled = 0;
    }
    gfx->rlc_loaded = 0;
    rc = rlc_stop(c, gfx);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);
    rc = gfx_write_reg(c, gc_reg1(gfx, GC_RLC_CGCG_CGLS_CTRL), 0);   /* no clock gating */
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);
    rc = gfx_write_reg(c, gc_reg1(gfx, GC_RLC_PG_CNTL), 0);          /* no power gating */
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);
    rc = rlc_load_images(c, gfx, file, &fw);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);

    /* gfx_v11_0_rlc_start(). No GFXOFF support, so the RLC must not wait for the SMU. */
    rc = rmw(c, gc_reg1(gfx, GC_RLC_PG_CNTL), 0, RLC_PG_CNTL_SMU_HANDSHAKE_OFF);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);
    rc = rmw(c, gc_reg1(gfx, GC_RLC_CNTL), 0, RLC_CNTL_ENABLE_F32);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);
    gfx->rlc_running = 1;
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);

    /* Only proves that the register took the write, not that the microcode booted. */
    uint32_t v = 0;
    rc = gfx_read_reg(c, gc_reg1(gfx, GC_RLC_CNTL), &v);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);
    if (v == 0xFFFFFFFFu) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, RDNA3_E_NODEV);
    if (!(v & RLC_CNTL_ENABLE_F32)) {
        gfx->last_rlc_cntl = v;
        return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, RDNA3_E_IO);
    }

    /* Program CSIB if a clear-state buffer was staged earlier. */
    if (gfx->csib_gpu && gfx->csib_dw) {
        rc = rdna3_gfx_rlc_program_csib(c, gfx, gfx->csib_gpu, gfx->csib_dw);
        if (rc) return rc;
    }

    gfx->rlc_loaded = 1;
    gfx->stage = RDNA3_GFX_STAGE_PFP;
    gfx_clear_diag(gfx);
    return RDNA3_OK;
}

/* GC 11.0 IMU registers, all BASE_IDX 1 (gc_11_0_0_offset.h). */
#define IMU_C2PMSG_16           0x4010u
#define IMU_C2PMSG_ACCESS_CTRL0 0x4040u
#define IMU_C2PMSG_ACCESS_CTRL1 0x4041u
#define IMU_SCRATCH_10          0x4072u
#define IMU_CORE_CTRL           0x40b6u
#define IMU_GFX_RESET_CTRL      0x40bcu
#define IMU_D_RAM_ADDR          0x40fcu
#define IMU_D_RAM_DATA          0x40fdu
#define IMU_I_RAM_ADDR          0x5f90u
#define IMU_I_RAM_DATA          0x5f91u
#define CPG_PSP_DEBUG_REG       0x5c10u
#define CPC_PSP_DEBUG_REG       0x5c11u
#define PSP_DEBUG_GPA_OVERRIDE  0x8u
#define IMU_RESET_DONE          0x1fu
#define IMU_START_TIMEOUT_MS    1000u

static uint32_t imu_reg(const rdna3_gfx_t* gfx, uint32_t off)
{
    return (gfx->gc_base1 + off) * 4u;
}

static int imu_set_bits(rdna3_core_t* c, uint32_t reg, uint32_t set, uint32_t clear)
{
    uint32_t v = 0;
    int rc = gfx_read_reg(c, reg, &v);
    if (rc) return rc;
    if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    return gfx_write_reg(c, reg, (v & ~clear) | set);
}

static int imu_write_ram(rdna3_core_t* c, const rdna3_gfx_t* gfx, uint32_t addr_reg,
                         uint32_t data_reg, const uint8_t* src, uint32_t size,
                         uint32_t version)
{
    int rc = gfx_write_reg(c, imu_reg(gfx, addr_reg), 0);
    for (uint32_t i = 0; !rc && i < size; i += 4) {
        uint32_t w = (uint32_t)src[i] | ((uint32_t)src[i + 1] << 8) |
                     ((uint32_t)src[i + 2] << 16) | ((uint32_t)src[i + 3] << 24);
        rc = gfx_write_reg(c, imu_reg(gfx, data_reg), w);
    }
    if (!rc) rc = gfx_write_reg(c, imu_reg(gfx, addr_reg), version);
    return rc;
}

int rdna3_gfx_load_imu(rdna3_core_t* c, rdna3_gfx_t* gfx,
                       uint32_t dma_slot, uint32_t blob_size)
{
    if (!c || !gfx || dma_slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (gfx->stage != RDNA3_GFX_STAGE_RLC || gfx->gc_num_base < 2) return RDNA3_E_NOTREADY;
    if (!c->dma[dma_slot].used) return RDNA3_E_NOENT;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, dma_slot, &opaque);
    if (rc) return rc;
    const uint8_t* data = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!data || blob_size > c->dma[dma_slot].size) return RDNA3_E_INVAL;

    rdna3_fw_imu_t fw;
    if ((rc = rdna3_fw_parse_imu(data, blob_size, &fw))) return rc;

    uint32_t core_ctrl = 0, reset = 0;
    if ((rc = gfx_read_reg(c, imu_reg(gfx, IMU_CORE_CTRL), &core_ctrl))) return rc;
    if ((rc = gfx_read_reg(c, imu_reg(gfx, IMU_GFX_RESET_CTRL), &reset))) return rc;
    if (core_ctrl == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    if (!(core_ctrl & 1u) && (reset & IMU_RESET_DONE) == IMU_RESET_DONE) return RDNA3_OK;

    if ((rc = imu_write_ram(c, gfx, IMU_I_RAM_ADDR, IMU_I_RAM_DATA,
                            data + fw.iram_offset, fw.iram_size, fw.ucode_version))) return rc;
    if ((rc = imu_write_ram(c, gfx, IMU_D_RAM_ADDR, IMU_D_RAM_DATA,
                            data + fw.dram_offset, fw.dram_size, fw.ucode_version))) return rc;

    /* setup: open C2PMSG access, disable Rtavfs/SmsRepair/DfllBTC/ClkB */
    if ((rc = gfx_write_reg(c, imu_reg(gfx, IMU_C2PMSG_ACCESS_CTRL0), 0xffffffu))) return rc;
    if ((rc = gfx_write_reg(c, imu_reg(gfx, IMU_C2PMSG_ACCESS_CTRL1), 0xffffu))) return rc;
    if ((rc = imu_set_bits(c, imu_reg(gfx, IMU_SCRATCH_10), 0x10007u, 0))) return rc;

    /* start: release CRESET and wait for the GFX reset handshake */
    if ((rc = imu_set_bits(c, imu_reg(gfx, IMU_CORE_CTRL), 0, 1u))) return rc;
    for (uint32_t i = 0; ; i++) {
        if ((rc = gfx_read_reg(c, imu_reg(gfx, IMU_GFX_RESET_CTRL), &reset))) return rc;
        if (reset == 0xFFFFFFFFu) return RDNA3_E_NODEV;
        if ((reset & IMU_RESET_DONE) == IMU_RESET_DONE) break;
        if (i >= IMU_START_TIMEOUT_MS) return RDNA3_E_TIMEDOUT;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }

    /* backdoor loading: leave GPA mode off for the CP */
    if ((rc = imu_set_bits(c, imu_reg(gfx, CPC_PSP_DEBUG_REG), PSP_DEBUG_GPA_OVERRIDE, 0))) return rc;
    return imu_set_bits(c, imu_reg(gfx, CPG_PSP_DEBUG_REG), PSP_DEBUG_GPA_OVERRIDE, 0);
}

int rdna3_gfx_load_ucode(rdna3_core_t* c, rdna3_gfx_t* gfx,
                         rdna3_fw_kind_t kind, uint32_t dma_slot,
                         uint32_t blob_size)
{
    rdna3_gfx_stage_t stage = (kind == RDNA3_FW_RLC) ? RDNA3_GFX_STAGE_RLC :
                              (kind == RDNA3_FW_PFP) ? RDNA3_GFX_STAGE_PFP :
                              (kind == RDNA3_FW_ME)  ? RDNA3_GFX_STAGE_ME :
                              (kind == RDNA3_FW_MEC) ? RDNA3_GFX_STAGE_MEC : RDNA3_GFX_STAGE_NONE;
    if (!c || !gfx || dma_slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (!c->dma[dma_slot].used) return RDNA3_E_NOENT;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, dma_slot, &opaque);
    if (rc) return rc;
    uint8_t* data = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!data || blob_size > c->dma[dma_slot].size) return RDNA3_E_INVAL;

    /* PFP/ME/MEC pick the loader by header version, as amdgpu does. RLC v2.x is unrelated. */
    if ((kind == RDNA3_FW_PFP || kind == RDNA3_FW_ME || kind == RDNA3_FW_MEC) &&
        blob_size >= 10u && data[8] == 2 && data[9] == 0)
        return load_rs64(c, gfx, kind, data, blob_size);

    if (kind == RDNA3_FW_RLC)
        return load_rlc(c, gfx, data, blob_size);

    /* What is left is a legacy v1 PFP/ME/MEC image (or a kind this loader does not handle).
     * GC 11 only ships RS64 CP firmware, and the old jump-table-only path never copied the
     * image or programmed the instruction cache base, so it could not start the engine while
     * still reporting success. Refuse it before any register is touched: the CP is not halted
     * and the load stage does not advance. */
    return gfx_fail(c, gfx, stage, RDNA3_E_UNSUPP);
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

    if (rdna3_dma_pin(c, slot)) { rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }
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

    if (!enable) {
        /* amdgpu polls CP_STAT==0 when halting. */
        rc = poll_cp_stat_zero(c, gfx);
        if (rc) return rc;
        return RDNA3_OK;
    }

    /* On unhalt the CP may start fetching immediately, so CP_STAT is not a
     * reliable "idle==0" success condition. The caller confirms CP_RB_ACTIVE. */
    return RDNA3_OK;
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
        return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, RDNA3_E_UNSUPP);

    uint64_t ring = rdna3_gfx_ring_addr(gfx);
    uint64_t wb = rdna3_gfx_wb_addr(gfx);
    if ((ring & 0xFFu) || (wb & 0x7u))
        return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, RDNA3_E_INVAL); /* 256 B / qword aligned */
    uint64_t rb_addr = ring >> 8;
    if (rb_addr > 0xFFFFFFFFFFull)
        return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, RDNA3_E_INVAL); /* 48-bit address space */

    /* Do not report success from a previous run; disable ring while reprogramming. */
    gfx->gfx_enabled = 0;
    (void)gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), 0);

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

#define W0(off, val) do { int _rc = gfx_write_reg(c, gc_reg0(gfx, (off)), (val)); if (_rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, _rc); } while (0)
#define W1(off, val) do { int _rc = gfx_write_reg(c, gc_reg1(gfx, (off)), (val)); if (_rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, _rc); } while (0)
#define R0(off, pv)  do { int _rc = gfx_read_reg(c, gc_reg0(gfx, (off)), (pv)); if (_rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, _rc); } while (0)
#define R1(off, pv)  do { int _rc = gfx_read_reg(c, gc_reg1(gfx, (off)), (pv)); if (_rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, _rc); } while (0)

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
        if (rc) {
            gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), 0);
            gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB0_CNTL), 0);
            return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, rc);
        }
    }

    /* gfx_v11_0_cp_gfx_start(): set max context/device id, then unhalt CP. */
    W0(GC_CP_MAX_CONTEXT, GFX11_MAX_HW_CONTEXTS - 1u);
    W0(GC_CP_DEVICE_ID, 1);
    {
        int rc = gfx_enable_cp(c, gfx, 1);
        if (rc) {
            gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), 0);
            gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB0_CNTL), 0);
            return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, rc);
        }
    }

    /* Confirm the ring is active. Do not report success on a stuck/disabled CP. */
    {
        uint32_t active = 0;
        int armed = 0;
        for (uint32_t i = 0; i < 100u; i++) {
            int rc = gfx_read_reg(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), &active);
            if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, rc);
            if (active == 0xFFFFFFFFu) {
                gfx->last_rb_active = active;
                return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, RDNA3_E_NODEV);
            }
            if (active & 1u) { armed = 1; break; }
            if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
        }
        if (!armed) {
            gfx->last_rb_active = active;
            gfx_snapshot(c, gfx);
            /* Safe stop path: leave CP halted and ring disabled, no false success. */
            (void)gfx_enable_cp(c, gfx, 0);
            (void)gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), 0);
            (void)gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB0_CNTL), 0);
            if (gfx->doorbell_index)
                (void)gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_DOORBELL_CONTROL), 0);
            gfx->gfx_enabled = 0;
            return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, RDNA3_E_TIMEDOUT);
        }
    }

#undef W0
#undef W1
#undef R0
#undef R1

    gfx->gfx_enabled = 1;
    gfx->stage = RDNA3_GFX_STAGE_READY;
    gfx_clear_diag(gfx);
    gfx_snapshot(c, gfx); /* capture a healthy snapshot for logs */
    return RDNA3_OK;
}
int rdna3_gfx_stop(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;

    /* Stop every engine before releasing any RS64 or ring allocation. On a
     * failed halt, retain pins and mappings so FreeDMA cannot create a UAF. */
    if (gfx->gfx_enabled || gfx->pfp_loaded || gfx->me_loaded ||
        gfx->rs64[0].gpu_addr || gfx->rs64[1].gpu_addr) {
        int rc = halt_cp_gfx(c, gfx);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);
        gfx->gfx_enabled = 0;
    }
    if (gfx->rs64[2].gpu_addr) {
        int rc = halt_mec_rs64(c, gfx);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);
    }
    if (gfx->rlc_running) {
        int rc = rlc_stop(c, gfx);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);
    }

    if (c->hal.mmio_write32 && gfx->gc_num_base) {
        (void)rdna3_reg_write(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), 0);
        (void)rdna3_reg_write(c, gc_reg0(gfx, GC_CP_RB0_CNTL), 0);
        if (gfx->doorbell_index)
            (void)rdna3_reg_write(c, gc_reg0(gfx, GC_CP_RB_DOORBELL_CONTROL), 0);
    }
    for (uint32_t i = 0; i < RDNA3_GFX_RS64_BUFS; i++)
        rs64_release(c, gfx, i);
    gfx_csib_release(c, gfx);
    gfx->pfp_loaded = gfx->me_loaded = gfx->mec_loaded = 0;
    gfx->rlc_loaded = 0;
    if (gfx->ring_slot < RDNA3_MAX_DMA) {
        (void)rdna3_dma_unpin(c, gfx->ring_slot);
        (void)rdna3_dma_free(c, gfx->ring_slot);
    }
    gfx->ring_slot = 0xFFFFFFFFu;
    gfx->ring_iova = 0;
    gfx->wb_iova = 0;
    gfx->ring_gpu = 0;
    gfx->wb_gpu = 0;
    gfx->ring_size = 0;
    gfx->doorbell_index = 0;
    gfx->stage = RDNA3_GFX_STAGE_NONE;
    gfx_clear_diag(gfx);
    return RDNA3_OK;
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
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);
    if (v == 0xFFFFFFFFu) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, RDNA3_E_NODEV); /* bus/device lost */

    /* stop fetching from the ring first */
    (void)gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), 0);
    (void)gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB0_CNTL), 0);
    if (gfx->doorbell_index)
        (void)gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_DOORBELL_CONTROL), 0);

    rc = gfx_write_reg(c, gc_reg0(gfx, GC_GRBM_SOFT_RESET), v | GRBM_SOFT_RESET_GFX_CP);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);
    rc = gfx_read_reg(c, gc_reg0(gfx, GC_GRBM_SOFT_RESET), &v);   /* post the write */
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    rc = gfx_write_reg(c, gc_reg0(gfx, GC_GRBM_SOFT_RESET), v & ~GRBM_SOFT_RESET_GFX_CP);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);
    rc = gfx_read_reg(c, gc_reg0(gfx, GC_GRBM_SOFT_RESET), &v);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);

    gfx->gfx_enabled = 0;
    gfx->rlc_loaded = gfx->pfp_loaded = gfx->me_loaded = gfx->mec_loaded = 0;
    gfx->stage = RDNA3_GFX_STAGE_RLC;
    gfx_clear_diag(gfx);
    gfx_snapshot(c, gfx);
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

int rdna3_gfx_ring_active(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (!gfx->gfx_enabled || gfx->stage != RDNA3_GFX_STAGE_READY) return RDNA3_E_NOTREADY;
    if (gfx->ring_slot >= RDNA3_MAX_DMA || gfx->ring_size < 16u) return RDNA3_E_NOTREADY;
    if (!gfx->gc_num_base) return RDNA3_E_NOTREADY;

    uint32_t active = 0;
    int rc = gfx_read_reg(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), &active);
    if (rc) return rc;
    if (active == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    if (!(active & 1u)) return RDNA3_E_NOTREADY;
    return RDNA3_OK;
}

int rdna3_gfx_ring_emit(void* ctx, const uint32_t* dw, uint32_t ndw)
{
    rdna3_gfx_ring_t* r = (rdna3_gfx_ring_t*)ctx;
    if (!r || !r->core || !r->gfx || (!dw && ndw)) return RDNA3_E_INVAL;
    if (ndw == 0) return RDNA3_OK;
    /* Basic packet-size sanity: non-zero, fits ring, dword-addressed. */

    rdna3_gfx_t* gfx = r->gfx;
    rdna3_core_t* c = r->core;
    if (!gfx->gfx_enabled) return RDNA3_E_NOTREADY;
    if (gfx->ring_slot >= RDNA3_MAX_DMA || gfx->ring_size < 16u) return RDNA3_E_NOTREADY;
    if ((gfx->ring_size & 3u) != 0) return RDNA3_E_INVAL;
    if (gfx->stage != RDNA3_GFX_STAGE_READY) return RDNA3_E_NOTREADY;
    if (!gfx->doorbell_index) return RDNA3_E_NOTREADY;

    /* Guarantee: only emit when CP is really active. */
    {
        int arc = rdna3_gfx_ring_active(c, gfx);
        if (arc) return arc == RDNA3_E_INVAL ? RDNA3_E_NOTREADY : arc;
    }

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
    __sync_synchronize();
    volatile uint64_t* wb_wptr = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_WPTR_OFF);
    *wb_wptr = (uint64_t)new_wptr;
    __sync_synchronize();

    if (!r->doorbell_bar_valid) return RDNA3_E_UNSUPP;
    rc = rdna3_bar_write64(c, r->doorbell_bar, gfx->doorbell_index * 4u, (uint64_t)new_wptr);
    if (rc) return rc;

    r->wptr = new_wptr;
    return RDNA3_OK;
}
int rdna3_gfx_ring_wait_idle(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_ring_t* ring, uint32_t timeout_ms)
{
    if (!c || !gfx || !ring) return RDNA3_E_INVAL;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;
    uint8_t *ring_cpu = NULL, *wb_cpu = NULL;
    int rc = gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu);
    if (rc) return rc;
    for (uint32_t i = 0; i <= timeout_ms; i++) {
        uint32_t rptr = *(volatile uint32_t*)(wb_cpu + RDNA3_GFX_WB_RPTR_OFF);
        if (rptr == ring->wptr) return RDNA3_OK;
        c->hal.delay_ms(c->hal.ctx, 1);
    }
    gfx->last_error = RDNA3_E_TIMEDOUT;
    gfx->fail_stage = RDNA3_GFX_STAGE_READY;
    gfx_snapshot(c, gfx);
    return RDNA3_E_TIMEDOUT;
}

int rdna3_gfx_ring_recover(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_ring_t* ring)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    int rc = rdna3_gfx_soft_reset(c, gfx);
    if (ring) ring->wptr = 0;
    return rc;
}

/* ---- minimal PM4 smoke submit (GFX ring) ---- */

#define GFX_PM4_PKT3(op, count) (0xC0000000u | (((uint32_t)(count) & 0x3FFFu) << 16) | (((uint32_t)(op) & 0xFFu) << 8))
#define GFX_PM4_NOP             0x10u
#define GFX_PM4_WRITE_DATA      0x37u
#define GFX_PM4_RELEASE_MEM     0x49u
#define GFX_PM4_WRITE_DATA_DST_MEM 5u
/* RELEASE_MEM: event_type=0x14 (CACHE_FLUSH_AND_INV_TS_EVENT) style used by n48n;
 * int_sel/data_sel bits match the existing n48n fence emission. */
#define GFX_PM4_RELMEM_CNTL     (0x14u | (5u << 8) | (1u << 12) | (1u << 13) | (1u << 21) | (1u << 22) | (3u << 25))
#define GFX_PM4_RELMEM_DATA64   (2u << 29)

static uint32_t* pm4_push_nop(uint32_t* p, uint32_t body_dwords)
{
    if (body_dwords == 0) body_dwords = 1;
    *p++ = GFX_PM4_PKT3(GFX_PM4_NOP, body_dwords);
    for (uint32_t i = 0; i < body_dwords; i++) *p++ = 0;
    return p;
}

static uint32_t* pm4_push_write_data_u64(uint32_t* p, uint64_t addr, uint64_t value)
{
    /* WRITE_DATA, dst_sel=memory, wr_confirm=1, 2 dwords of data */
    *p++ = GFX_PM4_PKT3(GFX_PM4_WRITE_DATA, 3u + 2u);
    *p++ = (GFX_PM4_WRITE_DATA_DST_MEM << 8) | (1u << 20);
    *p++ = (uint32_t)addr;
    *p++ = (uint32_t)(addr >> 32);
    *p++ = (uint32_t)value;
    *p++ = (uint32_t)(value >> 32);
    return p;
}

static uint32_t* pm4_push_release_mem_fence(uint32_t* p, uint64_t addr, uint64_t value)
{
    *p++ = GFX_PM4_PKT3(GFX_PM4_RELEASE_MEM, 6u);
    *p++ = GFX_PM4_RELMEM_CNTL;
    *p++ = GFX_PM4_RELMEM_DATA64;
    *p++ = (uint32_t)addr;
    *p++ = (uint32_t)(addr >> 32);
    *p++ = (uint32_t)value;
    *p++ = (uint32_t)(value >> 32);
    *p++ = 0;
    return p;
}

int rdna3_gfx_read_fence(rdna3_core_t* c, rdna3_gfx_t* gfx, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !gfx || !fence_out) return RDNA3_E_INVAL;
    uint8_t *ring_cpu = NULL, *wb_cpu = NULL;
    int rc = gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu);
    if (rc) return rc;
    volatile uint64_t* fence = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_FENCE_OFF);
    *fence_out = *fence;
    return RDNA3_OK;
}

int rdna3_gfx_wait_fence(rdna3_core_t* c, rdna3_gfx_t* gfx, uint64_t value, uint32_t timeout_ms)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;
    uint8_t *ring_cpu = NULL, *wb_cpu = NULL;
    int rc = gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu);
    if (rc) return rc;
    volatile uint64_t* fence = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_FENCE_OFF);
    for (uint32_t i = 0; i <= timeout_ms; i++) {
        uint64_t v = *fence;
        if (v >= value && value != 0) return RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    gfx->last_error = RDNA3_E_TIMEDOUT;
    gfx->fail_stage = RDNA3_GFX_STAGE_READY;
    gfx_snapshot(c, gfx);
    return RDNA3_E_TIMEDOUT;
}

#define GFX_PM4_INDIRECT_BUFFER 0x3Fu

static uint32_t* pm4_push_indirect_buffer(uint32_t* p, uint64_t ib_gpu, uint32_t ib_dw)
{
    /* INDIRECT_BUFFER: header + IB_BASE_LO + IB_BASE_HI + CONTROL (size in dwords, VMID=0, chain=1) */
    *p++ = GFX_PM4_PKT3(GFX_PM4_INDIRECT_BUFFER, 2u);
    *p++ = (uint32_t)ib_gpu & ~3u;
    *p++ = (uint32_t)(ib_gpu >> 32);
    /* control: IB_SIZE[19:0]=ib_dw, chain=1(bit20), valid=1(bit23), VMID=0 */
    *p++ = (ib_dw & 0x000FFFFFu) | (1u << 20) | (1u << 23);
    return p;
}

int rdna3_gfx_submit_ib(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_ring_t* ring,
                        uint64_t ib_gpu, uint32_t ib_dw,
                        uint32_t timeout_ms, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !gfx || !ring) return RDNA3_E_INVAL;
    if (!ib_gpu || (ib_gpu & 3u) || ib_dw == 0 || ib_dw > 0xFFFFFu) return RDNA3_E_INVAL;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;

    int rc = rdna3_gfx_ring_active(c, gfx);
    if (rc) return rc;

    uint8_t* ring_cpu = NULL;
    uint8_t* wb_cpu = NULL;
    rc = gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu);
    if (rc) return rc;

    volatile uint64_t* fence = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_FENCE_OFF);
    uint64_t seq = *fence + 1u;
    if (seq == 0) seq = 1;
    *fence = 0;
    __sync_synchronize();

    uint64_t wb_gpu = rdna3_gfx_wb_addr(gfx);
    uint64_t fence_addr = wb_gpu + RDNA3_GFX_WB_FENCE_OFF;

    uint32_t pm4[32];
    uint32_t* p = pm4;
    p = pm4_push_nop(p, 1);
    p = pm4_push_indirect_buffer(p, ib_gpu, ib_dw);
    p = pm4_push_release_mem_fence(p, fence_addr, seq);
    while (((uint32_t)(p - pm4) & 7u) != 0)
        p = pm4_push_nop(p, 1);

    rc = rdna3_gfx_ring_emit(ring, pm4, (uint32_t)(p - pm4));
    if (rc) return rc;

    rc = rdna3_gfx_wait_fence(c, gfx, seq, timeout_ms);
    if (rc) return rc;
    if (fence_out) *fence_out = seq;
    return RDNA3_OK;
}

int rdna3_gfx_mec_start(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    if (!gfx->mec_loaded) return RDNA3_E_NOTREADY;
    /* gfx_v11_0_cp_compute_enable(): release reset and halt, mark pipes active.
     * Compute queue programming is owned by MES/KCQ path. */
    uint32_t v = 0;
    int rc = gfx_read_reg(c, gc_reg1(gfx, GC_CP_MEC_RS64_CNTL), &v);
    if (rc) return rc;
    if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    v &= ~(MEC_RS64_INVALIDATE_ICACHE | MEC_RS64_PIPE_RESET_ALL | MEC_RS64_HALT);
    v |= MEC_RS64_PIPE_ACTIVE_ALL;
    rc = gfx_write_reg(c, gc_reg1(gfx, GC_CP_MEC_RS64_CNTL), v);
    if (rc) {
        gfx_snapshot(c, gfx);
        return rc;
    }

    /* Status check: MEC must no longer be halted/reset and pipes must be active. */
    gfx->last_mec_cntl = 0;
    rc = gfx_read_reg(c, gc_reg1(gfx, GC_CP_MEC_RS64_CNTL), &gfx->last_mec_cntl);
    if (rc) {
        gfx_snapshot(c, gfx);
        return rc;
    }
    if (gfx->last_mec_cntl == 0xFFFFFFFFu) {
        gfx_snapshot(c, gfx);
        return RDNA3_E_NODEV;
    }
    if (gfx->last_mec_cntl & (MEC_RS64_HALT | MEC_RS64_PIPE_RESET_ALL)) {
        gfx_snapshot(c, gfx);
        return RDNA3_E_IO;
    }
    if ((gfx->last_mec_cntl & MEC_RS64_PIPE_ACTIVE_ALL) != MEC_RS64_PIPE_ACTIVE_ALL) {
        gfx_snapshot(c, gfx);
        return RDNA3_E_IO;
    }

    /* Best-effort: confirm MEC_CNTL is not left in a halted ME1/ME2 state. */
    {
        uint32_t mec_cntl = 0;
        if (gfx_read_reg(c, gc_reg1(gfx, GC_CP_MEC_CNTL), &mec_cntl) == RDNA3_OK) {
            if (mec_cntl & (CP_MEC_CNTL__MEC_ME1_HALT_MASK | CP_MEC_CNTL__MEC_ME2_HALT_MASK)) {
                gfx->last_mec_cntl = mec_cntl;
                gfx_snapshot(c, gfx);
                return RDNA3_E_IO;
            }
        }
    }

    return RDNA3_OK;
}

int rdna3_gfx_smoke_submit(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_ring_t* ring,
                           uint32_t timeout_ms, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !gfx || !ring) return RDNA3_E_INVAL;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;

    int rc = rdna3_gfx_ring_active(c, gfx);
    if (rc) return rc;

    uint8_t* ring_cpu = NULL;
    uint8_t* wb_cpu = NULL;
    rc = gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu);
    if (rc) return rc;

    volatile uint64_t* fence = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_FENCE_OFF);
    volatile uint64_t* scratch = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_SCRATCH_OFF);
    uint64_t seq = *fence + 1u;
    if (seq == 0) seq = 1;
    const uint64_t scratch_val = 0xCAFEBABE00000000ull | (seq & 0xFFFFFFFFu);

    /* Clear targets before submit so completion is observable. */
    *scratch = 0;
    *fence = 0;
    __sync_synchronize();

    uint64_t wb_gpu = rdna3_gfx_wb_addr(gfx);
    uint64_t fence_addr = wb_gpu + RDNA3_GFX_WB_FENCE_OFF;
    uint64_t scratch_addr = wb_gpu + RDNA3_GFX_WB_SCRATCH_OFF;

    uint32_t pm4[32];
    uint32_t* p = pm4;
    p = pm4_push_nop(p, 1);
    p = pm4_push_write_data_u64(p, scratch_addr, scratch_val);
    p = pm4_push_release_mem_fence(p, fence_addr, seq);
    /* pad to 8-dword alignment (harmless NOPs) */
    while (((uint32_t)(p - pm4) & 7u) != 0)
        p = pm4_push_nop(p, 1);

    rc = rdna3_gfx_ring_emit(ring, pm4, (uint32_t)(p - pm4));
    if (rc) return rc;

    for (uint32_t i = 0; i <= timeout_ms; i++) {
        uint64_t v = *fence;
        uint64_t s = *scratch;
        if (v == seq && s == scratch_val) {
            if (fence_out) *fence_out = v;
            return RDNA3_OK;
        }
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }

    /* Snapshot for diagnostics on timeout. */
    gfx->last_error = RDNA3_E_TIMEDOUT;
    gfx->fail_stage = RDNA3_GFX_STAGE_READY;
    gfx_snapshot(c, gfx);
    return RDNA3_E_TIMEDOUT;
}

/* gfx_v11_0_config_gfx_rs64(): the PSP placed the code and data, the driver only sets the
 * program counters of every pipe and latches them with a pipe reset. */
int rdna3_gfx_adopt_psp(rdna3_core_t* c, rdna3_gfx_t* gfx, const rdna3_fw_rs64_t* pfp,
                        const rdna3_fw_rs64_t* me, const rdna3_fw_rs64_t* mec)
{
    if (!c || !gfx || !pfp || !me || !mec) return RDNA3_E_INVAL;
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    gfx->pfp_loaded = gfx->me_loaded = gfx->mec_loaded = gfx->rlc_loaded = 0;
    gfx->gfx_enabled = 0;

    int rc = halt_cp_gfx(c, gfx);
    if (!rc) rc = halt_mec_rs64(c, gfx);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_PFP, rc);
#define PSP_TRY(x) do { rc = (x); if (rc) goto out; } while (0)
    for (uint32_t pipe = 0; pipe < 2u; pipe++) {
        PSP_TRY(grbm_select(c, gfx, 0, pipe));
        PSP_TRY(write_start(c, gc_reg0(gfx, GC_CP_PFP_PRGRM_CNTR_START),
                        gc_reg0(gfx, GC_CP_PFP_PRGRM_CNTR_START_HI), pfp->start_addr));
    }
    PSP_TRY(grbm_select(c, gfx, 0, 0));
    PSP_TRY(rmw(c, gc_reg1(gfx, GC_CP_ME_CNTL), 0, CP_ME_CNTL__PFP_RESET_BOTH_MASK));
    PSP_TRY(rmw(c, gc_reg1(gfx, GC_CP_ME_CNTL), CP_ME_CNTL__PFP_RESET_BOTH_MASK, 0));
    for (uint32_t pipe = 0; pipe < 2u; pipe++) {
        PSP_TRY(grbm_select(c, gfx, 0, pipe));
        PSP_TRY(write_start(c, gc_reg0(gfx, GC_CP_ME_PRGRM_CNTR_START),
                        gc_reg0(gfx, GC_CP_ME_PRGRM_CNTR_START_HI), me->start_addr));
    }
    PSP_TRY(grbm_select(c, gfx, 0, 0));
    PSP_TRY(rmw(c, gc_reg1(gfx, GC_CP_ME_CNTL), 0, CP_ME_CNTL__ME_RESET_BOTH_MASK));
    PSP_TRY(rmw(c, gc_reg1(gfx, GC_CP_ME_CNTL), CP_ME_CNTL__ME_RESET_BOTH_MASK, 0));
    for (uint32_t pipe = 0; pipe < GFX11_MEC_PIPES; pipe++) {
        PSP_TRY(grbm_select(c, gfx, 1, pipe));
        PSP_TRY(write_start(c, gc_reg1(gfx, GC_CP_MEC_RS64_PRGRM_CNTR_START),
                        gc_reg1(gfx, GC_CP_MEC_RS64_PRGRM_CNTR_START_HI), mec->start_addr));
    }
    PSP_TRY(grbm_select(c, gfx, 0, 0));
    PSP_TRY(rmw(c, gc_reg1(gfx, GC_CP_MEC_RS64_CNTL), 0, MEC_RS64_PIPE_RESET_ALL));
    PSP_TRY(rmw(c, gc_reg1(gfx, GC_CP_MEC_RS64_CNTL), MEC_RS64_PIPE_RESET_ALL, 0));
#undef PSP_TRY
    gfx->pfp_loaded = gfx->me_loaded = gfx->mec_loaded = 1;
    gfx->rlc_loaded = gfx->rlc_running = 1; /* started by the RLC autoload */
    gfx->stage = RDNA3_GFX_STAGE_RING;
    gfx_clear_diag(gfx);
    return RDNA3_OK;
out:
    (void)grbm_select(c, gfx, 0, 0);
    return gfx_fail(c, gfx, RDNA3_GFX_STAGE_PFP, rc);
}
