#include "rdna3_n48n_internal.h"
#include "rdna3_vcn.h"
#include "rdna3_rt.h"
#include <string.h>


/* Canonical 48-bit VA: bits 63..47 all equal. */
void rdna3_n48n_set_lock(rdna3_n48n_t* s, const rdna3_n48n_lock_t* mtx)
{
    if (!s) return;
    if (mtx) s->mtx = *mtx;
    else memset(&s->mtx, 0, sizeof(s->mtx));
}

/* Poll until `seq` retires or ms milliseconds pass. Returns non-zero if still busy. */
const rdna3_n48n_bo_t* rdna3_n48n_bo(const rdna3_n48n_t* s, uint64_t h)
{
    return s && h && h < N48N_MAX_BOS && (s->bo[h].opaque || s->bo[h].is_vram || s->bo[h].is_import) ? &s->bo[h] : 0;
}

/* ---- open / close ---- */

int rdna3_n48n_open(rdna3_n48n_t* s, rdna3_core_t* c, rdna3_gmc_t* g, const rdna3_n48n_ring_t* ring)
{
    if (!s || !c || !g || s->vmid) return RDNA3_E_INVAL;
    if (!g->ready) return RDNA3_E_NOTREADY;

    uint32_t gc_base = 0, gb = 0;
    int rc = rdna3_ip_base(c, GC_HWID, 0, 0, &gc_base);
    if (!rc) rc = rdna3_reg_read(c, (gc_base + REG_GB_ADDR_CONFIG) * 4, &gb);
    if (rc) return rc;
    if (gb == 0 || gb == 0xFFFFFFFFu) return RDNA3_E_NODEV;

    if ((rc = rdna3_table_alloc(c, PAGE, &s->fence))) return rc;
    uint64_t page = s->fence.iova;
    if ((rc = rdna3_gart_map(c, g, &page, 1, &s->fence_gart))) {
        rdna3_table_free(c, &s->fence);
        return rc;
    }
    if ((rc = rdna3_vm_create(c, g, &s->vmid))) {
        if (!rdna3_gart_unmap(c, g, s->fence_gart, 1)) rdna3_table_free(c, &s->fence);
        s->vmid = 0;
        return rc;
    }
    s->core = c;
    s->gmc = g;
    s->gb_addr_config = gb;
    if (ring) {
        s->ring = *ring;
        (void)rdna3_n48n_set_queue(s, N48N_HW_IP_GFX, 0, 0, ring);
    }
    return RDNA3_OK;
}

void rdna3_n48n_bind_mes(rdna3_n48n_t* s, rdna3_mes_t* mes, uint64_t owner_tag)
{
    if (!s) return;
    s->mes = mes;
    s->mes_owner = owner_tag ? owner_tag : (uint64_t)s->vmid;
}

uint32_t scan_release(rdna3_n48n_t* s, uint64_t* out);
uint32_t scanx_release(rdna3_n48n_t* s, uint64_t* out);

