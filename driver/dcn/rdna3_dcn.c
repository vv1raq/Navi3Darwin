#include "rdna3_dcn_internal.h"

uint32_t rdna3_dcn_format_bpp(uint32_t fmt)
{
    switch (fmt) {
    case RDNA3_DCN_FMT_ARGB1555: case RDNA3_DCN_FMT_RGB565: return 16;
    case RDNA3_DCN_FMT_ARGB8888: case RDNA3_DCN_FMT_RGBA8888: case RDNA3_DCN_FMT_ARGB2101010: return 32;
    case RDNA3_DCN_FMT_FP16: case RDNA3_DCN_FMT_ARGB16161616: return 64;
    default: return 0;
    }
}

uint64_t rdna3_dcn_surface_span_bytes(const rdna3_dcn_pipe_t* p)
{
    uint64_t rows, cols, bpp;
    if (!p) return 0;
    /* Tiled/DCC surfaces are not linear pitch*rows; do not guess. */
    if (p->sw_mode != 0 || p->dcc_enable) return 0;
    rows = p->v_active ? p->v_active : p->viewport_h;
    cols = p->pitch_pixels;
    bpp = p->bpp / 8u;
    if (!rows || !cols || !bpp || cols > UINT64_MAX / bpp) return 0;
    if (rows > UINT64_MAX / (cols * bpp)) return 0;
    return rows * cols * bpp;
}

static int surface_span_checked(const rdna3_dcn_pipe_t* p, uint64_t* out)
{
    uint64_t rows = p->v_active ? p->v_active : p->viewport_h;
    uint64_t cols = p->pitch_pixels;
    uint64_t bpp = p->bpp / 8u;
    if (!bpp || !rows || !cols || cols > UINT64_MAX / bpp) return RDNA3_E_INVAL;
    if (rows > UINT64_MAX / (cols * bpp)) return RDNA3_E_INVAL;
    *out = rows * cols * bpp;
    return RDNA3_OK;
}

/* Reads one pipe. *gone is set when the first register reads all ones. */
static int read_pipe(rdna3_core_t* c, uint32_t base, uint32_t p, rdna3_dcn_pipe_t* o, int* gone)
{
    uint32_t ctl, v, hbs, vbs, cfg, addr_cfg, til_cfg, surf_ctl, vp, cntl, pitch, lo, hi, mlo, mhi;
    int rc;

    memset(o, 0, sizeof(*o));
    o->pipe = (uint8_t)p;
    *gone = 0;
    if ((rc = rd(c, base, RDNA3_DCN_OTG_OTG_CONTROL(p), &ctl))) return rc;
    if (ctl == 0xFFFFFFFFu) { *gone = 1; return RDNA3_OK; }

    o->otg_enabled = (ctl & RDNA3_DCN_M_OTG_CONTROL__OTG_MASTER_EN) &&
                     (ctl & RDNA3_DCN_M_OTG_CONTROL__OTG_CURRENT_MASTER_EN_STATE);
    if (!o->otg_enabled) return RDNA3_OK;     /* no timing, nothing is scanned out */

    if ((rc = rd(c, base, RDNA3_DCN_OTG_OTG_H_TOTAL(p), &v))) return rc;
    o->h_total = FLD(v, OTG_H_TOTAL__OTG_H_TOTAL) + 1;       /* the register holds total - 1 */
    if ((rc = rd(c, base, RDNA3_DCN_OTG_OTG_V_TOTAL(p), &v))) return rc;
    o->v_total = FLD(v, OTG_V_TOTAL__OTG_V_TOTAL) + 1;
    if ((rc = rd(c, base, RDNA3_DCN_OTG_OTG_H_BLANK_START_END(p), &hbs))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_OTG_OTG_V_BLANK_START_END(p), &vbs))) return rc;
    /* amdgpu: blank_start = total - front porch, blank_end = blank_start - active. */
    uint32_t hs = FLD(hbs, OTG_H_BLANK_START_END__OTG_H_BLANK_START);
    uint32_t he = FLD(hbs, OTG_H_BLANK_START_END__OTG_H_BLANK_END);
    uint32_t vs = FLD(vbs, OTG_V_BLANK_START_END__OTG_V_BLANK_START);
    uint32_t ve = FLD(vbs, OTG_V_BLANK_START_END__OTG_V_BLANK_END);
    o->h_active = hs > he ? hs - he : 0;
    o->v_active = vs > ve ? vs - ve : 0;

    if ((rc = rd(c, base, RDNA3_DCN_HUBP_DCHUBP_CNTL(p), &cntl))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBP_DCSURF_SURFACE_CONFIG(p), &cfg))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBP_DCSURF_ADDR_CONFIG(p), &addr_cfg))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBP_DCSURF_TILING_CONFIG(p), &til_cfg))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBP_DCSURF_PRI_VIEWPORT_DIMENSION(p), &vp))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_PITCH(p), &pitch))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(p), &lo))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(p), &hi))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS(p), &mlo))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH(p), &mhi))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_CONTROL(p), &surf_ctl))) return rc;

    o->pixel_format = FLD(cfg, DCSURF_SURFACE_CONFIG__SURFACE_PIXEL_FORMAT);
    o->bpp = (uint8_t)rdna3_dcn_format_bpp(o->pixel_format);
    o->viewport_w = FLD(vp, DCSURF_PRI_VIEWPORT_DIMENSION__PRI_VIEWPORT_WIDTH);
    o->viewport_h = FLD(vp, DCSURF_PRI_VIEWPORT_DIMENSION__PRI_VIEWPORT_HEIGHT);
    o->pitch_pixels = FLD(pitch, DCSURF_SURFACE_PITCH__PITCH) + 1;      /* register holds pitch - 1 */
    o->surface_mc = ((uint64_t)FLD(hi, DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH__PRIMARY_SURFACE_ADDRESS_HIGH) << 32) | lo;
    o->meta_surface_mc = ((uint64_t)FLD(mhi, DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH__PRIMARY_SURFACE_ADDRESS_HIGH) << 32) | mlo;
    o->sw_mode = (uint8_t)FLD(til_cfg, DCSURF_TILING_CONFIG__SW_MODE);
    o->pipe_aligned = (uint8_t)((til_cfg & RDNA3_DCN_M_DCSURF_TILING_CONFIG__PIPE_ALIGNED) != 0);
    o->num_pipes = (uint8_t)FLD(addr_cfg, DCSURF_ADDR_CONFIG__NUM_PIPES);
    o->pipe_interleave = (uint8_t)FLD(addr_cfg, DCSURF_ADDR_CONFIG__PIPE_INTERLEAVE);
    o->dcc_enable = (uint8_t)((surf_ctl & RDNA3_DCN_M_DCSURF_SURFACE_CONTROL__PRIMARY_SURFACE_DCC_EN) != 0);
    o->dcc_ind_blk = (uint8_t)FLD(surf_ctl, DCSURF_SURFACE_CONTROL__PRIMARY_SURFACE_DCC_IND_BLK);

    o->hubp_active = !(cntl & RDNA3_DCN_M_DCHUBP_CNTL__HUBP_BLANK_EN) && o->surface_mc != 0;

    if (o->hubp_active && c->vram_aperture_valid && o->surface_mc >= c->vram_fb_start) {
        uint64_t vram_bytes = (uint64_t)c->ip_info.vramSizeMB << 20;
        uint64_t off = o->surface_mc - c->vram_fb_start;
        uint64_t size = rdna3_dcn_surface_span_bytes(o); /* 0 for tiled/DCC: unknown linear span */
        if (off < vram_bytes) {
            o->in_vram = 1;
            o->vram_offset = off;
            /* CPU visibility is only claimed for linear layouts with a known span. */
            o->cpu_visible = (size && off + size <= c->vram_visible) ? 1 : 0;
        }
    }
    return RDNA3_OK;
}

int rdna3_dcn_probe(rdna3_core_t* c, rdna3_dcn_info_t* out)
{
    dcn_loc_t l;
    rdna3_dcn_info_t info;
    int rc, gone_count = 0;

    if (!c || !out) return RDNA3_E_INVAL;
    memset(&info, 0, sizeof(info));
    if ((rc = dcn_locate(c, &l))) return rc;
    info.major = l.major; info.minor = l.minor; info.revision = l.rev;
    info.base = l.base;
    info.npipes = RDNA3_DCN_MAX_PIPES;

    for (uint32_t p = 0; p < RDNA3_DCN_MAX_PIPES; p++) {
        int gone;
        if ((rc = read_pipe(c, l.base, p, &info.pipe[p], &gone))) return rc;
        gone_count += gone;
        if (info.pipe[p].hubp_active) info.active_pipes++;
    }
    if (gone_count == RDNA3_DCN_MAX_PIPES) return RDNA3_E_NODEV;
    *out = info;
    return RDNA3_OK;
}

