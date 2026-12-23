#include "rdna3_n48n.h"
#include <string.h>

#define PAGE      RDNA3_GPU_PAGE_SIZE
#define VA_MASK   0x0000FFFFFFFFFFFFull
#define GC_HWID   11
/* gc_11_0_0_offset.h: regGB_ADDR_CONFIG, base index 0 */
#define REG_GB_ADDR_CONFIG 0x13deu

/* PM4, as gfx_v11_0_ring_emit_ib_gfx() / _emit_fence() write it */
#define PKT3(op, count)       (0xC0000000u | ((uint32_t)(count) << 16) | ((uint32_t)(op) << 8))
#define IT_INDIRECT_BUFFER    0x3Fu
#define IT_RELEASE_MEM        0x49u
#define RELMEM_CNTL           (0x14u | (5u << 8) | (1u << 12) | (1u << 13) | (1u << 21) | \
                               (1u << 22) | (3u << 25))
#define RELMEM_DATA64         (2u << 29)

/* Canonical 48-bit VA: bits 63..47 all equal. */
static int va_canon(uint64_t va)
{
    uint64_t top = va >> 47;
    return top == 0 || top == 0x1FFFFull;
}

static uint32_t kr_of(int rc)
{
    switch (rc) {
    case RDNA3_OK:         return RDNA3_KR_SUCCESS;
    case RDNA3_E_INVAL:    return RDNA3_KR_BAD_ARGUMENT;
    case RDNA3_E_NOMEM:    return RDNA3_KR_NO_MEMORY;
    case RDNA3_E_NOSPC:    return RDNA3_KR_NO_RESOURCES;
    case RDNA3_E_NOENT:    return RDNA3_KR_NOT_FOUND;
    case RDNA3_E_TIMEDOUT: return RDNA3_KR_TIMEOUT;
    default:               return RDNA3_KR_NOT_READY;
    }
}

static inline void n48n_lock(rdna3_n48n_t* s)
{
    if (s->mtx.lock) s->mtx.lock(s->mtx.ctx);
}
static inline void n48n_unlock(rdna3_n48n_t* s)
{
    if (s->mtx.unlock) s->mtx.unlock(s->mtx.ctx);
}

void rdna3_n48n_set_lock(rdna3_n48n_t* s, const rdna3_n48n_lock_t* mtx)
{
    if (!s) return;
    if (mtx) s->mtx = *mtx;
    else memset(&s->mtx, 0, sizeof(s->mtx));
}

static uint64_t retired(const rdna3_n48n_t* s)
{
    return __atomic_load_n(&s->fence.cpu[0], __ATOMIC_ACQUIRE);
}

/* Poll until `seq` retires or ms milliseconds pass. Returns non-zero if still busy. */
static int wait_seq(const rdna3_n48n_t* s, uint64_t seq, uint64_t timeout_ns)
{
    /* Poll/timeout wait on the internal ring fence. Returns 1 if still busy.
     * timeout_ns == 0 => poll. s->lost acts as cancellation (do not spin forever). */
    if (retired(s) >= seq) return 0;
    if (s->lost) return 1;
    if (timeout_ns == 0 || !s->core->hal.delay_ms) return retired(s) < seq;

    uint64_t ms = timeout_ns / 1000000ull;
    if (ms == 0) ms = 1; /* sub-ms timeout: round up to one sleep tick */
    while (retired(s) < seq) {
        if (s->lost) return 1;
        if (ms == 0) return retired(s) < seq;
        s->core->hal.delay_ms(s->core->hal.ctx, 1);
        ms--;
    }
    return 0;
}

static rdna3_n48n_bo_t* bo_of(rdna3_n48n_t* s, uint64_t h)
{
    return h && h < N48N_MAX_BOS && (s->bo[h].opaque || s->bo[h].is_vram || s->bo[h].is_import) ? &s->bo[h] : 0;
}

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

static uint32_t scan_release(rdna3_n48n_t* s, uint64_t* out);
static uint32_t scanx_release(rdna3_n48n_t* s, uint64_t* out);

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
    else rdna3_table_free(s->core, &s->fence);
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

static uint32_t bo_create(rdna3_n48n_t* s, const struct n48n_gem_create_in* in, uint64_t* out)
{
    const uint64_t refused = N48N_GEM_CP_MQD_GFX9 | N48N_GEM_ENCRYPTED | N48N_GEM_PREEMPTIBLE;
    if (!in->bo_size || in->bo_size > RDNA3_N48N_MAX_BO || (in->alignment & (in->alignment - 1)) ||
        in->alignment > RDNA3_N48N_MAX_BO ||
        !(in->domains & (N48N_GEM_DOMAIN_GTT | N48N_GEM_DOMAIN_VRAM)) ||
        (in->domains & ~(uint64_t)(N48N_GEM_DOMAIN_CPU | N48N_GEM_DOMAIN_GTT | N48N_GEM_DOMAIN_VRAM)) ||
        (in->domain_flags & refused))
        return RDNA3_KR_BAD_ARGUMENT;

    const uint64_t size = (in->bo_size + PAGE - 1) & ~(PAGE - 1);
    if (!size || size < in->bo_size) return RDNA3_KR_BAD_ARGUMENT;
    const uint64_t align = in->alignment ? in->alignment : PAGE;
    if (align < PAGE || (align & (align - 1))) return RDNA3_KR_BAD_ARGUMENT;

    const int want_vram = (in->domains & N48N_GEM_DOMAIN_VRAM) != 0;
    const int want_gtt  = (in->domains & N48N_GEM_DOMAIN_GTT) != 0;
    if (!want_vram && !want_gtt) return RDNA3_KR_BAD_ARGUMENT;

    uint32_t h = 1;
    while (h < N48N_MAX_BOS && (s->bo[h].opaque || s->bo[h].is_vram || s->bo[h].is_import)) h++;
    if (h == N48N_MAX_BOS) return RDNA3_KR_NO_RESOURCES;

    rdna3_n48n_bo_t* b = &s->bo[h];
    memset(b, 0, sizeof(*b));

    /* Prefer physical VRAM when requested and a VRAM allocator is available. */
    if (want_vram && s->gmc && s->gmc->vram.ready) {
        if (size <= s->gmc->vram.total && s->used_vram <= s->gmc->vram.total - size) {
            uint64_t vram_off = 0;
            int rc = rdna3_gmc_vram_alloc(s->gmc, size, align, &vram_off);
            if (!rc) {
                b->is_vram = 1;
                b->vram_offset = vram_off;
                b->iova = s->gmc->info.fbOffset + vram_off;
                b->cpu = (uint64_t*)rdna3_gmc_vram_cpu_ptr(s->gmc, vram_off, size);
                b->size = size;
                b->domain = N48N_GEM_DOMAIN_VRAM;
                b->uncached = (in->domain_flags & N48N_GEM_UNCACHED) != 0;
                if (b->cpu) memset(b->cpu, 0, (size_t)size);
                s->used_vram += size;
                out[0] = h;
                out[1] = size;
                out[2] = N48N_GEM_DOMAIN_VRAM;
                out[3] = N48N_PLACED_ZEROED | (b->cpu ? N48N_PLACED_CPU_MAPPABLE : 0);
                return RDNA3_KR_SUCCESS;
            }
            if (!want_gtt) return kr_of(rc == RDNA3_E_NOSPC ? RDNA3_E_NOMEM : rc);
            /* VRAM allocation failed but GTT is allowed: fall back below. */
        } else if (!want_gtt) {
            return RDNA3_KR_NO_MEMORY;
        }
    } else if (want_vram && !want_gtt) {
        /* VRAM explicitly requested but not available. */
        return RDNA3_KR_NO_RESOURCES;
    }

    if (!want_gtt) return RDNA3_KR_NO_RESOURCES;
    if (size > RDNA3_N48N_HEAP_CAP || s->used_gtt > RDNA3_N48N_HEAP_CAP - size)
        return RDNA3_KR_NO_MEMORY;
    rdna3_table_t t;                         /* page-aligned, contiguous, zeroed DMA memory */
    int rc = rdna3_table_alloc(s->core, size, &t);
    if (rc) return kr_of(rc == RDNA3_E_NOSPC ? RDNA3_E_NOMEM : rc);

    b->opaque = t.opaque;
    b->iova = t.iova;
    b->cpu = t.cpu;
    b->size = size;
    b->domain = N48N_GEM_DOMAIN_GTT;
    b->uncached = (in->domain_flags & N48N_GEM_UNCACHED) != 0;
    s->used_gtt += size;

    out[0] = h;
    out[1] = size;
    out[2] = N48N_GEM_DOMAIN_GTT;
    out[3] = N48N_PLACED_CPU_MAPPABLE | N48N_PLACED_ZEROED;
    return RDNA3_KR_SUCCESS;
}

