#include "rdna3_n48n_internal.h"
#include "rdna3_dcn.h"

void rdna3_n48n_scanout_set_mode(rdna3_n48n_t* s, uint32_t w, uint32_t h, uint32_t pitch_px,
                                 uint32_t refresh_mhz, uint64_t console_mc)
{
    if (!s) return;
    n48n_lock(s);
    s->scan.mode_valid = (w && h && pitch_px >= w) ? 1u : 0u;
    s->scan.w = w; s->scan.h = h; s->scan.pitch_px = pitch_px;
    s->scan.refresh_mhz = refresh_mhz ? refresh_mhz : 60000u;
    s->scan.console_mc = console_mc;
    if (!s->scan.plane_mc) s->scan.plane_mc = console_mc;
    n48n_unlock(s);
}

void rdna3_n48n_scanout_bind_dcn(rdna3_n48n_t* s, rdna3_core_t* core, uint32_t pipe, uint32_t wait_vblank)
{
    if (!s) return;
    s->scan.dcn_core = core;
    s->scan.dcn_sm = NULL;
    s->scan.dcn_pipe = pipe;
    s->scan.dcn_bound = core ? 1u : 0u;
    s->scan.dcn_wait_vblank = wait_vblank ? 1u : 0u;
    /* When binding, pull a live DCN mode so present() geometry checks are coherent. */
    if (core) {
        rdna3_dcn_info_t info;
        if (rdna3_dcn_probe(core, &info) == RDNA3_OK && pipe < RDNA3_DCN_MAX_PIPES) {
            const rdna3_dcn_pipe_t* p = &info.pipe[pipe];
            uint32_t w = p->h_active ? p->h_active : p->viewport_w;
            uint32_t h = p->v_active ? p->v_active : p->viewport_h;
            uint32_t pitch_px = p->pitch_pixels;
            if (w && h && pitch_px >= w) {
                s->scan.mode_valid = 1;
                s->scan.w = w; s->scan.h = h; s->scan.pitch_px = pitch_px;
                if (!s->scan.refresh_mhz) s->scan.refresh_mhz = 60000;
                if (p->surface_mc) s->scan.console_mc = p->surface_mc;
                if (!s->scan.plane_mc) s->scan.plane_mc = s->scan.console_mc;
            }
        }
    }
}

void rdna3_n48n_scanout_bind_dcn_sm(rdna3_n48n_t* s, rdna3_core_t* core, rdna3_dcn_state_t* st,
                                    uint32_t pipe, uint32_t wait_vblank)
{
    if (!s) return;
    rdna3_n48n_scanout_bind_dcn(s, core, pipe, wait_vblank);
    s->scan.dcn_sm = (void*)st;
    s->scan.dcn_bound = (core && st) ? 1u : 0u;
    if (core && st) {
        rdna3_dcn_state_t* sm = (rdna3_dcn_state_t*)st;
        if (!sm->initialized) rdna3_dcn_state_init(sm, NULL, 100);
        if (pipe < RDNA3_DCN_MAX_PIPES) {
            sm->pipe[pipe].state = s->scan.mode_valid ? RDNA3_DCN_PIPE_ENABLED : RDNA3_DCN_PIPE_OFF;
            sm->pipe[pipe].mode_w = s->scan.w;
            sm->pipe[pipe].mode_h = s->scan.h;
            sm->pipe[pipe].mode_pitch_px = s->scan.pitch_px;
            sm->pipe[pipe].scanout_mc = s->scan.console_mc;
            sm->pipe[pipe].committed_mc = s->scan.console_mc;
            sm->pipe[pipe].last_good_mc = s->scan.console_mc;
        }
    }
}

void rdna3_n48n_scanoutx_set_mode(rdna3_n48n_t* s, uint32_t w, uint32_t h, uint32_t pitch_px,
                                  uint32_t refresh_mhz, uint64_t console_mc)
{
    if (!s) return;
    n48n_lock(s);
    s->scanx.mode_valid = (w && h && pitch_px >= w) ? 1u : 0u;
    s->scanx.w = w; s->scanx.h = h; s->scanx.pitch_px = pitch_px;
    s->scanx.refresh_mhz = refresh_mhz ? refresh_mhz : 60000u;
    s->scanx.console_mc = console_mc;
    if (!s->scanx.plane_mc) s->scanx.plane_mc = console_mc;
    n48n_unlock(s);
}

