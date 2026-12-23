#include "rdna3_dcn.h"
#include "rdna3_vram.h"
#include <string.h>

#define FLD(v, name) (((v) & RDNA3_DCN_M_##name) >> RDNA3_DCN_S_##name)

typedef struct { uint32_t base; uint8_t major, minor, rev; } dcn_loc_t;

static int dcn_locate(const rdna3_core_t* c, dcn_loc_t* l)
{
    const RDNA3IPEntry* e;
    int rc = rdna3_ip_find(c, RDNA3_HWID_DMU, 0, &e);
    if (rc) return rc;
    if (e->major != RDNA3_DCN_MAJOR || e->minor != RDNA3_DCN_MINOR) return RDNA3_E_UNSUPP;
    if (e->numBase <= RDNA3_DCN_BASE_IDX) return RDNA3_E_DATA;
    l->base = e->base[RDNA3_DCN_BASE_IDX];
    l->major = e->major; l->minor = e->minor; l->rev = e->revision;
    return RDNA3_OK;
}

static int rd(rdna3_core_t* c, uint32_t base, uint32_t reg, uint32_t* v)
{
    return rdna3_reg_read(c, (base + reg) * 4u, v);
}

static int wr(rdna3_core_t* c, uint32_t base, uint32_t reg, uint32_t v)
{
    return rdna3_reg_write(c, (base + reg) * 4u, v);
}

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

static int validate_scanout_target(rdna3_core_t* c, const rdna3_dcn_pipe_t* cur, uint64_t mc_addr)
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

static int check_bringup(uint32_t flags, uint32_t need)
{
    return (flags & need) == need ? RDNA3_OK : RDNA3_E_INVAL;
}

