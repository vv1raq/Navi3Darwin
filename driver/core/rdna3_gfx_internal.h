#ifndef RDNA3_GFX_INTERNAL_H
#define RDNA3_GFX_INTERNAL_H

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

int  poll_cp_stat_zero(rdna3_core_t* c, rdna3_gfx_t* gfx);
int  halt_cp_gfx(rdna3_core_t* c, rdna3_gfx_t* gfx);
int  halt_mec_rs64(rdna3_core_t* c, rdna3_gfx_t* gfx);
int  rlc_stop(rdna3_core_t* c, rdna3_gfx_t* gfx);
void rs64_release(rdna3_core_t* c, rdna3_gfx_t* gfx, uint32_t i);
void gfx_csib_release(rdna3_core_t* c, rdna3_gfx_t* gfx);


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

/* ---- gfx_v11_0_constants_init / golden registers (BASE_IDX per GC 11.0.x) ---- */
#define GC_GRBM_CNTL               0x0da0u   /* base 0: READ_TIMEOUT */
#define GC_GRBM_CNTL__READ_TIMEOUT_SHIFT 0
#define GC_GRBM_CNTL__READ_TIMEOUT_MASK  0x0000FFFFu
#define GC_TCP_CNTL                0x19a2u   /* base 1: golden bit 29 */
#define GC_TCP_CNTL__TCP_STALL_EN  0x20000000u
#define GC_DB_RING_CONTROL         0x13bbu   /* base 0: COUNTER_CONTROL */
#define GC_DB_RING_CONTROL__COUNTER_CONTROL_SHIFT 28
#define GC_DB_RING_CONTROL__COUNTER_CONTROL_MASK  0x30000000u
#define GC_SH_MEM_CONFIG           0x09e4u   /* base 1 */
#define GC_SH_MEM_BASES            0x09e3u   /* base 1 */
#define GC_SPI_GDBG_PER_VMID_CNTL  0x1f72u   /* base 0 */
#define GC_SPI_GDBG_PER_VMID_CNTL__TRAP_EN 0x00000001u
#define GC_GDS_VMID0_BASE          0x20a0u   /* base 0, stride 2 per vmid */
#define GC_GDS_VMID0_SIZE          0x20a1u   /* base 0, stride 2 per vmid */
#define GC_GDS_GWS_VMID0           0x20c0u   /* base 0, stride 1 per vmid */
#define GC_GDS_OA_VMID0            0x20d0u   /* base 0, stride 1 per vmid */

/* DEFAULT_SH_MEM_CONFIG: ADDRESS_MODE_64 | ALIGNMENT_MODE_UNALIGNED | prefetch. */
#define GFX11_SH_MEM_CONFIG_DEFAULT ((0u << 0) | (3u << 2) | (3u << 14))
#define GFX11_SH_MEM_BASES_LDS_SCRATCH ((1u << 16) | 2u)   /* compute VMIDs */
#define GFX11_COMPUTE_VMID_FIRST  8u
#define GFX11_COMPUTE_VMID_LAST   15u
#define GFX11_VMID_COUNT          16u

/* gfx_v11_0_cp_set_doorbell_range (Navi 10-style map, dword indices). */
#define GC_CP_MEC_DOORBELL_RANGE_LOWER 0x1dfcu   /* base 0 */
#define GC_CP_MEC_DOORBELL_RANGE_UPPER 0x1dfdu   /* base 0 */
#define GC_CP_INT_CNTL_RING0      0x1e0au        /* base 0 */
#define GC_CP_INT_CNTL_RING1      0x1e0bu        /* base 0 */
#define GC_RLC_SRM_CNTL           0x4c80u        /* base 1 */

/* Doorbell map: gfx ring0 at 0x8B, gfx user queues end at 0xFF; the compute
 * doorbells run from KIQ (0) to USERQUEUE_END (0x8A). Byte offset = index*4,
 * register field takes (index*2)<<2 as amdgpu writes it. */
#define GFX11_DB_GFX_RING0        0x8Bu
#define GFX11_DB_GFX_USERQUEUE_END 0xFFu
#define GFX11_DB_COMPUTE_USERQUEUE_END 0x8Au

#define RLC_SRM_CNTL__AUTO_INCR_ADDR_MASK 0x00000002u
#define RLC_SRM_CNTL__SRM_ENABLE_MASK     0x00000001u

/* CP_INT_CNTL_RING0/1: the four GUI-idle interrupt enables, all disabled
 * during bring-up (gfx_v11_0_enable_gui_idle_interrupt(false)). */
#define CP_INT_CNTL_RING__CNTX_BUSY_INT_ENABLE_MASK  0x00080000u
#define CP_INT_CNTL_RING__CNTX_EMPTY_INT_ENABLE_MASK 0x00100000u
#define CP_INT_CNTL_RING__CMP_BUSY_INT_ENABLE_MASK   0x00040000u
#define CP_INT_CNTL_RING__GFX_IDLE_INT_ENABLE_MASK   0x00200000u
#define CP_INT_CNTL_RING__GUI_IDLE_ALL_MASK \
    (CP_INT_CNTL_RING__CNTX_BUSY_INT_ENABLE_MASK | CP_INT_CNTL_RING__CNTX_EMPTY_INT_ENABLE_MASK | \
     CP_INT_CNTL_RING__CMP_BUSY_INT_ENABLE_MASK | CP_INT_CNTL_RING__GFX_IDLE_INT_ENABLE_MASK)