void rdna3_n48n_scanoutx_bind_dcn_sm(rdna3_n48n_t* s, rdna3_core_t* core, rdna3_dcn_state_t* st,
                                     uint32_t pipe, uint32_t wait_vblank)
{
    if (!s) return;
    s->scanx.dcn_core = core;
    s->scanx.dcn_sm = (void*)st;
    s->scanx.dcn_pipe = pipe;
    s->scanx.dcn_bound = (core && st) ? 1u : 0u;
    s->scanx.dcn_wait_vblank = wait_vblank ? 1u : 0u;
    if (core) {
        rdna3_dcn_info_t info;
        if (rdna3_dcn_probe(core, &info) == RDNA3_OK && pipe < RDNA3_DCN_MAX_PIPES) {
            const rdna3_dcn_pipe_t* p = &info.pipe[pipe];
            uint32_t w = p->h_active ? p->h_active : p->viewport_w;
            uint32_t h = p->v_active ? p->v_active : p->viewport_h;
            uint32_t pitch_px = p->pitch_pixels;
            if (w && h && pitch_px >= w) {
                s->scanx.mode_valid = 1;
                s->scanx.w = w; s->scanx.h = h; s->scanx.pitch_px = pitch_px;
                if (!s->scanx.refresh_mhz) s->scanx.refresh_mhz = 60000;
                if (p->surface_mc) s->scanx.console_mc = p->surface_mc;
                if (!s->scanx.plane_mc) s->scanx.plane_mc = s->scanx.console_mc;
            }
        }
    }
    if (core && st) {
        rdna3_dcn_state_t* sm = (rdna3_dcn_state_t*)st;
        if (!sm->initialized) rdna3_dcn_state_init(sm, NULL, 100);
        if (pipe < RDNA3_DCN_MAX_PIPES) {
            sm->pipe[pipe].state = s->scanx.mode_valid ? RDNA3_DCN_PIPE_ENABLED : RDNA3_DCN_PIPE_OFF;
            sm->pipe[pipe].mode_w = s->scanx.w;
            sm->pipe[pipe].mode_h = s->scanx.h;
            sm->pipe[pipe].mode_pitch_px = s->scanx.pitch_px;
            sm->pipe[pipe].scanout_mc = s->scanx.console_mc;
            sm->pipe[pipe].committed_mc = s->scanx.console_mc;
            sm->pipe[pipe].last_good_mc = s->scanx.console_mc;
        }
    }
}

void rdna3_n48n_set_role(rdna3_n48n_t* s, uint32_t role)
{
    if (!s) return;
    n48n_lock(s);
    s->role = role;
    n48n_unlock(s);
}

void rdna3_n48n_set_caps(rdna3_n48n_t* s, uint32_t caps)
{
    if (!s) return;
    n48n_lock(s);
    s->caps = caps;
    n48n_unlock(s);
}

static uint64_t scan_frame_of(const uint64_t *frame_base, const uint64_t *latched, const uint64_t *vupdates)
{
    return *frame_base + *latched + *vupdates;
}

typedef struct {
    uint32_t* acquired;
    uint32_t* front_slot;
    uint32_t* pending_slot;
    uint32_t* mode_valid;
    uint32_t* w;
    uint32_t* h;
    uint32_t* pitch_px;
    uint32_t* refresh_mhz;
    uint64_t* console_mc;
    uint64_t* plane_mc;
    uint64_t* presents;
    uint64_t* latched;
    uint64_t* replaced;
    uint64_t* repeats;
    uint64_t* vupdates;
    uint64_t* last_latch_frame;
    uint64_t* frame_base;
    uint32_t* slot_used;
    uint64_t* slot_mc;
    uint64_t* slot_bo;
    uint64_t* slot_off;
    uint32_t* slot_pitch;
    uint32_t* slot_flags;
    uint32_t* slot_presents;
    uint32_t* slot_latches;
    rdna3_core_t** dcn_core;
    void**         dcn_sm;
    uint32_t* dcn_pipe;
    uint32_t* dcn_bound;
    uint32_t* dcn_wait_vblank;
    uint32_t  is_scanx;
    uint64_t* restores;
    uint64_t* restore_failures;
    uint64_t* write_failures;
} scan_inst_t;

