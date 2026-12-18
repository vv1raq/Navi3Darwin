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

/* Reads one pipe. *gone is set when the first register reads all ones. */
static int read_pipe(rdna3_core_t* c, uint32_t base, uint32_t p, rdna3_dcn_pipe_t* o, int* gone)
{
    uint32_t ctl, v, hbs, vbs, cfg, vp, cntl, pitch, lo, hi;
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
    if ((rc = rd(c, base, RDNA3_DCN_HUBP_DCSURF_PRI_VIEWPORT_DIMENSION(p), &vp))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_PITCH(p), &pitch))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(p), &lo))) return rc;
    if ((rc = rd(c, base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(p), &hi))) return rc;

    o->pixel_format = FLD(cfg, DCSURF_SURFACE_CONFIG__SURFACE_PIXEL_FORMAT);
    o->bpp = (uint8_t)rdna3_dcn_format_bpp(o->pixel_format);
    o->viewport_w = FLD(vp, DCSURF_PRI_VIEWPORT_DIMENSION__PRI_VIEWPORT_WIDTH);
    o->viewport_h = FLD(vp, DCSURF_PRI_VIEWPORT_DIMENSION__PRI_VIEWPORT_HEIGHT);
    o->pitch_pixels = FLD(pitch, DCSURF_SURFACE_PITCH__PITCH) + 1;      /* register holds pitch - 1 */
    o->surface_mc = ((uint64_t)FLD(hi, DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH__PRIMARY_SURFACE_ADDRESS_HIGH) << 32) | lo;

    o->hubp_active = !(cntl & RDNA3_DCN_M_DCHUBP_CNTL__HUBP_BLANK_EN) && o->surface_mc != 0;

    if (o->hubp_active && c->vram_aperture_valid && o->surface_mc >= c->vram_fb_start) {
        uint64_t vram_bytes = (uint64_t)c->ip_info.vramSizeMB << 20;
        uint64_t off = o->surface_mc - c->vram_fb_start;
        uint64_t size = (uint64_t)o->pitch_pixels * (o->bpp / 8u) * (o->v_active ? o->v_active : o->viewport_h);
        if (off < vram_bytes) {
            o->in_vram = 1;
            o->vram_offset = off;
            o->cpu_visible = o->bpp && size && off + size <= c->vram_visible;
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

    /* The MC address is consumed directly by HUBP. Accept only the BAR0-visible
     * VRAM aperture whose base/extent were discovered by the GMC probe. This
     * implementation has no authoritative GART MC-range registry, so unknown
     * addresses (including arbitrary system-memory/GART addresses) are rejected.
     * Validate the complete current scanout footprint, not just its first byte. */
    uint64_t rows = cur.v_active ? cur.v_active : cur.viewport_h;
    uint64_t cols = cur.pitch_pixels;
    uint64_t bytes_per_pixel = cur.bpp / 8u;
    if (!bytes_per_pixel || !rows || !cols || cols > UINT64_MAX / bytes_per_pixel)
        return RDNA3_E_INVAL;
    uint64_t row_bytes = cols * bytes_per_pixel;
    if (rows > UINT64_MAX / row_bytes) return RDNA3_E_INVAL;
    uint64_t span = rows * row_bytes;
    int in_vram = c->vram_aperture_valid && c->vram_visible &&
                  mc_addr >= c->vram_fb_start &&
                  mc_addr - c->vram_fb_start < c->vram_visible &&
                  span <= c->vram_visible - (mc_addr - c->vram_fb_start);
    int in_gart = c->gart_aperture_valid && mc_addr >= c->gart_start &&
                  mc_addr <= c->gart_end && span - 1u <= c->gart_end - mc_addr;
    if (!in_vram && !in_gart) return RDNA3_E_INVAL;

    /* Re-pointing a pipe at the surface it already scans out is a no-op: allow it
     * even if the layout has an overlapping reservation (e.g. a scratch page that
     * was carved inside the firmware's framebuffer range). */
    const int same_surface = (mc_addr == cur.surface_mc);

    /* Single source of truth: reject moves into reserved VRAM regions. */
    if (in_vram && !same_surface) {
        uint64_t off = mc_addr - c->vram_fb_start;
        if (c->vram_layout) {
            const rdna3_vram_layout_t* l = c->vram_layout;
            for (uint32_t i = 0; i < l->count; i++) {
                const rdna3_vram_region_t* r = &l->region[i];
                uint64_t r_end;
                if (r->kind == (uint8_t)RDNA3_VRAM_REGION_GART || !r->size) continue;
                /* Allow overlap with this pipe's own current scanout reservation. */
                if (r->kind == (uint8_t)RDNA3_VRAM_REGION_SCANOUT && r->id == (uint8_t)pipe)
                    continue;
                r_end = r->offset + r->size;
                if (off < r_end && r->offset < off + span)
                    return RDNA3_E_NOSPC;
            }
        } else {
            /* Legacy fallback: scanout reservations from core. */
            for (uint32_t i = 0; i < c->vram_reserved_count && i < 4u; i++) {
                uint64_t rstart = c->vram_reserved[i].offset;
                uint64_t rsize = c->vram_reserved[i].size;
                if (!rsize || rstart > UINT64_MAX - rsize) continue;
                if (i == pipe) continue;
                if (off < rstart + rsize && rstart < off + span)
                    return RDNA3_E_NOSPC;
            }
        }
    }

    uint32_t reg_fc = RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe);
    if ((rc = rd(c, l.base, reg_fc, &fc))) return rc;
    if (fc & RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK) return RDNA3_E_NOTREADY; /* someone else holds it */

    /* Lock, write HIGH then LOW (LOW arms the update), unlock. The lock is dropped on failure too. */
    if ((rc = wr(c, l.base, reg_fc, fc | RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK))) return rc;
    rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(pipe), (uint32_t)(mc_addr >> 32));
    if (!rc) rc = wr(c, l.base, RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(pipe), (uint32_t)mc_addr);
    rc2 = wr(c, l.base, reg_fc, fc & ~RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK);
    if (rc) return rc;
    if (rc2) return rc2;

    if (out_pipe && (rc = read_pipe(c, l.base, pipe, out_pipe, &gone))) return rc;
    return RDNA3_OK;
}