static uint32_t unmap_one(rdna3_n48n_t* s, rdna3_n48n_map_t* m)
{
    int rc = rdna3_vm_unmap(s->core, s->gmc, s->vmid, m->va, m->size);
    if (rc) {                                /* stale TLB entries may remain */
        s->lost = 1;
        return kr_of(rc);
    }
    memset(m, 0, sizeof(*m));
    return RDNA3_KR_SUCCESS;
}

static uint32_t bo_free(rdna3_n48n_t* s, uint64_t h)
{
    rdna3_n48n_bo_t* b = bo_of(s, h);
    if (!b) return RDNA3_KR_NOT_FOUND;
    if (s->lost) return RDNA3_KR_ABORTED;
    /* Lifecycle: do not free a BO that is registered as an active scanout slot. */
    if (s->scan.acquired) {
        for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++)
            if (s->scan.slot_used[i] && s->scan.slot_bo[i] == h) return RDNA3_KR_BUSY;
    }
    if (s->scanx.acquired) {
        for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++)
            if (s->scanx.slot_used[i] && s->scanx.slot_bo[i] == h) return RDNA3_KR_BUSY;
    }
    for (uint32_t i = 0; i < RDNA3_N48N_MAX_MAPS; i++) {
        if (s->map[i].handle != h) continue;
        uint32_t kr = unmap_one(s, &s->map[i]);
        if (kr) return kr;
    }
    if (b->gart) {
        /* the CP may still have a fence write pending into it */
        if (wait_seq(s, s->seq, 2000ull * 1000000ull)) return RDNA3_KR_BUSY;
        if (rdna3_gart_unmap(s->core, s->gmc, b->gart, (uint32_t)(b->size / PAGE))) {
            s->lost = 1;
            return RDNA3_KR_ABORTED;
        }
    }
    if (b->is_vram) {
        int rc = rdna3_gmc_vram_free(s->gmc, b->vram_offset, b->size);
        if (rc) { s->lost = 1; return RDNA3_KR_ABORTED; }
    } else if (b->is_import) {
        /* Imported pages may still be referenced by in-flight GPU work. */
        if (wait_seq(s, s->seq, 2000ull * 1000000ull)) return RDNA3_KR_BUSY;
        if (s->importer.unpin)
            s->importer.unpin(s->importer.ctx, b->host_va, b->size, b->import_tbl.cpu, b->import_npages);
        rdna3_table_free(s->core, &b->import_tbl);
        if (s->used_import >= b->size) s->used_import -= b->size;
        else s->used_import = 0;
        memset(b, 0, sizeof(*b));
        return RDNA3_KR_SUCCESS;
    } else {
        s->core->hal.dma_free(s->core->hal.ctx, b->opaque);
    }
    if (b->domain == N48N_GEM_DOMAIN_VRAM) s->used_vram -= b->size;
    else s->used_gtt -= b->size;
    memset(b, 0, sizeof(*b));
    return RDNA3_KR_SUCCESS;
}

static uint32_t bo_import_host(rdna3_n48n_t* s, const uint64_t* sin, uint64_t* out)
{
    const uint64_t host_va = sin[0];
    const uint64_t size = sin[1];
    const uint64_t flags = sin[2];
    const uint64_t gpu_va_in = sin[3];

    if (s->lost) return RDNA3_KR_ABORTED;
    if (!s->importer.pin || !s->importer.unpin) return RDNA3_KR_UNSUPPORTED;
    /* Ownership boundary: portable core validates shape/range; platform importer
     * must pin only caller-owned pages (IOKit IOMemoryDescriptor with task). */
    if (host_va == 0 || !size || (size & (PAGE - 1)) || (host_va & (PAGE - 1))) return RDNA3_KR_BAD_ARGUMENT;
    if (size < PAGE || size > RDNA3_N48N_IMPORT_MAX_BO) return RDNA3_KR_BAD_ARGUMENT;
    if (host_va > UINT64_MAX - size) return RDNA3_KR_BAD_ARGUMENT;
    if (s->used_import > RDNA3_N48N_IMPORT_CAP - size) return RDNA3_KR_NO_RESOURCES;

    const uint32_t npages = (uint32_t)(size / PAGE);
    if ((uint64_t)npages != size / PAGE) return RDNA3_KR_BAD_ARGUMENT;

    /* If mapping at import, validate VA/flags now (no partial side effects). */
    uint32_t map_flags = RDNA3_VM_SYSTEM;
    uint64_t map_va = 0;
    if (gpu_va_in) {
        if (!va_canon(gpu_va_in)) return RDNA3_KR_BAD_ARGUMENT;
        map_va = gpu_va_in & VA_MASK;
        if ((map_va & (PAGE - 1)) || map_va < RDNA3_VA_MIN || map_va >= RDNA3_VA_LIMIT ||
            size > RDNA3_VA_LIMIT - map_va)
            return RDNA3_KR_BAD_ARGUMENT;
        const uint64_t allowed = (uint64_t)N48N_VM_PAGE_READABLE | N48N_VM_PAGE_WRITEABLE |
                                 N48N_VM_PAGE_EXECUTABLE | N48N_VM_PAGE_PRT | N48N_VM_MTYPE_MASK;
        if (flags & ~allowed) return RDNA3_KR_BAD_ARGUMENT;
        if (flags & N48N_VM_PAGE_READABLE)   map_flags |= RDNA3_VM_READ;
        if (flags & N48N_VM_PAGE_WRITEABLE)  map_flags |= RDNA3_VM_WRITE;
        if (flags & N48N_VM_PAGE_EXECUTABLE) map_flags |= RDNA3_VM_EXEC;
        if (flags & N48N_VM_PAGE_PRT)        map_flags |= RDNA3_VM_PRT;
        if ((flags & N48N_VM_MTYPE_MASK) == N48N_VM_MTYPE_UC) map_flags |= RDNA3_VM_UNCACHED;
        if (!(map_flags & (RDNA3_VM_READ | RDNA3_VM_WRITE | RDNA3_VM_EXEC | RDNA3_VM_PRT)))
            return RDNA3_KR_BAD_ARGUMENT;
    } else if (flags) {
        return RDNA3_KR_BAD_ARGUMENT;
    }

    uint32_t h = 1;
    while (h < N48N_MAX_BOS && (s->bo[h].opaque || s->bo[h].is_vram || s->bo[h].is_import)) h++;
    if (h == N48N_MAX_BOS) return RDNA3_KR_NO_RESOURCES;

    rdna3_n48n_bo_t* b = &s->bo[h];
    memset(b, 0, sizeof(*b));

    uint64_t tbl_size = ((uint64_t)npages * 8 + PAGE - 1) & ~(PAGE - 1);
    int rc = rdna3_table_alloc(s->core, tbl_size, &b->import_tbl);
    if (rc) return kr_of(rc == RDNA3_E_NOSPC ? RDNA3_E_NOMEM : rc);

    rc = s->importer.pin(s->importer.ctx, host_va, size, b->import_tbl.cpu, npages);
    if (rc) {
        rdna3_table_free(s->core, &b->import_tbl);
        return kr_of(rc);
    }
    for (uint32_t i = 0; i < npages; i++) {
        uint64_t p = b->import_tbl.cpu[i];
        if (!p || (p & (PAGE - 1)) || (p & ~RDNA3_PTE_ADDR_MASK)) {
            s->importer.unpin(s->importer.ctx, host_va, size, b->import_tbl.cpu, npages);
            rdna3_table_free(s->core, &b->import_tbl);
            return RDNA3_KR_BAD_ARGUMENT;
        }
    }

    b->is_import = 1;
    b->host_va = host_va;
    b->iova = b->import_tbl.cpu[0];
    b->size = size;
    b->domain = N48N_GEM_DOMAIN_GTT; /* system pages */
    b->uncached = 0;
    b->import_npages = npages;
    s->used_import += size;

    /* Optional immediate mapping. */
    if (gpu_va_in) {
        /* Find a free map slot first. */
        uint32_t slot = 0;
        while (slot < RDNA3_N48N_MAX_MAPS && s->map[slot].handle) slot++;
        if (slot == RDNA3_N48N_MAX_MAPS) {
            s->used_import -= size;
            s->importer.unpin(s->importer.ctx, host_va, size, b->import_tbl.cpu, npages);
            rdna3_table_free(s->core, &b->import_tbl);
            memset(b, 0, sizeof(*b));
            return RDNA3_KR_NO_RESOURCES;
        }
        /* Map in contiguous physical runs (common case: 1 run). */
        for (uint32_t i = 0; i < npages; ) {
            uint32_t run = 1;
            while (i + run < npages &&
                   b->import_tbl.cpu[i + run] == b->import_tbl.cpu[i + run - 1] + PAGE)
                run++;
            rc = rdna3_vm_map(s->core, s->gmc, s->vmid, map_va + (uint64_t)i * PAGE,
                              b->import_tbl.cpu[i], (uint64_t)run * PAGE, map_flags);
            if (rc) {
                /* rollback mapped pages (by runs for efficiency) */
                uint32_t mapped = i;
                for (uint32_t j = 0; j < mapped; ) {
                    uint32_t r = 1;
                    while (j + r < mapped &&
                           b->import_tbl.cpu[j + r] == b->import_tbl.cpu[j + r - 1] + PAGE)
                        r++;
                    (void)rdna3_vm_unmap(s->core, s->gmc, s->vmid, map_va + (uint64_t)j * PAGE,
                                         (uint64_t)r * PAGE);
                    j += r;
                }
                s->used_import -= size;
                s->importer.unpin(s->importer.ctx, host_va, size, b->import_tbl.cpu, npages);
                rdna3_table_free(s->core, &b->import_tbl);
                memset(b, 0, sizeof(*b));
                return kr_of(rc == RDNA3_E_NOSPC ? RDNA3_E_INVAL : rc);
            }
            i += run;
        }
        s->map[slot].va = map_va;
        s->map[slot].size = size;
        s->map[slot].handle = h;
        out[2] = map_va;
    } else {
        out[2] = 0;
    }

    out[0] = h;
    out[1] = size;
    out[3] = N48N_PLACED_HOST_IMPORT;
    return RDNA3_KR_SUCCESS;
}