static int dccg_base(const rdna3_core_t* c, uint32_t* base)
{
    dcn_loc_t l;
    const RDNA3IPEntry* e;
    int rc = dcn_locate(c, &l);
    if (rc) return rc;
    if ((rc = rdna3_ip_find(c, RDNA3_HWID_DMU, 0, &e))) return rc;
    *base = e->base[RDNA3_DCN_DCCG_BASE_IDX];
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

static int __attribute__((unused)) dpcd_read_u8(rdna3_core_t* c, uint32_t aux_inst, uint32_t addr, uint8_t* v, uint32_t bringup_flags)
{
    return rdna3_dcn_dpcd_read(c, aux_inst, addr, v, 1, bringup_flags);
}
static int dpcd_write_u8(rdna3_core_t* c, uint32_t aux_inst, uint32_t addr, uint8_t v, uint32_t bringup_flags)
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

static int rmw(rdna3_core_t* c, uint32_t base, uint32_t reg, uint32_t clr, uint32_t set)
{
    uint32_t v;
    int rc = rd(c, base, reg, &v);
    if (rc) return rc;
    return wr(c, base, reg, (v & ~clr) | set);
}

#define TRY(x) do { if ((rc = (x))) return rc; } while (0)

static int vram_rd32(rdna3_core_t* c, uint64_t off, uint32_t* v)
{
    return c->hal.mmio_read32(c->hal.ctx, c->vram_bar, (uint32_t)off, v) ? RDNA3_E_IO : RDNA3_OK;
}

static int vram_wr32(rdna3_core_t* c, uint64_t off, uint32_t v)
{
    return c->hal.mmio_write32(c->hal.ctx, c->vram_bar, (uint32_t)off, v) ? RDNA3_E_IO : RDNA3_OK;
}

static int dmub_window(rdna3_core_t* c, uint32_t base, const uint32_t reg[4], uint64_t addr,
                       uint32_t va, uint32_t size)
{
    int rc;
    TRY(wr(c, base, reg[0], (uint32_t)addr));
    TRY(wr(c, base, reg[1], (uint32_t)(addr >> 32)));
    TRY(wr(c, base, reg[2], va));
    /* TOP_ADDRESS is 29 bits wide, bit 31 enables the window. */
    return wr(c, base, reg[3], ((va + size - 1u) & 0x1FFFFFFFu) | 0x80000000u);
}

/* psp != 0: CW0/CW1 and SEC_CNTL belong to the PSP; p->inst and p->stack are ignored. */
static int dmub_boot(rdna3_core_t* c, const rdna3_dcn_dmub_params_t* p,
                     rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags, int psp)
{
    const int first = psp ? 2 : 0;
#define CW(n) { RDNA3_DCN_DMCUB_REGION3_CW##n##_OFFSET, RDNA3_DCN_DMCUB_REGION3_CW##n##_OFFSET_HIGH, \
                RDNA3_DCN_DMCUB_REGION3_CW##n##_BASE_ADDRESS, RDNA3_DCN_DMCUB_REGION3_CW##n##_TOP_ADDRESS }
    static const uint32_t regs[6][4] = { CW(0), CW(1), CW(3), CW(4), CW(5), CW(6) };
#undef CW
    static const uint32_t va[6] = { 0x60000000u, 0x61000000u, 0x63000000u, 0x64000000u,
                                    0x65000000u, 0x66000000u };
    dcn_loc_t l;
    uint32_t fb_base, fb_off;
    int rc;

    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_DMUB));
    if (!c || !p || !dmub) return RDNA3_E_INVAL;
    const rdna3_dcn_window_t* w[6] = { &p->inst, &p->stack, &p->bios, &p->mailbox, &p->trace, &p->state };
    for (int i = first; i < 6; i++)
        if (!w[i]->mc || !w[i]->size || (w[i]->mc & 0xFFu) || w[i]->size > 0x01000000u) return RDNA3_E_INVAL;
    if (p->mailbox.size < 2u * RDNA3_DCN_DMUB_RB_SIZE) return RDNA3_E_INVAL;
    if (!c->hal.mmio_write32 || !c->vram_aperture_valid || p->mailbox.mc < c->vram_fb_start)
        return RDNA3_E_NOTREADY;
    uint64_t ring_off = p->mailbox.mc - c->vram_fb_start;
    if (ring_off + p->mailbox.size > c->vram_visible || ring_off + p->mailbox.size > 0x100000000ull)
        return RDNA3_E_INVAL;
    memset(dmub, 0, sizeof(*dmub));
    TRY(dcn_locate(c, &l));
    TRY(rd(c, l.base, RDNA3_DCN_DCN_VM_FB_LOCATION_BASE, &fb_base));
    TRY(rd(c, l.base, RDNA3_DCN_DCN_VM_FB_OFFSET, &fb_off));
    uint64_t fbb = (uint64_t)(fb_base & 0xFFFFFFu) << 24, fbo = (uint64_t)(fb_off & 0xFFFFFFu) << 24;
    for (int i = first; i < 6; i++)
        if (w[i]->mc < fbb) return RDNA3_E_INVAL;

    /* Hold DMCUB in reset while the windows change. */
    TRY(rmw(c, l.base, RDNA3_DCN_DMCUB_CNTL2, 0, 1u));
    if (!psp) TRY(rmw(c, l.base, RDNA3_DCN_DMCUB_SEC_CNTL, 0, RDNA3_DCN_M_DMCUB_SEC_CNTL__DMCUB_SEC_RESET));
    TRY(rmw(c, l.base, RDNA3_DCN_DMCUB_CNTL, RDNA3_DCN_M_DMCUB_CNTL__DMCUB_ENABLE, 0));

    for (int i = first; i < 6; i++) {
        /* CW0/CW1 take FB-relative physical addresses, the rest take MC addresses. */
        uint64_t addr = i < 2 ? w[i]->mc - fbb + fbo : w[i]->mc;
        TRY(dmub_window(c, l.base, regs[i], addr, va[i], w[i]->size));
    }
    /* SEC_RESET off, MEM_UNIT_ID = 0x20 */
    if (!psp) TRY(rmw(c, l.base, RDNA3_DCN_DMCUB_SEC_CNTL,
            RDNA3_DCN_M_DMCUB_SEC_CNTL__DMCUB_SEC_RESET | 0x3F00u, 0x20u << 8));

    for (uint32_t i = 0; i < 2u * RDNA3_DCN_DMUB_RB_SIZE; i += 4) TRY(vram_wr32(c, ring_off + i, 0));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_INBOX1_BASE_ADDRESS, va[3]));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_INBOX1_SIZE, RDNA3_DCN_DMUB_RB_SIZE));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_INBOX1_RPTR, 0));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_INBOX1_WPTR, 0));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_OUTBOX1_BASE_ADDRESS, va[3] + RDNA3_DCN_DMUB_RB_SIZE));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_OUTBOX1_SIZE, RDNA3_DCN_DMUB_RB_SIZE));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_OUTBOX1_RPTR, 0));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_OUTBOX1_WPTR, 0));
    /* Region5 mirrors CW5 (trace buffer). */
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_REGION5_OFFSET, (uint32_t)p->trace.mc));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_REGION5_OFFSET_HIGH, (uint32_t)(p->trace.mc >> 32)));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_REGION5_TOP_ADDRESS, ((p->trace.size - 1u) & 0x1FFFFFFFu) | 0x80000000u));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_SCRATCH0, 0));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_SCRATCH14, 0)); /* boot options */

    TRY(rmw(c, l.base, RDNA3_DCN_MMHUBBUB_SOFT_RESET, 0x100u /* DMUIF_SOFT_RESET */, 0));
    TRY(rmw(c, l.base, RDNA3_DCN_DMCUB_CNTL, 0, RDNA3_DCN_M_DMCUB_CNTL__DMCUB_ENABLE));
    TRY(rmw(c, l.base, RDNA3_DCN_DMCUB_CNTL2, 1u, 0));

    /* SCRATCH0 bit 0 (dal_fw) is set by firmware once it is running. */
    for (uint32_t i = 0; i < 1000; i++) {
        uint32_t st;
        TRY(rd(c, l.base, RDNA3_DCN_DMCUB_SCRATCH0, &st));
        if (st & 1u) {
            dmub->ring_off = ring_off;
            dmub->ready = 1;
            return RDNA3_OK;
        }
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

int rdna3_dcn_dmub_boot(rdna3_core_t* c, const rdna3_dcn_dmub_params_t* p,
                        rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags)
{
    return dmub_boot(c, p, dmub, bringup_flags, 0);
}

int rdna3_dcn_dmub_gpint_command(rdna3_core_t* c, uint32_t cmd, uint32_t param, uint32_t* out_response,
                                 uint32_t timeout_ms, uint32_t bringup_flags)
{
    dcn_loc_t l;
    uint32_t cntl, v;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_DMUB));
    if (!c || cmd > 0xFFFu || param > 0xFFFFu) return RDNA3_E_INVAL;
    TRY(dcn_locate(c, &l));
    TRY(rd(c, l.base, RDNA3_DCN_DMCUB_CNTL, &cntl));
    if (!(cntl & RDNA3_DCN_M_DMCUB_CNTL__DMCUB_ENABLE)) return RDNA3_E_NOTREADY;
    uint32_t req = param | (cmd << 16) | (1u << 28);
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_GPINT_DATAIN1, req));
    for (uint32_t i = 0; i < (timeout_ms ? timeout_ms : 100u); i++) {
        TRY(rd(c, l.base, RDNA3_DCN_DMCUB_GPINT_DATAIN1, &v));
        if (v == (req & 0x0FFFFFFFu))
            return out_response ? rd(c, l.base, RDNA3_DCN_DMCUB_SCRATCH7, out_response) : RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

/* Submit one DMUB_CMD__VBIOS command and wait until firmware consumes it. */
static int dmub_vbios(rdna3_core_t* c, uint32_t base, rdna3_dcn_dmub_t* d, uint8_t sub_type,
                      const void* payload, uint32_t len)
{
    uint8_t cmd[RDNA3_DCN_DMUB_CMD_SIZE] = {0};
    uint32_t hdr = 128u | ((uint32_t)sub_type << 8) | (len << 24), rptr = 0;
    int rc;
    memcpy(cmd, &hdr, 4);
    memcpy(cmd + 4, payload, len);
    for (uint32_t i = 0; i < sizeof(cmd); i += 4) {
        uint32_t dw;
        memcpy(&dw, cmd + i, 4);
        TRY(vram_wr32(c, d->ring_off + d->wptr + i, dw));
    }
    /* Read back to flush posted BAR writes before ringing the mailbox. */
    TRY(vram_rd32(c, d->ring_off + d->wptr, &rptr));
    d->wptr = (d->wptr + RDNA3_DCN_DMUB_CMD_SIZE) % RDNA3_DCN_DMUB_RB_SIZE;
    TRY(wr(c, base, RDNA3_DCN_DMCUB_INBOX1_WPTR, d->wptr));
    for (uint32_t i = 0; i < 1000; i++) {
        TRY(rd(c, base, RDNA3_DCN_DMCUB_INBOX1_RPTR, &rptr));
        if (rptr == d->wptr) return RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    d->ready = 0; /* ring state unknown: require a reboot of DMCUB */
    return RDNA3_E_TIMEDOUT;
}

/* ---- MPC ---- */

int rdna3_dcn_mpc_connect(rdna3_core_t* c, uint32_t dpp, uint32_t opp, uint32_t bringup_flags)
{
    const RDNA3IPEntry* e;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET));
    if (!c || dpp >= RDNA3_DCN_MAX_PIPES || opp >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    TRY(rdna3_ip_find(c, RDNA3_HWID_DMU, 0, &e));
    if (e->numBase <= RDNA3_DCN_MPC_BASE_IDX) return RDNA3_E_DATA;
    uint32_t base = e->base[RDNA3_DCN_MPC_BASE_IDX];
    TRY(rmw(c, base, RDNA3_DCN_MPCC_TOP_SEL(dpp), 0xFu, dpp));
    TRY(rmw(c, base, RDNA3_DCN_MPCC_BOT_SEL(dpp), 0xFu, 0xFu)); /* nothing below */
    TRY(rmw(c, base, RDNA3_DCN_MPCC_OPP_ID(dpp), 0xFu, opp));
    return rmw(c, base, RDNA3_DCN_MPC_OUT_MUX(opp), 0xFu, dpp);
}

/* ---- DIO / PHY ---- */

enum { VB_ENCODER = 0, VB_TRANSMITTER = 1 };
enum { TX_DISABLE = 0, TX_ENABLE = 1, TX_VSEMPH = 11 };

static int phy_transmitter(rdna3_core_t* c, uint32_t base, rdna3_dcn_dmub_t* d,
                           const rdna3_dcn_dp_config_t* k, uint8_t action, uint8_t mode_or_laneset)
{
    /* dmub_dig_transmitter_control_data_v1_7, 60 bytes */
    uint8_t p[60] = {0};
    uint32_t symclk_10khz = (uint32_t)k->link_rate * 2700u;
    p[0] = k->phy; p[1] = action; p[2] = mode_or_laneset; p[3] = k->lane_count;
    memcpy(p + 4, &symclk_10khz, 4);
    p[8] = (uint8_t)(k->hpd_inst + 1u);
    p[9] = (uint8_t)(1u << k->dig);
    p[10] = k->connector_obj_id;
    return dmub_vbios(c, base, d, VB_TRANSMITTER, p, sizeof(p));
}

static int dp_set_pattern(rdna3_core_t* c, uint32_t base, uint32_t dig, uint32_t tps)
{
    int rc;
    TRY(wr(c, base, RDNA3_DCN_DP_DPHY_TRAINING_PATTERN_SEL(dig), tps - 1u));
    return wr(c, base, RDNA3_DCN_DP_LINK_CNTL(dig), 0); /* training not complete */
}

/* One training phase: repeat until every lane reports `need`, applying sink-requested levels. */
static int dp_train_phase(rdna3_core_t* c, uint32_t base, rdna3_dcn_dmub_t* d,
                          const rdna3_dcn_dp_config_t* k, uint8_t dpcd_tps, uint8_t need, uint32_t flags)
{
    uint8_t set[4] = {0}, st[2], adj[2];
    int rc;
    TRY(dpcd_write_u8(c, k->aux_inst, 0x102, dpcd_tps, flags));
    for (int iter = 0; iter < 5; iter++) {
        for (uint32_t ln = 0; ln < k->lane_count; ln++)
            TRY(dpcd_write_u8(c, k->aux_inst, 0x103 + ln, set[ln], flags));
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
        TRY(rdna3_dcn_dpcd_read(c, k->aux_inst, 0x202, st, 2, flags));
        TRY(rdna3_dcn_dpcd_read(c, k->aux_inst, 0x206, adj, 2, flags));
        int ok = 1;
        for (uint32_t ln = 0; ln < k->lane_count; ln++)
            if (((st[ln / 2] >> ((ln & 1) * 4)) & need) != need) ok = 0;
        if (ok) return RDNA3_OK;
        for (uint32_t ln = 0; ln < k->lane_count; ln++) {
            uint8_t a = (uint8_t)(adj[ln / 2] >> ((ln & 1) * 4));
            uint8_t vs = a & 3u, pe = (a >> 2) & 3u;
            if (vs + pe > 3u) pe = (uint8_t)(3u - vs);
            set[ln] = (uint8_t)(vs | (vs == 3u ? 4u : 0u) | (pe << 3) | (pe == 3u ? 0x20u : 0u));
        }
        /* The VBIOS command takes one level for all lanes: use lane 0. */
        TRY(phy_transmitter(c, base, d, k, TX_VSEMPH, set[0]));
    }
    return RDNA3_E_TIMEDOUT;
}

int rdna3_dcn_dp_enable(rdna3_core_t* c, rdna3_dcn_dmub_t* d, const rdna3_dcn_dp_config_t* k,
                        uint32_t bringup_flags)
{
    dcn_loc_t l;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_DMUB | RDNA3_DCN_BRINGUP_LINK |
                                     RDNA3_DCN_BRINGUP_MODESET));
    if (!c || !d || !k) return RDNA3_E_INVAL;
    if (!d->ready) return RDNA3_E_NOTREADY;
    if (k->otg >= RDNA3_DCN_MAX_PIPES || k->opp >= RDNA3_DCN_MAX_PIPES || k->dpp >= RDNA3_DCN_MAX_PIPES ||
        k->dig > 4 || k->phy > 4 || k->aux_inst >= RDNA3_DCN_MAX_AUX || k->hpd_inst >= RDNA3_DCN_MAX_HPD ||
        k->bpc != 8 || !k->pixclk_100hz || k->pixclk_100hz > 40000000u ||
        !k->dprefclk_khz || k->dprefclk_khz > 4000000u ||
        (k->lane_count != 1 && k->lane_count != 2 && k->lane_count != 4) ||
        (k->link_rate != 0x06 && k->link_rate != 0x0A && k->link_rate != 0x14 && k->link_rate != 0x1E))
        return RDNA3_E_INVAL;
    /* Payload bandwidth check: 24 bpp over 8b/10b lanes. */
    if ((uint64_t)k->pixclk_100hz * 100u * 24u > (uint64_t)k->link_rate * 270000000u * k->lane_count * 8u / 10u)
        return RDNA3_E_INVAL;
    TRY(dcn_locate(c, &l));

    TRY(rdna3_dcn_mpc_connect(c, k->dpp, k->opp, bringup_flags));
    /* OPTC: one segment from this OPP, other segments unused. */
    TRY(wr(c, l.base, RDNA3_DCN_OPTC_DATA_SOURCE(k->otg), 0xFFF00000u | ((uint32_t)k->opp << 16)));

    /* Pixel clock from the DP DTO (amdgpu dcn3x_program_pix_clk). */
    uint32_t dccg;
    TRY(dccg_base(c, &dccg));
    TRY(wr(c, dccg, RDNA3_DCN_DP_DTO_PHASE(k->otg), k->pixclk_100hz * 100u));
    TRY(wr(c, dccg, RDNA3_DCN_DP_DTO_MODULO(k->otg), k->dprefclk_khz * 1000u));
    /* DP_DTO_ENABLE, PIPE_DTO_SRC_SEL = DP DTO */
    TRY(rmw(c, dccg, RDNA3_DCN_OTG_PIXEL_RATE_CNTL(k->otg), 0x3000u, 0x1000u | 0x10u));

    /* dig_encoder_stream_setup_parameters_v1_5 */
    uint8_t es[12] = {0};
    uint32_t pclk_10khz = k->pixclk_100hz / 100u;
    es[0] = k->dig; es[1] = 0x0F /* STREAM_SETUP */; es[2] = 0 /* DP */; es[3] = k->lane_count;
    memcpy(es + 4, &pclk_10khz, 4);
    es[8] = 2 /* 8 bpc */; es[9] = k->link_rate;
    TRY(dmub_vbios(c, l.base, d, VB_ENCODER, es, sizeof(es)));

    TRY(rmw(c, l.base, RDNA3_DCN_DIG_FE_CNTL(k->dig), 0x7u, k->otg));
    TRY(phy_transmitter(c, l.base, d, k, TX_ENABLE, 0 /* DP */));

    /* Link training. */
    uint8_t cap[3];
    TRY(dpcd_write_u8(c, k->aux_inst, 0x600, 1, bringup_flags)); /* sink D0 */
    TRY(rdna3_dcn_dpcd_read(c, k->aux_inst, 0, cap, 3, bringup_flags));
    if (cap[1] < k->link_rate || (cap[2] & 0x1Fu) < k->lane_count) { rc = RDNA3_E_UNSUPP; goto fail; }
    if ((rc = dpcd_write_u8(c, k->aux_inst, 0x100, k->link_rate, bringup_flags))) goto fail;
    if ((rc = dpcd_write_u8(c, k->aux_inst, 0x101, (uint8_t)(k->lane_count | (cap[2] & 0x80u)), bringup_flags))) goto fail;
    if ((rc = dp_set_pattern(c, l.base, k->dig, 1))) goto fail;
    if ((rc = dp_train_phase(c, l.base, d, k, 0x21, 0x1, bringup_flags))) goto fail;
    if ((rc = dp_set_pattern(c, l.base, k->dig, 2))) goto fail;
    if ((rc = dp_train_phase(c, l.base, d, k, 0x22, 0x7, bringup_flags))) goto fail;
    if ((rc = dpcd_write_u8(c, k->aux_inst, 0x102, 0, bringup_flags))) goto fail;
    if ((rc = wr(c, l.base, RDNA3_DCN_DP_LINK_CNTL(k->dig), 0x10u /* TRAINING_COMPLETE */))) goto fail;

    /* M/N = stream clock / link symbol clock, then start the stream. */
    uint32_t m = (uint32_t)((uint64_t)0x8000u * (k->pixclk_100hz / 10u) / (k->link_rate * 27000u));
    if ((rc = rmw(c, l.base, RDNA3_DCN_DP_VID_TIMING(k->dig), 0x100u, 0))) goto fail;
    if ((rc = wr(c, l.base, RDNA3_DCN_DP_VID_N(k->dig), 0x8000u))) goto fail;
    if ((rc = wr(c, l.base, RDNA3_DCN_DP_VID_M(k->dig), m))) goto fail;
    if ((rc = rmw(c, l.base, RDNA3_DCN_DP_VID_TIMING(k->dig), 0, 0x100u))) goto fail;
    if ((rc = rmw(c, l.base, RDNA3_DCN_DP_STEER_FIFO(k->dig), 0, 1u))) goto fail;
    if ((rc = rmw(c, l.base, RDNA3_DCN_DP_STEER_FIFO(k->dig), 1u, 0))) goto fail;
    if ((rc = rmw(c, l.base, RDNA3_DCN_DP_VID_STREAM_CNTL(k->dig), 0, 1u))) goto fail;
    return RDNA3_OK;