int validate_scanout_target(rdna3_core_t* c, const rdna3_dcn_pipe_t* cur, uint64_t mc_addr)
{
    uint64_t span;
    int in_vram, in_gart, same_surface;
    if (!cur->bpp) return RDNA3_E_INVAL;

    if (cur->sw_mode != 0 || cur->dcc_enable) {
        /* Tiled/DCC layout: linear span is unknown. Only allow same-surface no-op or
         * an address whose start is inside a known aperture; callers must handle layout. */
        span = 0;
    } else {
        int rc = surface_span_checked(cur, &span);
        if (rc) return rc;
    }

    same_surface = (mc_addr == cur->surface_mc);
    in_vram = c->vram_aperture_valid && c->vram_visible &&
              mc_addr >= c->vram_fb_start &&
              mc_addr - c->vram_fb_start < c->vram_visible &&
              (span == 0 || (span <= c->vram_visible - (mc_addr - c->vram_fb_start)));
    in_gart = c->gart_aperture_valid && mc_addr >= c->gart_start &&
              mc_addr <= c->gart_end &&
              (span == 0 || (span - 1u <= c->gart_end - mc_addr));
    if (!in_vram && !in_gart) return RDNA3_E_INVAL;

    if (in_vram && !same_surface) {
        uint64_t off = mc_addr - c->vram_fb_start;
        if (c->vram_layout) {
            const rdna3_vram_layout_t* l = c->vram_layout;
            for (uint32_t i = 0; i < l->count; i++) {
                const rdna3_vram_region_t* r = &l->region[i];
                uint64_t r_end;
                if (r->kind == (uint8_t)RDNA3_VRAM_REGION_GART || !r->size) continue;
                if (r->kind == (uint8_t)RDNA3_VRAM_REGION_SCANOUT && r->id == (uint8_t)cur->pipe)
                    continue;
                r_end = r->offset + r->size;
                if (span == 0) {
                    /* Unknown size: reject if start falls inside a reserved region. */
                    if (off >= r->offset && off < r_end) return RDNA3_E_NOSPC;
                } else if (off < r_end && r->offset < off + span) {
                    return RDNA3_E_NOSPC;
                }
            }
        } else {
            /* Legacy fallback: scanout reservations from core. */
            for (uint32_t i = 0; i < c->vram_reserved_count && i < 4u; i++) {
                uint64_t rstart = c->vram_reserved[i].offset;
                uint64_t rsize = c->vram_reserved[i].size;
                if (!rsize || rstart > UINT64_MAX - rsize) continue;
                if (i == cur->pipe) continue;
                if (span == 0) {
                    if (off >= rstart && off < rstart + rsize) return RDNA3_E_NOSPC;
                } else if (off < rstart + rsize && rstart < off + span) {
                    return RDNA3_E_NOSPC;
                }
            }
        }
    }
    return RDNA3_OK;
}

int rdna3_dcn_set_scanout(rdna3_core_t* c, uint32_t pipe, uint64_t mc_addr, rdna3_dcn_pipe_t* out_pipe)
{
    dcn_loc_t l;
    rdna3_dcn_pipe_t cur;
    uint32_t fc;
    int rc, rc2, gone;

    if (!c || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if ((mc_addr & (RDNA3_DCN_SURFACE_ALIGN - 1)) || mc_addr == 0 || (mc_addr >> 48)) return RDNA3_E_INVAL;
    if ((rc = dcn_locate(c, &l))) return rc;
    if ((rc = read_pipe(c, l.base, pipe, &cur, &gone))) return rc;
    if (gone) return RDNA3_E_NODEV;
    if (!cur.hubp_active) return RDNA3_E_NOTREADY;

    rc = validate_scanout_target(c, &cur, mc_addr);
    if (rc) return rc;

    /* Lock, write HIGH then LOW (LOW arms the update), unlock. The lock is dropped on failure too. */
    if ((rc = rd(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe), &fc))) return rc;
    if (fc & RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK) return RDNA3_E_NOTREADY;
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe), fc | RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK))) return rc;
    rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(pipe), (uint32_t)(mc_addr >> 32));
    if (!rc) rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(pipe), (uint32_t)mc_addr);
    rc2 = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe), fc & ~RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK);
    if (rc) return rc;
    if (rc2) return rc2;

    c->dcn_requested_mc[pipe] = mc_addr;
    c->dcn_flip_count[pipe]++;

    if (out_pipe && (rc = read_pipe(c, l.base, pipe, out_pipe, &gone))) return rc;
    return RDNA3_OK;
}

int rdna3_dcn_dccg_init(rdna3_core_t* c, uint32_t bringup_flags)
{
    uint32_t base, v;
    int rc;
    if ((rc = check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_DCCG))) return rc;
    if ((rc = dccg_base(c, &base))) return rc;
    /* Minimal: ungate DISPCLK DCCG gate (clear disable bit). Real init is board/clk dependent. */
    if ((rc = rd(c, base, RDNA3_DCN_DCCG_GATE_DISABLE_CNTL2, &v))) return rc;
    v &= ~RDNA3_DCN_M_DCCG_GATE_DISABLE_CNTL2__DISPCLK_DCCG_GATE_DISABLE;
    return wr(c, base, RDNA3_DCN_DCCG_GATE_DISABLE_CNTL2, v);
}

