#include "rdna3_n48n_internal.h"

uint32_t bo_create(rdna3_n48n_t* s, const struct n48n_gem_create_in* in, uint64_t* out)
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

uint32_t bo_free(rdna3_n48n_t* s, uint64_t h)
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
        if (s->maps[i].handle != h) continue;
        uint32_t kr = unmap_one(s, &s->maps[i]);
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

uint32_t bo_import_host(rdna3_n48n_t* s, const uint64_t* sin, uint64_t* out)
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
        while (slot < RDNA3_N48N_MAX_MAPS && s->maps[slot].handle) slot++;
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
        s->maps[slot].va = map_va;
        s->maps[slot].size = size;
        s->maps[slot].handle = h;
        out[2] = map_va;
    } else {
        out[2] = 0;
    }

    out[0] = h;
    out[1] = size;
    out[3] = N48N_PLACED_HOST_IMPORT;
    return RDNA3_KR_SUCCESS;
}

uint32_t gem_va(rdna3_n48n_t* s, const struct n48n_gem_va* v)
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
            rdna3_n48n_map_t* m = &s->maps[i];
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
    while (slot < RDNA3_N48N_MAX_MAPS && s->maps[slot].handle) slot++;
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
    s->maps[slot].va = va;
    s->maps[slot].size = v->map_size;
    s->maps[slot].handle = v->handle;
    return RDNA3_KR_SUCCESS;
}

/* ---- contexts ---- */