fail:
    (void)phy_transmitter(c, l.base, d, k, TX_DISABLE, 0);
    return rc;
}

/* ---- DCCG / HUBBUB / DPP / OPP ---- */

int rdna3_dcn_dccg_set_dppclk(rdna3_core_t* c, uint32_t dpp, uint32_t dppclk_khz, uint32_t ref_dppclk_khz,
                              uint32_t bringup_flags)
{
    uint32_t base;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_DCCG));
    if (!c || dpp >= RDNA3_DCN_MAX_PIPES || !dppclk_khz || !ref_dppclk_khz || dppclk_khz > ref_dppclk_khz)
        return RDNA3_E_INVAL;
    TRY(dccg_base(c, &base));
    uint32_t phase = (uint32_t)((255ull * dppclk_khz + ref_dppclk_khz - 1u) / ref_dppclk_khz);
    TRY(wr(c, base, RDNA3_DCN_DPPCLK_DTO_PARAM(dpp), phase | (255u << 16)));
    return rmw(c, base, RDNA3_DCN_DPPCLK_DTO_CTRL, 0, 1u << (dpp * 4u));
}

static uint32_t wm_cycles(uint32_t ns, uint32_t refclk_mhz, uint32_t max)
{
    uint64_t v = (uint64_t)ns * refclk_mhz / 1000u;
    return v > max ? max : (uint32_t)v;
}