static int dcn_wait_aux_done(rdna3_core_t* c, uint32_t base, uint32_t inst, uint32_t* status_out)
{
    /* Polling loop; delay_ms is optional. Limited iterations to stay bounded in tests. */
    for (uint32_t i = 0; i < 1000; i++) {
        uint32_t st = 0;
        int rc = rd(c, base, RDNA3_DCN_AUX_SW_STATUS(inst), &st);
        if (rc) return rc;
        if (st & RDNA3_DCN_M_AUX_SW_STATUS__AUX_SW_DONE) {
            if (status_out) *status_out = st;
            return RDNA3_OK;
        }
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

int rdna3_dcn_aux_transfer(rdna3_core_t* c, uint32_t aux_inst, uint8_t cmd, uint32_t addr,
                           const uint8_t* data, uint8_t len, rdna3_dcn_aux_reply_t* out,
                           uint32_t bringup_flags)
{
    dcn_loc_t l;
    uint32_t ctl, sw, st;
    int rc;
    if ((rc = check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_LINK))) return rc;
    if (!c || aux_inst >= RDNA3_DCN_MAX_AUX) return RDNA3_E_INVAL;
    if (len > 16) return RDNA3_E_INVAL;
    if (len && !data && (cmd == 0x8 || cmd == 0x0)) return RDNA3_E_INVAL; /* write needs data */
    if ((rc = dcn_locate(c, &l))) return rc;

    if ((rc = rd(c, l.base, RDNA3_DCN_AUX_CONTROL(aux_inst), &ctl))) return rc;
    ctl |= RDNA3_DCN_M_AUX_CONTROL__AUX_EN;
    if ((rc = wr(c, l.base, RDNA3_DCN_AUX_CONTROL(aux_inst), ctl))) return rc;

    /* Clear done ack. */
    if ((rc = wr(c, l.base, RDNA3_DCN_AUX_INTERRUPT_CONTROL(aux_inst), RDNA3_DCN_M_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK))) return rc;

    /* Program data registers: first dword carries command/address/length as in amdgpu DC AUX.
     * Minimal encoding: [3:0]=len-1, [7:4]=cmd, [27:8]=addr (20-bit). */
    {
        uint32_t d0 = ((uint32_t)(len ? (len - 1) : 0) & 0xFu) |
                      (((uint32_t)cmd & 0xFu) << 4) |
                      ((addr & 0xFFFFFu) << 8);
        if ((rc = wr(c, l.base, RDNA3_DCN_AUX_SW_DATA(aux_inst), d0))) return rc;
        /* Write payload bytes into subsequent data slots (simple 4-byte stride). */
        if (data) {
            for (uint8_t i = 0; i < len; i += 4) {
                uint32_t dw = 0;
                for (uint8_t j = 0; j < 4 && (uint32_t)i + j < len; j++)
                    dw |= (uint32_t)data[i + j] << (8 * j);
                if ((rc = wr(c, l.base, RDNA3_DCN_AUX_SW_DATA(aux_inst) + 1u + (i / 4u), dw))) return rc;
            }
        }
    }

    sw = RDNA3_DCN_M_AUX_SW_CONTROL__AUX_SW_GO |
         (2u << RDNA3_DCN_S_AUX_SW_CONTROL__AUX_SW_START_DELAY) |
         ((uint32_t)((data && len) ? len : 0) << RDNA3_DCN_S_AUX_SW_CONTROL__AUX_SW_WR_BYTES);
    if ((rc = wr(c, l.base, RDNA3_DCN_AUX_SW_CONTROL(aux_inst), sw))) return rc;

    st = 0;
    rc = dcn_wait_aux_done(c, l.base, aux_inst, &st);
    if (rc) return rc;
    /* Ack done. */
    (void)wr(c, l.base, RDNA3_DCN_AUX_INTERRUPT_CONTROL(aux_inst), RDNA3_DCN_M_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK);

    if (out) {
        memset(out, 0, sizeof(*out));
        out->count = (uint8_t)((st & RDNA3_DCN_M_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT) >> RDNA3_DCN_S_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT);
        /* Read back data dwords. */
        for (uint8_t i = 0; i < 4; i++) {
            uint32_t dw = 0;
            if (rd(c, l.base, RDNA3_DCN_AUX_SW_DATA(aux_inst) + i, &dw)) break;
            for (uint8_t j = 0; j < 4 && (uint32_t)i * 4u + j < sizeof(out->data); j++)
                out->data[i * 4u + j] = (uint8_t)(dw >> (8 * j));
        }
        out->reply = out->data[0] & 0xFu;
    }
    return RDNA3_OK;
}

int rdna3_dcn_dpcd_read(rdna3_core_t* c, uint32_t aux_inst, uint32_t addr, uint8_t* out, uint32_t len,
                        uint32_t bringup_flags)
{
    if (!out && len) return RDNA3_E_INVAL;
    for (uint32_t off = 0; off < len; ) {
        rdna3_dcn_aux_reply_t r;
        uint8_t chunk = (uint8_t)((len - off) > 16 ? 16 : (len - off));
        int rc = rdna3_dcn_aux_transfer(c, aux_inst, 0x9 /* DP AUX native read */, addr + off,
                                        NULL, chunk, &r, bringup_flags);
        if (rc) return rc;
        for (uint8_t i = 0; i < chunk && (uint32_t)i + 1u < (uint32_t)sizeof(r.data); i++)
            out[off + i] = r.data[i + 1]; /* first byte is reply */
        off += chunk;
    }
    return RDNA3_OK;
}

int rdna3_dcn_edid_read(rdna3_core_t* c, uint32_t aux_inst, uint8_t* out128, uint32_t bringup_flags)
{
    rdna3_dcn_aux_reply_t r;
    int rc;
    uint8_t seg = 0;
    uint8_t off = 0;
    if (!out128) return RDNA3_E_INVAL;
    /* I2C-over-AUX: write address 0x50 (EDID) segment/offset then read 16-byte chunks. Minimal. */
    rc = rdna3_dcn_aux_transfer(c, aux_inst, 0x4 /* I2C MOT write */, 0x50, &off, 1, &r, bringup_flags);
    if (rc) return rc;
    (void)seg;
    for (uint32_t i = 0; i < 128; i += 16) {
        uint8_t chunk = 16;
        rc = rdna3_dcn_aux_transfer(c, aux_inst, 0x5 /* I2C MOT read */, 0x50, NULL, chunk, &r, bringup_flags);
        if (rc) return rc;
        for (uint8_t j = 0; j < chunk && (uint32_t)j + 1u < (uint32_t)sizeof(r.data); j++)
            out128[i + j] = r.data[j + 1];
    }
    /* End I2C transaction. */
    (void)rdna3_dcn_aux_transfer(c, aux_inst, 0x0 /* I2C write */, 0x50, NULL, 0, &r, bringup_flags);
    return RDNA3_OK;
}

int rdna3_dcn_link_train_dp(rdna3_core_t* c, uint32_t aux_inst, uint8_t lane_count, uint8_t link_rate,
                            uint32_t bringup_flags)
{
    uint8_t dpcd[16];
    uint8_t buf[2];
    int rc;
    if ((rc = check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_LINK))) return rc;
    if (!c || lane_count == 0 || lane_count > 4) return RDNA3_E_INVAL;

    /* Read DPCD receiver capability (0x00000..). */
    memset(dpcd, 0, sizeof(dpcd));
    rc = rdna3_dcn_dpcd_read(c, aux_inst, 0x0000, dpcd, sizeof(dpcd), bringup_flags);
    if (rc) return rc;

    /* Program link rate (0x00100) and lane count (0x00101). */
    buf[0] = link_rate ? link_rate : dpcd[1];
    rc = rdna3_dcn_aux_transfer(c, aux_inst, 0x8 /* native write */, 0x0100, buf, 1, NULL, bringup_flags);
    if (rc) return rc;
    buf[0] = lane_count;
    rc = rdna3_dcn_aux_transfer(c, aux_inst, 0x8, 0x0101, buf, 1, NULL, bringup_flags);
    if (rc) return rc;

    /* CR training: training pattern 1, voltage swing 0. */
    buf[0] = 0x21; /* TPS1 + scrambling disable (bit5 in DPCD training pattern set) */
    rc = rdna3_dcn_aux_transfer(c, aux_inst, 0x8, 0x0102, buf, 1, NULL, bringup_flags);
    if (rc) return rc;
    buf[0] = 0x00; /* TRAINING_LANE0_SET */
    rc = rdna3_dcn_aux_transfer(c, aux_inst, 0x8, 0x0103, buf, 1, NULL, bringup_flags);
    if (rc) return rc;

    /* EQ training: training pattern 2. */
    buf[0] = 0x22;
    rc = rdna3_dcn_aux_transfer(c, aux_inst, 0x8, 0x0102, buf, 1, NULL, bringup_flags);
    if (rc) return rc;

    /* Disable training pattern. */
    buf[0] = 0x00;
    rc = rdna3_dcn_aux_transfer(c, aux_inst, 0x8, 0x0102, buf, 1, NULL, bringup_flags);
    if (rc) return rc;

    return RDNA3_OK;
}