static uint32_t gem_va(rdna3_n48n_t* s, const struct n48n_gem_va* v)
{
    if (s->lost) return RDNA3_KR_ABORTED;
    if (v->_pad || v->vm_timeline_point || v->vm_timeline_syncobj_out || v->num_syncobj_handles ||
        v->input_fence_syncobj_handles || !va_canon(v->va_address))
        return RDNA3_KR_BAD_ARGUMENT;
    if (v->operation != N48N_VA_OP_MAP && v->operation != N48N_VA_OP_UNMAP)
        return RDNA3_KR_UNSUPPORTED;

    rdna3_n48n_bo_t* b = bo_of(s, v->handle);
    if (!b) return RDNA3_KR_NOT_FOUND;
    const uint64_t va = v->va_address & VA_MASK;

    if (v->operation == N48N_VA_OP_UNMAP) {
        if (!v->map_size || (v->map_size & (PAGE - 1)) || (va & (PAGE - 1)))
            return RDNA3_KR_BAD_ARGUMENT;
        for (uint32_t i = 0; i < RDNA3_N48N_MAX_MAPS; i++) {
            rdna3_n48n_map_t* m = &s->map[i];
            if (m->handle == v->handle && m->va == va && m->size == v->map_size)
                return unmap_one(s, m);
        }
        return RDNA3_KR_NOT_FOUND;
    }

    if (!v->map_size || (v->map_size & (PAGE - 1)) || (v->offset_in_bo & (PAGE - 1)))
        return RDNA3_KR_BAD_ARGUMENT;
    if (v->offset_in_bo >= b->size || v->map_size > b->size - v->offset_in_bo)
        return RDNA3_KR_BAD_ARGUMENT;
    if ((va & (PAGE - 1)) || va < RDNA3_VA_MIN || va >= RDNA3_VA_LIMIT || v->map_size > RDNA3_VA_LIMIT - va)
        return RDNA3_KR_BAD_ARGUMENT;

    uint32_t flags = (b->is_vram ? 0u : RDNA3_VM_SYSTEM);
    if (v->flags & N48N_VM_PAGE_READABLE)   flags |= RDNA3_VM_READ;
    if (v->flags & N48N_VM_PAGE_WRITEABLE)  flags |= RDNA3_VM_WRITE;
    if (v->flags & N48N_VM_PAGE_EXECUTABLE) flags |= RDNA3_VM_EXEC;
    if (v->flags & N48N_VM_PAGE_PRT)        flags |= RDNA3_VM_PRT;
    if (b->uncached || (v->flags & N48N_VM_MTYPE_MASK) == N48N_VM_MTYPE_UC) flags |= RDNA3_VM_UNCACHED;
    if (!(flags & (RDNA3_VM_READ | RDNA3_VM_WRITE | RDNA3_VM_EXEC | RDNA3_VM_PRT)))
        return RDNA3_KR_BAD_ARGUMENT;

    uint32_t slot = 0;
    while (slot < RDNA3_N48N_MAX_MAPS && s->map[slot].handle) slot++;
    if (slot == RDNA3_N48N_MAX_MAPS) return RDNA3_KR_NO_RESOURCES;

    int rc = RDNA3_OK;
    if (b->is_import) {
        const uint32_t first = (uint32_t)(v->offset_in_bo / PAGE);
        const uint32_t npages = (uint32_t)(v->map_size / PAGE);
        if ((uint64_t)npages != v->map_size / PAGE || first > b->import_npages || npages > b->import_npages - first)
            return RDNA3_KR_BAD_ARGUMENT;
        for (uint32_t i = 0; i < npages; ) {
            uint32_t run = 1;
            while (i + run < npages &&
                   b->import_tbl.cpu[first + i + run] == b->import_tbl.cpu[first + i + run - 1] + PAGE)
                run++;
            rc = rdna3_vm_map(s->core, s->gmc, s->vmid, va + (uint64_t)i * PAGE,
                              b->import_tbl.cpu[first + i], (uint64_t)run * PAGE, flags);
            if (rc) {
                uint32_t mapped = i;
                for (uint32_t j = 0; j < mapped; ) {
                    uint32_t r = 1;
                    while (j + r < mapped &&
                           b->import_tbl.cpu[first + j + r] == b->import_tbl.cpu[first + j + r - 1] + PAGE)
                        r++;
                    (void)rdna3_vm_unmap(s->core, s->gmc, s->vmid, va + (uint64_t)j * PAGE,
                                         (uint64_t)r * PAGE);
                    j += r;
                }
                if (rc == RDNA3_E_NOSPC) return RDNA3_KR_BAD_ARGUMENT;
                return kr_of(rc);
            }
            i += run;
        }
    } else {
        rc = rdna3_vm_map(s->core, s->gmc, s->vmid, va, b->iova + v->offset_in_bo, v->map_size, flags);
        if (rc) {
            if (rc == RDNA3_E_NOSPC) return RDNA3_KR_BAD_ARGUMENT;
            return kr_of(rc);
        }
    }
    s->map[slot].va = va;
    s->map[slot].size = v->map_size;
    s->map[slot].handle = v->handle;
    return RDNA3_KR_SUCCESS;
}

/* ---- contexts ---- */

static uint32_t ctx_op(rdna3_n48n_t* s, const struct n48n_ctx* in, struct n48n_ctx* out)
{
    memset(out, 0, sizeof(*out));
    if (in->op == N48N_CTX_OP_ALLOC) {
        for (uint32_t i = 0; i < N48N_MAX_CTX; i++) {
            if (s->ctx_used & (1ull << i)) continue;
            s->ctx_used |= 1ull << i;
            out->op = i + 1;                 /* dword0 of the reply */
            return RDNA3_KR_SUCCESS;
        }
        return RDNA3_KR_NO_RESOURCES;
    }
    if (!in->ctx_id || in->ctx_id > N48N_MAX_CTX || !(s->ctx_used & (1ull << (in->ctx_id - 1))))
        return RDNA3_KR_NOT_FOUND;
    if (in->op == N48N_CTX_OP_FREE) {
        s->ctx_used &= ~(1ull << (in->ctx_id - 1));
        return RDNA3_KR_SUCCESS;
    }
    if (in->op == N48N_CTX_OP_QUERY_STATE2) {
        if (s->lost) out->op = (uint32_t)N48N_CTX_QUERY2_RESET;
        return RDNA3_KR_SUCCESS;
    }
    return RDNA3_KR_UNSUPPORTED;
}