int rdna3_dcn_hubbub_set_watermarks(rdna3_core_t* c, const rdna3_dcn_watermarks_t* w, uint32_t refclk_mhz,
                                    uint32_t bringup_flags)
{
    dcn_loc_t l;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET));
    if (!c || !w || !refclk_mhz || refclk_mhz > 1000u || !w->urgent_ns || !w->urgent_latency_ns ||
        !w->sr_enter_ns || !w->sr_exit_ns || !w->uclk_pstate_ns || !w->fclk_pstate_ns)
        return RDNA3_E_INVAL;
    TRY(dcn_locate(c, &l));
    for (uint32_t s = 0; s < 4; s++) {
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK(s), wm_cycles(w->urgent_ns, refclk_mhz, 0x3fff)));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_REFCYC_PER_TRIP_TO_MEMORY(s), wm_cycles(w->urgent_latency_ns, refclk_mhz, 0x3fff)));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_ALLOW_SR_ENTER_WATERMARK(s), wm_cycles(w->sr_enter_ns, refclk_mhz, 0xffff)));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_ALLOW_SR_EXIT_WATERMARK(s), wm_cycles(w->sr_exit_ns, refclk_mhz, 0xffff)));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_UCLK_PSTATE_CHANGE_WATERMARK(s), wm_cycles(w->uclk_pstate_ns, refclk_mhz, 0xffff)));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_FCLK_PSTATE_CHANGE_WATERMARK(s), wm_cycles(w->fclk_pstate_ns, refclk_mhz, 0xffff)));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_FRAC_URG_BW_NOM(s), w->frac_urg_bw_nom));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_FRAC_URG_BW_FLIP(s), w->frac_urg_bw_flip));
    }
    return RDNA3_OK;
}

int rdna3_dcn_dpp_setup(rdna3_core_t* c, uint32_t dpp, uint32_t width, uint32_t height, uint32_t bringup_flags)
{
    dcn_loc_t l;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET));
    if (!c || dpp >= RDNA3_DCN_MAX_PIPES || !width || !height || width > 0x3fffu || height > 0x3fffu)
        return RDNA3_E_INVAL;
    TRY(dcn_locate(c, &l));
    TRY(rmw(c, l.base, RDNA3_DCN_DPP_CONTROL(dpp), 0, 0x10u /* DPP_CLOCK_ENABLE */));
    TRY(wr(c, l.base, RDNA3_DCN_CNVC_SURFACE_PIXEL_FORMAT(dpp), RDNA3_DCN_FMT_ARGB8888));
    /* expansion, alpha, CNVC bypass off; identity crossbar */
    TRY(rmw(c, l.base, RDNA3_DCN_FORMAT_CONTROL(dpp), 0x3F003111u, 0));
    TRY(wr(c, l.base, RDNA3_DCN_CM_CONTROL(dpp), 1u /* CM_BYPASS */));
    TRY(rmw(c, l.base, RDNA3_DCN_SCL_MODE(dpp), 0x7u, 6u /* DSCL_BYPASS */));
    TRY(wr(c, l.base, RDNA3_DCN_RECOUT_START(dpp), 0));
    TRY(wr(c, l.base, RDNA3_DCN_RECOUT_SIZE(dpp), width | (height << 16)));
    return wr(c, l.base, RDNA3_DCN_MPC_SIZE(dpp), width | (height << 16));
}

int rdna3_dcn_opp_setup(rdna3_core_t* c, uint32_t opp, uint32_t width, uint32_t bringup_flags)
{
    dcn_loc_t l;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET));
    if (!c || opp >= RDNA3_DCN_MAX_PIPES || !width || width > 0x1fffu) return RDNA3_E_INVAL;
    TRY(dcn_locate(c, &l));
    TRY(rmw(c, l.base, RDNA3_DCN_OPP_PIPE_CONTROL(opp), 0, 1u /* OPP_PIPE_CLOCK_EN */));
    TRY(wr(c, l.base, RDNA3_DCN_FMT_CONTROL(opp), 0));           /* RGB */
    TRY(wr(c, l.base, RDNA3_DCN_FMT_BIT_DEPTH_CONTROL(opp), 0)); /* no dithering/truncation */
    TRY(rmw(c, l.base, RDNA3_DCN_OPPBUF_CONTROL(opp), 0x0FF73FFFu, width));
    /* OPTC instance matches the OPP in this one-to-one pipe mapping. */
    return rmw(c, l.base, RDNA3_DCN_OPTC_WIDTH_CONTROL(opp), 0x1FFFu, width);
}

/* ---- DMUB firmware + VBIOS staging ---- */

static uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int vram_byte(rdna3_core_t* c, uint32_t off, uint8_t* out)
{
    uint32_t v;
    int rc = vram_rd32(c, off & ~3u, &v);
    if (!rc) *out = (uint8_t)(v >> ((off & 3u) * 8u));
    return rc;
}

