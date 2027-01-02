#include "rdna3_gfx_internal.h"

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

/* gfx_v11_0_constants_init(): GRBM read timeout, golden registers, per-VMID
 * SH_MEM_CONFIG/SH_MEM_BASES, compute-VMID (KFD) setup and GDS sizing.
 * Runs once, between the memory hub init and the CP resume. */
int rdna3_gfx_init_constants(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    uint32_t v;
    int rc;

    if (!c || !gfx) return RDNA3_E_INVAL;
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    if (gfx->constants_initialized) return RDNA3_OK;

    /* GRBM read timeout: a read of a silent block returns instead of hanging. */
    rc = gfx_read_reg(c, gc_reg0(gfx, GC_GRBM_CNTL), &v);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
    v = GFX11_SET_FIELD(v, GC_GRBM_CNTL__READ_TIMEOUT_MASK,
                        GC_GRBM_CNTL__READ_TIMEOUT_SHIFT, 0xFFu);
    rc = gfx_write_reg(c, gc_reg0(gfx, GC_GRBM_CNTL), v);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);

    /* Golden registers (gfx_v11_0_init_golden_registers, GC 11.0 subset):
     * TCP_CNTL bit 29 (stall prevention) and DB_RING_CONTROL COUNTER_CONTROL=0
     * (two gfx pipes). */
    rc = gfx_read_reg(c, gc_reg1(gfx, GC_TCP_CNTL), &v);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
    v |= GC_TCP_CNTL__TCP_STALL_EN;
    rc = gfx_write_reg(c, gc_reg1(gfx, GC_TCP_CNTL), v);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);

    rc = gfx_read_reg(c, gc_reg0(gfx, GC_DB_RING_CONTROL), &v);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
    v &= ~GC_DB_RING_CONTROL__COUNTER_CONTROL_MASK;
    rc = gfx_write_reg(c, gc_reg0(gfx, GC_DB_RING_CONTROL), v);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);

    /* for_each_vmid: SH_MEM_CONFIG defaults; SH_MEM_BASES private/shared
     * apertures for the non-zero VMIDs. */
    for (uint32_t vmid = 0; vmid < GFX11_VMID_COUNT; vmid++) {
        rc = grbm_select_vmid(c, gfx, vmid);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);

        rc = gfx_write_reg(c, gc_reg1(gfx, GC_SH_MEM_CONFIG),
                           GFX11_SH_MEM_CONFIG_DEFAULT);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);

        if (vmid != 0) {
            /* private_aperture_start >> 48, shared_aperture_start >> 48 */
            rc = gfx_write_reg(c, gc_reg1(gfx, GC_SH_MEM_BASES),
                               (0x1000u << 0) | (0x2000u << 16));
            if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
        }
    }

    /* gfx_v11_0_init_compute_vmid(): the KFD VMIDs (8..15) get LDS at 0x1,
     * scratch at 0x2 and the debug trap enabled. */
    for (uint32_t vmid = GFX11_COMPUTE_VMID_FIRST; vmid <= GFX11_COMPUTE_VMID_LAST; vmid++) {
        rc = grbm_select_vmid(c, gfx, vmid);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);

        rc = gfx_write_reg(c, gc_reg1(gfx, GC_SH_MEM_CONFIG),
                           GFX11_SH_MEM_CONFIG_DEFAULT);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
        rc = gfx_write_reg(c, gc_reg1(gfx, GC_SH_MEM_BASES),
                           GFX11_SH_MEM_BASES_LDS_SCRATCH);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);

        rc = gfx_read_reg(c, gc_reg0(gfx, GC_SPI_GDBG_PER_VMID_CNTL), &v);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
        v |= GC_SPI_GDBG_PER_VMID_CNTL__TRAP_EN;
        rc = gfx_write_reg(c, gc_reg0(gfx, GC_SPI_GDBG_PER_VMID_CNTL), v);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
    }

    /* Back to VMID 0 / ME 0 / PIPE 0 before the GDS writes. */
    rc = grbm_select_vmid(c, gfx, 0);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);

    /* gfx_v11_0_init_gds_vmid(): no GDS/GWS/OA for the compute VMIDs. */
    for (uint32_t vmid = GFX11_COMPUTE_VMID_FIRST; vmid <= GFX11_COMPUTE_VMID_LAST; vmid++) {
        rc = gfx_write_reg(c, gc_reg0(gfx, GC_GDS_VMID0_BASE + 2 * vmid), 0);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
        rc = gfx_write_reg(c, gc_reg0(gfx, GC_GDS_VMID0_SIZE + 2 * vmid), 0);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
        rc = gfx_write_reg(c, gc_reg0(gfx, GC_GDS_GWS_VMID0 + vmid), 0);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
        rc = gfx_write_reg(c, gc_reg0(gfx, GC_GDS_OA_VMID0 + vmid), 0);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
    }

    /* gfx_v11_0_cp_set_doorbell_range(): the graphics doorbells from ring0
     * (0x8B) to the gfx user-queue end (0xFF); the compute doorbells from
     * KIQ (0) to the compute user-queue end (0x8A). amdgpu writes the
     * byte offset of the last dword index: (index * 2) << 2. */
    rc = gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_DOORBELL_RANGE_LOWER),
                       (GFX11_DB_GFX_RING0 * 2u) << 2);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
    rc = gfx_write_reg(c, gc_reg0(gfx, GC_CP_RB_DOORBELL_RANGE_UPPER),
                       (GFX11_DB_GFX_USERQUEUE_END * 2u) << 2);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
    rc = gfx_write_reg(c, gc_reg0(gfx, GC_CP_MEC_DOORBELL_RANGE_LOWER), 0);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
    rc = gfx_write_reg(c, gc_reg0(gfx, GC_CP_MEC_DOORBELL_RANGE_UPPER),
                       (GFX11_DB_COMPUTE_USERQUEUE_END * 2u) << 2);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);

    /* gfx_v11_0_rlc_enable_srm(): the RLC save/restore machine with
     * auto-increment, as the PSP-load path leaves it. */
    rc = gfx_read_reg(c, gc_reg1(gfx, GC_RLC_SRM_CNTL), &v);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
    v |= RLC_SRM_CNTL__AUTO_INCR_ADDR_MASK | RLC_SRM_CNTL__SRM_ENABLE_MASK;
    rc = gfx_write_reg(c, gc_reg1(gfx, GC_RLC_SRM_CNTL), v);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);

    /* gfx_v11_0_enable_gui_idle_interrupt(false) on both graphics rings:
     * the GUI-idle interrupts stay masked until the queues are mapped. */
    for (uint32_t ring = 0; ring < 2; ring++) {
        uint32_t off = ring == 0 ? GC_CP_INT_CNTL_RING0 : GC_CP_INT_CNTL_RING1;
        rc = gfx_read_reg(c, gc_reg0(gfx, off), &v);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
        v &= ~CP_INT_CNTL_RING__GUI_IDLE_ALL_MASK;
        rc = gfx_write_reg(c, gc_reg0(gfx, off), v);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_CONSTANTS, rc);
    }

    gfx->constants_initialized = 1;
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
    int rc = rdna3_gfx_quiesce(c, gfx);
    return rc ? rc : rdna3_gfx_release_stopped(c, gfx);
}