static scan_inst_t scan_inst_scan(rdna3_n48n_t* s)
{
    scan_inst_t i;
    i.acquired = &s->scan.acquired;
    i.front_slot = &s->scan.front_slot;
    i.pending_slot = &s->scan.pending_slot;
    i.mode_valid = &s->scan.mode_valid;
    i.w = &s->scan.w;
    i.h = &s->scan.h;
    i.pitch_px = &s->scan.pitch_px;
    i.refresh_mhz = &s->scan.refresh_mhz;
    i.console_mc = &s->scan.console_mc;
    i.plane_mc = &s->scan.plane_mc;
    i.presents = &s->scan.presents;
    i.latched = &s->scan.latched;
    i.replaced = &s->scan.replaced;
    i.repeats = &s->scan.repeats;
    i.vupdates = &s->scan.vupdates;
    i.last_latch_frame = &s->scan.last_latch_frame;
    i.frame_base = &s->scan.frame_base;
    i.slot_used = s->scan.slot_used;
    i.slot_mc = s->scan.slot_mc;
    i.slot_bo = s->scan.slot_bo;
    i.slot_off = s->scan.slot_off;
    i.slot_pitch = s->scan.slot_pitch;
    i.slot_flags = s->scan.slot_flags;
    i.slot_presents = s->scan.slot_presents;
    i.slot_latches = s->scan.slot_latches;
    i.dcn_core = &s->scan.dcn_core;
    i.dcn_sm = &s->scan.dcn_sm;
    i.dcn_pipe = &s->scan.dcn_pipe;
    i.dcn_bound = &s->scan.dcn_bound;
    i.dcn_wait_vblank = &s->scan.dcn_wait_vblank;
    i.is_scanx = 0;
    i.restores = NULL;
    i.restore_failures = NULL;
    i.write_failures = NULL;
    return i;
}

static scan_inst_t scan_inst_scanx(rdna3_n48n_t* s)
{
    scan_inst_t i;
    i.acquired = &s->scanx.acquired;
    i.front_slot = &s->scanx.front_slot;
    i.pending_slot = &s->scanx.pending_slot;
    i.mode_valid = &s->scanx.mode_valid;
    i.w = &s->scanx.w;
    i.h = &s->scanx.h;
    i.pitch_px = &s->scanx.pitch_px;
    i.refresh_mhz = &s->scanx.refresh_mhz;
    i.console_mc = &s->scanx.console_mc;
    i.plane_mc = &s->scanx.plane_mc;
    i.presents = &s->scanx.presents;
    i.latched = &s->scanx.latched;
    i.replaced = &s->scanx.replaced;
    i.repeats = &s->scanx.repeats;
    i.vupdates = &s->scanx.vupdates;
    i.last_latch_frame = &s->scanx.last_latch_frame;
    i.frame_base = &s->scanx.frame_base;
    i.slot_used = s->scanx.slot_used;
    i.slot_mc = s->scanx.slot_mc;
    i.slot_bo = s->scanx.slot_bo;
    i.slot_off = s->scanx.slot_off;
    i.slot_pitch = s->scanx.slot_pitch;
    i.slot_flags = s->scanx.slot_flags;
    i.slot_presents = s->scanx.slot_presents;
    i.slot_latches = s->scanx.slot_latches;
    i.dcn_core = &s->scanx.dcn_core;
    i.dcn_sm = &s->scanx.dcn_sm;
    i.dcn_pipe = &s->scanx.dcn_pipe;
    i.dcn_bound = &s->scanx.dcn_bound;
    i.dcn_wait_vblank = &s->scanx.dcn_wait_vblank;
    i.is_scanx = 1;
    i.restores = &s->scanx.restores;
    i.restore_failures = &s->scanx.restore_failures;
    i.write_failures = &s->scanx.write_failures;
    return i;
}

static uint64_t scan_inst_frame(const scan_inst_t* i)
{
    return scan_frame_of(i->frame_base, i->latched, i->vupdates);
}