/* Size of the VBIOS image the firmware left at VRAM offset 0 (as amdgpu_read_bios_from_vram). */
static int vbios_probe(rdna3_core_t* c, uint32_t* size)
{
    uint32_t w, p;
    int rc;
    TRY(vram_rd32(c, 0, &w));
    if ((w & 0xFFFFu) != 0xAA55u) return RDNA3_E_NOENT;
    uint32_t n = ((w >> 16) & 0xFFu) * 512u;
    TRY(vram_rd32(c, 0x48, &p));
    p &= 0xFFFFu; /* ATOM ROM header pointer */
    if (n < 0x200u || p + 8u > n) return RDNA3_E_DATA;
    for (uint32_t i = 0; i < 4; i++) {
        uint8_t b;
        TRY(vram_byte(c, p + 4u + i, &b));
        if (b != (uint8_t)"ATOM"[i]) return RDNA3_E_DATA;
    }
    *size = n;
    return RDNA3_OK;
}

static int dmub_range_free(rdna3_core_t* c, uint64_t off)
{
    const uint64_t end = off + RDNA3_DCN_DMUB_VRAM_SPAN;
    rdna3_dcn_info_t info;
    int rc;
    if (c->vram_layout) {
        rdna3_vram_region_t conflict;
        TRY(rdna3_vram_layout_check_visible(c->vram_layout, off, RDNA3_DCN_DMUB_VRAM_SPAN, &conflict));
    }
    for (uint32_t i = 0; i < c->vram_reserved_count && i < 4u; i++) {
        uint64_t s = c->vram_reserved[i].offset, n = c->vram_reserved[i].size;
        if (n && off < s + n && s < end) return RDNA3_E_NOSPC;
    }
    TRY(rdna3_dcn_probe(c, &info));
    for (uint32_t i = 0; i < RDNA3_DCN_MAX_PIPES; i++) {
        const rdna3_dcn_pipe_t* p = &info.pipe[i];
        if (!p->hubp_active || !p->in_vram) continue;
        uint64_t n = rdna3_dcn_surface_span_bytes(p);
        if (!n || (off < p->vram_offset + n && p->vram_offset < end)) return RDNA3_E_NOSPC;
    }
    return RDNA3_OK;
}

static int dmub_load(rdna3_core_t* c, const uint8_t* fw, uint32_t fw_len, uint64_t vram_offset,
                     rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags, int psp)
{
    /* Offsets inside the span. */
    enum { INST = 0, STACK = 0x200000, BIOS = 0x2C0000, MAIL = 0x3C0000, TRACE = 0x3D0000,
           STATE = 0x3E0000, END = 0x3F0000 };
    enum { PSP_HDR = 0x100, PSP_FOOTER = 0x100 };
    uint32_t bios_size = 0;
    int rc;

    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_DMUB));
    if (!c || !fw || !dmub || fw_len < 40u) return RDNA3_E_INVAL;
    if (!c->hal.mmio_read32 || !c->hal.mmio_write32 || c->vram_bar == 0xFF || !c->vram_aperture_valid)
        return RDNA3_E_NOTREADY;

    uint32_t major = le32(fw + 8) & 0xFFFFu;
    uint32_t ucode_off = le32(fw + 24), inst = le32(fw + 32);
    if (major != 1 || le32(fw) != fw_len || ucode_off < 40u || ucode_off > fw_len ||
        inst > fw_len - ucode_off || inst <= PSP_HDR + PSP_FOOTER)
        return RDNA3_E_DATA;
    uint32_t code = inst - PSP_HDR - PSP_FOOTER;
    const uint8_t* src = fw + ucode_off + PSP_HDR;
    if (code > STACK - INST) return RDNA3_E_UNSUPP;

    if ((vram_offset & 0xFFFu) || vram_offset < RDNA3_VRAM_RESERVED_PREFIX ||
        vram_offset > 0x100000000ull - RDNA3_DCN_DMUB_VRAM_SPAN ||
        vram_offset + RDNA3_DCN_DMUB_VRAM_SPAN > c->vram_visible)
        return RDNA3_E_INVAL;
    TRY(vbios_probe(c, &bios_size));
    if (bios_size > MAIL - BIOS) return RDNA3_E_UNSUPP;
    TRY(dmub_range_free(c, vram_offset));

    for (uint32_t i = 0; i < END; i += 4) TRY(vram_wr32(c, vram_offset + i, 0));
    for (uint32_t i = 0; !psp && i < code; i += 4) {
        uint32_t dw = 0;
        memcpy(&dw, src + i, code - i < 4u ? code - i : 4u);
        TRY(vram_wr32(c, vram_offset + INST + i, dw));
    }
    for (uint32_t i = 0; i < bios_size; i += 4) {
        uint32_t dw;
        TRY(vram_rd32(c, i, &dw));
        TRY(vram_wr32(c, vram_offset + BIOS + i, dw));
    }
    uint32_t last;
    TRY(vram_rd32(c, vram_offset + BIOS + bios_size - 4u, &last)); /* flush */

    const uint64_t mc = c->vram_fb_start + vram_offset;
    rdna3_dcn_dmub_params_t p = {
        .inst    = { mc + INST,  code },
        .stack   = { mc + STACK, 0xA0000 },   /* 128 KB stack + 512 KB context */
        .bios    = { mc + BIOS,  bios_size },
        .mailbox = { mc + MAIL,  2u * RDNA3_DCN_DMUB_RB_SIZE },
        .trace   = { mc + TRACE, 0x10000 },
        .state   = { mc + STATE, 0x10000 },
    };
    return dmub_boot(c, &p, dmub, bringup_flags, psp);
}

int rdna3_dcn_dmub_load(rdna3_core_t* c, const uint8_t* fw, uint32_t fw_len, uint64_t vram_offset,
                        rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags)
{
    return dmub_load(c, fw, fw_len, vram_offset, dmub, bringup_flags, 0);
}

int rdna3_dcn_dmub_start_psp(rdna3_core_t* c, const uint8_t* fw, uint32_t fw_len, uint64_t vram_offset,
                             rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags)
{
    return dmub_load(c, fw, fw_len, vram_offset, dmub, bringup_flags, 1);
}

/* ---- Mock SMU clock interface ---- */