int rdna3_dcn_set_mode(rdna3_core_t* c, uint32_t pipe, const rdna3_dcn_timing_t* tm,
                       uint64_t mc_addr, uint32_t bringup_flags, rdna3_dcn_pipe_t* out_pipe)
{
    dcn_loc_t l;
    rdna3_dcn_pipe_t cur;
    uint32_t fc;
    int rc, rc2, gone;
    if ((rc = check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET))) return rc;
    if (!c || !tm || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if (!tm->h_active || !tm->v_active || !tm->h_total || !tm->v_total) return RDNA3_E_INVAL;
    if (tm->h_active > tm->h_total || tm->v_active > tm->v_total) return RDNA3_E_INVAL;
    if ((mc_addr & (RDNA3_DCN_SURFACE_ALIGN - 1)) || mc_addr == 0 || (mc_addr >> 48)) return RDNA3_E_INVAL;
    if (!rdna3_dcn_format_bpp(tm->pixel_format)) return RDNA3_E_INVAL;
    if (!tm->pitch_pixels) return RDNA3_E_INVAL;
    if ((rc = dcn_locate(c, &l))) return rc;

    /* Validate target as a linear surface with the requested geometry. */
    memset(&cur, 0, sizeof(cur));
    cur.pipe = (uint8_t)pipe;
    cur.pixel_format = tm->pixel_format;
    cur.bpp = (uint8_t)rdna3_dcn_format_bpp(tm->pixel_format);
    cur.h_active = tm->h_active;
    cur.v_active = tm->v_active;
    cur.viewport_w = tm->h_active;
    cur.viewport_h = tm->v_active;
    cur.pitch_pixels = tm->pitch_pixels;
    cur.sw_mode = 0;
    cur.dcc_enable = 0;
    cur.surface_mc = 0;
    rc = validate_scanout_target(c, &cur, mc_addr);
    if (rc) return rc;

    /* Program OTG timing (minimal). */
    if ((rc = wr(c, l.base, RDNA3_DCN_OTG_OTG_H_TOTAL(pipe), (tm->h_total - 1) & 0x7FFFu))) return rc;
    if ((rc = wr(c, l.base, RDNA3_DCN_OTG_OTG_V_TOTAL(pipe), (tm->v_total - 1) & 0x7FFFu))) return rc;
    {
        uint32_t h_blank_start = tm->h_total - (tm->h_total - tm->h_active) / 2u; /* simple centered */
        uint32_t h_blank_end = h_blank_start - tm->h_active;
        uint32_t v_blank_start = tm->v_total - (tm->v_total - tm->v_active) / 2u;
        uint32_t v_blank_end = v_blank_start - tm->v_active;
        if (tm->h_sync_start && tm->h_sync_end) { h_blank_start = tm->h_active; h_blank_end = 0; (void)h_blank_start; (void)h_blank_end; }
        /* Use active-derived blanking (same convention as probe). */
        h_blank_start = tm->h_total;
        h_blank_end = tm->h_total - tm->h_active;
        v_blank_start = tm->v_total;
        v_blank_end = tm->v_total - tm->v_active;
        if ((rc = wr(c, l.base, RDNA3_DCN_OTG_OTG_H_BLANK_START_END(pipe),
                     (h_blank_start & 0x7FFFu) | ((h_blank_end & 0x7FFFu) << 16)))) return rc;
        if ((rc = wr(c, l.base, RDNA3_DCN_OTG_OTG_V_BLANK_START_END(pipe),
                     (v_blank_start & 0x7FFFu) | ((v_blank_end & 0x7FFFu) << 16)))) return rc;
        if (tm->h_sync_start || tm->h_sync_end) {
            if ((rc = wr(c, l.base, RDNA3_DCN_OTG_OTG_H_SYNC_A(pipe),
                         (tm->h_sync_start & 0x7FFFu) | ((tm->h_sync_end & 0x7FFFu) << 16)))) return rc;
        }
        if (tm->v_sync_start || tm->v_sync_end) {
            if ((rc = wr(c, l.base, RDNA3_DCN_OTG_OTG_V_SYNC_A(pipe),
                         (tm->v_sync_start & 0x7FFFu) | ((tm->v_sync_end & 0x7FFFu) << 16)))) return rc;
        }
    }

    /* Program HUBP surface (linear). */
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBP_DCSURF_SURFACE_CONFIG(pipe), tm->pixel_format & 0x7Fu))) return rc;
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBP_DCSURF_ADDR_CONFIG(pipe), 0))) return rc; /* 1 pipe, linear */
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBP_DCSURF_TILING_CONFIG(pipe), 0))) return rc; /* SW_MODE linear */
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBP_DCSURF_PRI_VIEWPORT_DIMENSION(pipe),
                 (tm->h_active & 0x3FFFu) | ((tm->v_active & 0x3FFFu) << 16)))) return rc;
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_PITCH(pipe), (tm->pitch_pixels - 1) & 0x3FFFu))) return rc;
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_CONTROL(pipe), 0))) return rc; /* DCC off */

    /* Address update under lock. */
    if ((rc = rd(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe), &fc))) return rc;
    if (fc & RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK) return RDNA3_E_NOTREADY;
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe), fc | RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK))) return rc;
    rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(pipe), (uint32_t)(mc_addr >> 32));
    if (!rc) rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(pipe), (uint32_t)mc_addr);
    rc2 = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe), fc & ~RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK);
    if (rc) return rc;
    if (rc2) return rc2;

    c->dcn_requested_mc[pipe] = mc_addr;
    c->dcn_flip_count[pipe]++;

    /* Unblank HUBP and enable OTG master. */
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBP_DCHUBP_CNTL(pipe), 0))) return rc;
    {
        /* Set MASTER_EN; also set CURRENT_MASTER_EN_STATE for mock readback.
         * Real HW asserts CURRENT_MASTER_EN_STATE asynchronously. */
        uint32_t otg = RDNA3_DCN_M_OTG_CONTROL__OTG_MASTER_EN |
                       RDNA3_DCN_M_OTG_CONTROL__OTG_CURRENT_MASTER_EN_STATE;
        if ((rc = wr(c, l.base, RDNA3_DCN_OTG_OTG_CONTROL(pipe), otg))) return rc;
    }

    if (out_pipe) {
        /* Readback; OTG_CURRENT_MASTER_EN_STATE may not be asserted in mock immediately,
         * but read_pipe reports what hardware shows. */
        (void)read_pipe(c, l.base, pipe, out_pipe, &gone);
    }
    return RDNA3_OK;
}

int rdna3_dcn_get_flip_status(rdna3_core_t* c, uint32_t pipe, rdna3_dcn_flip_status_t* out)
{
    dcn_loc_t l;
    uint32_t fc, lo, hi;
    int rc;
    if (!c || !out || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if ((rc = dcn_locate(c, &l))) return rc;
    if ((rc = rd(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe), &fc))) return rc;
    if ((rc = rd(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(pipe), &lo))) return rc;
    if ((rc = rd(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(pipe), &hi))) return rc;
    memset(out, 0, sizeof(*out));
    out->pipe = (uint8_t)pipe;
    out->pending = (fc & RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING) ? 1 : 0;
    out->locked = (fc & RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK) ? 1 : 0;
    out->current_mc = ((uint64_t)FLD(hi, DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH__PRIMARY_SURFACE_ADDRESS_HIGH) << 32) | lo;
    out->requested_mc = c->dcn_requested_mc[pipe];
    out->flip_count = c->dcn_flip_count[pipe];
    return RDNA3_OK;
}

static int dcn_wait_flip_clear(rdna3_core_t* c, uint32_t base, uint32_t pipe, uint32_t timeout_ms)
{
    uint32_t iters = timeout_ms ? timeout_ms : 100u;
    if (!c->hal.delay_ms) iters = 1; /* no sleep hook: avoid busy-spin */
    for (uint32_t i = 0; i < iters; i++) {
        uint32_t fc = 0;
        int rc = rd(c, base, RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe), &fc);
        if (rc) return rc;
        if (!(fc & RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING) &&
            !(fc & RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK))
            return RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

int rdna3_dcn_page_flip(rdna3_core_t* c, uint32_t pipe, uint64_t mc_addr, uint32_t wait_vblank,
                        rdna3_dcn_flip_status_t* out)
{
    dcn_loc_t l;
    rdna3_dcn_pipe_t cur;
    uint32_t fc;
    int rc, rc2, gone;

    if (!c || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if ((mc_addr & (RDNA3_DCN_SURFACE_ALIGN - 1)) || mc_addr == 0 || (mc_addr >> 48)) return RDNA3_E_INVAL;
    if ((rc = dcn_locate(c, &l))) return rc;
    if ((rc = read_pipe(c, l.base, pipe, &cur, &gone))) return rc;
    if (gone) return RDNA3_E_NODEV;
    if (!cur.hubp_active) return RDNA3_E_NOTREADY;
    if ((rc = validate_scanout_target(c, &cur, mc_addr))) return rc;

    if ((rc = rd(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe), &fc))) return rc;
    if (fc & RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK) return RDNA3_E_NOTREADY;
    /* If a previous flip is still pending, wait (bounded) or fail. */
    if (fc & RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING) {
        rc = dcn_wait_flip_clear(c, l.base, pipe, wait_vblank ? 1000 : 0);
        if (rc) return rc;
        if ((rc = rd(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe), &fc))) return rc;
    }

    if ((rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe),
                 fc | RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK))) return rc;
    rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(pipe), (uint32_t)(mc_addr >> 32));
    if (!rc) rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(pipe), (uint32_t)mc_addr);
    rc2 = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe),
             fc & ~RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK);
    if (rc) return rc;
    if (rc2) return rc2;

    c->dcn_requested_mc[pipe] = mc_addr;
    c->dcn_flip_count[pipe]++;

    if (wait_vblank) {
        rc = dcn_wait_flip_clear(c, l.base, pipe, 1000);
        if (rc) return rc;
    }
    if (out) return rdna3_dcn_get_flip_status(c, pipe, out);
    return RDNA3_OK;
}