void scan_fill_query(const rdna3_n48n_t* s, struct n48n_scan_query* q)
{
    const scan_inst_t i = scan_inst_scan((rdna3_n48n_t*)s);
    memset(q, 0, sizeof(*q));
    q->h_active = *i.w;
    q->v_active = *i.h;
    q->h_total = *i.w; /* unknown totals in software model */
    q->v_total = *i.h;
    q->pitch_px = *i.pitch_px;
    q->hubp_format = N48N_SCAN_FMT_ARGB8888;
    q->refresh_mhz = *i.refresh_mhz;
    q->dcc_en = 0;
    q->frame_count = scan_inst_frame(&i);
    q->console_mc = *i.console_mc;
    q->plane_mc = *i.plane_mc ? *i.plane_mc : *i.console_mc;
    q->earliest_mc = q->plane_mc;
    q->acquired = *i.acquired;
    q->plane_w = *i.w;
    q->plane_h = *i.h;
    if (*i.dcn_bound) {
        rdna3_dcn_info_t info;
        if (rdna3_dcn_probe(*i.dcn_core, &info) == RDNA3_OK && *i.dcn_pipe < info.npipes) {
            const rdna3_dcn_pipe_t* p = &info.pipe[*i.dcn_pipe];
            q->h_active = p->h_active ? p->h_active : q->h_active;
            q->v_active = p->v_active ? p->v_active : q->v_active;
            q->h_total = p->h_total ? p->h_total : q->h_total;
            q->v_total = p->v_total ? p->v_total : q->v_total;
            q->pitch_px = p->pitch_pixels ? p->pitch_pixels : q->pitch_px;
            q->hubp_format = p->pixel_format;
            q->dcc_en = p->dcc_enable;
            q->plane_w = q->h_active;
            q->plane_h = q->v_active;
            q->plane_mc = p->surface_mc ? p->surface_mc : q->plane_mc;
            q->earliest_mc = q->plane_mc;
            if (p->otg_enabled) q->flags |= N48N_SCANQ_LIT;
            if (p->hubp_active && p->sw_mode == 0 && !p->dcc_enable) q->flags |= N48N_SCANQ_GEOM_OK | N48N_SCANQ_NATIVE | N48N_SCANQ_DTO_VALID;
        }
    } else if (*i.mode_valid) {
        q->flags |= N48N_SCANQ_LIT | N48N_SCANQ_NATIVE | N48N_SCANQ_GEOM_OK | N48N_SCANQ_DTO_VALID;
    }
    if (*i.acquired) q->flags |= N48N_SCANQ_ACQUIRED;
}

uint32_t scan_acquire(rdna3_n48n_t* s, uint64_t* out)
{
    scan_inst_t i = scan_inst_scan(s);
    if (*i.acquired) return RDNA3_KR_BUSY;
    if (*i.dcn_bound) {
        rdna3_dcn_info_t info;
        rdna3_dcn_pipe_t p;
        int rc = rdna3_dcn_probe(*i.dcn_core, &info);
        if (rc) return RDNA3_KR_NOT_READY;
        if (*i.dcn_pipe >= info.npipes) return RDNA3_KR_BAD_ARGUMENT;
        p = info.pipe[*i.dcn_pipe];
        if (!p.otg_enabled || !p.hubp_active) return RDNA3_KR_NOT_READY;
        /* Derive mode from probed pipe when not explicitly configured. */
        if (!*i.mode_valid || *i.w == 0) {
            *i.w = p.h_active ? p.h_active : p.viewport_w;
            *i.h = p.v_active ? p.v_active : p.viewport_h;
            *i.pitch_px = p.pitch_pixels;
            *i.mode_valid = (*i.w && *i.h && *i.pitch_px >= *i.w) ? 1u : 0u;
        }
        /* Console MC is the currently programmed hardware surface. */
        if (p.surface_mc) *i.console_mc = p.surface_mc;
        *i.plane_mc = p.surface_mc;
        if (p.pixel_format == N48N_SCAN_FMT_ARGB8888 || p.pixel_format == 0) {
            /* ok */
        } else {
            /* Non-ARGB8888 console: still allow acquire but keep mode as reported. */
        }
    }
    if (!*i.mode_valid) return RDNA3_KR_NOT_READY;
    *i.acquired = 1;
    *i.front_slot = N48N_SCAN_NO_SLOT;
    *i.pending_slot = N48N_SCAN_NO_SLOT;
    if (!*i.plane_mc) *i.plane_mc = *i.console_mc;
    *i.frame_base = scan_inst_frame(&i); /* keep monotonic */
    *i.vupdates = 0;
    out[0] = *i.console_mc;
    out[1] = scan_inst_frame(&i);
    return RDNA3_KR_SUCCESS;
}