static int n48n_close_locked(rdna3_n48n_t* s)
{
    if (!s || !s->vmid) return RDNA3_E_INVAL;
    if (wait_seq(s, s->seq, 2000ull * 1000000ull)) return RDNA3_E_TIMEDOUT;     /* leak everything */

    /* Lifecycle: release scanout instances (restores DCN console when bound) before teardown. */
    if (s->scanx.acquired) {
        uint64_t out[2] = {0,0};
        (void)scanx_release(s, out);
    }
    if (s->scan.acquired) {
        uint64_t out[2] = {0,0};
        (void)scan_release(s, out);
    }
    s->metal_nub_published = 0;
    s->metal_nub_id = 0;
    s->mode_busy = 0;
    s->mode_latched = 0;

    /* Security/lifecycle: remove any MES queues owned by this client before
     * tearing down VMID/GART so hardware does not retain stale queue state. */
    if (s->mes) {
        uint64_t owner = s->mes_owner ? s->mes_owner : (uint64_t)s->vmid;
        (void)rdna3_mes_remove_queues_for_owner(s->core, s->mes, owner);
        /* Fallback for legacy queues mapped without owner tag. */
        (void)rdna3_mes_remove_queues_for_vmid(s->core, s->mes, s->vmid);
    }

    int rc = rdna3_vm_destroy(s->core, s->gmc, s->vmid);
    if (rc) return rc;
    for (uint32_t h = 1; h < N48N_MAX_BOS; h++) {
        rdna3_n48n_bo_t* b = &s->bo[h];
        if (!b->opaque && !b->is_vram && !b->is_import) continue;
        if (b->gart) {
            int r = rdna3_gart_unmap(s->core, s->gmc, b->gart, (uint32_t)(b->size / PAGE));
            if (r) { rc = r; continue; }
        }
        if (b->is_vram) {
            int r = rdna3_gmc_vram_free(s->gmc, b->vram_offset, b->size);
            if (r) { rc = r; continue; }
        } else if (b->is_import) {
            if (s->importer.unpin)
                s->importer.unpin(s->importer.ctx, b->host_va, b->size, b->import_tbl.cpu, b->import_npages);
            rdna3_table_free(s->core, &b->import_tbl);
        } else {
            s->core->hal.dma_free(s->core->hal.ctx, b->opaque);
        }
    }
    int r = rdna3_gart_unmap(s->core, s->gmc, s->fence_gart, 1);
    if (r) rc = r;
    rdna3_table_free(s->core, &s->fence);
    memset(s, 0, sizeof(*s));
    return rc;
}

int rdna3_n48n_close(rdna3_n48n_t* s)
{
    if (!s) return RDNA3_E_INVAL;
    rdna3_n48n_lock_t mtx = s->mtx;
    n48n_lock(s);
    int rc = n48n_close_locked(s);
    /* if close zeroed state, we still need to unlock the original mutex */
    if (rc == RDNA3_OK) {
        /* s was memset to zero including mtx; unlock using copied mtx */
        if (mtx.unlock) mtx.unlock(mtx.ctx);
        return rc;
    }
    /* on failure (TIMEOUT leak path) state is still live */
    n48n_unlock(s);
    return rc;
}

/* ---- buffers ---- */

static void query_info(const rdna3_n48n_t* s, struct n48n_info* i)
{
    memset(i, 0, sizeof(*i));
    i->abi_version = N48N_ABI_VERSION;
    i->flags = s->lost ? N48N_INFO_HUNG : 0;
    i->vmid = s->vmid;
    i->gb_addr_config = s->gb_addr_config;
    i->gc_version = s->gmc->info.gcVersion;
    i->max_ibs = N48N_MAX_IBS;
    if (s->gmc->vram.ready) {
        i->vram_vis_total = s->gmc->info.visibleVramSize;
        i->vram_hi_total = s->gmc->info.vramSize > s->gmc->info.visibleVramSize ?
            s->gmc->info.vramSize - s->gmc->info.visibleVramSize : 0;
        /* Conservative: report free as total minus tracked N48N VRAM usage (allocator owns the rest). */
        uint64_t vis_used = s->used_vram < i->vram_vis_total ? s->used_vram : i->vram_vis_total;
        i->vram_vis_free = i->vram_vis_total - vis_used;
        uint64_t hi_used = s->used_vram > i->vram_vis_total ? s->used_vram - i->vram_vis_total : 0;
        i->vram_hi_free = hi_used < i->vram_hi_total ? i->vram_hi_total - hi_used : 0;
    } else {
        i->vram_vis_total = RDNA3_N48N_HEAP_CAP;
        i->vram_vis_free = s->used_vram < RDNA3_N48N_HEAP_CAP ? RDNA3_N48N_HEAP_CAP - s->used_vram : 0;
    }
    i->gtt_cap = RDNA3_N48N_HEAP_CAP;
    i->gtt_used = s->used_gtt;
    i->gtt_max_bo = RDNA3_N48N_MAX_BO;
    i->seq_emitted = s->seq;
    i->seq_retired = retired(s);
    i->va_low_first = 0x10000;
    i->va_low_last = 0x00007FFFFFFFFFFFull;
    i->va_high_first = 0xFFFF800000000000ull;
    i->va_high_last = 0xFFFFFFFFFFFFFFFFull;
    i->max_bos = N48N_MAX_BOS;
    i->fence_slots = N48N_FENCE_SLOTS;
    i->reserved[2] = RDNA3_N48N_ABI_MINOR;
    /* ABI 1.10 budget words: report a conservative per-session VRAM budget. */
    {
        uint64_t total = i->vram_vis_total + i->vram_hi_total;
        uint64_t cap = total / 4u; /* 25% */
        uint64_t avail = cap > s->used_vram ? (cap - s->used_vram) : 0;
        uint64_t free_total = i->vram_vis_free + i->vram_hi_free;
        if (avail > free_total) avail = free_total;
        i->reserved[N48N_INFO_R_BUDGET_FLAGS] = N48N_BUDGET_VALID | (s->role == RDNA3_N48N_ROLE_APP ? N48N_BUDGET_APP : 0);
        i->reserved[N48N_INFO_R_BUDGET_CAP_LO] = (uint32_t)(cap & 0xFFFFFFFFu);
        i->reserved[N48N_INFO_R_BUDGET_CAP_HI] = (uint32_t)(cap >> 32);
        i->reserved[N48N_INFO_R_BUDGET_AVAIL_LO] = (uint32_t)(avail & 0xFFFFFFFFu);
        i->reserved[N48N_INFO_R_BUDGET_AVAIL_HI] = (uint32_t)(avail >> 32);
    }
}