int rdna3_gfx_quiesce(rdna3_core_t* c, rdna3_gfx_t* gfx)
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
        int rc = rdna3_reg_write(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), 0);
        if (!rc) rc = rdna3_reg_write(c, gc_reg0(gfx, GC_CP_RB0_CNTL), 0);
        if (!rc && gfx->doorbell_index)
            rc = rdna3_reg_write(c, gc_reg0(gfx, GC_CP_RB_DOORBELL_CONTROL), 0);
        if (rc) return rc;
    }
    return RDNA3_OK;
}

int rdna3_gfx_release_stopped(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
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

/* ---- Power Management Implementation ---- */

#include "rdna3_smu.h"

/* Wait for CP to be fully idle (no active rings, CP_STAT == 0). */
static int gfx_wait_cp_idle(rdna3_core_t* c, rdna3_gfx_t* gfx, uint32_t timeout_ms)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    for (uint32_t i = 0; i < timeout_ms; i++) {
        uint32_t rb_active = 0, cp_stat = 0;
        int rc = gfx_read_reg(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), &rb_active);
        if (rc) return rc;
        rc = gfx_read_reg(c, gc_reg0(gfx, GC_CP_STAT), &cp_stat);
        if (rc) return rc;
        if ((rb_active & 1u) == 0 && cp_stat == 0)
            return RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

/* GFXOFF Entry Sequence (amdgpu gfx_v11_0_gfxoff_enter):
 * 1. Ensure CP is idle (no active rings)
 * 2. Disable RLC clock gating (CGCG)
 * 3. Enable RLC power gating (PG) with SMU handshake
 * 4. Notify SMU of GFXOFF entry
 * 5. SMU coordinates hardware power gating
 */
int rdna3_gfx_enter_gfxoff(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    if (!gfx->rlc_loaded || !gfx->rlc_running) return RDNA3_E_NOTREADY;
    if (!c->smu_valid) return RDNA3_E_NOTREADY;  /* SMU must be probed */

    int rc;

    /* 1. Wait for CP to be fully idle */
    rc = gfx_wait_cp_idle(c, gfx, 100);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    /* 2. Disable RLC clock gating (CGCG) */
    rc = rdna3_rlc_enable_cgcg(c, gfx, 0);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    /* 3. Enable RLC power gating with SMU handshake */
    rc = rdna3_rlc_gfxoff_handshake(c, gfx, 1);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);
    rc = rdna3_rlc_enable_pg(c, gfx, 1);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    /* Stop fetch before requesting power gating. Never touch CP after it. */
    rc = halt_cp_gfx(c, gfx);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);
    gfx->gfx_enabled = 0;
    rc = halt_mec_rs64(c, gfx);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    /* 4. Notify SMU to enter GFXOFF */
    rc = rdna3_smu_notify_gfxoff_state(c, 1);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    rc = rdna3_smu_enter_gfxoff(c);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    return RDNA3_OK;
}