/* ---- submission ---- */

static uint32_t* release_mem(uint32_t* p, uint64_t addr, uint64_t value)
{
    *p++ = PKT3(IT_RELEASE_MEM, 6);
    *p++ = RELMEM_CNTL;
    *p++ = RELMEM_DATA64;
    *p++ = (uint32_t)addr;
    *p++ = (uint32_t)(addr >> 32);
    *p++ = (uint32_t)value;
    *p++ = (uint32_t)(value >> 32);
    *p++ = 0;
    return p;
}

static const rdna3_n48n_ring_t* find_queue(const rdna3_n48n_t* s, uint32_t ip_type, uint32_t inst, uint32_t ring_id)
{
    for (uint32_t i = 0; i < s->num_queues; i++) {
        const rdna3_n48n_queue_t* q = &s->queues[i];
        if (q->q.emit && q->ip_type == ip_type && q->ip_instance == inst && q->ring == ring_id)
            return &q->q;
    }
    if (s->ring.emit && ip_type == N48N_HW_IP_GFX && inst == 0 && ring_id == 0)
        return &s->ring;
    return 0;
}

static int ip_type_supported(uint32_t ip_type)
{
    return ip_type == N48N_HW_IP_GFX || ip_type == N48N_HW_IP_COMPUTE ||
           ip_type == N48N_HW_IP_SDMA || ip_type == N48N_HW_IP_VCN_DEC ||
           ip_type == N48N_HW_IP_VCN_ENC || ip_type == N48N_HW_IP_VCN_JPEG;
}

static int ip_uses_gfx_pm4(uint32_t ip_type)
{
    return ip_type == N48N_HW_IP_GFX || ip_type == N48N_HW_IP_COMPUTE;
}

static uint32_t* sdma_nop(uint32_t* p, uint32_t count)
{
    while (count--) *p++ = 0u; /* SDMA_OP_NOP */
    return p;
}

static uint32_t* sdma_pad8(uint32_t* p, uint32_t* start)
{
    uint32_t used = (uint32_t)(p - start);
    uint32_t pad = (8u - (used & 7u)) & 7u;
    return sdma_nop(p, pad);
}

/* SDMA v6.0 INDIRECT_BUFFER (op=4): 6 DW, must start/end on 8-DW boundary.
 * vmid in header bits 16..19; ib_size is DWORD count. */
static uint32_t* sdma_indirect(uint32_t* p, uint64_t va, uint32_t ib_bytes, uint32_t vmid)
{
    *p++ = (4u << 0) | ((vmid & 0xFu) << 16); /* SDMA_OP_INDIRECT | VMID */
    *p++ = (uint32_t)va & 0xFFFFFFE0u;        /* 32-byte aligned */
    *p++ = (uint32_t)(va >> 32);
    *p++ = (ib_bytes / 4u) & 0x000FFFFFu;      /* ib_size in DWORDs */
    *p++ = 0; /* csa lo */
    *p++ = 0; /* csa hi */
    return p;
}

/* SDMA FENCE (op=5): 4 DW, mtype UC. 64-bit value uses two fence packets. */
static uint32_t* sdma_fence64(uint32_t* p, uint64_t addr, uint64_t value)
{
    /* low 32 */
    *p++ = (5u << 0) | (3u << 16); /* SDMA_OP_FENCE | MTYPE_UC */
    *p++ = (uint32_t)addr;
    *p++ = (uint32_t)(addr >> 32);
    *p++ = (uint32_t)value;
    /* high 32 at addr+4 */
    *p++ = (5u << 0) | (3u << 16);
    *p++ = (uint32_t)(addr + 4u);
    *p++ = (uint32_t)((addr + 4u) >> 32);
    *p++ = (uint32_t)(value >> 32);
    return p;
}

int rdna3_n48n_set_queue(rdna3_n48n_t* s, uint32_t ip_type, uint32_t ip_instance, uint32_t ring_id,
                         const rdna3_n48n_ring_t* q)
{
    if (!s || !q || !q->emit || !ip_type_supported(ip_type))
        return RDNA3_E_INVAL;
    n48n_lock(s);
    if (!s->vmid) { n48n_unlock(s); return RDNA3_E_INVAL; }
    for (uint32_t i = 0; i < s->num_queues; i++) {
        rdna3_n48n_queue_t* e = &s->queues[i];
        if (e->ip_type == ip_type && e->ip_instance == ip_instance && e->ring == ring_id) {
            e->q = *q;
            n48n_unlock(s);
            return RDNA3_OK;
        }
    }
    if (s->num_queues >= RDNA3_N48N_MAX_QUEUES) { n48n_unlock(s); return RDNA3_E_NOSPC; }
    rdna3_n48n_queue_t* e = &s->queues[s->num_queues++];
    e->ip_type = ip_type;
    e->ip_instance = ip_instance;
    e->ring = ring_id;
    e->q = *q;
    n48n_unlock(s);
    return RDNA3_OK;
}

static int range_mapped(const rdna3_n48n_t* s, uint64_t va, uint64_t bytes)
{
    const rdna3_vm_t* vm = &s->gmc->vm[s->vmid - RDNA3_VMID_FIRST];
    uint64_t pte;
    if (bytes == 0) return 1;
    if (va >= RDNA3_VA_LIMIT || bytes > RDNA3_VA_LIMIT - va) return 0;
    uint64_t end = va + bytes;
    for (uint64_t p = va & ~((uint64_t)PAGE - 1); p < end; p += (uint64_t)PAGE) {
        if (rdna3_vm_pt_lookup(vm, p, &pte)) return 0;
        if (p > UINT64_MAX - (uint64_t)PAGE) return 0;
    }
    return 1;
}