/* Exact input count and size, enough room for the output. */
static int shape(uint32_t nsin, uint32_t ni, size_t stinsz, size_t si,
                 uint32_t ncap, uint32_t no, size_t ocap, size_t so)
{
    return nsin == ni && stinsz == si && ncap >= no && ocap >= so;
}

static uint32_t read_regs(const rdna3_n48n_t* s, uint64_t off, uint64_t count, uint64_t inst,
                           void* stout, size_t stoutsz)
{
    if (count < 1 || count > 16) return RDNA3_KR_BAD_ARGUMENT;
    if (inst != 0xFFFFFFFFull && inst != 0) return RDNA3_KR_BAD_ARGUMENT;
    if ((off & 3) || off > UINT32_MAX) return RDNA3_KR_BAD_ARGUMENT;
    const uint64_t bytes = count * 4;
    if (off + bytes < off) return RDNA3_KR_BAD_ARGUMENT;
    if (s->core->mmio_size && off + bytes > s->core->mmio_size) return RDNA3_KR_BAD_ARGUMENT;
    if (stoutsz < bytes) return RDNA3_KR_BAD_ARGUMENT;
    uint32_t* out = (uint32_t*)stout;
    for (uint64_t i = 0; i < count; i++) {
        uint32_t v = 0;
        int rc = rdna3_reg_read(s->core, (uint32_t)(off + i * 4), &v);
        if (rc) return kr_of(rc);
        out[i] = v;
    }
    return RDNA3_KR_SUCCESS;
}

static int role_allows(uint32_t role, uint32_t sel)
{
    if (role != RDNA3_N48N_ROLE_APP) return 1;
    /* APP: 0,1,3..8,21 only (no ReadRegs 2, no scanout 9..14, no 15..20, no scanx 22..26). */
    switch (sel) {
    case N48N_SEL_HELLO:
    case N48N_SEL_QUERYINFO:
    case N48N_SEL_BOCREATE:
    case N48N_SEL_BOFREE:
    case N48N_SEL_GEMVA:
    case N48N_SEL_CTX:
    case N48N_SEL_SUBMIT:
    case N48N_SEL_WAITSEQ:
    case N48N_SEL_BO_IMPORT_HOST:
        return 1;
    default:
        return 0;
    }
}

static void fill_mode_denied(struct n48n_mode_result* r, uint32_t row, uint32_t deny)
{
    memset(r, 0, sizeof(*r));
    r->row = row;
    r->verdict = N48N_MODE_V_DENIED;
    r->deny = deny;
}

static void fill_dal_denied(struct n48n_dal_result* r, uint32_t step, uint32_t deny)
{
    memset(r, 0, sizeof(*r));
    r->step = step;
    r->verdict = N48N_DAL_V_DENIED;
    r->deny = deny;
}

static __attribute__((unused)) uint32_t unsupported_selector(uint32_t sel, uint32_t nsin, size_t stinsz, uint32_t ncap, size_t ocap)
{
    (void)sel; (void)nsin; (void)stinsz; (void)ncap; (void)ocap;
    return RDNA3_KR_UNSUPPORTED;
}

