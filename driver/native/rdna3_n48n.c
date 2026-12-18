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

static uint64_t retired(const rdna3_n48n_t* s)
{
    return __atomic_load_n(&s->fence.cpu[0], __ATOMIC_ACQUIRE);
}

/* Poll until `seq` retires or ms milliseconds pass. Returns non-zero if still busy. */
static int wait_seq(const rdna3_n48n_t* s, uint64_t seq, uint64_t ms)
{
    while (retired(s) < seq) {
        if (!ms-- || !s->core->hal.delay_ms) return retired(s) < seq;
        s->core->hal.delay_ms(s->core->hal.ctx, 1);
    }
    return 0;
}

static rdna3_n48n_bo_t* bo_of(rdna3_n48n_t* s, uint64_t h)
{
    return h && h < N48N_MAX_BOS && (s->bo[h].opaque || s->bo[h].is_vram) ? &s->bo[h] : 0;
}

const rdna3_n48n_bo_t* rdna3_n48n_bo(const rdna3_n48n_t* s, uint64_t h)
{
    return s && h && h < N48N_MAX_BOS && (s->bo[h].opaque || s->bo[h].is_vram) ? &s->bo[h] : 0;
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
    if (ring) s->ring = *ring;
    return RDNA3_OK;
}

int rdna3_n48n_close(rdna3_n48n_t* s)
{
    if (!s || !s->vmid) return RDNA3_E_INVAL;
    if (wait_seq(s, s->seq, 2000)) return RDNA3_E_TIMEDOUT;     /* leak everything */

    int rc = rdna3_vm_destroy(s->core, s->gmc, s->vmid);
    if (rc) return rc;
    for (uint32_t h = 1; h < N48N_MAX_BOS; h++) {
        rdna3_n48n_bo_t* b = &s->bo[h];
        if (!b->opaque && !b->is_vram) continue;
        if (b->gart) {
            int r = rdna3_gart_unmap(s->core, s->gmc, b->gart, (uint32_t)(b->size / PAGE));
            if (r) { rc = r; continue; }
        }
        if (b->is_vram) {
            int r = rdna3_gmc_vram_free(s->gmc, b->vram_offset, b->size);
            if (r) { rc = r; continue; }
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
    if (align < PAGE) return RDNA3_KR_BAD_ARGUMENT;

    uint32_t h = 1;
    while (h < N48N_MAX_BOS && (s->bo[h].opaque || s->bo[h].is_vram)) h++;
    if (h == N48N_MAX_BOS) return RDNA3_KR_NO_RESOURCES;

    rdna3_n48n_bo_t* b = &s->bo[h];
    memset(b, 0, sizeof(*b));

    /* Prefer physical VRAM when requested and a VRAM allocator is available. */
    if ((in->domains & N48N_GEM_DOMAIN_VRAM) && s->gmc && s->gmc->vram.ready) {
        if (size > s->gmc->vram.total || s->used_vram > s->gmc->vram.total - size)
            return RDNA3_KR_NO_MEMORY;
        uint64_t vram_off = 0;
        int rc = rdna3_gmc_vram_alloc(s->gmc, size, align, &vram_off);
        if (rc) return kr_of(rc == RDNA3_E_NOSPC ? RDNA3_E_NOMEM : rc);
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

    if (size > 2 * RDNA3_N48N_HEAP_CAP - s->used_vram - s->used_gtt) return RDNA3_KR_NO_MEMORY;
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
    for (uint32_t i = 0; i < RDNA3_N48N_MAX_MAPS; i++) {
        if (s->map[i].handle != h) continue;
        uint32_t kr = unmap_one(s, &s->map[i]);
        if (kr) return kr;
    }
    if (b->gart) {
        /* the CP may still have a fence write pending into it */
        if (wait_seq(s, s->seq, 2000)) return RDNA3_KR_BUSY;
        if (rdna3_gart_unmap(s->core, s->gmc, b->gart, (uint32_t)(b->size / PAGE))) {
            s->lost = 1;
            return RDNA3_KR_ABORTED;
        }
    }
    if (b->is_vram) {
        int rc = rdna3_gmc_vram_free(s->gmc, b->vram_offset, b->size);
        if (rc) { s->lost = 1; return RDNA3_KR_ABORTED; }
    } else {
        s->core->hal.dma_free(s->core->hal.ctx, b->opaque);
    }
    if (b->domain == N48N_GEM_DOMAIN_VRAM) s->used_vram -= b->size;
    else s->used_gtt -= b->size;
    memset(b, 0, sizeof(*b));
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
        for (uint32_t i = 0; i < RDNA3_N48N_MAX_MAPS; i++) {
            rdna3_n48n_map_t* m = &s->map[i];
            if (m->handle == v->handle && m->va == va && m->size == v->map_size)
                return unmap_one(s, m);
        }
        return RDNA3_KR_NOT_FOUND;
    }

    if (v->flags & N48N_VM_PAGE_PRT) return RDNA3_KR_UNSUPPORTED;
    if (v->offset_in_bo >= b->size || v->map_size > b->size - v->offset_in_bo ||
        (v->offset_in_bo & (PAGE - 1)))
        return RDNA3_KR_BAD_ARGUMENT;

    uint32_t flags = b->is_vram ? 0u : RDNA3_VM_SYSTEM;
    if (v->flags & N48N_VM_PAGE_READABLE)   flags |= RDNA3_VM_READ;
    if (v->flags & N48N_VM_PAGE_WRITEABLE)  flags |= RDNA3_VM_WRITE;
    if (v->flags & N48N_VM_PAGE_EXECUTABLE) flags |= RDNA3_VM_EXEC;
    if (b->uncached || (v->flags & N48N_VM_MTYPE_MASK) == N48N_VM_MTYPE_UC) flags |= RDNA3_VM_UNCACHED;

    uint32_t slot = 0;
    while (slot < RDNA3_N48N_MAX_MAPS && s->map[slot].handle) slot++;
    if (slot == RDNA3_N48N_MAX_MAPS) return RDNA3_KR_NO_RESOURCES;

    int rc = rdna3_vm_map(s->core, s->gmc, s->vmid, va, b->iova + v->offset_in_bo, v->map_size, flags);
    if (rc) return kr_of(rc == RDNA3_E_NOSPC ? RDNA3_E_INVAL : rc);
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

static int range_mapped(const rdna3_n48n_t* s, uint64_t va, uint64_t bytes)
{
    const rdna3_vm_t* vm = &s->gmc->vm[s->vmid - RDNA3_VMID_FIRST];
    uint64_t pte;
    for (uint64_t p = va & ~(PAGE - 1); p < va + bytes; p += PAGE)
        if (rdna3_vm_pt_lookup(vm, p, &pte)) return 0;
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
    if (!s->ring.emit) return RDNA3_KR_NOT_READY;

    uint32_t pm4[RDNA3_N48N_PM4_MAX], *p = pm4;
    const uint32_t accepted = N48N_IB_FLAG_PREAMBLE | N48N_IB_FLAG_PREEMPT |
                              N48N_IB_FLAG_TC_WB_NOT_INVALIDATE;
    for (uint32_t i = 0; i < h.num_ibs; i++) {
        struct n48n_cs_ib ib;
        memcpy(&ib, (const uint8_t*)in + sizeof(h) + i * sizeof(ib), sizeof(ib));
        const uint64_t va = ib.va_start & VA_MASK;
        if ((ib.flags & ~accepted) || ib.ip_type != N48N_HW_IP_GFX || ib.ip_instance || ib.ring)
            return RDNA3_KR_UNSUPPORTED;
        if (!va_canon(ib.va_start) || (va & 3) || !ib.ib_bytes || (ib.ib_bytes & 3) ||
            ib.ib_bytes / 4 > RDNA3_N48N_IB_MAX_DW || !range_mapped(s, va, ib.ib_bytes))
            return RDNA3_KR_BAD_ARGUMENT;
        *p++ = PKT3(IT_INDIRECT_BUFFER, 2);
        *p++ = (uint32_t)va;
        *p++ = (uint32_t)(va >> 32);
        *p++ = ib.ib_bytes / 4 | (s->vmid << 24);
    }

    const uint64_t seq = s->seq + 1;
    if (h.flags & N48N_CS_HAS_FENCE) {
        rdna3_n48n_bo_t* b = bo_of(s, h.fence_handle);
        if (!b) return RDNA3_KR_NOT_FOUND;
        if ((h.fence_offset & 7) || b->size > RDNA3_N48N_FENCE_BO_MAX ||
            h.fence_offset > b->size - 8)
            return RDNA3_KR_BAD_ARGUMENT;
        if (b->is_vram) {
            /* RELEASE_MEM uses a GART/system address; VRAM fence BOs are not supported. */
            return RDNA3_KR_BAD_ARGUMENT;
        }
        if (!b->gart) {                      /* RELEASE_MEM runs in VMID 0 */
            uint64_t pages[RDNA3_N48N_FENCE_BO_MAX / PAGE];
            const uint32_t n = (uint32_t)(b->size / PAGE);
            for (uint32_t i = 0; i < n; i++) pages[i] = b->iova + i * PAGE;
            int rc = rdna3_gart_map(s->core, s->gmc, pages, n, &b->gart);
            if (rc) { b->gart = 0; return kr_of(rc); }
        }
        p = release_mem(p, b->gart + h.fence_offset, seq);
    }
    p = release_mem(p, s->fence_gart, seq);

    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    int erc = s->ring.emit(s->ring.ctx, pm4, (uint32_t)(p - pm4));
    if (erc) {
        if (erc == RDNA3_E_NOTREADY) return RDNA3_KR_NOT_READY;
        return RDNA3_KR_NO_RESOURCES;
    }
    s->seq = seq;
    *seq_out = seq;
    return RDNA3_KR_SUCCESS;
}

/* ---- dispatch ---- */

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
    i->reserved[2] = RDNA3_N48N_ABI_MINOR;
}

/* Exact input count and size, enough room for the output. */
static int shape(uint32_t nsin, uint32_t ni, size_t stinsz, size_t si,
                 uint32_t ncap, uint32_t no, size_t ocap, size_t so)
{
    return nsin == ni && stinsz == si && ncap >= no && ocap >= so;
}

uint32_t rdna3_n48n_call(rdna3_n48n_t* s, uint32_t sel,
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
        sout[1] = 0;
        sout[2] = N48N_MAX_IBS;
        sout[3] = s->vmid;
        if (nsout) *nsout = 4;
        s->hello = 1;
        return RDNA3_KR_SUCCESS;
    }
    if (sel != N48N_SEL_QUERYINFO && sel != N48N_SEL_BOCREATE && sel != N48N_SEL_BOFREE &&
        sel != N48N_SEL_GEMVA && sel != N48N_SEL_CTX && sel != N48N_SEL_SUBMIT &&
        sel != N48N_SEL_WAITSEQ)
        return RDNA3_KR_UNSUPPORTED;
    if (!s->hello) return RDNA3_KR_NOT_READY;

    switch (sel) {
    case N48N_SEL_QUERYINFO: {
        if (!shape(nsin, 0, stinsz, 0, ncap, 0, ocap, sizeof(struct n48n_info))) return RDNA3_KR_BAD_ARGUMENT;
        struct n48n_info i;
        query_info(s, &i);
        memcpy(stout, &i, sizeof(i));
        if (stoutsz) *stoutsz = sizeof(i);
        return RDNA3_KR_SUCCESS;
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
    default: {                               /* WaitSeq */
        if (!shape(nsin, 3, stinsz, 0, ncap, 3, ocap, 0)) return RDNA3_KR_BAD_ARGUMENT;
        const uint64_t seq = sin[0] == N48N_SEQ_LAST ? s->seq : sin[0];
        if (seq > s->seq) return RDNA3_KR_BAD_ARGUMENT;
        const uint64_t ns = sin[1] > N48N_WAIT_CAP_NS ? N48N_WAIT_CAP_NS : sin[1];
        sout[0] = (uint64_t)wait_seq(s, seq, ns / 1000000u);
        sout[1] = retired(s);
        sout[2] = s->seq;
        if (nsout) *nsout = 3;
        return RDNA3_KR_SUCCESS;
    }
    }
}