static uint32_t submit(rdna3_n48n_t* s, const void* in, size_t size, uint64_t* seq_out)
{
    struct n48n_cs_in h;
    if (size < sizeof(h)) return RDNA3_KR_BAD_ARGUMENT;
    memcpy(&h, in, sizeof(h));
    if (h.abi != N48N_ABI_VERSION || !h.num_ibs || h.num_ibs > N48N_MAX_IBS ||
        size != sizeof(h) + (size_t)h.num_ibs * sizeof(struct n48n_cs_ib) ||
        (h.flags & ~N48N_CS_HAS_FENCE) || h.reserved)
        return RDNA3_KR_BAD_ARGUMENT;
    if (!h.ctx_id || h.ctx_id > N48N_MAX_CTX || !(s->ctx_used & (1ull << (h.ctx_id - 1))))
        return RDNA3_KR_NOT_FOUND;
    if (s->lost) return RDNA3_KR_ABORTED;

    /* Validate IBs and ensure every referenced queue exists. Mixed queues are supported:
     * IBs are emitted in order, segmented by (ip_type, ip_instance, ring). */
    const uint32_t accepted = N48N_IB_FLAG_PREAMBLE | N48N_IB_FLAG_PREEMPT |
                              N48N_IB_FLAG_TC_WB_NOT_INVALIDATE;
    for (uint32_t i = 0; i < h.num_ibs; i++) {
        struct n48n_cs_ib ib;
        memcpy(&ib, (const uint8_t*)in + sizeof(h) + i * sizeof(ib), sizeof(ib));
        const uint64_t va = ib.va_start & VA_MASK;
        if ((ib.flags & ~accepted) || !ip_type_supported(ib.ip_type))
            return RDNA3_KR_UNSUPPORTED;
        if (!va_canon(ib.va_start) || (va & 3) || !ib.ib_bytes || (ib.ib_bytes & 3) ||
            ib.ib_bytes / 4 > RDNA3_N48N_IB_MAX_DW || !range_mapped(s, va, ib.ib_bytes))
            return RDNA3_KR_BAD_ARGUMENT;
        if (!find_queue(s, ib.ip_type, ib.ip_instance, ib.ring)) {
            /* Queue type is known but not registered in this driver instance. */
            return RDNA3_KR_NOT_READY;
        }
        /* VCN portable core: no CPU fence fallback and no hardware VCN fence packet.
         * Without a real VCN fence path we cannot advance ring/submit fences safely,
         * so VCN submits are explicitly refused (single stable refusal). */
        if (ib.ip_type == N48N_HW_IP_VCN_DEC || ib.ip_type == N48N_HW_IP_VCN_ENC || ib.ip_type == N48N_HW_IP_VCN_JPEG)
            return RDNA3_KR_UNSUPPORTED;
    }

    rdna3_n48n_bo_t* fence_bo = 0;
    if (h.flags & N48N_CS_HAS_FENCE) {
        fence_bo = bo_of(s, h.fence_handle);
        if (!fence_bo) return RDNA3_KR_NOT_FOUND;
        if ((h.fence_offset & 7) || fence_bo->size > RDNA3_N48N_FENCE_BO_MAX ||
            h.fence_offset > fence_bo->size - 8)
            return RDNA3_KR_BAD_ARGUMENT;
        if (fence_bo->is_vram) {
            /* RELEASE_MEM uses a GART/system address; VRAM fence BOs are not supported. */
            return RDNA3_KR_BAD_ARGUMENT;
        }
        if (!fence_bo->gart) {                      /* RELEASE_MEM runs in VMID 0 */
            uint64_t pages[RDNA3_N48N_FENCE_BO_MAX / PAGE];
            const uint32_t n = (uint32_t)(fence_bo->size / PAGE);
            if (n == 0 || n > RDNA3_N48N_FENCE_BO_MAX / PAGE) return RDNA3_KR_BAD_ARGUMENT;
            if (fence_bo->is_import) {
                if (n > fence_bo->import_npages || !fence_bo->import_tbl.cpu) return RDNA3_KR_BAD_ARGUMENT;
                for (uint32_t i = 0; i < n; i++) pages[i] = fence_bo->import_tbl.cpu[i];
            } else {
                for (uint32_t i = 0; i < n; i++) pages[i] = fence_bo->iova + i * PAGE;
            }
            int rc = rdna3_gart_map(s->core, s->gmc, pages, n, &fence_bo->gart);
            if (rc) { fence_bo->gart = 0; return kr_of(rc); }
        }
    }

    const uint64_t seq = s->seq + 1;
    uint32_t emitted_segments = 0;

    /* Emit in-order segments. A segment is a maximal run of IBs targeting the same queue. */
    for (uint32_t i = 0; i < h.num_ibs; ) {
        struct n48n_cs_ib ib0;
        memcpy(&ib0, (const uint8_t*)in + sizeof(h) + i * sizeof(ib0), sizeof(ib0));
        const rdna3_n48n_ring_t* q = find_queue(s, ib0.ip_type, ib0.ip_instance, ib0.ring);
        if (!q || !q->emit) return RDNA3_KR_NOT_READY;

        uint32_t pm4[RDNA3_N48N_PM4_MAX], *p = pm4;
        const int gfx_pm4 = ip_uses_gfx_pm4(ib0.ip_type);
        const int is_sdma = (ib0.ip_type == N48N_HW_IP_SDMA);
        uint32_t j = i;
        for (; j < h.num_ibs; j++) {
            struct n48n_cs_ib ib;
            memcpy(&ib, (const uint8_t*)in + sizeof(h) + j * sizeof(ib), sizeof(ib));
            if (ib.ip_type != ib0.ip_type || ib.ip_instance != ib0.ip_instance || ib.ring != ib0.ring)
                break;
            const uint64_t va = ib.va_start & VA_MASK;
            if (gfx_pm4) {
                *p++ = PKT3(IT_INDIRECT_BUFFER, 2);
                *p++ = (uint32_t)va;
                *p++ = (uint32_t)(va >> 32);
                *p++ = ib.ib_bytes / 4 | (s->vmid << 24);
            } else if (is_sdma) {
                /* SDMA IBs must start on 8-DW boundary. */
                p = sdma_pad8(p, pm4);
                p = sdma_indirect(p, va, ib.ib_bytes, s->vmid);
            } else {
                /* VCN is rejected during validation (no CPU fallback / no real fence path). */
                return RDNA3_KR_UNSUPPORTED;
            }
            if ((uint32_t)(p - pm4) > RDNA3_N48N_PM4_MAX - 32u) return RDNA3_KR_BAD_ARGUMENT;
        }

        /* Attach fences to the last emitted segment so prior same-queue work is ordered.
         * For mixed queues, callers requiring cross-queue ordering must use explicit sync;
         * portable core documents this limitation. */
        const int last_seg = (j == h.num_ibs);
        if (last_seg) {
            if (h.flags & N48N_CS_HAS_FENCE) {
                if (gfx_pm4) p = release_mem(p, fence_bo->gart + h.fence_offset, seq);
                else if (is_sdma) { p = sdma_pad8(p, pm4); p = sdma_fence64(p, fence_bo->gart + h.fence_offset, seq); }
                else return RDNA3_KR_UNSUPPORTED; /* VCN fence unsupported (no CPU fallback) */
            }
            if (gfx_pm4) p = release_mem(p, s->fence_gart, seq);
            else if (is_sdma) { p = sdma_pad8(p, pm4); p = sdma_fence64(p, s->fence_gart, seq); }
            else return RDNA3_KR_UNSUPPORTED; /* VCN internal fence unsupported */
        }
        if (is_sdma) p = sdma_pad8(p, pm4);

        if ((uint32_t)(p - pm4) > RDNA3_N48N_PM4_MAX) return RDNA3_KR_BAD_ARGUMENT;
        if (p == pm4) return RDNA3_KR_BAD_ARGUMENT;

        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        int erc = q->emit(q->ctx, pm4, (uint32_t)(p - pm4));
        if (erc) {
            if (erc == RDNA3_E_NOTREADY) return RDNA3_KR_NOT_READY;
            return RDNA3_KR_NO_RESOURCES;
        }
        emitted_segments++;
        i = j;
    }

    if (!emitted_segments) return RDNA3_KR_BAD_ARGUMENT;
    s->seq = seq;
    *seq_out = seq;
    return RDNA3_KR_SUCCESS;
}

/* ---- dispatch ---- */

/* ---- scanout / WSI (software-tracked state machine) ---- */

static uint64_t scan_frame(const rdna3_n48n_t* s)
{
    return s->scan.frame_base + s->scan.latched + s->scan.vupdates;
}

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

