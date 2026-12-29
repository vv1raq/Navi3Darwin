/* Display mode timing: recomputes mode-dependent register values for modes
 * other than the 1920x1080@60 baseline capture (see rdna3_dcn_replay.c). */

#include "mode_timing.h"
#include <string.h>

static const struct navi3_mode k_base = {148500, 1920, 88, 44, 148, 2200, 1080, 4, 5, 36, 1125, 1, 1, 0, 16, 60};

static uint32_t sat32(uint64_t v)
{
    return v > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)v;
}

/* base * num / den, rounded to nearest, in 64 bits. */
static uint32_t scale(uint32_t base, uint64_t num, uint64_t den)
{
    if (!den) return base;
    return sat32(((uint64_t)base * num + den / 2) / den);
}

/* Line-time ratio mode / base: (htotal / pclk) / (base.htotal / base.pclk). */
static uint32_t by_line(uint32_t base, const struct navi3_mode* m)
{
    return scale(base, (uint64_t)m->h_total * k_base.pclk_khz,
                       (uint64_t)k_base.h_total * m->pclk_khz);
}

/* Pixel-clock ratio: base.pclk / pclk. */
static uint32_t by_inv_pclk(uint32_t base, const struct navi3_mode* m)
{
    return scale(base, k_base.pclk_khz, m->pclk_khz);
}

/* Time to fetch one line of active pixels, relative to the baseline. */
static uint32_t by_active(uint32_t base, const struct navi3_mode* m)
{
    return scale(base, (uint64_t)m->h_active * k_base.pclk_khz,
                       (uint64_t)k_base.h_active * m->pclk_khz);
}

/* Dentist divider code (DID) -> divider in quarter steps. */
static uint32_t units_from_did(uint32_t did)
{
    if (did < 0x08) did = 0x08;
    if (did < 0x40) return 8 + (did - 0x08);
    if (did < 0x60) return 64 + 2 * (did - 0x40);
    if (did < 0x7e) return 128 + 4 * (did - 0x60);
    return 248 + 264 * (did - 0x7e);
}

/* Largest code whose divider is not above `units` (clock not below request). */
static uint32_t did_from_units(uint32_t units)
{
    if (units <= 8) return 0x08;
    if (units < 64) return 0x08 + (units - 8);
    if (units < 128) return 0x40 + (units - 64) / 2;
    if (units < 248) return 0x60 + (units - 128) / 4;
    return 0x7e;
}

#define K_DENTIST_VCO_QUARTER_KHZ (4ull * 4300000)   /* 4.3 GHz VCO, quarter steps */

uint32_t navi3_dispclk_register(uint32_t current, const struct navi3_mode* mode, int* changed)
{
    uint32_t cur_did = (current >> 24) & 0x7F;
    uint64_t cur_khz = K_DENTIST_VCO_QUARTER_KHZ / units_from_did(cur_did);
    uint64_t need_khz = (uint64_t)mode->pclk_khz * 10175 / 10000;   /* 1.75% headroom */
    *changed = 0;
    if (cur_khz >= need_khz || !need_khz) return current;
    uint32_t did = did_from_units((uint32_t)(K_DENTIST_VCO_QUARTER_KHZ / need_khz));
    *changed = 1;
    return (did << 24) | (current & 0x00FF0000u) | (did << 8) | did;
}

uint32_t navi3_dispclk_khz(uint32_t value)
{
    return (uint32_t)(K_DENTIST_VCO_QUARTER_KHZ / units_from_did(value & 0x7F));
}

const struct navi3_mode* navi3_base_mode(void) { return &k_base; }

unsigned navi3_pitch_pixels(unsigned width) { return (width + 63u) & ~63u; }