static uint32_t scan_inst_register(rdna3_n48n_t* s, scan_inst_t* i, const struct n48n_scan_reg* r, uint64_t* out)
{
    if (!*i->acquired) return RDNA3_KR_NOT_READY;
    if (!r || r->reserved0) return RDNA3_KR_BAD_ARGUMENT;
    if (r->format != N48N_SCAN_FMT_ARGB8888) return RDNA3_KR_BAD_ARGUMENT;
    if (!*i->mode_valid) return RDNA3_KR_NOT_READY;
    if (r->width != *i->w || r->height != *i->h) return RDNA3_KR_BAD_ARGUMENT;
    if (*i->pitch_px > UINT32_MAX / 4u || r->pitch_bytes != *i->pitch_px * 4u)
        return RDNA3_KR_BAD_ARGUMENT;
    rdna3_n48n_bo_t* b = bo_of(s, r->handle);
    if (!b) return RDNA3_KR_NOT_FOUND;
    /* Scanout requires a visible VRAM BO (ABI contract). */
    if (b->domain != N48N_GEM_DOMAIN_VRAM || b->is_import) return RDNA3_KR_BAD_ARGUMENT;
    const uint64_t frame_bytes = (uint64_t)r->pitch_bytes * (uint64_t)r->height;
    if (r->offset > b->size || frame_bytes > b->size - r->offset)
        return RDNA3_KR_BAD_ARGUMENT;
    if (r->offset > UINT64_MAX - b->iova) return RDNA3_KR_BAD_ARGUMENT;
    const uint64_t mc = b->iova + r->offset;
    if (mc & 0xFFFFu) return RDNA3_KR_BAD_ARGUMENT; /* 64KB aligned */
    /* Reuse existing slot for same BO/offset or allocate free slot. */
    uint32_t slot = N48N_SCAN_NO_SLOT;
    for (uint32_t j = 0; j < N48N_SCAN_MAX_SLOTS; j++) {
        if (i->slot_used[j] && i->slot_bo[j] == r->handle && i->slot_off[j] == r->offset) {
            slot = j; break;
        }
    }
    if (slot == N48N_SCAN_NO_SLOT) {
        for (uint32_t j = 0; j < N48N_SCAN_MAX_SLOTS; j++) {
            if (!i->slot_used[j]) { slot = j; break; }
        }
    }
    if (slot == N48N_SCAN_NO_SLOT) return RDNA3_KR_NO_RESOURCES;
    i->slot_used[slot] = 1;
    i->slot_mc[slot] = mc;
    i->slot_bo[slot] = r->handle;
    i->slot_off[slot] = r->offset;
    i->slot_pitch[slot] = r->pitch_bytes;
    i->slot_flags[slot] = N48N_SCANSLOT_REUSABLE;
    out[0] = i->is_scanx ? (uint64_t)(N48N_SCANX_SLOT_TAG | slot) : (uint64_t)slot;
    out[1] = mc;
    return RDNA3_KR_SUCCESS;
}

uint32_t scan_register(rdna3_n48n_t* s, const struct n48n_scan_reg* r, uint64_t* out)
{
    scan_inst_t i = scan_inst_scan(s);
    return scan_inst_register(s, &i, r, out);
}

uint32_t scanx_register(rdna3_n48n_t* s, const struct n48n_scan_reg* r, uint64_t* out)
{
    scan_inst_t i = scan_inst_scanx(s);
    if (!(s->caps & RDNA3_N48N_CAP_SCANX)) return RDNA3_KR_UNSUPPORTED;
    return scan_inst_register(s, &i, r, out);
}