static void scan_fill_query(const rdna3_n48n_t* s, struct n48n_scan_query* q)
{
    memset(q, 0, sizeof(*q));
    q->h_active = s->scan.w;
    q->v_active = s->scan.h;
    q->h_total = s->scan.w; /* unknown totals in software model */
    q->v_total = s->scan.h;
    q->pitch_px = s->scan.pitch_px;
    q->hubp_format = N48N_SCAN_FMT_ARGB8888;
    q->refresh_mhz = s->scan.refresh_mhz;
    q->dcc_en = 0;
    q->frame_count = scan_frame(s);
    q->console_mc = s->scan.console_mc;
    q->plane_mc = s->scan.plane_mc ? s->scan.plane_mc : s->scan.console_mc;
    q->earliest_mc = q->plane_mc;
    q->acquired = s->scan.acquired;
    q->plane_w = s->scan.w;
    q->plane_h = s->scan.h;
    if (s->scan.dcn_bound) {
        rdna3_dcn_info_t info;
        if (rdna3_dcn_probe(s->scan.dcn_core, &info) == RDNA3_OK && s->scan.dcn_pipe < info.npipes) {
            const rdna3_dcn_pipe_t* p = &info.pipe[s->scan.dcn_pipe];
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
    } else if (s->scan.mode_valid) {
        q->flags |= N48N_SCANQ_LIT | N48N_SCANQ_NATIVE | N48N_SCANQ_GEOM_OK | N48N_SCANQ_DTO_VALID;
    }
    if (s->scan.acquired) q->flags |= N48N_SCANQ_ACQUIRED;
}

static uint32_t scan_acquire(rdna3_n48n_t* s, uint64_t* out)
{
    if (s->scan.acquired) return RDNA3_KR_BUSY;
    if (s->scan.dcn_bound) {
        rdna3_dcn_info_t info;
        rdna3_dcn_pipe_t p;
        int rc = rdna3_dcn_probe(s->scan.dcn_core, &info);
        if (rc) return RDNA3_KR_NOT_READY;
        if (s->scan.dcn_pipe >= info.npipes) return RDNA3_KR_BAD_ARGUMENT;
        p = info.pipe[s->scan.dcn_pipe];
        if (!p.otg_enabled || !p.hubp_active) return RDNA3_KR_NOT_READY;
        /* Derive mode from probed pipe when not explicitly configured. */
        if (!s->scan.mode_valid || s->scan.w == 0) {
            s->scan.w = p.h_active ? p.h_active : p.viewport_w;
            s->scan.h = p.v_active ? p.v_active : p.viewport_h;
            s->scan.pitch_px = p.pitch_pixels;
            s->scan.mode_valid = (s->scan.w && s->scan.h && s->scan.pitch_px >= s->scan.w) ? 1u : 0u;
        }
        /* Console MC is the currently programmed hardware surface. */
        if (p.surface_mc) s->scan.console_mc = p.surface_mc;
        s->scan.plane_mc = p.surface_mc;
        if (p.pixel_format == N48N_SCAN_FMT_ARGB8888 || p.pixel_format == 0) {
            /* ok */
        } else {
            /* Non-ARGB8888 console: still allow acquire but keep mode as reported. */
        }
    }
    if (!s->scan.mode_valid) return RDNA3_KR_NOT_READY;
    s->scan.acquired = 1;
    s->scan.front_slot = N48N_SCAN_NO_SLOT;
    s->scan.pending_slot = N48N_SCAN_NO_SLOT;
    if (!s->scan.plane_mc) s->scan.plane_mc = s->scan.console_mc;
    s->scan.frame_base = scan_frame(s); /* keep monotonic */
    s->scan.vupdates = 0;
    out[0] = s->scan.console_mc;
    out[1] = scan_frame(s);
    return RDNA3_KR_SUCCESS;
}

static uint32_t scan_register(rdna3_n48n_t* s, const struct n48n_scan_reg* r, uint64_t* out)
{
    if (!s->scan.acquired) return RDNA3_KR_NOT_READY;
    if (!r || r->reserved0) return RDNA3_KR_BAD_ARGUMENT;
    if (r->format != N48N_SCAN_FMT_ARGB8888) return RDNA3_KR_BAD_ARGUMENT;
    if (!s->scan.mode_valid) return RDNA3_KR_NOT_READY;
    if (r->width != s->scan.w || r->height != s->scan.h) return RDNA3_KR_BAD_ARGUMENT;
    if (r->pitch_bytes != s->scan.pitch_px * 4u) return RDNA3_KR_BAD_ARGUMENT;
    rdna3_n48n_bo_t* b = bo_of(s, r->handle);
    if (!b) return RDNA3_KR_NOT_FOUND;
    /* Scanout requires a visible VRAM BO (ABI contract). */
    if (b->domain != N48N_GEM_DOMAIN_VRAM || b->is_import) return RDNA3_KR_BAD_ARGUMENT;
    const uint64_t need = r->offset + (uint64_t)r->pitch_bytes * (uint64_t)r->height;
    if (need < r->offset || need > b->size) return RDNA3_KR_BAD_ARGUMENT;
    const uint64_t mc = b->iova + r->offset;
    if (mc & 0xFFFFu) return RDNA3_KR_BAD_ARGUMENT; /* 64KB aligned */
    /* Reuse existing slot for same BO/offset or allocate free slot. */
    uint32_t slot = N48N_SCAN_NO_SLOT;
    for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++) {
        if (s->scan.slot_used[i] && s->scan.slot_bo[i] == r->handle && s->scan.slot_off[i] == r->offset) {
            slot = i; break;
        }
    }
    if (slot == N48N_SCAN_NO_SLOT) {
        for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++) {
            if (!s->scan.slot_used[i]) { slot = i; break; }
        }
    }
    if (slot == N48N_SCAN_NO_SLOT) return RDNA3_KR_NO_RESOURCES;
    s->scan.slot_used[slot] = 1;
    s->scan.slot_mc[slot] = mc;
    s->scan.slot_bo[slot] = r->handle;
    s->scan.slot_off[slot] = r->offset;
    s->scan.slot_pitch[slot] = r->pitch_bytes;
    s->scan.slot_flags[slot] = N48N_SCANSLOT_REUSABLE;
    out[0] = slot;
    out[1] = mc;
    return RDNA3_KR_SUCCESS;
}

static uint32_t scan_present(rdna3_n48n_t* s, uint64_t slot, uint64_t flags, uint64_t* out)
{
    if (!s->scan.acquired) return RDNA3_KR_NOT_READY;
    if (flags != 0) return RDNA3_KR_BAD_ARGUMENT;
    if (slot >= N48N_SCAN_MAX_SLOTS || !s->scan.slot_used[slot]) return RDNA3_KR_NOT_FOUND;
    if (s->scan.pending_slot != N48N_SCAN_NO_SLOT && s->scan.pending_slot != (uint32_t)slot)
        s->scan.replaced++;
    s->scan.pending_slot = (uint32_t)slot;
    s->scan.presents++;
    s->scan.slot_presents[slot]++;

    if (s->scan.dcn_bound) {
        /* Real DCN path: program page flip through DCN state machine when available. */
        rdna3_dcn_flip_status_t st;
        int rc;
        if (s->scan.dcn_sm) {
            rc = rdna3_dcn_atomic_flip_sm(s->scan.dcn_core, (rdna3_dcn_state_t*)s->scan.dcn_sm,
                                          s->scan.dcn_pipe, s->scan.slot_mc[slot],
                                          s->scan.dcn_wait_vblank ? 1u : 0u,
                                          s->scan.dcn_wait_vblank ? 1000u : 0u, &st);
        } else {
            rc = rdna3_dcn_page_flip(s->scan.dcn_core, s->scan.dcn_pipe, s->scan.slot_mc[slot],
                                     s->scan.dcn_wait_vblank ? 1u : 0u, &st);
        }
        if (rc) {
            /* Keep pending state so caller can observe failure/retry; do not latch. */
            s->scan.slot_flags[slot] = N48N_SCANSLOT_PENDING;
            if (rc == RDNA3_E_NOTREADY || rc == RDNA3_E_BUSY) return RDNA3_KR_BUSY;
            if (rc == RDNA3_E_TIMEDOUT) return RDNA3_KR_TIMEOUT;
            if (rc == RDNA3_E_INVAL || rc == RDNA3_E_NOSPC) return RDNA3_KR_BAD_ARGUMENT;
            return RDNA3_KR_ABORTED;
        }
        s->scan.vupdates++;
        s->scan.front_slot = (uint32_t)slot;
        s->scan.pending_slot = st.pending ? (uint32_t)slot : N48N_SCAN_NO_SLOT;
        s->scan.plane_mc = s->scan.slot_mc[slot];
        s->scan.latched++;
        s->scan.slot_latches[slot]++;
        s->scan.last_latch_frame = scan_frame(s);
        s->scan.slot_flags[slot] = st.pending ? N48N_SCANSLOT_PENDING : N48N_SCANSLOT_INUSE;
        for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++) {
            if (i != (uint32_t)slot && s->scan.slot_used[i])
                s->scan.slot_flags[i] = (s->scan.pending_slot == i) ? N48N_SCANSLOT_PENDING : N48N_SCANSLOT_REUSABLE;
        }
        out[0] = s->scan.presents;
        out[1] = scan_frame(s);
        out[2] = s->scan.vupdates;
        return RDNA3_KR_SUCCESS;
    }

    /* Software model: latch immediately. */
    s->scan.vupdates++;
    s->scan.front_slot = (uint32_t)slot;
    s->scan.pending_slot = N48N_SCAN_NO_SLOT;
    s->scan.plane_mc = s->scan.slot_mc[slot];
    s->scan.latched++;
    s->scan.slot_latches[slot]++;
    s->scan.last_latch_frame = scan_frame(s);
    s->scan.slot_flags[slot] = N48N_SCANSLOT_INUSE;
    for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++) {
        if (i != (uint32_t)slot && s->scan.slot_used[i])
            s->scan.slot_flags[i] = N48N_SCANSLOT_REUSABLE;
    }
    out[0] = s->scan.presents; /* present id */
    out[1] = scan_frame(s);    /* target frame */
    out[2] = s->scan.vupdates; /* vupdate count at program */
    return RDNA3_KR_SUCCESS;
}