static uint32_t n48n_call_locked(rdna3_n48n_t* s, uint32_t sel,
                         const uint64_t* sin, uint32_t nsin, const void* stin, size_t stinsz,
                         uint64_t* sout, uint32_t* nsout, void* stout, size_t* stoutsz)
{
    if (!s || !s->vmid) return RDNA3_KR_NOT_READY;
    const uint32_t ncap = nsout ? *nsout : 0;
    const size_t ocap = stoutsz ? *stoutsz : 0;
    if (nsout) *nsout = 0;
    if (stoutsz) *stoutsz = 0;
    if ((nsin && !sin) || (stinsz && !stin) || (ncap && !sout) || (ocap && !stout))
        return RDNA3_KR_BAD_ARGUMENT;

    if (sel == N48N_SEL_HELLO) {
        if (!shape(nsin, 2, stinsz, 0, ncap, 4, ocap, 0)) return RDNA3_KR_BAD_ARGUMENT;
        if (sin[0] != N48N_ABI_VERSION || (sin[1] & ~(uint64_t)N48N_HELLO_F_MINOR))
            return RDNA3_KR_BAD_ARGUMENT;
        sout[0] = N48N_ABI_VERSION | (sin[1] ? (uint64_t)RDNA3_N48N_ABI_MINOR << 16 : 0);
        sout[1] = 0; /* kext build unknown in portable core */
        sout[2] = N48N_MAX_IBS;
        sout[3] = s->vmid;
        if (nsout) *nsout = 4;
        s->hello = 1;
        return RDNA3_KR_SUCCESS;
    }

    /* Hello must come first for every other selector. */
    if (!s->hello) return RDNA3_KR_NOT_READY;
    if (!role_allows(s->role, sel)) return RDNA3_KR_NOT_PRIVILEGED;

    switch (sel) {
    case N48N_SEL_QUERYINFO: {
        if (!shape(nsin, 0, stinsz, 0, ncap, 0, ocap, sizeof(struct n48n_info))) return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_info i;
        query_info(s, &i);
        memcpy(stout, &i, sizeof(i));
        if (stoutsz) *stoutsz = sizeof(i);
        return RDNA3_KR_SUCCESS;
    }
    case N48N_SEL_READREGS: {
        if (nsin < 2 || nsin > 3 || stinsz != 0 || ncap != 0) return RDNA3_KR_BAD_ARGUMENT;
        const uint64_t inst = (nsin == 3) ? sin[2] : 0xFFFFFFFFull;
        uint32_t kr = read_regs(s, sin[0], sin[1], inst, stout, ocap);
        if (!kr && stoutsz) *stoutsz = (size_t)sin[1] * 4;
        return kr;
    }
    case N48N_SEL_BOCREATE: {
        if (!shape(nsin, 0, stinsz, sizeof(struct n48n_gem_create_in), ncap, 4, ocap, 0)) return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_gem_create_in in;
        memcpy(&in, stin, sizeof(in));
        uint32_t kr = bo_create(s, &in, sout);
        if (!kr && nsout) *nsout = 4;
        return kr;
    }
    case N48N_SEL_BOFREE:
        if (!shape(nsin, 1, stinsz, 0, ncap, 0, ocap, 0)) return RDNA3_KR_BAD_ARGUMENT;
        return bo_free(s, sin[0]);
    case N48N_SEL_BO_IMPORT_HOST: {
        if (!shape(nsin, 4, stinsz, 0, ncap, 4, ocap, 0)) return RDNA3_KR_BAD_ARGUMENT;
        uint32_t kr = bo_import_host(s, sin, sout);
        if (!kr && nsout) *nsout = 4;
        return kr;
    }
    case N48N_SEL_GEMVA: {
        if (!shape(nsin, 0, stinsz, sizeof(struct n48n_gem_va), ncap, 0, ocap, 0)) return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_gem_va v;
        memcpy(&v, stin, sizeof(v));
        return gem_va(s, &v);
    }
    case N48N_SEL_CTX: {
        if (!shape(nsin, 0, stinsz, sizeof(struct n48n_ctx), ncap, 0, ocap, sizeof(struct n48n_ctx))) return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_ctx in, out;
        memcpy(&in, stin, sizeof(in));
        uint32_t kr = ctx_op(s, &in, &out);
        if (!kr) { memcpy(stout, &out, sizeof(out)); if (stoutsz) *stoutsz = sizeof(out); }
        return kr;
    }
    case N48N_SEL_SUBMIT: {
        if (nsin || ncap < 1) return RDNA3_KR_BAD_ARGUMENT;
        uint32_t kr = submit(s, stin, stinsz, sout);
        if (!kr && nsout) *nsout = 1;
        return kr;
    }
    case N48N_SEL_WAITSEQ: {
        if (!shape(nsin, 3, stinsz, 0, ncap, 3, ocap, 0)) return RDNA3_KR_BAD_ARGUMENT;
        const uint64_t seq = sin[0] == N48N_SEQ_LAST ? s->seq : sin[0];
        if (seq > s->seq) return RDNA3_KR_BAD_ARGUMENT;
        const uint64_t ns = sin[1] > N48N_WAIT_CAP_NS ? N48N_WAIT_CAP_NS : sin[1];
        sout[0] = (uint64_t)wait_seq(s, seq, ns);
        sout[1] = retired(s);
        sout[2] = s->seq;
        if (nsout) *nsout = 3;
        return RDNA3_KR_SUCCESS;
    }
    case N48N_SEL_SCAN_QUERY: {
        if (!shape(nsin, 0, stinsz, 0, ncap, 0, ocap, sizeof(struct n48n_scan_query))) return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_scan_query q;
        scan_fill_query(s, &q);
        memcpy(stout, &q, sizeof(q));
        if (stoutsz) *stoutsz = sizeof(q);
        return RDNA3_KR_SUCCESS;
    }
    case N48N_SEL_SCAN_ACQUIRE: {
        if (nsin != 1 || stinsz != 0 || ncap < 2) return RDNA3_KR_BAD_ARGUMENT;
        if (sin[0] != 0) return RDNA3_KR_BAD_ARGUMENT;
        uint32_t kr = scan_acquire(s, sout);
        if (!kr && nsout) *nsout = 2;
        return kr;
    }
    case N48N_SEL_SCAN_REGISTER: {
        if (!shape(nsin, 0, stinsz, sizeof(struct n48n_scan_reg), ncap, 2, ocap, 0)) return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_scan_reg r;
        memcpy(&r, stin, sizeof(r));
        uint32_t kr = scan_register(s, &r, sout);
        if (!kr && nsout) *nsout = 2;
        return kr;
    }
    case N48N_SEL_SCAN_PRESENT: {
        if (nsin != 2 || stinsz != 0 || ncap < 3) return RDNA3_KR_BAD_ARGUMENT;
        uint32_t kr = scan_present(s, sin[0], sin[1], sout);
        if (!kr && nsout) *nsout = 3;
        return kr;
    }
    case N48N_SEL_SCAN_STATUS: {
        if (!shape(nsin, 0, stinsz, 0, ncap, 0, ocap, sizeof(struct n48n_scan_status))) return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_scan_status st;
        scan_fill_status(s, &st);
        memcpy(stout, &st, sizeof(st));
        if (stoutsz) *stoutsz = sizeof(st);
        return RDNA3_KR_SUCCESS;
    }
    case N48N_SEL_SCAN_RELEASE: {
        if (nsin != 0 || stinsz != 0 || ncap < 2) return RDNA3_KR_BAD_ARGUMENT;
        uint32_t kr = scan_release(s, sout);
        if (!kr && nsout) *nsout = 2;
        return kr;
    }
    case N48N_SEL_DAL_STEP: {
        /* Portable core contract (no HW validation / no DAL-SMU-DCN clock programming):
         * selector is recognized and shape-validated, but execution is explicitly denied.
         * This is a stable, documented refusal (not silent success, not UNSUPPORTED). */
        if (nsin != 2 || stinsz != 0 || ncap != 0 || ocap < sizeof(struct n48n_dal_result))
            return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_dal_result r;
        uint32_t step = (uint32_t)sin[0];
        uint32_t deny = N48N_MODE_D_NOT_ARMED;
        if (step < N48N_DAL_STEP_E1B || step > N48N_DAL_STEP_E4)
            deny = N48N_MODE_D_BAD_ROW;
        else if (sin[1] != 0)
            deny = N48N_MODE_D_BAD_ROW;
        fill_dal_denied(&r, step, deny);
        memcpy(stout, &r, sizeof(r));
        if (stoutsz) *stoutsz = sizeof(r);
        return RDNA3_KR_SUCCESS;
    }
    case N48N_SEL_MODE_TRIAL: {
        /* Portable core contract: mode programming is not armed/available; return shaped DENIED. */
        if (nsin != 3 || stinsz != 0 || ncap != 0 || ocap < sizeof(struct n48n_mode_result))
            return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_mode_result r;
        uint32_t row = (uint32_t)sin[0];
        uint32_t deny = N48N_MODE_D_NOT_ARMED;
        if (row != N48N_MODE_ROW_RESYNC && row != N48N_MODE_ROW_VTOTAL && row != N48N_MODE_ROW_50 && row != N48N_MODE_ROW_120)
            deny = N48N_MODE_D_BAD_ROW;
        else if (sin[1] > N48N_MODE_MAX_DWELL_MS)
            deny = N48N_MODE_D_BAD_DWELL;
        else if ((uint32_t)sin[2] & ~(uint32_t)N48N_MODE_TF_MASK)
            deny = N48N_MODE_D_BAD_ROW;
        fill_mode_denied(&r, row, deny);
        memcpy(stout, &r, sizeof(r));
        if (stoutsz) *stoutsz = sizeof(r);
        return RDNA3_KR_SUCCESS;
    }
    case N48N_SEL_MODE_HOLD: {
        /* Portable core contract: no hold/mode transition support; return shaped DENIED. */
        if (nsin != 2 || stinsz != 0 || ncap != 0 || ocap < sizeof(struct n48n_mode_result))
            return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_mode_result r;
        uint32_t row = N48N_MODE_ROW_120;
        uint32_t max_hold = (uint32_t)sin[0];
        uint32_t flags = (uint32_t)sin[1];
        uint32_t deny = N48N_MODE_D_NOT_ARMED;
        if (flags & ~(uint32_t)N48N_HOLD_F_MASK) deny = N48N_MODE_D_BAD_ROW;
        else if (max_hold != 0 && (max_hold < 1000u || max_hold > N48N_MODE_MAX_HOLD_MS)) deny = N48N_MODE_D_BAD_DWELL;
        (void)max_hold;
        fill_mode_denied(&r, row, deny);
        memcpy(stout, &r, sizeof(r));
        if (stoutsz) *stoutsz = sizeof(r);
        return RDNA3_KR_SUCCESS;
    }
    case N48N_SEL_MODE_RELEASE: {
        /* Portable core contract: nothing is held; return shaped DENIED/NOT_HELD. */
        if (nsin != 1 || stinsz != 0 || ncap != 0 || ocap < sizeof(struct n48n_mode_result))
            return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_mode_result r;
        memset(&r, 0, sizeof(r));
        r.row = N48N_MODE_ROW_120;
        r.verdict = N48N_MODE_V_DENIED;
        r.deny = N48N_MODE_D_NOT_HELD;
        if ((uint32_t)sin[0] & ~(uint32_t)N48N_REL_F_MASK) r.deny = N48N_MODE_D_BAD_ROW;
        memcpy(stout, &r, sizeof(r));
        if (stoutsz) *stoutsz = sizeof(r);
        return RDNA3_KR_SUCCESS;
    }
    case N48N_SEL_METAL_NUB_PUBLISH: {
        /* Portable core contract: nub publish is capability-gated and never auto-done.
         * Without RDNA3_N48N_CAP_METAL_NUB -> UNSUPPORTED (feature not exposed).
         * With cap but no platform metal-nub binding -> NOT_READY (explicit refusal). */
        if (nsin != 1 || stinsz != 0 || ncap < 4) return RDNA3_KR_BAD_ARGUMENT;
        if (sin[0] != 0) return RDNA3_KR_BAD_ARGUMENT;
        if (!(s->caps & RDNA3_N48N_CAP_METAL_NUB)) return RDNA3_KR_UNSUPPORTED;
        if (s->metal_nub_published) return RDNA3_KR_BUSY;
        return RDNA3_KR_NOT_READY;
    }
    case N48N_SEL_METAL_NUB_WITHDRAW: {
        /* Portable core contract: withdraw is idempotent only in the sense ABI states:
         * NOT_FOUND when no nub was published. */
        if (nsin != 1 || stinsz != 0 || ncap < 1) return RDNA3_KR_BAD_ARGUMENT;
        if (sin[0] != 0) return RDNA3_KR_BAD_ARGUMENT;
        if (!s->metal_nub_published) return RDNA3_KR_NOT_FOUND;
        sout[0] = 1;
        if (nsout) *nsout = 1;
        s->metal_nub_published = 0;
        s->metal_nub_id = 0;
        return RDNA3_KR_SUCCESS;
    }
    case N48N_SEL_SCANX_ACQUIRE: {
        if (nsin != 2 || stinsz != 0 || ncap < 3) return RDNA3_KR_BAD_ARGUMENT;
        if (sin[0] != N48N_SCANX_INSTANCE || sin[1] != 0) return RDNA3_KR_BAD_ARGUMENT;
        uint32_t kr = scanx_acquire(s, sout);
        if (!kr && nsout) *nsout = 3;
        return kr;
    }
    case N48N_SEL_SCANX_REGISTER: {
        if (!shape(nsin, 1, stinsz, sizeof(struct n48n_scan_reg), ncap, 2, ocap, 0)) return RDNA3_KR_BAD_ARGUMENT;
        if (sin[0] != N48N_SCANX_INSTANCE) return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_scan_reg r;
        memcpy(&r, stin, sizeof(r));
        uint32_t kr = scanx_register(s, &r, sout);
        if (!kr && nsout) *nsout = 2;
        return kr;
    }
    case N48N_SEL_SCANX_PRESENT: {
        if (nsin != 3 || stinsz != 0 || ncap < 3) return RDNA3_KR_BAD_ARGUMENT;
        if (sin[0] != N48N_SCANX_INSTANCE) return RDNA3_KR_BAD_ARGUMENT;
        uint32_t kr = scanx_present(s, sin[1], sin[2], sout);
        if (!kr && nsout) *nsout = 3;
        return kr;
    }
    case N48N_SEL_SCANX_STATUS: {
        if (!shape(nsin, 1, stinsz, 0, ncap, 4, ocap, sizeof(struct n48n_scan_status))) return RDNA3_KR_BAD_ARGUMENT;
        if (sin[0] != N48N_SCANX_INSTANCE) return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_scan_status st;
        scanx_fill_status(s, &st);
        memcpy(stout, &st, sizeof(st));
        if (stoutsz) *stoutsz = sizeof(st);
        sout[0] = s->m6_table_gen;
        sout[1] = 0;
        sout[2] = (uint64_t)s->scanx.restores | ((uint64_t)s->scanx.restore_failures << 32);
        sout[3] = (uint64_t)s->scanx.write_refusals | ((uint64_t)s->scanx.write_failures << 32);
        if (nsout) *nsout = 4;
        return RDNA3_KR_SUCCESS;
    }
    case N48N_SEL_SCANX_RELEASE: {
        if (nsin != 1 || stinsz != 0 || ncap < 2) return RDNA3_KR_BAD_ARGUMENT;
        if (sin[0] != N48N_SCANX_INSTANCE) return RDNA3_KR_BAD_ARGUMENT;
        uint32_t kr = scanx_release(s, sout);
        if (!kr && nsout) *nsout = 2;
        return kr;
    }
    default:
        return RDNA3_KR_UNSUPPORTED;
    }
}


uint32_t rdna3_n48n_call(rdna3_n48n_t* s, uint32_t sel,
                         const uint64_t* sin, uint32_t nsin, const void* stin, size_t stinsz,
                         uint64_t* sout, uint32_t* nsout, void* stout, size_t* stoutsz)
{
    if (!s) return RDNA3_KR_NOT_READY;
    n48n_lock(s);
    uint32_t kr = n48n_call_locked(s, sel, sin, nsin, stin, stinsz, sout, nsout, stout, stoutsz);
    n48n_unlock(s);
    return kr;
}