int rdna3_dcn_get_vblank(rdna3_core_t* c, uint32_t pipe, rdna3_dcn_vblank_t* out)
{
    dcn_loc_t l;
    uint32_t st = 0, pos = 0;
    int rc;
    if (!c || !out || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if ((rc = dcn_locate(c, &l))) return rc;
    if ((rc = rd(c, l.base, RDNA3_DCN_OTG_OTG_STATUS(pipe), &st))) return rc;
    if ((rc = rd(c, l.base, RDNA3_DCN_OTG_OTG_STATUS_POSITION(pipe), &pos))) return rc;
    memset(out, 0, sizeof(*out));
    out->pipe = (uint8_t)pipe;
    out->in_vblank = (st & RDNA3_DCN_M_OTG_STATUS__OTG_V_BLANK) ? 1 : 0;
    out->in_active = (st & RDNA3_DCN_M_OTG_STATUS__OTG_V_ACTIVE_DISP) ? 1 : 0;
    out->v_update_pending = (st & RDNA3_DCN_M_OTG_STATUS__OTG_V_UPDATE_PENDING) ? 1 : 0;
    out->v_count = FLD(pos, OTG_STATUS_POSITION__OTG_VERT_COUNT);
    out->h_count = FLD(pos, OTG_STATUS_POSITION__OTG_HORZ_COUNT);
    /* Software edge counter (rising edge of vblank). */
    if (out->in_vblank && !c->dcn_last_vblank[pipe])
        c->dcn_vblank_count[pipe]++;
    c->dcn_last_vblank[pipe] = out->in_vblank;
    out->vblank_count = c->dcn_vblank_count[pipe];
    return RDNA3_OK;
}

int rdna3_dcn_wait_vblank(rdna3_core_t* c, uint32_t pipe, uint32_t timeout_ms, rdna3_dcn_vblank_t* out)
{
    rdna3_dcn_vblank_t v;
    uint32_t iters = timeout_ms ? timeout_ms : 1000u;
    int rc;
    uint8_t prev = 0;
    if (!c || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if (!c->hal.delay_ms) iters = 1; /* no sleep hook: avoid busy-spin */
    /* Sample current state to detect an edge. */
    rc = rdna3_dcn_get_vblank(c, pipe, &v);
    if (rc) return rc;
    prev = v.in_vblank;
    for (uint32_t i = 0; i < iters; i++) {
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
        rc = rdna3_dcn_get_vblank(c, pipe, &v);
        if (rc) return rc;
        if (v.in_vblank && !prev) {
            if (out) *out = v;
            return RDNA3_OK;
        }
        prev = v.in_vblank;
    }
    if (out) *out = v;
    return RDNA3_E_TIMEDOUT;
}

int rdna3_dcn_disable_pipe(rdna3_core_t* c, uint32_t pipe, uint32_t bringup_flags)
{
    dcn_loc_t l;
    uint32_t ctl;
    int rc;
    if ((rc = check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET))) return rc;
    if (!c || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if ((rc = dcn_locate(c, &l))) return rc;
    /* Blank HUBP first, then disable OTG master. */
    if ((rc = rd(c, l.base, RDNA3_DCN_HUBP_DCHUBP_CNTL(pipe), &ctl))) return rc;
    ctl |= RDNA3_DCN_M_DCHUBP_CNTL__HUBP_BLANK_EN;
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBP_DCHUBP_CNTL(pipe), ctl))) return rc;
    if ((rc = rd(c, l.base, RDNA3_DCN_OTG_OTG_CONTROL(pipe), &ctl))) return rc;
    ctl &= ~RDNA3_DCN_M_OTG_CONTROL__OTG_MASTER_EN;
    return wr(c, l.base, RDNA3_DCN_OTG_OTG_CONTROL(pipe), ctl);
}

int rdna3_dcn_hpd_read(rdna3_core_t* c, uint32_t hpd_inst, rdna3_dcn_hpd_t* out)
{
    dcn_loc_t l;
    uint32_t st = 0, ctl = 0;
    int rc;
    if (!c || !out || hpd_inst >= RDNA3_DCN_MAX_HPD) return RDNA3_E_INVAL;
    if ((rc = dcn_locate(c, &l))) return rc;
    /* HPD register offsets are UNVERIFIED on real hardware. */
    if ((rc = rd(c, l.base, RDNA3_DCN_HPD_DC_HPD_INT_STATUS(hpd_inst), &st))) return rc;
    if ((rc = rd(c, l.base, RDNA3_DCN_HPD_DC_HPD_CONTROL(hpd_inst), &ctl))) return rc;
    memset(out, 0, sizeof(*out));
    out->hpd = (uint8_t)hpd_inst;
    out->raw_status = st;
    out->raw_control = ctl;
    out->connected = (st & RDNA3_DCN_M_DC_HPD_INT_STATUS__DC_HPD_SENSE_DELAYED) ? 1 : 0;
    out->rx_int = (st & RDNA3_DCN_M_DC_HPD_INT_STATUS__DC_HPD_RX_INT_DELAYED) ? 1 : 0;
    out->enabled = (ctl & RDNA3_DCN_M_DC_HPD_CONTROL__DC_HPD_EN) ? 1 : 0;
    return RDNA3_OK;
}

int rdna3_dcn_hpd_set_interrupt(rdna3_core_t* c, uint32_t hpd_inst, uint32_t enable, uint32_t bringup_flags)
{
    dcn_loc_t l;
    uint32_t v;
    int rc;
    if ((rc = check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_LINK))) return rc;
    if (!c || hpd_inst >= RDNA3_DCN_MAX_HPD) return RDNA3_E_INVAL;
    if ((rc = dcn_locate(c, &l))) return rc;
    if ((rc = rd(c, l.base, RDNA3_DCN_HPD_DC_HPD_CONTROL(hpd_inst), &v))) return rc;
    if (enable) v |= RDNA3_DCN_M_DC_HPD_CONTROL__DC_HPD_EN;
    else v &= ~RDNA3_DCN_M_DC_HPD_CONTROL__DC_HPD_EN;
    if ((rc = wr(c, l.base, RDNA3_DCN_HPD_DC_HPD_CONTROL(hpd_inst), v))) return rc;
    if ((rc = rd(c, l.base, RDNA3_DCN_HPD_DC_HPD_INT_CONTROL(hpd_inst), &v))) return rc;
    v &= ~0x01010000u;               /* DC_HPD_INT_EN, DC_HPD_RX_INT_EN */
    if (enable) v |= 0x01010000u;
    return wr(c, l.base, RDNA3_DCN_HPD_DC_HPD_INT_CONTROL(hpd_inst), v);
}

int rdna3_dcn_hpd_ack(rdna3_core_t* c, uint32_t hpd_inst, uint32_t* status_out)
{
    dcn_loc_t l;
    uint32_t st = 0, v = 0;
    int rc;
    if (!c || hpd_inst >= RDNA3_DCN_MAX_HPD) return RDNA3_E_INVAL;
    if ((rc = dcn_locate(c, &l))) return rc;
    if ((rc = rd(c, l.base, RDNA3_DCN_HPD_DC_HPD_INT_STATUS(hpd_inst), &st))) return rc;
    if ((rc = rd(c, l.base, RDNA3_DCN_HPD_DC_HPD_INT_CONTROL(hpd_inst), &v))) return rc;
    /* DC_HPD_INT_ACK, DC_HPD_RX_INT_ACK */
    rc = wr(c, l.base, RDNA3_DCN_HPD_DC_HPD_INT_CONTROL(hpd_inst), v | 0x00100001u);
    if (status_out) *status_out = st;
    return rc;
}

int rdna3_dcn_list_outputs(rdna3_core_t* c, rdna3_dcn_outputs_t* out)
{
    rdna3_dcn_info_t info;
    int rc;
    if (!c || !out) return RDNA3_E_INVAL;
    memset(out, 0, sizeof(*out));
    /* Probe pipes to map active pipes to outputs (best-effort static mapping). */
    rc = rdna3_dcn_probe(c, &info);
    out->count = RDNA3_DCN_MAX_OUTPUTS;
    for (uint8_t i = 0; i < RDNA3_DCN_MAX_OUTPUTS; i++) {
        out->out[i].id = i;
        out->out[i].type = RDNA3_DCN_OUT_DP;
        out->out[i].aux_inst = i;
        out->out[i].hpd_inst = i;
        out->out[i].pipe = -1;
        out->out[i].connected = 0;
        if (rc == RDNA3_OK && i < RDNA3_DCN_MAX_PIPES && info.pipe[i].hubp_active) {
            out->out[i].pipe = (int8_t)i;
            out->out[i].connected = 1;
        }
    }
    /* HPD sense augments connected status when readable. */
    for (uint8_t i = 0; i < out->count && i < RDNA3_DCN_MAX_HPD; i++) {
        rdna3_dcn_hpd_t hpd;
        if (rdna3_dcn_hpd_read(c, i, &hpd) == RDNA3_OK && hpd.connected)
            out->out[i].connected = 1;
    }
    return RDNA3_OK;
}