static void scan_fill_status(const rdna3_n48n_t* s, struct n48n_scan_status* st)
{
    memset(st, 0, sizeof(*st));
    st->acquired = s->scan.acquired;
    st->flags = 0;
    st->front_slot = s->scan.front_slot;
    st->pending_slot = s->scan.pending_slot;
    st->frame_count = scan_frame(s);
    st->console_mc = s->scan.console_mc;
    st->plane_mc = s->scan.plane_mc ? s->scan.plane_mc : s->scan.console_mc;
    st->earliest_mc = st->plane_mc;
    st->presents = s->scan.presents;
    st->latched = s->scan.latched;
    st->replaced = s->scan.replaced;
    st->repeats = s->scan.repeats;
    st->vupdates = s->scan.vupdates;
    if (s->scan.dcn_bound) {
        rdna3_dcn_flip_status_t fs;
        if (rdna3_dcn_get_flip_status(s->scan.dcn_core, s->scan.dcn_pipe, &fs) == RDNA3_OK) {
            st->plane_mc = fs.current_mc ? fs.current_mc : st->plane_mc;
            st->earliest_mc = st->plane_mc;
            if (fs.pending && st->pending_slot == N48N_SCAN_NO_SLOT && st->front_slot < N48N_SCAN_MAX_SLOTS)
                st->pending_slot = st->front_slot;
        }
    }
    for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++) {
        st->slot[i].mc = s->scan.slot_mc[i];
        st->slot[i].latched_frame = (s->scan.front_slot == i) ? s->scan.last_latch_frame : 0;
        st->slot[i].used = s->scan.slot_used[i];
        st->slot[i].flags = s->scan.slot_flags[i];
        st->slot[i].presents = s->scan.slot_presents[i];
        st->slot[i].latches = s->scan.slot_latches[i];
        if (s->scan.dcn_bound && st->slot[i].used && st->slot[i].mc == st->plane_mc)
            st->slot[i].flags |= N48N_SCANSLOT_INUSE;
    }
}

static uint32_t scan_release(rdna3_n48n_t* s, uint64_t* out)
{
    /* idempotent */
    uint32_t restored = 1;
    if (s->scan.acquired) {
        if (s->scan.dcn_bound && s->scan.console_mc) {
            /* Best-effort restore console surface on real DCN. */
            int rc = rdna3_dcn_set_scanout(s->scan.dcn_core, s->scan.dcn_pipe, s->scan.console_mc, NULL);
            restored = (rc == RDNA3_OK) ? 1u : 0u;
            if (s->scan.dcn_sm) {
                rdna3_dcn_state_t* sm = (rdna3_dcn_state_t*)s->scan.dcn_sm;
                if (s->scan.dcn_pipe < RDNA3_DCN_MAX_PIPES) {
                    sm->pipe[s->scan.dcn_pipe].scanout_mc = s->scan.console_mc;
                    sm->pipe[s->scan.dcn_pipe].committed_mc = s->scan.console_mc;
                    sm->pipe[s->scan.dcn_pipe].last_good_mc = s->scan.console_mc;
                    sm->pipe[s->scan.dcn_pipe].pending_mc = 0;
                    sm->pipe[s->scan.dcn_pipe].flip_pending = 0;
                    sm->pipe[s->scan.dcn_pipe].state = restored ? RDNA3_DCN_PIPE_ENABLED : RDNA3_DCN_PIPE_ERROR;
                }
            }
        }
        s->scan.plane_mc = s->scan.console_mc;
        s->scan.acquired = 0;
        s->scan.front_slot = N48N_SCAN_NO_SLOT;
        s->scan.pending_slot = N48N_SCAN_NO_SLOT;
        for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++) {
            s->scan.slot_used[i] = 0;
            s->scan.slot_mc[i] = 0;
            s->scan.slot_bo[i] = 0;
            s->scan.slot_off[i] = 0;
            s->scan.slot_flags[i] = 0;
            s->scan.slot_presents[i] = 0;
            s->scan.slot_latches[i] = 0;
        }
    }
    out[0] = restored;
    out[1] = s->scan.console_mc;
    return RDNA3_KR_SUCCESS;
}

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

static __attribute__((unused)) void scanx_fill_query(const rdna3_n48n_t* s, struct n48n_scan_query* q)
{
    memset(q, 0, sizeof(*q));
    q->h_active = s->scanx.w;
    q->v_active = s->scanx.h;
    q->h_total = s->scanx.w;
    q->v_total = s->scanx.h;
    q->pitch_px = s->scanx.pitch_px;
    q->hubp_format = N48N_SCAN_FMT_ARGB8888;
    q->refresh_mhz = s->scanx.refresh_mhz;
    q->dcc_en = 0;
    q->frame_count = s->scanx.frame_base + s->scanx.latched + s->scanx.vupdates;
    q->console_mc = s->scanx.console_mc;
    q->plane_mc = s->scanx.plane_mc ? s->scanx.plane_mc : s->scanx.console_mc;
    q->earliest_mc = q->plane_mc;
    q->acquired = s->scanx.acquired;
    q->plane_w = s->scanx.w;
    q->plane_h = s->scanx.h;
    if (s->scanx.mode_valid) q->flags |= N48N_SCANQ_LIT | N48N_SCANQ_NATIVE | N48N_SCANQ_GEOM_OK | N48N_SCANQ_DTO_VALID;
    if (s->scanx.acquired) q->flags |= N48N_SCANQ_ACQUIRED;
    if (s->caps & RDNA3_N48N_CAP_SCANX) q->flags |= N48N_SCANQ_M6 | N48N_SCANQ_M6FLIP;
}

static uint32_t scanx_acquire(rdna3_n48n_t* s, uint64_t* out)
{
    if (!(s->caps & RDNA3_N48N_CAP_SCANX)) return RDNA3_KR_UNSUPPORTED;
    if (!s->scan.acquired) return RDNA3_KR_NOT_READY; /* must hold instance 0 */
    if (!s->scanx.mode_valid) return RDNA3_KR_NOT_READY;
    if (s->scanx.acquired) return RDNA3_KR_BUSY;
    s->scanx.acquired = 1;
    s->scanx.front_slot = N48N_SCAN_NO_SLOT;
    s->scanx.pending_slot = N48N_SCAN_NO_SLOT;
    s->scanx.plane_mc = s->scanx.console_mc;
    s->scanx.frame_base = s->scanx.frame_base + s->scanx.latched + s->scanx.vupdates;
    s->scanx.vupdates = 0;
    s->m6_table_gen++;
    out[0] = s->scanx.console_mc;
    out[1] = s->scanx.frame_base;
    out[2] = s->m6_table_gen;
    return RDNA3_KR_SUCCESS;
}

static uint32_t scanx_register(rdna3_n48n_t* s, const struct n48n_scan_reg* r, uint64_t* out)
{
    if (!(s->caps & RDNA3_N48N_CAP_SCANX)) return RDNA3_KR_UNSUPPORTED;
    if (!s->scanx.acquired) return RDNA3_KR_NOT_READY;
    if (!r || r->reserved0) return RDNA3_KR_BAD_ARGUMENT;
    if (r->format != N48N_SCAN_FMT_ARGB8888) return RDNA3_KR_BAD_ARGUMENT;
    if (!s->scanx.mode_valid) return RDNA3_KR_NOT_READY;
    if (r->width != s->scanx.w || r->height != s->scanx.h) return RDNA3_KR_BAD_ARGUMENT;
    if (r->pitch_bytes != s->scanx.pitch_px * 4u) return RDNA3_KR_BAD_ARGUMENT;
    rdna3_n48n_bo_t* b = bo_of(s, r->handle);
    if (!b) return RDNA3_KR_NOT_FOUND;
    if (b->domain != N48N_GEM_DOMAIN_VRAM || b->is_import) return RDNA3_KR_BAD_ARGUMENT;
    const uint64_t need = r->offset + (uint64_t)r->pitch_bytes * (uint64_t)r->height;
    if (need < r->offset || need > b->size) return RDNA3_KR_BAD_ARGUMENT;
    const uint64_t mc = b->iova + r->offset;
    if (mc & 0xFFFFu) return RDNA3_KR_BAD_ARGUMENT;
    uint32_t slot = N48N_SCAN_NO_SLOT;
    for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++) {
        if (s->scanx.slot_used[i] && s->scanx.slot_bo[i] == r->handle && s->scanx.slot_off[i] == r->offset) { slot = i; break; }
    }
    if (slot == N48N_SCAN_NO_SLOT) {
        for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++) { if (!s->scanx.slot_used[i]) { slot = i; break; } }
    }
    if (slot == N48N_SCAN_NO_SLOT) return RDNA3_KR_NO_RESOURCES;
    s->scanx.slot_used[slot] = 1;
    s->scanx.slot_mc[slot] = mc;
    s->scanx.slot_bo[slot] = r->handle;
    s->scanx.slot_off[slot] = r->offset;
    s->scanx.slot_pitch[slot] = r->pitch_bytes;
    s->scanx.slot_flags[slot] = N48N_SCANSLOT_REUSABLE;
    out[0] = (uint64_t)(N48N_SCANX_SLOT_TAG | slot);
    out[1] = mc;
    return RDNA3_KR_SUCCESS;
}