static uint32_t scan_inst_present(scan_inst_t* i, uint64_t slot_in, uint64_t flags, uint64_t* out)
{
    if (flags != 0) return RDNA3_KR_BAD_ARGUMENT;
    uint32_t slot;
    if (i->is_scanx) {
        if (slot_in < N48N_SCANX_SLOT_TAG) return RDNA3_KR_BAD_ARGUMENT;
        slot = (uint32_t)(slot_in - N48N_SCANX_SLOT_TAG);
        if (slot >= N48N_SCAN_MAX_SLOTS) return RDNA3_KR_BAD_ARGUMENT;
        if (!i->slot_used[slot]) return RDNA3_KR_NOT_FOUND;
    } else {
        if (slot_in >= N48N_SCAN_MAX_SLOTS || !i->slot_used[slot_in]) return RDNA3_KR_NOT_FOUND;
        slot = (uint32_t)slot_in;
    }
    if (*i->pending_slot != N48N_SCAN_NO_SLOT && *i->pending_slot != slot)
        (*i->replaced)++;
    *i->pending_slot = slot;
    (*i->presents)++;
    i->slot_presents[slot]++;

    if (*i->dcn_bound) {
        rdna3_dcn_flip_status_t st;
        int rc;
        if (*i->dcn_sm) {
            rc = rdna3_dcn_atomic_flip_sm(*i->dcn_core, (rdna3_dcn_state_t*)*i->dcn_sm,
                                          *i->dcn_pipe, i->slot_mc[slot],
                                          *i->dcn_wait_vblank ? 1u : 0u,
                                          *i->dcn_wait_vblank ? 1000u : 0u, &st);
        } else {
            rc = rdna3_dcn_page_flip(*i->dcn_core, *i->dcn_pipe, i->slot_mc[slot],
                                     *i->dcn_wait_vblank ? 1u : 0u, &st);
        }
        if (rc) {
            i->slot_flags[slot] = N48N_SCANSLOT_PENDING;
            if (i->is_scanx && i->write_failures) (*i->write_failures)++;
            if (rc == RDNA3_E_NOTREADY || rc == RDNA3_E_BUSY) return RDNA3_KR_BUSY;
            if (rc == RDNA3_E_TIMEDOUT) return RDNA3_KR_TIMEOUT;
            if (rc == RDNA3_E_INVAL || rc == RDNA3_E_NOSPC) return RDNA3_KR_BAD_ARGUMENT;
            return RDNA3_KR_ABORTED;
        }
        (*i->vupdates)++;
        *i->front_slot = slot;
        *i->pending_slot = st.pending ? slot : N48N_SCAN_NO_SLOT;
        *i->plane_mc = i->slot_mc[slot];
        (*i->latched)++;
        i->slot_latches[slot]++;
        *i->last_latch_frame = scan_inst_frame(i);
        i->slot_flags[slot] = st.pending ? N48N_SCANSLOT_PENDING : N48N_SCANSLOT_INUSE;
        for (uint32_t j = 0; j < N48N_SCAN_MAX_SLOTS; j++) {
            if (j != slot && i->slot_used[j])
                i->slot_flags[j] = (*i->pending_slot == j) ? N48N_SCANSLOT_PENDING : N48N_SCANSLOT_REUSABLE;
        }
        out[0] = *i->presents;
        out[1] = scan_inst_frame(i);
        out[2] = *i->vupdates;
        return RDNA3_KR_SUCCESS;
    }

    /* Software model: latch immediately. */
    (*i->vupdates)++;
    *i->front_slot = slot;
    *i->pending_slot = N48N_SCAN_NO_SLOT;
    *i->plane_mc = i->slot_mc[slot];
    (*i->latched)++;
    i->slot_latches[slot]++;
    *i->last_latch_frame = scan_inst_frame(i);
    i->slot_flags[slot] = N48N_SCANSLOT_INUSE;
    for (uint32_t j = 0; j < N48N_SCAN_MAX_SLOTS; j++) {
        if (j != slot && i->slot_used[j])
            i->slot_flags[j] = N48N_SCANSLOT_REUSABLE;
    }
    out[0] = *i->presents;
    out[1] = scan_inst_frame(i);
    out[2] = i->is_scanx ? 0u : *i->vupdates;
    return RDNA3_KR_SUCCESS;
}

