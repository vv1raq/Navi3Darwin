#include "rdna3_dcn_internal.h"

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
    pixclk = (uint64_t)tm->h_total * tm->v_total;
    if (pixclk > ((uint64_t)UINT32_MAX * 1000u) / 60u) return RDNA3_E_INVAL;
    pixclk *= 60u;
    out->pixel_clock_khz = (uint32_t)(pixclk / 1000ull);
    out->bytes_per_pixel = bpp / 8u;
    out->refclk_mhz = refclk_mhz ? refclk_mhz : 100u;
    /* Bandwidth in KB/s. */
    bw = pixclk * (uint64_t)out->bytes_per_pixel / 1000ull;
    if (bw > UINT32_MAX) return RDNA3_E_INVAL;
    out->bandwidth_kbps = (uint32_t)bw;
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

int rdna3_dcn_adopt_scanout(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t pipe)
{
    if (!c || !st || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    rdna3_dcn_info_t info;
    int rc = rdna3_dcn_probe(c, &info);
    if (rc) return rc;
    const rdna3_dcn_pipe_t* p = &info.pipe[pipe];
    if (!p->otg_enabled || !p->hubp_active) return RDNA3_E_NOTREADY;
    if (p->sw_mode || p->dcc_enable || !p->bpp) return RDNA3_E_UNSUPP;
    if (!p->h_active || !p->v_active || p->pitch_pixels < p->h_active ||
        p->h_active > p->h_total || p->v_active > p->v_total ||
        (p->surface_mc & (RDNA3_DCN_SURFACE_ALIGN - 1u))) return RDNA3_E_INVAL;
    if ((rc = validate_scanout_target(c, p, p->surface_mc))) return rc;
    rdna3_dcn_flip_status_t fs;
    if ((rc = rdna3_dcn_get_flip_status(c, pipe, &fs))) return rc;
    if (fs.pending || fs.locked || fs.current_mc != p->surface_mc) return RDNA3_E_BUSY;
    if (!st->initialized) rdna3_dcn_state_init(st, NULL, 100);
    rdna3_dcn_pipe_sm_t* dst = &st->pipe[pipe];
    dst->mode_w = p->h_active;
    dst->mode_h = p->v_active;
    dst->mode_fmt = p->pixel_format;
    dst->mode_pitch_px = p->pitch_pixels;
    dst->committed_mc = dst->last_good_mc = dst->scanout_mc = p->surface_mc;
    dst->flip_pending = 0;
    dst->pending_mc = 0;
    dst->calc.valid = 0; /* readback cannot establish the firmware clock policy */
    dst->state = RDNA3_DCN_PIPE_ENABLED;
    return RDNA3_OK;
}

int rdna3_dcn_modeset_sm(rdna3_core_t* c, rdna3_dcn_state_t* st,
                         uint32_t pipe, uint32_t output_id,
                         const rdna3_dcn_timing_t* tm, uint64_t mc_addr,
                         uint32_t bringup_flags)
{
    if (!c || !st || !tm || pipe >= RDNA3_DCN_MAX_PIPES ||
        output_id >= RDNA3_DCN_MAX_OUTPUTS || !mc_addr || (mc_addr >> 48) ||
        (mc_addr & (RDNA3_DCN_SURFACE_ALIGN - 1u)) ||
        !(bringup_flags & RDNA3_DCN_BRINGUP_MODESET)) return RDNA3_E_INVAL;
    rdna3_dcn_mode_calc_t calc;
    int rc = rdna3_dcn_calc_mode(tm, 100, &calc);
    if (rc) return rc;
    /* Cold modeset requires a validated DML configuration and PHY sequence. */
    return RDNA3_E_UNSUPP;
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

    if (st->pipe[pipe].flip_pending) {
        if ((rc = rdna3_dcn_get_flip_status(c, pipe, &fs))) return rc;
        if (fs.pending || fs.locked) return RDNA3_E_BUSY;
        if (fs.current_mc != st->pipe[pipe].pending_mc) return RDNA3_E_IO;
        st->pipe[pipe].last_good_mc = st->pipe[pipe].committed_mc = fs.current_mc;
        st->pipe[pipe].scanout_mc = fs.current_mc;
        st->pipe[pipe].pending_mc = 0;
        st->pipe[pipe].flip_pending = 0;
    }

    /* Program flip. */
    st->pipe[pipe].pending_mc = mc_addr;
    st->pipe[pipe].flip_pending = 1;
    rc = rdna3_dcn_page_flip(c, pipe, mc_addr, wait_vblank ? 1u : 0u, &fs);
    if (rc) {
        st->pipe[pipe].flip_errors++;
        st->atomic_flip_failures++;
        st->pipe[pipe].flip_pending = 0;
        st->pipe[pipe].pending_mc = 0;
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

    if (fs.pending || fs.locked) {
        if (out) *out = fs;
        return RDNA3_OK;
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