static uint32_t scanx_present(rdna3_n48n_t* s, uint64_t slot_tagged, uint64_t flags, uint64_t* out)
{
    if (!(s->caps & RDNA3_N48N_CAP_SCANX)) return RDNA3_KR_UNSUPPORTED;
    if (!s->scanx.acquired) return RDNA3_KR_NOT_READY;
    if (flags != 0) return RDNA3_KR_BAD_ARGUMENT;
    if (slot_tagged < N48N_SCANX_SLOT_TAG) return RDNA3_KR_BAD_ARGUMENT;
    uint32_t slot = (uint32_t)(slot_tagged - N48N_SCANX_SLOT_TAG);
    if (slot >= N48N_SCAN_MAX_SLOTS) return RDNA3_KR_BAD_ARGUMENT;
    if (!s->scanx.slot_used[slot]) return RDNA3_KR_NOT_FOUND;
    if (s->scanx.pending_slot != N48N_SCAN_NO_SLOT && s->scanx.pending_slot != slot) s->scanx.replaced++;
    s->scanx.pending_slot = slot;
    s->scanx.presents++;
    s->scanx.slot_presents[slot]++;

    if (s->scanx.dcn_bound) {
        rdna3_dcn_flip_status_t st;
        int rc;
        if (s->scanx.dcn_sm) {
            rc = rdna3_dcn_atomic_flip_sm(s->scanx.dcn_core, (rdna3_dcn_state_t*)s->scanx.dcn_sm,
                                          s->scanx.dcn_pipe, s->scanx.slot_mc[slot],
                                          s->scanx.dcn_wait_vblank ? 1u : 0u,
                                          s->scanx.dcn_wait_vblank ? 1000u : 0u, &st);
        } else {
            rc = rdna3_dcn_page_flip(s->scanx.dcn_core, s->scanx.dcn_pipe, s->scanx.slot_mc[slot],
                                     s->scanx.dcn_wait_vblank ? 1u : 0u, &st);
        }
        if (rc) {
            s->scanx.slot_flags[slot] = N48N_SCANSLOT_PENDING;
            s->scanx.write_failures++;
            if (rc == RDNA3_E_NOTREADY || rc == RDNA3_E_BUSY) return RDNA3_KR_BUSY;
            if (rc == RDNA3_E_TIMEDOUT) return RDNA3_KR_TIMEOUT;
            if (rc == RDNA3_E_INVAL || rc == RDNA3_E_NOSPC) return RDNA3_KR_BAD_ARGUMENT;
            return RDNA3_KR_ABORTED;
        }
        s->scanx.vupdates++;
        s->scanx.front_slot = slot;
        s->scanx.pending_slot = st.pending ? slot : N48N_SCAN_NO_SLOT;
        s->scanx.plane_mc = s->scanx.slot_mc[slot];
        s->scanx.latched++;
        s->scanx.slot_latches[slot]++;
        s->scanx.last_latch_frame = s->scanx.frame_base + s->scanx.latched + s->scanx.vupdates;
        s->scanx.slot_flags[slot] = st.pending ? N48N_SCANSLOT_PENDING : N48N_SCANSLOT_INUSE;
        for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++) {
            if (i != slot && s->scanx.slot_used[i])
                s->scanx.slot_flags[i] = (s->scanx.pending_slot == i) ? N48N_SCANSLOT_PENDING : N48N_SCANSLOT_REUSABLE;
        }
        out[0] = s->scanx.presents;
        out[1] = s->scanx.last_latch_frame;
        out[2] = s->scanx.vupdates;
        return RDNA3_KR_SUCCESS;
    }

    s->scanx.vupdates++;
    s->scanx.front_slot = slot;
    s->scanx.pending_slot = N48N_SCAN_NO_SLOT;
    s->scanx.plane_mc = s->scanx.slot_mc[slot];
    s->scanx.latched++;
    s->scanx.slot_latches[slot]++;
    s->scanx.last_latch_frame = s->scanx.frame_base + s->scanx.latched + s->scanx.vupdates;
    s->scanx.slot_flags[slot] = N48N_SCANSLOT_INUSE;
    for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++) {
        if (i != slot && s->scanx.slot_used[i]) s->scanx.slot_flags[i] = N48N_SCANSLOT_REUSABLE;
    }
    out[0] = s->scanx.presents;
    out[1] = s->scanx.last_latch_frame;
    out[2] = 0;
    return RDNA3_KR_SUCCESS;
}

static void scanx_fill_status(const rdna3_n48n_t* s, struct n48n_scan_status* st)
{
    memset(st, 0, sizeof(*st));
    st->acquired = s->scanx.acquired;
    st->flags = 0;
    st->front_slot = (s->scanx.front_slot == N48N_SCAN_NO_SLOT) ? N48N_SCAN_NO_SLOT : (N48N_SCANX_SLOT_TAG | s->scanx.front_slot);
    st->pending_slot = (s->scanx.pending_slot == N48N_SCAN_NO_SLOT) ? N48N_SCAN_NO_SLOT : (N48N_SCANX_SLOT_TAG | s->scanx.pending_slot);
    st->frame_count = s->scanx.frame_base + s->scanx.latched + s->scanx.vupdates;
    st->console_mc = s->scanx.console_mc;
    st->plane_mc = s->scanx.plane_mc ? s->scanx.plane_mc : s->scanx.console_mc;
    st->earliest_mc = st->plane_mc;
    st->presents = s->scanx.presents;
    st->latched = s->scanx.latched;
    st->replaced = s->scanx.replaced;
    st->repeats = s->scanx.repeats;
    st->vupdates = s->scanx.vupdates;
    for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++) {
        st->slot[i].mc = s->scanx.slot_mc[i];
        st->slot[i].latched_frame = (s->scanx.front_slot == i) ? s->scanx.last_latch_frame : 0;
        st->slot[i].used = s->scanx.slot_used[i];
        st->slot[i].flags = s->scanx.slot_flags[i];
        st->slot[i].presents = s->scanx.slot_presents[i];
        st->slot[i].latches = s->scanx.slot_latches[i];
    }
}

static uint32_t scanx_release(rdna3_n48n_t* s, uint64_t* out)
{
    if (!(s->caps & RDNA3_N48N_CAP_SCANX)) return RDNA3_KR_UNSUPPORTED;
    uint32_t restored = 1;
    if (s->scanx.acquired) {
        s->scanx.restores++;
        if (s->scanx.dcn_bound && s->scanx.console_mc) {
            int rc = rdna3_dcn_set_scanout(s->scanx.dcn_core, s->scanx.dcn_pipe, s->scanx.console_mc, NULL);
            restored = (rc == RDNA3_OK) ? 1u : 0u;
            if (!restored) s->scanx.restore_failures++;
            if (s->scanx.dcn_sm) {
                rdna3_dcn_state_t* sm = (rdna3_dcn_state_t*)s->scanx.dcn_sm;
                if (s->scanx.dcn_pipe < RDNA3_DCN_MAX_PIPES) {
                    sm->pipe[s->scanx.dcn_pipe].scanout_mc = s->scanx.console_mc;
                    sm->pipe[s->scanx.dcn_pipe].committed_mc = s->scanx.console_mc;
                    sm->pipe[s->scanx.dcn_pipe].last_good_mc = s->scanx.console_mc;
                    sm->pipe[s->scanx.dcn_pipe].pending_mc = 0;
                    sm->pipe[s->scanx.dcn_pipe].flip_pending = 0;
                    sm->pipe[s->scanx.dcn_pipe].state = restored ? RDNA3_DCN_PIPE_ENABLED : RDNA3_DCN_PIPE_ERROR;
                }
            }
        }
        s->scanx.plane_mc = s->scanx.console_mc;
        s->scanx.acquired = 0;
        s->scanx.front_slot = N48N_SCAN_NO_SLOT;
        s->scanx.pending_slot = N48N_SCAN_NO_SLOT;
        for (uint32_t i = 0; i < N48N_SCAN_MAX_SLOTS; i++) {
            s->scanx.slot_used[i] = 0;
            s->scanx.slot_mc[i] = 0;
            s->scanx.slot_bo[i] = 0;
            s->scanx.slot_off[i] = 0;
            s->scanx.slot_flags[i] = 0;
            s->scanx.slot_presents[i] = 0;
            s->scanx.slot_latches[i] = 0;
        }
    }
    out[0] = restored;
    out[1] = s->scanx.console_mc;
    return RDNA3_KR_SUCCESS;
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
