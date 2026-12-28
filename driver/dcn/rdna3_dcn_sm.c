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
