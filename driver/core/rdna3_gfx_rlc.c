#include "rdna3_gfx_internal.h"

int poll_cp_stat_zero(rdna3_core_t* c, rdna3_gfx_t* gfx)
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

int halt_cp_gfx(rdna3_core_t* c, rdna3_gfx_t* gfx)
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

void rs64_release(rdna3_core_t* c, rdna3_gfx_t* gfx, uint32_t i)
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

int halt_mec_rs64(rdna3_core_t* c, rdna3_gfx_t* gfx)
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

void gfx_csib_release(rdna3_core_t* c, rdna3_gfx_t* gfx)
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

int rlc_stop(rdna3_core_t* c, rdna3_gfx_t* gfx)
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