uint32_t scan_present(rdna3_n48n_t* s, uint64_t slot, uint64_t flags, uint64_t* out)
{
    scan_inst_t i = scan_inst_scan(s);
    if (!*i.acquired) return RDNA3_KR_NOT_READY;
    return scan_inst_present(&i, slot, flags, out);
}

uint32_t scanx_present(rdna3_n48n_t* s, uint64_t slot_tagged, uint64_t flags, uint64_t* out)
{
    scan_inst_t i = scan_inst_scanx(s);
    if (!(s->caps & RDNA3_N48N_CAP_SCANX)) return RDNA3_KR_UNSUPPORTED;
    if (!*i.acquired) return RDNA3_KR_NOT_READY;
    return scan_inst_present(&i, slot_tagged, flags, out);
}

void scan_fill_status(const rdna3_n48n_t* s, struct n48n_scan_status* st)
{
    const scan_inst_t i = scan_inst_scan((rdna3_n48n_t*)s);
    memset(st, 0, sizeof(*st));
    st->acquired = *i.acquired;
    st->flags = 0;
    st->front_slot = *i.front_slot;
    st->pending_slot = *i.pending_slot;
    st->frame_count = scan_inst_frame(&i);
    st->console_mc = *i.console_mc;
    st->plane_mc = *i.plane_mc ? *i.plane_mc : *i.console_mc;
    st->earliest_mc = st->plane_mc;
    st->presents = *i.presents;
    st->latched = *i.latched;
    st->replaced = *i.replaced;
    st->repeats = *i.repeats;
    st->vupdates = *i.vupdates;
    if (*i.dcn_bound) {
        rdna3_dcn_flip_status_t fs;
        if (rdna3_dcn_get_flip_status(*i.dcn_core, *i.dcn_pipe, &fs) == RDNA3_OK) {
            st->plane_mc = fs.current_mc ? fs.current_mc : st->plane_mc;
            st->earliest_mc = st->plane_mc;
            if (fs.pending && st->pending_slot == N48N_SCAN_NO_SLOT && st->front_slot < N48N_SCAN_MAX_SLOTS)
                st->pending_slot = st->front_slot;
        }
    }
    for (uint32_t j = 0; j < N48N_SCAN_MAX_SLOTS; j++) {
        st->slot[j].mc = i.slot_mc[j];
        st->slot[j].latched_frame = (*i.front_slot == j) ? *i.last_latch_frame : 0;
        st->slot[j].used = i.slot_used[j];
        st->slot[j].flags = i.slot_flags[j];
        st->slot[j].presents = i.slot_presents[j];
        st->slot[j].latches = i.slot_latches[j];
        if (*i.dcn_bound && st->slot[j].used && st->slot[j].mc == st->plane_mc)
            st->slot[j].flags |= N48N_SCANSLOT_INUSE;
    }
}

void scanx_fill_status(const rdna3_n48n_t* s, struct n48n_scan_status* st)
{
    const scan_inst_t i = scan_inst_scanx((rdna3_n48n_t*)s);
    memset(st, 0, sizeof(*st));
    st->acquired = *i.acquired;
    st->flags = 0;
    st->front_slot = (*i.front_slot == N48N_SCAN_NO_SLOT) ? N48N_SCAN_NO_SLOT : (N48N_SCANX_SLOT_TAG | *i.front_slot);
    st->pending_slot = (*i.pending_slot == N48N_SCAN_NO_SLOT) ? N48N_SCAN_NO_SLOT : (N48N_SCANX_SLOT_TAG | *i.pending_slot);
    st->frame_count = scan_inst_frame(&i);
    st->console_mc = *i.console_mc;
    st->plane_mc = *i.plane_mc ? *i.plane_mc : *i.console_mc;
    st->earliest_mc = st->plane_mc;
    st->presents = *i.presents;
    st->latched = *i.latched;
    st->replaced = *i.replaced;
    st->repeats = *i.repeats;
    st->vupdates = *i.vupdates;
    for (uint32_t j = 0; j < N48N_SCAN_MAX_SLOTS; j++) {
        st->slot[j].mc = i.slot_mc[j];
        st->slot[j].latched_frame = (*i.front_slot == j) ? *i.last_latch_frame : 0;
        st->slot[j].used = i.slot_used[j];
        st->slot[j].flags = i.slot_flags[j];
        st->slot[j].presents = i.slot_presents[j];
        st->slot[j].latches = i.slot_latches[j];
    }
}