/* GFXOFF Exit Sequence (amdgpu gfx_v11_0_gfxoff_exit):
 * 1. Notify SMU of GFXOFF exit
 * 2. Disable RLC power gating
 * 3. Re-enable RLC clock gating (CGCG)
 * 4. Restart CP/ME/MEC
 */
int rdna3_gfx_exit_gfxoff(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    if (!c->smu_valid) return RDNA3_E_NOTREADY;

    int rc;

    /* 1. Notify SMU to exit GFXOFF */
    rc = rdna3_smu_notify_gfxoff_state(c, 0);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    rc = rdna3_smu_exit_gfxoff(c);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    /* 2. Disable RLC power gating */
    rc = rdna3_rlc_enable_pg(c, gfx, 0);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    rc = rdna3_rlc_gfxoff_handshake(c, gfx, 0);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    /* 3. Re-enable RLC clock gating */
    rc = rdna3_rlc_enable_cgcg(c, gfx, 1);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    /* 4. Restart CP (ME/PFP) */
    rc = rdna3_gfx_start(c, gfx);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    /* 5. Restart MEC (compute) */
    rc = rdna3_gfx_mec_start(c, gfx);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    return RDNA3_OK;
}

/* RLC Power Gating (PG) control */
int rdna3_gfx_rlc_enable_pg(rdna3_core_t* c, rdna3_gfx_t* gfx, uint8_t enable)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    return rdna3_rlc_enable_pg(c, gfx, enable);
}

/* RLC Clock Gating (CGCG) control */
int rdna3_gfx_rlc_enable_cgcg(rdna3_core_t* c, rdna3_gfx_t* gfx, uint8_t enable)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    return rdna3_rlc_enable_cgcg(c, gfx, enable);
}

/* Sleep preparation: quiesce all engines, halt CP/ME/MEC, stop RLC.
 * This helper does not enter GFXOFF/BACO;
 * that requires explicit SMU coordination. */
int rdna3_gfx_prepare_sleep(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;

    int rc;

    /* 1. Wait for CP to be idle */
    rc = gfx_wait_cp_idle(c, gfx, 100);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    /* 2. Halt CP (ME/PFP) */
    rc = halt_cp_gfx(c, gfx);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    /* 3. Halt MEC (compute) */
    rc = halt_mec_rs64(c, gfx);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);

    /* 4. Stop RLC (disable, clear PG/CG) */
    if (gfx->rlc_running) {
        rc = rlc_stop(c, gfx);
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_NONE, rc);
    }

    gfx->gfx_enabled = 0;
    return RDNA3_OK;
}

/* Wake resume: restart RLC, CP, MEC.
 * This retained-state helper does not reload firmware;
 * if firmware was lost (BACO), caller must reload before calling this. */
int rdna3_gfx_resume_wake(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (!gc_has_base1(gfx)) return RDNA3_E_UNSUPP;
    if (!gfx->rlc_loaded || !gfx->pfp_loaded || !gfx->me_loaded || !gfx->mec_loaded)
        return RDNA3_E_NOTREADY;

    int rc;

    /* 1. Start RLC (already loaded) */
    if (!gfx->rlc_running) {
        /* Retained sleep preserves RLC microcode. RS64 slot 0 holds PFP,
         * never an RLC image. A cold boot must reload through PSP instead. */
        uint32_t reg = gc_reg1(gfx, GC_RLC_CNTL);
        uint32_t value = 0;
        rc = gfx_read_reg(c, reg, &value);
        if (!rc && value == UINT32_MAX) rc = RDNA3_E_NODEV;
        if (!rc) rc = gfx_write_reg(c, reg, value | RLC_CNTL_ENABLE_F32);
        if (!rc) rc = gfx_read_reg(c, reg, &value);
        if (!rc && (value == UINT32_MAX || !(value & RLC_CNTL_ENABLE_F32))) rc = RDNA3_E_IO;
        if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RLC, rc);
        gfx->rlc_running = 1;
    }

    /* 2. Restart CP (ME/PFP) */
    rc = rdna3_gfx_start(c, gfx);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, rc);

    /* 3. Restart MEC (compute) */
    rc = rdna3_gfx_mec_start(c, gfx);
    if (rc) return gfx_fail(c, gfx, RDNA3_GFX_STAGE_RING, rc);

    return RDNA3_OK;
}

/* PCIe L1/L2 link power management via SMU */
int rdna3_gfx_pcie_set_l1_l2(rdna3_core_t* c, rdna3_gfx_t* gfx, uint8_t enable)
{
    if (!c) return RDNA3_E_INVAL;
    (void)gfx;
    uint32_t mask = enable ? 0x3u : 0u;  /* L1SS + L2 */
    return rdna3_smu_enable_l1_l2(c, mask);
}