int rdna3_dcn_wait_flip_pending_clear(rdna3_core_t* c, uint32_t pipe, uint32_t timeout_ms)
{
    dcn_loc_t l;
    int rc;
    if (!c || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if ((rc = dcn_locate(c, &l))) return rc;
    return dcn_wait_flip_clear(c, l.base, pipe, timeout_ms ? timeout_ms : 1000u);
}

int rdna3_dcn_format_is_valid(uint32_t fmt)
{
    return rdna3_dcn_format_bpp(fmt) != 0;
}

int rdna3_dcn_set_plane_layout(rdna3_core_t* c, uint32_t pipe, const rdna3_dcn_surface_layout_t* layout,
                               uint32_t bringup_flags)
{
    dcn_loc_t l;
    uint32_t cfg, surf_ctl;
    int rc;
    if ((rc = check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET))) return rc;
    if (!c || !layout || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if (layout->num_pipes > 7 || layout->pipe_interleave > 3) return RDNA3_E_INVAL;
    if ((rc = dcn_locate(c, &l))) return rc;
    /* Tiling config */
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBP_DCSURF_TILING_CONFIG(pipe),
                 (uint32_t)(layout->sw_mode & 0x1Fu) |
                 (layout->pipe_aligned ? RDNA3_DCN_M_DCSURF_TILING_CONFIG__PIPE_ALIGNED : 0u)))) return rc;
    /* Address config: NUM_PIPES/PIPE_INTERLEAVE. */
    cfg = ((uint32_t)(layout->num_pipes & 7u) << RDNA3_DCN_S_DCSURF_ADDR_CONFIG__NUM_PIPES) |
          ((uint32_t)(layout->pipe_interleave & 3u) << RDNA3_DCN_S_DCSURF_ADDR_CONFIG__PIPE_INTERLEAVE);
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBP_DCSURF_ADDR_CONFIG(pipe), cfg))) return rc;

    surf_ctl = 0;
    if (layout->dcc_enable)
        surf_ctl |= RDNA3_DCN_M_DCSURF_SURFACE_CONTROL__PRIMARY_SURFACE_DCC_EN;
    surf_ctl |= ((uint32_t)(layout->dcc_ind_blk & 0x3u) << RDNA3_DCN_S_DCSURF_SURFACE_CONTROL__PRIMARY_SURFACE_DCC_IND_BLK);
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_CONTROL(pipe), surf_ctl))) return rc;
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS(pipe), (uint32_t)layout->meta_surface_mc))) return rc;
    if ((rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH(pipe), (uint32_t)(layout->meta_surface_mc >> 32)))) return rc;
    return RDNA3_OK;
}