int navi3_mode_register(const char* name, uint32_t base_value,
                        const struct navi3_mode_ctx* ctx, uint32_t* out)
{
    const struct navi3_mode* m;
    if (!name || !ctx || !ctx->mode || !out) return 0;
    m = ctx->mode;

    /* OTG timing */
    /* OTG timing: the replay capture uses short names ("OTG_H_TOTAL") while the
     * pipe-specific names carry the instance ("OTG0_OTG_H_TOTAL"). Accept both. */
    if (strcmp(name, "OTG0_OTG_H_TOTAL") == 0 || strcmp(name, "OTG_H_TOTAL") == 0) {
        *out = ((uint32_t)(m->h_total - 1) << 16) | (uint32_t)(m->h_active - 1);
        return 1;
    }
    if (strcmp(name, "OTG0_OTG_H_BLANK_START_END") == 0 ||
        strcmp(name, "OTG_H_BLANK_START_END") == 0) {
        *out = (((uint32_t)m->h_total - 1) << 16) | (uint32_t)m->h_active;
        return 1;
    }
    if (strcmp(name, "OTG0_OTG_H_SYNC_A") == 0 || strcmp(name, "OTG_H_SYNC_A") == 0) {
        uint32_t start = (uint32_t)m->h_active + m->h_fp;
        *out = ((start + m->h_sync - 1) << 16) | start;
        return 1;
    }
    if (strcmp(name, "OTG0_OTG_H_SYNC_A_CNTL") == 0 ||
        strcmp(name, "OTG_H_SYNC_A_CNTL") == 0) {
        *out = base_value & ~0x1u;
        if (!m->h_sync_pos) *out |= 0x1u;
        return 1;
    }
    if (strcmp(name, "OTG0_OTG_V_TOTAL") == 0 || strcmp(name, "OTG_V_TOTAL") == 0) {
        *out = ((uint32_t)(m->v_total - 1) << 16) | (uint32_t)(m->v_active - 1);
        return 1;
    }
    if (strcmp(name, "OTG0_OTG_V_BLANK_START_END") == 0 ||
        strcmp(name, "OTG_V_BLANK_START_END") == 0) {
        *out = (((uint32_t)m->v_total - 1) << 16) | (uint32_t)m->v_active;
        return 1;
    }
    if (strcmp(name, "OTG0_OTG_V_SYNC_A") == 0 || strcmp(name, "OTG_V_SYNC_A") == 0) {
        uint32_t start = (uint32_t)m->v_active + m->v_fp;
        *out = ((start + m->v_sync - 1) << 16) | start;
        return 1;
    }
    if (strcmp(name, "OTG0_OTG_V_SYNC_A_CNTL") == 0 ||
        strcmp(name, "OTG_V_SYNC_A_CNTL") == 0) {
        *out = base_value & ~0x1u;
        if (!m->v_sync_pos) *out |= 0x1u;
        return 1;
    }
    if (strcmp(name, "OTG0_OTG_INTERLACE_CONTROL") == 0) {
        *out = 0;   /* progressive only */
        return 1;
    }

    /* HUBP viewport / surface geometry */
    if (strcmp(name, "HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION") == 0 ||
        strcmp(name, "HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION_C") == 0 ||
        strcmp(name, "HUBP0_DCSURF_SEC_VIEWPORT_DIMENSION") == 0 ||
        strcmp(name, "HUBP0_DCSURF_SEC_VIEWPORT_DIMENSION_C") == 0) {
        *out = ((uint32_t)m->h_active << 16) | (uint32_t)m->v_active;
        return 1;
    }
    if (strcmp(name, "HUBP0_DCSURF_SURFACE_PITCH") == 0 ||
        strcmp(name, "HUBP0_DCSURF_SURFACE_PITCH_C") == 0) {
        *out = (uint32_t)navi3_pitch_pixels(m->h_active);
        return 1;
    }
    if (strcmp(name, "HUBP0_DCSURF_PRI_VIEWPORT_START") == 0 ||
        strcmp(name, "HUBP0_DCSURF_PRI_VIEWPORT_START_C") == 0 ||
        strcmp(name, "HUBP0_DCSURF_SEC_VIEWPORT_START") == 0 ||
        strcmp(name, "HUBP0_DCSURF_SEC_VIEWPORT_START_C") == 0) {
        *out = 0;   /* 1:1, no scaling */
        return 1;
    }

    /* DP M/N and MSA timing scale with the pixel clock. */
    if (strcmp(name, "DP_VID_N") == 0 || strcmp(name, "DP0_DP_VID_N") == 0) {
        *out = by_inv_pclk(base_value, m);
        return 1;
    }
    if (strcmp(name, "DP_VID_M") == 0 || strcmp(name, "DP0_DP_VID_M") == 0) {
        *out = by_inv_pclk(base_value, m);
        return 1;
    }
    if (strncmp(name, "DP_MSA_TIMING_PARAM", 19) == 0) {
        /* MSA params carry H/V timing: recompute like the OTG registers. */
        char buf[32];
        size_t n = strlen(name);
        if (n < sizeof(buf)) {
            memcpy(buf, name, n + 1);
            /* "DP_MSA_TIMING_PARAM1" -> which of the four, 1..4 */
            int idx = buf[19] - '1';
            if (idx >= 0 && idx <= 3) {
                switch (idx) {
                case 1:
                    *out = ((uint32_t)(m->h_active - 1) << 16) | (uint32_t)(m->v_active - 1);
                    break;
                case 2:
                    *out = ((uint32_t)(m->h_total - 1) << 16) | (uint32_t)(m->v_total - 1);
                    break;
                case 3:
                    *out = ((uint32_t)(m->h_active + m->h_fp) << 16) | (uint32_t)(m->v_active + m->v_fp);
                    break;
                default:
                    *out = base_value;
                    break;
                }
                return 1;
            }
        }
    }

    /* Watermarks / delivery counters scale by line time. */
    if (strcmp(name, "HUBPREQ0_DCN_TTU_QOS_WM") == 0 ||
        strcmp(name, "HUBPREQ0_DCN_SURF0_TTU_CNTL0") == 0 ||
        strcmp(name, "HUBPREQ0_DCN_SURF0_TTU_CNTL1") == 0) {
        *out = by_line(base_value, m);
        return 1;
    }

    /* DPG dimensions follow the active area. */
    if (strcmp(name, "DPG_DIMENSIONS") == 0) {
        *out = ((uint32_t)m->h_active << 16) | (uint32_t)m->v_active;
        return 1;
    }
    (void)by_active;   /* kept for HUBP request sizing once captures need it */

    (void)by_active;
    return 0;
}