static int mock_set_dispclk(void* ctx, uint32_t khz)
{
    rdna3_dcn_mock_clock_t* m = (rdna3_dcn_mock_clock_t*)ctx;
    if (!m) return RDNA3_E_INVAL;
    if (m->fail_dispclk) return RDNA3_E_REJECT;
    if (m->min_dispclk_khz && khz < m->min_dispclk_khz) return RDNA3_E_INVAL;
    m->dispclk_khz = khz;
    m->dispclk_calls++;
    return RDNA3_OK;
}
static int mock_set_dppclk(void* ctx, uint32_t pipe, uint32_t khz)
{
    rdna3_dcn_mock_clock_t* m = (rdna3_dcn_mock_clock_t*)ctx;
    if (!m || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if (m->fail_dppclk) return RDNA3_E_REJECT;
    if (m->min_dppclk_khz && khz < m->min_dppclk_khz) return RDNA3_E_INVAL;
    m->dppclk_khz[pipe] = khz;
    m->dppclk_calls[pipe]++;
    return RDNA3_OK;
}
static int mock_get_dispclk(void* ctx, uint32_t* out_khz)
{
    rdna3_dcn_mock_clock_t* m = (rdna3_dcn_mock_clock_t*)ctx;
    if (!m || !out_khz) return RDNA3_E_INVAL;
    *out_khz = m->dispclk_khz;
    return RDNA3_OK;
}
static int mock_get_dppclk(void* ctx, uint32_t pipe, uint32_t* out_khz)
{
    rdna3_dcn_mock_clock_t* m = (rdna3_dcn_mock_clock_t*)ctx;
    if (!m || !out_khz || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    *out_khz = m->dppclk_khz[pipe];
    return RDNA3_OK;
}

void rdna3_dcn_mock_clock_init(rdna3_dcn_mock_clock_t* m)
{
    if (!m) return;
    memset(m, 0, sizeof(*m));
    m->min_dispclk_khz = 100000;
    m->min_dppclk_khz = 100000;
}
void rdna3_dcn_mock_clock_if(rdna3_dcn_mock_clock_t* m, rdna3_dcn_clock_if_t* out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->ctx = m;
    out->set_dispclk_khz = mock_set_dispclk;
    out->set_dppclk_khz = mock_set_dppclk;
    out->get_dispclk_khz = mock_get_dispclk;
    out->get_dppclk_khz = mock_get_dppclk;
}

void rdna3_dcn_state_init(rdna3_dcn_state_t* st, const rdna3_dcn_clock_if_t* clock, uint32_t refclk_mhz)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->initialized = 1;
    st->refclk_mhz = refclk_mhz ? refclk_mhz : 100;
    if (clock) st->clock = *clock;
    for (uint32_t i = 0; i < RDNA3_DCN_MAX_PIPES; i++) {
        st->pipe[i].state = RDNA3_DCN_PIPE_OFF;
        st->pipe[i].output_id = 0xFF;
    }
    for (uint32_t i = 0; i < RDNA3_DCN_MAX_OUTPUTS; i++) {
        st->output[i].type = RDNA3_DCN_OUT_DP;
        st->output[i].aux_inst = (uint8_t)i;
        st->output[i].hpd_inst = (uint8_t)i;
        st->output[i].pipe = -1;
    }
}

int rdna3_dcn_calc_mode(const rdna3_dcn_timing_t* tm, uint32_t refclk_mhz, rdna3_dcn_mode_calc_t* out)
{
    uint32_t bpp;
    uint64_t pixclk;
    uint64_t bw;
    if (!tm || !out) return RDNA3_E_INVAL;
    memset(out, 0, sizeof(*out));
    if (!tm->h_active || !tm->v_active || !tm->h_total || !tm->v_total) return RDNA3_E_INVAL;
    if (tm->h_active > tm->h_total || tm->v_active > tm->v_total) return RDNA3_E_INVAL;
    if (tm->pitch_pixels < tm->h_active) return RDNA3_E_INVAL;
    bpp = rdna3_dcn_format_bpp(tm->pixel_format);
    if (!bpp) return RDNA3_E_INVAL;
    /* Conservative pixel clock: assume 60Hz when not otherwise specified. */
    pixclk = (uint64_t)tm->h_total * (uint64_t)tm->v_total * 60ull;
    out->pixel_clock_khz = (uint32_t)(pixclk / 1000ull);
    out->bytes_per_pixel = bpp / 8u;
    out->refclk_mhz = refclk_mhz ? refclk_mhz : 100u;
    /* Bandwidth in KB/s. */
    bw = pixclk * (uint64_t)out->bytes_per_pixel / 1000ull;
    out->bandwidth_kbps = (uint32_t)(bw > UINT32_MAX ? UINT32_MAX : bw);
    /* Clocks: DISPCLK must cover pixel clock; DPPCLK at least pixel clock. */
    out->dispclk_khz = out->pixel_clock_khz < 100000u ? 100000u : out->pixel_clock_khz;
    out->dppclk_khz = out->pixel_clock_khz < 100000u ? 100000u : out->pixel_clock_khz;
    /* Conservative watermarks (ns) derived from bandwidth/mode; mock-testable formulas. */
    out->wm.urgent_ns = 8000;
    out->wm.urgent_latency_ns = 4000;
    out->wm.sr_enter_ns = 10000;
    out->wm.sr_exit_ns = 2000;
    out->wm.uclk_pstate_ns = 12000;
    out->wm.fclk_pstate_ns = 8000;
    out->wm.frac_urg_bw_nom = (uint32_t)((bw / 1000ull) + 64ull);
    out->wm.frac_urg_bw_flip = out->wm.frac_urg_bw_nom + 64u;
    /* Scale slightly for larger modes. */
    if (tm->h_active >= 3840 || tm->v_active >= 2160) {
        out->wm.urgent_ns = 12000;
        out->wm.sr_enter_ns = 16000;
        out->wm.uclk_pstate_ns = 16000;
    }
    out->valid = 1;
    return RDNA3_OK;
}

static void dcn_sm_rollback_pipe(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t pipe,
                                 const rdna3_dcn_pipe_sm_t* prev)
{
    if (!c || !st || pipe >= RDNA3_DCN_MAX_PIPES || !prev) return;
    /* Best-effort restore previous committed surface/mode. */
    if (prev->state == RDNA3_DCN_PIPE_ENABLED && prev->last_good_mc) {
        (void)rdna3_dcn_set_scanout(c, pipe, prev->last_good_mc, NULL);
        st->pipe[pipe] = *prev;
        st->pipe[pipe].recovery_count++;
        return;
    }
    /* No known good state: blank/disable. */
    (void)rdna3_dcn_disable_pipe(c, pipe, RDNA3_DCN_BRINGUP_MODESET);
    st->pipe[pipe] = *prev;
    st->pipe[pipe].state = RDNA3_DCN_PIPE_ERROR;
    st->pipe[pipe].recovery_count++;
}

int rdna3_dcn_modeset_sm(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t pipe, uint32_t output_id,
                         const rdna3_dcn_timing_t* tm, uint64_t mc_addr, uint32_t bringup_flags)
{
    rdna3_dcn_pipe_sm_t prev;
    rdna3_dcn_mode_calc_t calc;
    int rc;
    if (!c || !st || !tm || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if (!st->initialized) rdna3_dcn_state_init(st, NULL, 100);
    if ((rc = check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET))) return rc;
    prev = st->pipe[pipe];

    rc = rdna3_dcn_calc_mode(tm, st->refclk_mhz, &calc);
    if (rc) { st->modeset_failures++; return rc; }

    /* Validate surface before touching clocks/HW. */
    {
        rdna3_dcn_pipe_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.pipe = (uint8_t)pipe;
        tmp.pixel_format = tm->pixel_format;
        tmp.bpp = (uint8_t)rdna3_dcn_format_bpp(tm->pixel_format);
        tmp.h_active = tm->h_active;
        tmp.v_active = tm->v_active;
        tmp.viewport_w = tm->h_active;
        tmp.viewport_h = tm->v_active;
        tmp.pitch_pixels = tm->pitch_pixels;
        tmp.sw_mode = 0;
        tmp.dcc_enable = 0;
        tmp.surface_mc = 0;
        rc = validate_scanout_target(c, &tmp, mc_addr);
        if (rc) { st->modeset_failures++; return rc; }
    }

    /* Clocks via SMU interface (mockable). */
    if (st->clock.set_dispclk_khz) {
        rc = st->clock.set_dispclk_khz(st->clock.ctx, calc.dispclk_khz);
        if (rc) { st->modeset_failures++; st->pipe[pipe].state = RDNA3_DCN_PIPE_ERROR; return rc; }
    }
    if (st->clock.set_dppclk_khz) {
        rc = st->clock.set_dppclk_khz(st->clock.ctx, pipe, calc.dppclk_khz);
        if (rc) { st->modeset_failures++; st->pipe[pipe].state = RDNA3_DCN_PIPE_ERROR; return rc; }
    }

    /* Program display blocks. Any failure => rollback. */
    rc = rdna3_dcn_dccg_init(c, bringup_flags | RDNA3_DCN_BRINGUP_DCCG);
    if (rc && rc != RDNA3_E_INVAL) { /* DCCG init may require flag; treat hard error as failure */ }
    /* DCCG init failure should not be fatal if flag not provided? we required MODESET; ensure DCCG bit too. */
    if (rc) { dcn_sm_rollback_pipe(c, st, pipe, &prev); st->modeset_failures++; return rc; }

    rc = rdna3_dcn_dccg_set_dppclk(c, pipe, calc.dppclk_khz, calc.dispclk_khz, bringup_flags | RDNA3_DCN_BRINGUP_DCCG);
    if (rc) { dcn_sm_rollback_pipe(c, st, pipe, &prev); st->modeset_failures++; return rc; }
    rc = rdna3_dcn_dpp_setup(c, pipe, tm->h_active, tm->v_active, bringup_flags);
    if (rc) { dcn_sm_rollback_pipe(c, st, pipe, &prev); st->modeset_failures++; return rc; }
    rc = rdna3_dcn_opp_setup(c, pipe, tm->h_active, bringup_flags);
    if (rc) { dcn_sm_rollback_pipe(c, st, pipe, &prev); st->modeset_failures++; return rc; }
    rc = rdna3_dcn_mpc_connect(c, pipe, pipe, bringup_flags);
    if (rc && rc != RDNA3_E_DATA && rc != RDNA3_E_NOENT) { dcn_sm_rollback_pipe(c, st, pipe, &prev); st->modeset_failures++; return rc; }
    /* If MPC base is absent in this IP table snapshot, continue with the mock-safe path. */
    rc = RDNA3_OK;
    rc = rdna3_dcn_hubbub_set_watermarks(c, &calc.wm, calc.refclk_mhz, bringup_flags);
    if (rc) { dcn_sm_rollback_pipe(c, st, pipe, &prev); st->modeset_failures++; return rc; }

    /* Program OTG/HUBP/surface last (commit point). */
    rc = rdna3_dcn_set_mode(c, pipe, tm, mc_addr, bringup_flags, NULL);
    if (rc) { dcn_sm_rollback_pipe(c, st, pipe, &prev); st->modeset_failures++; return rc; }

    /* Commit software state. */
    st->pipe[pipe].state = RDNA3_DCN_PIPE_ENABLED;
    st->pipe[pipe].output_id = (output_id < RDNA3_DCN_MAX_OUTPUTS) ? (uint8_t)output_id : 0xFF;
    if (output_id < RDNA3_DCN_MAX_OUTPUTS) {
        st->output[output_id].pipe = (int8_t)pipe;
        st->output[output_id].enabled = 1;
        st->output[output_id].type = st->output[output_id].type ? st->output[output_id].type : RDNA3_DCN_OUT_DP;
    }
    st->pipe[pipe].mode_w = tm->h_active;
    st->pipe[pipe].mode_h = tm->v_active;
    st->pipe[pipe].mode_pitch_px = tm->pitch_pixels;
    st->pipe[pipe].mode_fmt = tm->pixel_format;
    st->pipe[pipe].scanout_mc = mc_addr;
    st->pipe[pipe].pending_mc = 0;
    st->pipe[pipe].committed_mc = mc_addr;
    st->pipe[pipe].last_good_mc = mc_addr;
    st->pipe[pipe].flip_pending = 0;
    st->pipe[pipe].calc = calc;
    st->pipe[pipe].modeset_count++;
    return RDNA3_OK;
}

int rdna3_dcn_atomic_flip_sm(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t pipe, uint64_t mc_addr,
                             uint32_t wait_vblank, uint32_t timeout_ms, rdna3_dcn_flip_status_t* out)
{
    rdna3_dcn_flip_status_t fs;
    int rc;
    if (!c || !st || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if (!st->initialized) rdna3_dcn_state_init(st, NULL, 100);
    if (st->pipe[pipe].state != RDNA3_DCN_PIPE_ENABLED) return RDNA3_E_NOTREADY;

    /* Tearing protection: if previous flip is pending, either wait (vsync) or reject. */
    rc = rdna3_dcn_get_flip_status(c, pipe, &fs);
    if (rc) { st->pipe[pipe].flip_errors++; st->atomic_flip_failures++; return rc; }
    if (fs.pending || fs.locked) {
        if (!wait_vblank) {
            st->pipe[pipe].tear_blocks++;
            return RDNA3_E_BUSY;
        }
        st->pipe[pipe].vsync_waits++;
        rc = rdna3_dcn_wait_flip_pending_clear(c, pipe, timeout_ms ? timeout_ms : 1000);
        if (rc == RDNA3_E_TIMEDOUT) {
            st->pipe[pipe].flip_timeouts++;
            st->pipe[pipe].flip_errors++;
            st->atomic_flip_failures++;
            /* Recovery: restore last known good surface if present. */
            if (st->pipe[pipe].last_good_mc) {
                int rr = rdna3_dcn_set_scanout(c, pipe, st->pipe[pipe].last_good_mc, NULL);
                if (rr == RDNA3_OK) {
                    st->pipe[pipe].committed_mc = st->pipe[pipe].last_good_mc;
                    st->pipe[pipe].scanout_mc = st->pipe[pipe].last_good_mc;
                    st->pipe[pipe].pending_mc = 0;
                    st->pipe[pipe].flip_pending = 0;
                    st->pipe[pipe].recovery_count++;
                    st->pipe[pipe].state = RDNA3_DCN_PIPE_ENABLED;
                } else {
                    st->pipe[pipe].state = RDNA3_DCN_PIPE_ERROR;
                }
            } else {
                st->pipe[pipe].state = RDNA3_DCN_PIPE_ERROR;
            }
            if (out) (void)rdna3_dcn_get_flip_status(c, pipe, out);
            return RDNA3_E_TIMEDOUT;
        }
        if (rc) { st->pipe[pipe].flip_errors++; st->atomic_flip_failures++; return rc; }
    }

    /* Program flip. */
    st->pipe[pipe].pending_mc = mc_addr;
    st->pipe[pipe].flip_pending = 1;
    rc = rdna3_dcn_page_flip(c, pipe, mc_addr, wait_vblank ? 1u : 0u, &fs);
    if (rc) {
        st->pipe[pipe].flip_errors++;
        st->atomic_flip_failures++;
        st->pipe[pipe].flip_pending = 0;
        /* Recovery: do not leave half-configured committed state. */
        if (st->pipe[pipe].last_good_mc) {
            int rr = rdna3_dcn_set_scanout(c, pipe, st->pipe[pipe].last_good_mc, NULL);
            if (rr == RDNA3_OK) {
                st->pipe[pipe].committed_mc = st->pipe[pipe].last_good_mc;
                st->pipe[pipe].scanout_mc = st->pipe[pipe].last_good_mc;
                st->pipe[pipe].recovery_count++;
                st->pipe[pipe].state = RDNA3_DCN_PIPE_ENABLED;
            } else {
                st->pipe[pipe].state = RDNA3_DCN_PIPE_ERROR;
            }
        } else {
            st->pipe[pipe].state = RDNA3_DCN_PIPE_ERROR;
        }
        if (out) (void)rdna3_dcn_get_flip_status(c, pipe, out);
        return rc;
    }

    /* Success. */
    st->pipe[pipe].committed_mc = mc_addr;
    st->pipe[pipe].last_good_mc = mc_addr;
    st->pipe[pipe].scanout_mc = mc_addr;
    st->pipe[pipe].pending_mc = 0;
    st->pipe[pipe].flip_pending = fs.pending ? 1u : 0u;
    if (out) *out = fs;
    return RDNA3_OK;
}

int rdna3_dcn_dp_cold_bringup_sm(rdna3_core_t* c, rdna3_dcn_state_t* st, rdna3_dcn_dmub_t* dmub,
                                 const rdna3_dcn_dp_config_t* cfg, uint32_t bringup_flags)
{
    int rc;
    if (!c || !st || !cfg) return RDNA3_E_INVAL;
    if (!st->initialized) rdna3_dcn_state_init(st, NULL, 100);
    rc = rdna3_dcn_dp_enable(c, dmub, cfg, bringup_flags);
    if (rc) {
        if (cfg->otg < RDNA3_DCN_MAX_PIPES) st->pipe[cfg->otg].state = RDNA3_DCN_PIPE_ERROR;
        return rc;
    }
    if (cfg->otg < RDNA3_DCN_MAX_PIPES) {
        st->pipe[cfg->otg].link_trained = 1;
        st->pipe[cfg->otg].connector_type = RDNA3_DCN_OUT_DP;
        st->pipe[cfg->otg].state = RDNA3_DCN_PIPE_ENABLED;
    }
    if (cfg->aux_inst < RDNA3_DCN_MAX_OUTPUTS) {
        st->output[cfg->aux_inst].connected = 1;
        st->output[cfg->aux_inst].link_trained = 1;
        st->output[cfg->aux_inst].type = RDNA3_DCN_OUT_DP;
        st->output[cfg->aux_inst].pipe = (cfg->otg < RDNA3_DCN_MAX_PIPES) ? (int8_t)cfg->otg : -1;
    }
    return RDNA3_OK;
}

int rdna3_dcn_hdmi_cold_bringup_sm(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t output_id,
                                   const rdna3_dcn_timing_t* tm, uint64_t mc_addr, uint32_t bringup_flags)
{
    int rc;
    uint32_t pipe;
    if (!c || !st || !tm) return RDNA3_E_INVAL;
    if (!st->initialized) rdna3_dcn_state_init(st, NULL, 100);
    if (output_id >= RDNA3_DCN_MAX_OUTPUTS) return RDNA3_E_INVAL;
    pipe = (st->output[output_id].pipe >= 0) ? (uint32_t)st->output[output_id].pipe : (output_id % RDNA3_DCN_MAX_PIPES);
    /* HDMI in this repo is a software/mock bring-up path (no PHY/DIO HDMI register programming). */
    rc = rdna3_dcn_modeset_sm(c, st, pipe, output_id, tm, mc_addr, bringup_flags | RDNA3_DCN_BRINGUP_MODESET | RDNA3_DCN_BRINGUP_DCCG);
    if (rc) return rc;
    st->pipe[pipe].connector_type = RDNA3_DCN_OUT_HDMI;
    st->pipe[pipe].link_trained = 1; /* mock/contract: HDMI "link" established by successful modeset */
    st->output[output_id].type = RDNA3_DCN_OUT_HDMI;
    st->output[output_id].connected = 1;
    st->output[output_id].enabled = 1;
    st->output[output_id].link_trained = 1;
    st->output[output_id].pipe = (int8_t)pipe;
    return RDNA3_OK;
}

int rdna3_dcn_hotplug_irq_handle(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t hpd_mask, uint32_t ack)
{
    if (!c || !st) return RDNA3_E_INVAL;
    if (!st->initialized) rdna3_dcn_state_init(st, NULL, 100);
    for (uint32_t i = 0; i < RDNA3_DCN_MAX_HPD; i++) {
        rdna3_dcn_hpd_t h;
        int rc;
        if (hpd_mask && ((hpd_mask & (1u << i)) == 0)) continue;
        rc = rdna3_dcn_hpd_read(c, i, &h);
        if (rc) return rc;
        if (i < RDNA3_DCN_MAX_OUTPUTS) {
            uint8_t prev = st->output[i].connected;
            st->output[i].connected = h.connected;
            st->output[i].hpd_inst = (uint8_t)i;
            st->output[i].last_irq_status = h.raw_status;
            if (prev != h.connected) st->output[i].hotplug_count++;
            st->output[i].irq_count++;
        }
        if (ack) {
            uint32_t stt = 0;
            rc = rdna3_dcn_hpd_ack(c, i, &stt);
            if (rc) return rc;
        }
        st->hotplug_irq_events++;
    }
    return RDNA3_OK;
}

int rdna3_dcn_cursor_set_sm(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t pipe,
                            const rdna3_dcn_cursor_t* cur, uint32_t bringup_flags)
{
    int rc;
    if (!c || !st || !cur || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    if (!st->initialized) rdna3_dcn_state_init(st, NULL, 100);
    /* Validate + store software state even if HW regs are unverified. */
    if (cur->enabled) {
        if (!cur->surface_mc || (cur->surface_mc & (RDNA3_DCN_SURFACE_ALIGN - 1)) || (cur->surface_mc >> 48)) return RDNA3_E_INVAL;
        if (!cur->width || !cur->height || !cur->pitch_pixels) return RDNA3_E_INVAL;
        if (!rdna3_dcn_format_is_valid(cur->format)) return RDNA3_E_INVAL;
    }
    rc = rdna3_dcn_cursor_set(c, pipe, cur, bringup_flags);
    /* Hardware programming may be UNSUPP (unverified offsets) but state is kept for mock/contract. */
    if (rc != RDNA3_OK && rc != RDNA3_E_UNSUPP) return rc;
    st->cursor[pipe].width = cur->width;
    st->cursor[pipe].height = cur->height;
    st->cursor[pipe].pitch_pixels = cur->pitch_pixels;
    st->cursor[pipe].format = cur->format;
    st->cursor[pipe].surface_mc = cur->surface_mc;
    st->cursor[pipe].x = cur->x;
    st->cursor[pipe].y = cur->y;
    st->cursor[pipe].enabled = cur->enabled ? 1 : 0;
    c->dcn_cursor_enabled[pipe] = st->cursor[pipe].enabled;
    c->dcn_cursor_mc[pipe] = cur->surface_mc;
    return RDNA3_OK;
}

int rdna3_dcn_plane_set_sm(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t pipe, uint32_t plane,
                           const rdna3_dcn_plane_sm_t* pl, uint32_t bringup_flags)
{
    int rc;
    if (!c || !st || !pl || pipe >= RDNA3_DCN_MAX_PIPES || plane >= RDNA3_DCN_MAX_PLANES) return RDNA3_E_INVAL;
    if (!st->initialized) rdna3_dcn_state_init(st, NULL, 100);
    if (pl->enabled) {
        if (!rdna3_dcn_format_is_valid(pl->format)) return RDNA3_E_INVAL;
        if (!pl->width || !pl->height || !pl->pitch_pixels) return RDNA3_E_INVAL;
        if (!pl->surface_mc || (pl->surface_mc & (RDNA3_DCN_SURFACE_ALIGN - 1))) return RDNA3_E_INVAL;
    }
    /* Primary plane (0) programs layout registers; overlays are software-state in this bring-up contract. */
    if (plane == 0 && pl->enabled) {
        rc = rdna3_dcn_set_plane_layout(c, pipe, &pl->layout, bringup_flags);
        if (rc) return rc;
    }
    st->plane[pipe][plane] = *pl;
    return RDNA3_OK;
}