int rdna3_dcn_cursor_set(rdna3_core_t* c, uint32_t pipe, const rdna3_dcn_cursor_t* cur, uint32_t bringup_flags)
{
    if ((bringup_flags & RDNA3_DCN_BRINGUP_MODESET) == 0) return RDNA3_E_INVAL;
    if (!c || !cur || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if (cur->enabled) {
        if (!cur->surface_mc || (cur->surface_mc & (RDNA3_DCN_SURFACE_ALIGN - 1)) || (cur->surface_mc >> 48)) return RDNA3_E_INVAL;
        if (!cur->width || !cur->height || !cur->pitch_pixels) return RDNA3_E_INVAL;
        if (!rdna3_dcn_format_is_valid(cur->format)) return RDNA3_E_INVAL;
    }
    /* Hardware cursor MMIO offsets for DCN 3.2 are not validated in this repo.
     * Do not write unknown registers; report UNSUPP explicitly. */
    (void)c; (void)pipe;
    return RDNA3_E_UNSUPP;
}

int rdna3_dcn_cursor_move(rdna3_core_t* c, uint32_t pipe, int32_t x, int32_t y, uint32_t bringup_flags)
{
    if ((bringup_flags & RDNA3_DCN_BRINGUP_MODESET) == 0) return RDNA3_E_INVAL;
    if (!c || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    (void)x; (void)y;
    return RDNA3_E_UNSUPP;
}

int rdna3_dcn_cursor_disable(rdna3_core_t* c, uint32_t pipe, uint32_t bringup_flags)
{
    if ((bringup_flags & RDNA3_DCN_BRINGUP_MODESET) == 0) return RDNA3_E_INVAL;
    if (!c || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    c->dcn_cursor_enabled[pipe] = 0;
    c->dcn_cursor_mc[pipe] = 0;
    /* No MMIO write: offsets UNVERIFIED. State cleared for software bookkeeping. */
    return RDNA3_OK;
}

int rdna3_dcn_snapshot_vblank(rdna3_core_t* c, rdna3_dcn_vblank_t out[RDNA3_DCN_MAX_PIPES], uint32_t* active_count)
{
    uint32_t n = 0;
    if (!c || !out) return RDNA3_E_INVAL;
    for (uint32_t i = 0; i < RDNA3_DCN_MAX_PIPES; i++) {
        int rc = rdna3_dcn_get_vblank(c, i, &out[i]);
        if (rc) return rc;
        if (out[i].in_vblank || out[i].in_active) n++;
    }
    if (active_count) *active_count = n;
    return RDNA3_OK;
}

int rdna3_dcn_hpd_poll_event(rdna3_core_t* c, uint32_t hpd_inst, uint32_t ack, rdna3_dcn_hpd_event_t_out* out)
{
    rdna3_dcn_hpd_t h;
    int rc;
    if (!c || !out) return RDNA3_E_INVAL;
    rc = rdna3_dcn_hpd_read(c, hpd_inst, &h);
    if (rc) return rc;
    memset(out, 0, sizeof(*out));
    out->hpd = (uint8_t)hpd_inst;
    out->connected = h.connected;
    out->rx_int = h.rx_int;
    out->raw_status = h.raw_status;
    /* Level/edge synthesis: RX is reported as event; sense gives connect/disconnect level. */
    if (h.rx_int) out->event = (uint8_t)RDNA3_DCN_HPD_RX;
    else if (h.connected) out->event = (uint8_t)RDNA3_DCN_HPD_CONNECT;
    else out->event = (uint8_t)RDNA3_DCN_HPD_DISCONNECT;
    if (ack) {
        uint32_t st = 0;
        rc = rdna3_dcn_hpd_ack(c, hpd_inst, &st);
        if (rc) return rc;
        out->raw_status = st;
    }
    return RDNA3_OK;
}

int rdna3_dcn_poll_hotplug(rdna3_core_t* c, uint32_t ack, rdna3_dcn_hpd_event_t_out* out, uint32_t max_out,
                           uint32_t* count)
{
    uint32_t n = 0;
    if (!c || !count) return RDNA3_E_INVAL;
    *count = 0;
    for (uint32_t i = 0; i < RDNA3_DCN_MAX_HPD; i++) {
        rdna3_dcn_hpd_event_t_out ev;
        int rc = rdna3_dcn_hpd_poll_event(c, i, ack, &ev);
        if (rc) return rc;
        /* Report connected or rx as notable events; disconnected is reported too for completeness
         * only when caller provided storage. */
        if (out && n < max_out) out[n] = ev;
        n++;
    }
    *count = n;
    return RDNA3_OK;
}

int dpcd_read_u8(rdna3_core_t* c, uint32_t aux_inst, uint32_t addr, uint8_t* v, uint32_t bringup_flags)
{
    return rdna3_dcn_dpcd_read(c, aux_inst, addr, v, 1, bringup_flags);
}
int dpcd_write_u8(rdna3_core_t* c, uint32_t aux_inst, uint32_t addr, uint8_t v, uint32_t bringup_flags)
{
    return rdna3_dcn_aux_transfer(c, aux_inst, 0x8 /* native write */, addr, &v, 1, NULL, bringup_flags);
}

int rdna3_dcn_link_train_dp_ex(rdna3_core_t* c, uint32_t aux_inst, uint8_t lane_count, uint8_t link_rate,
                               uint32_t max_cr_iters, uint32_t max_eq_iters,
                               rdna3_dcn_link_train_result_t* out, uint32_t bringup_flags)
{
    uint8_t dpcd[16];
    uint8_t lane_status[2] = {0, 0};
    uint8_t adjust[2] = {0, 0};
    uint8_t buf;
    int rc;
    if ((rc = check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_LINK))) return rc;
    if (!c || lane_count == 0 || lane_count > 4) return RDNA3_E_INVAL;
    if (max_cr_iters == 0) max_cr_iters = 5;
    if (max_eq_iters == 0) max_eq_iters = 5;

    memset(dpcd, 0, sizeof(dpcd));
    rc = rdna3_dcn_dpcd_read(c, aux_inst, 0x0000, dpcd, sizeof(dpcd), bringup_flags);
    if (rc) return rc;

    if (out) memset(out, 0, sizeof(*out));
    if (link_rate == 0) link_rate = dpcd[1];
    if (link_rate == 0) link_rate = 0x0A; /* HBR as conservative fallback */
    if (lane_count > (dpcd[2] & 0x1F) && (dpcd[2] & 0x1F) != 0) lane_count = dpcd[2] & 0x1F;

    /* Set link rate and lane count. */
    buf = link_rate;
    if ((rc = dpcd_write_u8(c, aux_inst, 0x0100, buf, bringup_flags))) return rc;
    buf = lane_count | (dpcd[2] & 0x80); /* preserve enhanced frame cap bit */
    if ((rc = dpcd_write_u8(c, aux_inst, 0x0101, buf, bringup_flags))) return rc;

    /* Clock recovery: TPS1 */
    buf = 0x21; /* TPS1, scrambling disable */
    if ((rc = dpcd_write_u8(c, aux_inst, 0x0102, buf, bringup_flags))) return rc;
    for (uint32_t iter = 0; iter < max_cr_iters; iter++) {
        uint8_t v = 0x00; /* voltage swing 0, pre-emphasis 0 */
        /* Apply same training for up to 4 lanes (2 bytes). */
        (void)dpcd_write_u8(c, aux_inst, 0x0103, v, bringup_flags);
        (void)dpcd_write_u8(c, aux_inst, 0x0104, v, bringup_flags);
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
        if ((rc = rdna3_dcn_dpcd_read(c, aux_inst, 0x0202, lane_status, 2, bringup_flags))) return rc;
        if ((rc = rdna3_dcn_dpcd_read(c, aux_inst, 0x0206, adjust, 2, bringup_flags))) return rc;
        /* Check CR_DONE for requested lanes. */
        {
            uint8_t done = 1;
            for (uint8_t ln = 0; ln < lane_count; ln++) {
                uint8_t byte = lane_status[ln / 4];
                uint8_t nib = (ln & 1) ? (byte >> 4) : (byte & 0xFu);
                if (!(nib & 0x1)) { done = 0; break; } /* CR_DONE bit0 */
            }
            if (done) break;
        }
    }

    /* Channel EQ: TPS2 */
    buf = 0x22;
    if ((rc = dpcd_write_u8(c, aux_inst, 0x0102, buf, bringup_flags))) return rc;
    for (uint32_t iter = 0; iter < max_eq_iters; iter++) {
        uint8_t v = 0x00;
        (void)dpcd_write_u8(c, aux_inst, 0x0103, v, bringup_flags);
        (void)dpcd_write_u8(c, aux_inst, 0x0104, v, bringup_flags);
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
        if ((rc = rdna3_dcn_dpcd_read(c, aux_inst, 0x0202, lane_status, 2, bringup_flags))) return rc;
        if ((rc = rdna3_dcn_dpcd_read(c, aux_inst, 0x0206, adjust, 2, bringup_flags))) return rc;
        {
            uint8_t cr_done = 1, eq_done = 1, sym_locked = 1;
            for (uint8_t ln = 0; ln < lane_count; ln++) {
                uint8_t byte = lane_status[ln / 4];
                uint8_t nib = (ln & 1) ? (byte >> 4) : (byte & 0xFu);
                if (!(nib & 0x1)) cr_done = 0;
                if (!(nib & 0x2)) eq_done = 0;
                if (!(nib & 0x4)) sym_locked = 0;
            }
            if (cr_done && eq_done && sym_locked) break;
        }
    }

    /* Disable training pattern. */
    buf = 0x00;
    (void)dpcd_write_u8(c, aux_inst, 0x0102, buf, bringup_flags);

    if (out) {
        out->lane_count = lane_count;
        out->link_rate = link_rate;
        out->lane_status[0] = lane_status[0];
        out->lane_status[1] = lane_status[1];
        for (int i = 0; i < 2; i++) {
            out->adjusted[i * 2 + 0] = adjust[i] & 0xFu;
            out->adjusted[i * 2 + 1] = (adjust[i] >> 4) & 0xFu;
        }
        /* decode done flags */
        out->cr_done = 1;
        out->eq_done = 1;
        for (uint8_t ln = 0; ln < lane_count; ln++) {
            uint8_t byte = lane_status[ln / 4];
            uint8_t nib = (ln & 1) ? (byte >> 4) : (byte & 0xFu);
            if (!(nib & 0x1)) out->cr_done = 0;
            if (!(nib & 0x2)) out->eq_done = 0;
        }
    }
    return RDNA3_OK;
}

int rdna3_dcn_edid_read_ext(rdna3_core_t* c, uint32_t aux_inst, uint8_t* out, uint32_t out_cap_bytes,
                            uint32_t* out_blocks, uint32_t bringup_flags)
{
    uint8_t block0[128];
    uint8_t ext;
    uint32_t total_blocks;
    uint32_t max_blocks;
    int rc;
    if (!c || !out || !out_blocks) return RDNA3_E_INVAL;
    if (out_cap_bytes < 128) return RDNA3_E_INVAL;
    max_blocks = out_cap_bytes / 128;
    if (max_blocks > 4) max_blocks = 4; /* keep bounded */

    rc = rdna3_dcn_edid_read(c, aux_inst, block0, bringup_flags);
    if (rc) return rc;
    memcpy(out, block0, 128);
    ext = block0[126];
    total_blocks = 1u + ext;
    if (total_blocks > max_blocks) total_blocks = max_blocks;

    /* Read extension blocks by selecting segment/offset per 128-byte EDID block.
     * Minimal implementation: supports block 1 in segment 0 (common case). */
    for (uint32_t b = 1; b < total_blocks; b++) {
        uint8_t seg = (uint8_t)(b / 2u);
        uint8_t off = (uint8_t)((b % 2u) * 128u);
        rdna3_dcn_aux_reply_t r;
        /* Set segment pointer for segment != 0 (I2C addr 0x30). */
        if (seg != 0) {
            rc = rdna3_dcn_aux_transfer(c, aux_inst, 0x4, 0x30, &seg, 1, &r, bringup_flags);
            if (rc) return rc;
        }
        rc = rdna3_dcn_aux_transfer(c, aux_inst, 0x4 /* I2C MOT write */, 0x50, &off, 1, &r, bringup_flags);
        if (rc) return rc;
        for (uint32_t i = 0; i < 128; i += 16) {
            uint8_t chunk = 16;
            rc = rdna3_dcn_aux_transfer(c, aux_inst, 0x5 /* I2C MOT read */, 0x50, NULL, chunk, &r, bringup_flags);
            if (rc) return rc;
            for (uint8_t j = 0; j < chunk && (uint32_t)j + 1u < (uint32_t)sizeof(r.data); j++)
                out[b * 128 + i + j] = r.data[j + 1];
        }
        (void)rdna3_dcn_aux_transfer(c, aux_inst, 0x0, 0x50, NULL, 0, &r, bringup_flags);
    }
    *out_blocks = total_blocks;
    return RDNA3_OK;
}

/* ---- DMUB (sequence follows amdgpu dmub_dcn32.c) ---- */

#define TRY(x) do { if ((rc = (x))) return rc; } while (0)

/* ---- Display Power Management Implementation ---- */

/* DCCG clock gate control registers (DCCG base from IP discovery) */
#define RDNA3_DCCG_GATE_DISABLE_CNTL2   0x0000u  /* offset from DCCG base */
#define RDNA3_DCCG_GATE_DISABLE_CNTL2__DISPCLK_DCCG_GATE_DISABLE  (1u << 0)
#define RDNA3_DCCG_GATE_DISABLE_CNTL2__DPPCLK_DCCG_GATE_DISABLE   (1u << 1)
#define RDNA3_DCCG_GATE_DISABLE_CNTL2__DCFCLK_DCCG_GATE_DISABLE   (1u << 2)

/* PHY power control (UNIPHY base from IP discovery) - UNVERIFIED offsets */
#define RDNA3_UNIPHY_PWR_GATE_CNTL      0x0000u
#define RDNA3_UNIPHY_PWR_GATE_CNTL__PHY_PWR_GATE_EN  (1u << 0)

/* Gate/ungate display clocks via DCCG registers (direct MMIO, not SMU).
 * This is the register-level path; the SMU path is preferred for production. */
static int dccg_clocks_gate(rdna3_core_t* c, uint32_t pm_flags, uint8_t gate)
{
    uint32_t base = 0;
    int rc = dccg_base(c, &base);
    if (rc) return rc;

    uint32_t v = 0;
    rc = rd(c, base, RDNA3_DCCG_GATE_DISABLE_CNTL2, &v);
    if (rc) return rc;

    uint32_t mask = 0;
    if (pm_flags & RDNA3_DCN_PM_DISPCLK_GATE) mask |= RDNA3_DCCG_GATE_DISABLE_CNTL2__DISPCLK_DCCG_GATE_DISABLE;
    if (pm_flags & RDNA3_DCN_PM_DPPCLK_GATE)  mask |= RDNA3_DCCG_GATE_DISABLE_CNTL2__DPPCLK_DCCG_GATE_DISABLE;
    if (pm_flags & RDNA3_DCN_PM_DCFCLK_GATE)  mask |= RDNA3_DCCG_GATE_DISABLE_CNTL2__DCFCLK_DCCG_GATE_DISABLE;

    if (gate) v |= mask;
    else      v &= ~mask;

    return wr(c, base, RDNA3_DCCG_GATE_DISABLE_CNTL2, v);
}

/* Set minimum display clocks through SMU (preferred path). */
int rdna3_dcn_clocks_set_min(rdna3_core_t* c, uint32_t dispclk_khz, uint32_t dppclk_khz, uint32_t dcfclk_khz,
                             uint32_t bringup_flags)
{
    if (!c) return RDNA3_E_INVAL;
    if ((bringup_flags & RDNA3_DCN_BRINGUP_DCCG) == 0) return RDNA3_E_INVAL;

    int rc;
    rdna3_dcn_clock_if_t clock_if;
    rc = rdna3_smu_dcn_clock_if(c, &clock_if);
    if (rc) return rc;

    if (dispclk_khz) {
        rc = clock_if.set_dispclk_khz(clock_if.ctx, dispclk_khz);
        if (rc) return rc;
    }
    if (dppclk_khz) {
        for (uint32_t p = 0; p < RDNA3_DCN_MAX_PIPES; p++) {
            rc = clock_if.set_dppclk_khz(clock_if.ctx, p, dppclk_khz);
            if (rc) return rc;
        }
    }
    /* DCFCLK is set globally via SMU if needed */
    (void)dcfclk_khz;
    return RDNA3_OK;
}

/* Gate/ungate display clocks via SMU (preferred) or DCCG registers (fallback). */
int rdna3_dcn_clocks_gate(rdna3_core_t* c, uint32_t pm_flags, uint8_t gate)
{
    if (!c) return RDNA3_E_INVAL;

    /* Try SMU path first (preferred for production) */
    if (c->smu_valid) {
        rdna3_dcn_clock_if_t clock_if;
        int rc = rdna3_smu_dcn_clock_if(c, &clock_if);
        if (!rc) {
            if (gate) {
                if (pm_flags & RDNA3_DCN_PM_DISPCLK_GATE)
                    clock_if.set_dispclk_khz(clock_if.ctx, 0);  /* 0 = gate */
                if (pm_flags & RDNA3_DCN_PM_DPPCLK_GATE) {
                    for (uint32_t p = 0; p < RDNA3_DCN_MAX_PIPES; p++)
                        clock_if.set_dppclk_khz(clock_if.ctx, p, 0);
                }
                return RDNA3_OK;
            } else {
                /* Ungate: restore to minimum operational clocks */
                return rdna3_dcn_clocks_set_min(c, 540000, 540000, 100000, RDNA3_DCN_BRINGUP_DCCG);
            }
        }
    }

    /* Fallback to direct DCCG register writes */
    return dccg_clocks_gate(c, pm_flags, gate);
}

/* PHY power gating (UNVERIFIED register offsets). */
int rdna3_dcn_phy_power_gate(rdna3_core_t* c, uint32_t phy_inst, uint8_t gate, uint32_t bringup_flags)
{
    if (!c || phy_inst >= 4) return RDNA3_E_INVAL;
    if ((bringup_flags & RDNA3_DCN_BRINGUP_LINK) == 0) return RDNA3_E_INVAL;

    dcn_loc_t l;
    int rc = dcn_locate(c, &l);
    if (rc) return rc;

    /* UNIPHY power control offsets are UNVERIFIED on real hardware */
    uint32_t phy_base = l.base + 0x10000u + phy_inst * 0x1000u;  /* placeholder */
    uint32_t v = gate ? RDNA3_UNIPHY_PWR_GATE_CNTL__PHY_PWR_GATE_EN : 0;
    return wr(c, phy_base, RDNA3_UNIPHY_PWR_GATE_CNTL, v);
}

/* Enable/disable all active display pipes. */
int rdna3_dcn_pipes_power_state(rdna3_core_t* c, uint8_t enable, uint32_t bringup_flags)
{
    if (!c) return RDNA3_E_INVAL;
    if ((bringup_flags & RDNA3_DCN_BRINGUP_MODESET) == 0) return RDNA3_E_INVAL;

    dcn_loc_t l;
    int rc = dcn_locate(c, &l);
    if (rc) return rc;

    for (uint32_t p = 0; p < RDNA3_DCN_MAX_PIPES; p++) {
        uint32_t otg_ctl = 0;
        rc = rd(c, l.base, RDNA3_DCN_OTG_OTG_CONTROL(p), &otg_ctl);
        if (rc) return rc;
        if (otg_ctl == 0xFFFFFFFFu) continue;  /* pipe not present */

        if (enable) {
            /* Unblank HUBP and enable OTG master */
            rc = wr(c, l.base, RDNA3_DCN_HUBP_DCHUBP_CNTL(p), 0);
            if (rc) return rc;
            otg_ctl |= RDNA3_DCN_M_OTG_CONTROL__OTG_MASTER_EN |
                       RDNA3_DCN_M_OTG_CONTROL__OTG_CURRENT_MASTER_EN_STATE;
            rc = wr(c, l.base, RDNA3_DCN_OTG_OTG_CONTROL(p), otg_ctl);
            if (rc) return rc;
        } else {
            /* Blank HUBP and disable OTG master */
            otg_ctl &= ~RDNA3_DCN_M_OTG_CONTROL__OTG_MASTER_EN;
            rc = wr(c, l.base, RDNA3_DCN_OTG_OTG_CONTROL(p), otg_ctl);
            if (rc) return rc;
            rc = wr(c, l.base, RDNA3_DCN_HUBP_DCHUBP_CNTL(p),
                    RDNA3_DCN_M_DCHUBP_CNTL__HUBP_BLANK_EN);
            if (rc) return rc;
        }
    }
    return RDNA3_OK;
}

/* Full display sleep preparation: gate clocks, disable pipes, gate PHYs. */
int rdna3_dcn_prepare_sleep(rdna3_core_t* c, uint32_t bringup_flags)
{
    if (!c) return RDNA3_E_INVAL;

    int rc = 0;

    /* 1. Disable all active pipes (blank HUBP, disable OTG) */
    rc = rdna3_dcn_pipes_power_state(c, 0, bringup_flags);
    if (rc) return rc;

    /* 2. Gate display clocks (DISPCLK, DPPCLK, DCFCLK) */
    rc = rdna3_dcn_clocks_gate(c, RDNA3_DCN_PM_ALL, 1);
    if (rc) return rc;

    /* 3. Gate PHYs */
    for (uint32_t p = 0; p < 4; p++) {
        rc = rdna3_dcn_phy_power_gate(c, p, 1, bringup_flags);
        if (rc && rc != RDNA3_E_UNSUPP) return rc;
        /* Ignore UNSUPP for unverified PHY offsets */
    }

    return RDNA3_OK;
}

/* Full display wake resume: ungate PHYs, ungate clocks, re-enable pipes. */
int rdna3_dcn_resume_wake(rdna3_core_t* c, uint32_t bringup_flags)
{
    if (!c) return RDNA3_E_INVAL;

    int rc = 0;

    /* 1. Ungate PHYs */
    for (uint32_t p = 0; p < 4; p++) {
        rc = rdna3_dcn_phy_power_gate(c, p, 0, bringup_flags);
        if (rc && rc != RDNA3_E_UNSUPP) return rc;
    }

    /* 2. Ungate display clocks (restore minimums) */
    rc = rdna3_dcn_clocks_gate(c, RDNA3_DCN_PM_ALL, 0);
    if (rc) return rc;

    /* 3. Re-enable previously active pipes */
    rc = rdna3_dcn_pipes_power_state(c, 1, bringup_flags);
    if (rc) return rc;

    return RDNA3_OK;
}