static uint32_t scan_inst_release(rdna3_n48n_t* s, scan_inst_t* i, uint64_t* out)
{
    (void)s;
    uint32_t restored = 1;
    if (*i->acquired) {
        if (i->is_scanx && i->restores) (*i->restores)++;
        if (*i->dcn_bound && *i->console_mc) {
            /* Best-effort restore console surface on real DCN. */
            int rc = rdna3_dcn_set_scanout(*i->dcn_core, *i->dcn_pipe, *i->console_mc, NULL);
            restored = (rc == RDNA3_OK) ? 1u : 0u;
            if (i->is_scanx && !restored && i->restore_failures) (*i->restore_failures)++;
            if (*i->dcn_sm) {
                rdna3_dcn_state_t* sm = (rdna3_dcn_state_t*)*i->dcn_sm;
                if (*i->dcn_pipe < RDNA3_DCN_MAX_PIPES) {
                    sm->pipe[*i->dcn_pipe].scanout_mc = *i->console_mc;
                    sm->pipe[*i->dcn_pipe].committed_mc = *i->console_mc;
                    sm->pipe[*i->dcn_pipe].last_good_mc = *i->console_mc;
                    sm->pipe[*i->dcn_pipe].pending_mc = 0;
                    sm->pipe[*i->dcn_pipe].flip_pending = 0;
                    sm->pipe[*i->dcn_pipe].state = restored ? RDNA3_DCN_PIPE_ENABLED : RDNA3_DCN_PIPE_ERROR;
                }
            }
        }
        *i->plane_mc = *i->console_mc;
        *i->acquired = 0;
        *i->front_slot = N48N_SCAN_NO_SLOT;
        *i->pending_slot = N48N_SCAN_NO_SLOT;
        for (uint32_t j = 0; j < N48N_SCAN_MAX_SLOTS; j++) {
            i->slot_used[j] = 0;
            i->slot_mc[j] = 0;
            i->slot_bo[j] = 0;
            i->slot_off[j] = 0;
            i->slot_flags[j] = 0;
            i->slot_presents[j] = 0;
            i->slot_latches[j] = 0;
        }
    }
    out[0] = restored;
    out[1] = *i->console_mc;
    return RDNA3_KR_SUCCESS;
}

uint32_t scan_release(rdna3_n48n_t* s, uint64_t* out)
{
    scan_inst_t i = scan_inst_scan(s);
    return scan_inst_release(s, &i, out);
}

uint32_t scanx_release(rdna3_n48n_t* s, uint64_t* out)
{
    scan_inst_t i = scan_inst_scanx(s);
    if (!(s->caps & RDNA3_N48N_CAP_SCANX)) return RDNA3_KR_UNSUPPORTED;
    return scan_inst_release(s, &i, out);
}

uint32_t scanx_acquire(rdna3_n48n_t* s, uint64_t* out)
{
    scan_inst_t i = scan_inst_scanx(s);
    if (!(s->caps & RDNA3_N48N_CAP_SCANX)) return RDNA3_KR_UNSUPPORTED;
    if (!s->scan.acquired) return RDNA3_KR_NOT_READY; /* must hold instance 0 */
    if (!*i.mode_valid) return RDNA3_KR_NOT_READY;
    if (*i.acquired) return RDNA3_KR_BUSY;
    *i.acquired = 1;
    *i.front_slot = N48N_SCAN_NO_SLOT;
    *i.pending_slot = N48N_SCAN_NO_SLOT;
    *i.plane_mc = *i.console_mc;
    *i.frame_base = scan_inst_frame(&i);
    *i.vupdates = 0;
    s->m6_table_gen++;
    out[0] = *i.console_mc;
    out[1] = *i.frame_base;
    out[2] = s->m6_table_gen;
    return RDNA3_KR_SUCCESS;
}