static inline uint32_t gc_reg0(const rdna3_gfx_t* gfx, uint32_t off)
{
    return (gfx->gc_base + off) * 4u;
}

static inline uint32_t gc_reg1(const rdna3_gfx_t* gfx, uint32_t off)
{
    return (gfx->gc_base1 + off) * 4u;
}

static inline int gc_has_base1(const rdna3_gfx_t* gfx)
{
    return gfx->gc_num_base >= 2;
}

static inline int gfx_write_reg(rdna3_core_t* c, uint32_t reg, uint32_t v)
{
    return rdna3_reg_write(c, reg, v) ? RDNA3_E_IO : RDNA3_OK;
}

static inline int gfx_read_reg(rdna3_core_t* c, uint32_t reg, uint32_t* v)
{
    return rdna3_reg_read(c, reg, v) ? RDNA3_E_IO : RDNA3_OK;
}

static inline void gfx_note_fail(rdna3_gfx_t* gfx, rdna3_gfx_stage_t stage, int err)
{
    if (!gfx) return;
    gfx->fail_stage = stage;
    gfx->last_error = err;
}

static inline void gfx_clear_diag(rdna3_gfx_t* gfx)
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

static inline void gfx_read_reg_best_effort(rdna3_core_t* c, uint32_t reg, uint32_t* out)
{
    uint32_t v = 0;
    if (!c || !out) return;
    if (gfx_read_reg(c, reg, &v) == RDNA3_OK)
        *out = v;
}

static inline void gfx_snapshot(rdna3_core_t* c, rdna3_gfx_t* gfx)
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

static inline int gfx_fail(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_stage_t stage, int err)
{
    gfx_note_fail(gfx, stage, err);
    gfx_snapshot(c, gfx);
    return err;
}

/* Bitfield helper for the constants-init registers (mask/shift style). */
#define GFX11_SET_FIELD(val, mask, shift, field_val) \
    (((uint32_t)(val) & ~(uint32_t)(mask)) | (((uint32_t)(field_val) << (uint32_t)(shift)) & (uint32_t)(mask)))

/* GRBM_GFX_CNTL: select the ME/PIPE/VMID the following per-VMID registers
 * (SH_MEM_CONFIG etc.) apply to. gfx_v11_0's grbm_select(). */
static inline int grbm_select_vmid(rdna3_core_t* c, rdna3_gfx_t* gfx, uint32_t vmid)
{
    uint32_t v = 0;
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    int rc = gfx_read_reg(c, gc_reg1(gfx, GC_GRBM_GFX_CNTL), &v);
    if (rc) return rc;
    /* MEID=0, PIPEID=0, QUEUEID=0, VMID in bits [7:4] (GRBM_GFX_CNTL layout). */
    v &= ~0x000000F0u;
    v |= (vmid & 0xFu) << 4;
    return gfx_write_reg(c, gc_reg1(gfx, GC_GRBM_GFX_CNTL), v);
}

static inline int gfx_ring_cpu(rdna3_core_t* c, const rdna3_gfx_t* gfx,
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

static inline uint32_t* pm4_push_nop(uint32_t* p, uint32_t body_dwords)
{
    if (body_dwords == 0) return p;
    *p++ = 0xC0000000u | ((body_dwords - 1u) << 16);
    for (uint32_t i = 0; i < body_dwords - 1u; i++) *p++ = 0;
    return p;
}

static inline uint32_t* pm4_push_write_data_u64(uint32_t* p, uint64_t addr, uint64_t value)
{
    *p++ = 0xC0004600u; /* WRITE_DATA, count=4 */
    *p++ = (2u << 8) | (5u << 16); /* engine sel mem, WR_CONFIRM, dst=memory 64 */
    *p++ = (uint32_t)addr;
    *p++ = (uint32_t)(addr >> 32);
    *p++ = (uint32_t)value;
    *p++ = (uint32_t)(value >> 32);
    return p;
}

static inline uint32_t* pm4_push_release_mem_fence(uint32_t* p, uint64_t addr, uint64_t value)
{
    *p++ = 0xC0004900u | (6u << 16); /* RELEASE_MEM, count=6 */
    *p++ = 0x14u | (5u << 8) | (1u << 12) | (1u << 13) | (1u << 21) | (1u << 26);
    *p++ = (uint32_t)addr;
    *p++ = (uint32_t)(addr >> 32);
    *p++ = (uint32_t)value;
    *p++ = (uint32_t)(value >> 32);
    *p++ = 0;
    *p++ = 0;
    return p;
}

static inline uint32_t* pm4_push_indirect_buffer(uint32_t* p, uint64_t ib_gpu, uint32_t ib_dw)
{
    *p++ = 0xC0003F00u | (2u << 16); /* INDIRECT_BUFFER, count=2 */
    *p++ = (uint32_t)ib_gpu;
    *p++ = (uint32_t)(ib_gpu >> 32);
    *p++ = ib_dw & 0xFFFFFu;
    return p;
}

#endif
