#include "rdna3_vm.h"
#include "rdna3_coherency.h"
#include <string.h>

#define PTB_LEVEL   3u
#define PTB_SPAN    (RDNA3_PT_ENTRIES * RDNA3_GPU_PAGE_SIZE)   /* 2 MB */
#define SYS_PDE     (RDNA3_PTE_VALID | RDNA3_PTE_SYSTEM | RDNA3_PTE_SNOOPED)

static unsigned idx_at(uint64_t va, unsigned level)
{
    return (unsigned)(va >> (12 + 9 * (PTB_LEVEL - level))) & (RDNA3_PT_ENTRIES - 1);
}

/* Value of an unused entry, as amdgpu_vm_pt_clear() writes it. */
static uint64_t empty_entry(unsigned level)
{
    if (level < 2) return RDNA3_PDE_PTE;
    if (level == PTB_LEVEL) return RDNA3_PTE_EXECUTABLE;
    return 0;
}

int rdna3_table_alloc(rdna3_core_t* c, uint64_t size, rdna3_table_t* t)
{
    if (!c || !t || !size || (size & (RDNA3_GPU_PAGE_SIZE - 1))) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    memset(t, 0, sizeof(*t));
    int rc = c->hal.dma_alloc(c->hal.ctx, size, &t->opaque, &t->iova);
    if (rc) return rc < 0 ? rc : RDNA3_E_NOMEM;
    t->cpu = (uint64_t*)c->hal.dma_cpu(c->hal.ctx, t->opaque);
    if (!t->cpu || (t->iova & ~RDNA3_PTE_ADDR_MASK)) {
        c->hal.dma_free(c->hal.ctx, t->opaque);
        memset(t, 0, sizeof(*t));
        return RDNA3_E_DATA;
    }
    memset(t->cpu, 0, (size_t)size);
    return RDNA3_OK;
}

void rdna3_table_free(rdna3_core_t* c, rdna3_table_t* t)
{
    if (t->opaque) c->hal.dma_free(c->hal.ctx, t->opaque);
    memset(t, 0, sizeof(*t));
}

static int new_table(rdna3_core_t* c, rdna3_vm_t* vm, unsigned level, rdna3_table_t** out)
{
    if (vm->ntables >= RDNA3_VM_MAX_TABLES) return RDNA3_E_NOSPC;
    rdna3_table_t* t = &vm->tables[vm->ntables];
    int rc = rdna3_table_alloc(c, RDNA3_GPU_PAGE_SIZE, t);
    if (rc) return rc;
    t->level = (uint8_t)level;
    for (unsigned i = 0; i < RDNA3_PT_ENTRIES; i++) t->cpu[i] = empty_entry(level);
    vm->ntables++;
    *out = t;
    return RDNA3_OK;
}

static rdna3_table_t* child_of(const rdna3_vm_t* vm, const rdna3_table_t* parent, unsigned idx)
{
    uint64_t pde = parent->cpu[idx];
    if (!(pde & RDNA3_PTE_VALID)) return 0;
    uint64_t iova = pde & RDNA3_PTE_ADDR_MASK;
    for (unsigned i = 1; i < vm->ntables; i++)
        if (vm->tables[i].iova == iova)
            return (rdna3_table_t*)&vm->tables[i];
    return 0;
}

/* The PTB covering va, or NULL. */
static rdna3_table_t* find_ptb(const rdna3_vm_t* vm, uint64_t va)
{
    rdna3_table_t* t = (rdna3_table_t*)&vm->tables[0];
    for (unsigned level = 0; t && level < PTB_LEVEL; level++)
        t = child_of(vm, t, idx_at(va, level));
    return t;
}

static int ensure_ptb(rdna3_core_t* c, rdna3_vm_t* vm, uint64_t va)
{
    rdna3_table_t* t = &vm->tables[0];
    for (unsigned level = 0; level < PTB_LEVEL; level++) {
        unsigned i = idx_at(va, level);
        rdna3_table_t* n = child_of(vm, t, i);
        if (!n) {
            int rc = new_table(c, vm, level + 1, &n);
            if (rc) return rc;
            uint64_t pde = n->iova | SYS_PDE;
            if (level == 1) pde |= RDNA3_PDE_BFS(9);
            if (level == 2) pde |= RDNA3_PTE_TF;
            t->cpu[i] = pde;
        }
        t = n;
    }
    return RDNA3_OK;
}

int rdna3_vm_pt_init(rdna3_core_t* c, rdna3_vm_t* vm)
{
    rdna3_table_t* root;
    if (!c || !vm || vm->used) return RDNA3_E_INVAL;
    uint32_t gen = vm->generation;
    memset(vm, 0, sizeof(*vm));
    vm->generation = gen;
    int rc = new_table(c, vm, 0, &root);
    if (!rc) {
        vm->used = 1;
        vm->va_limit = RDNA3_VA_LIMIT;
    }
    return rc;
}

void rdna3_vm_pt_fini(rdna3_core_t* c, rdna3_vm_t* vm)
{
    if (!c || !vm) return;
    for (unsigned i = 0; i < vm->ntables; i++) rdna3_table_free(c, &vm->tables[i]);
    uint32_t gen = vm->generation + 1;
    memset(vm, 0, sizeof(*vm));
    vm->generation = gen; /* stale-handle protection */
}

static int range_ok_vm(const rdna3_vm_t* vm, uint64_t va, uint64_t size)
{
    uint64_t limit = (vm && vm->va_limit) ? vm->va_limit : RDNA3_VA_LIMIT;
    if (limit > RDNA3_VA_LIMIT) limit = RDNA3_VA_LIMIT;
    return size && !((va | size) & (RDNA3_GPU_PAGE_SIZE - 1)) && va >= RDNA3_VA_MIN &&
           va < limit && size <= limit - va;
}

int rdna3_vm_pt_lookup(const rdna3_vm_t* vm, uint64_t va, uint64_t* pte)
{
    if (!vm || !vm->used || !pte || va >= RDNA3_VA_LIMIT) return RDNA3_E_INVAL;
    const rdna3_table_t* t = find_ptb(vm, va);
    if (!t || !(t->cpu[idx_at(va, PTB_LEVEL)] & RDNA3_PTE_VALID)) return RDNA3_E_NOENT;
    *pte = t->cpu[idx_at(va, PTB_LEVEL)];
    return RDNA3_OK;
}

static void rollback_tables(rdna3_core_t* c, rdna3_vm_t* vm, uint16_t old_ntables)
{
    if (!c || !vm || vm->ntables <= old_ntables) return;
    /* Clear PDEs that point to tables we are about to free. */
    for (uint16_t ti = 0; ti < old_ntables && ti < vm->ntables; ti++) {
        rdna3_table_t* t = &vm->tables[ti];
        if (t->level >= PTB_LEVEL) continue;
        for (unsigned i = 0; i < RDNA3_PT_ENTRIES; i++) {
            uint64_t pde = t->cpu[i];
            if (!(pde & RDNA3_PTE_VALID)) continue;
            uint64_t iova = pde & RDNA3_PTE_ADDR_MASK;
            for (uint16_t ni = old_ntables; ni < vm->ntables; ni++) {
                if (vm->tables[ni].iova == iova) {
                    t->cpu[i] = empty_entry(t->level);
                    break;
                }
            }
        }
    }
    for (uint16_t i = old_ntables; i < vm->ntables; i++)
        rdna3_table_free(c, &vm->tables[i]);
    vm->ntables = old_ntables;
}

int rdna3_vm_pt_map(rdna3_core_t* c, rdna3_vm_t* vm, uint64_t va, uint64_t pa,
                    uint64_t size, uint32_t flags)
{
    if (!c || !vm || !vm->used || !range_ok_vm(vm, va, size)) return RDNA3_E_INVAL;
    if ((pa & ~RDNA3_PTE_ADDR_MASK) || size - RDNA3_GPU_PAGE_SIZE > RDNA3_PTE_ADDR_MASK - pa)
        return RDNA3_E_INVAL;
    if (!(flags & (RDNA3_VM_READ | RDNA3_VM_WRITE | RDNA3_VM_EXEC | RDNA3_VM_PRT))) return RDNA3_E_INVAL;
    if ((flags & RDNA3_VM_PRT) && (flags & RDNA3_VM_SYSTEM)) {
        /* PRT is used for VRAM sparse mappings; system+PRT is not a supported combo here. */
        return RDNA3_E_INVAL;
    }

    /* A table holds at most 2 MB, so this also bounds the loops below. */
    if (size > (uint64_t)RDNA3_VM_MAX_TABLES * PTB_SPAN) return RDNA3_E_NOSPC;

    const uint16_t old_ntables = vm->ntables;

    /* First make sure the whole range is free and all tables exist ... */
    for (uint64_t off = 0; off < size; off += RDNA3_GPU_PAGE_SIZE) {
        uint64_t pte;
        if (rdna3_vm_pt_lookup(vm, va + off, &pte) == RDNA3_OK) {
            rollback_tables(c, vm, old_ntables);
            return RDNA3_E_NOSPC;
        }
        int rc = ensure_ptb(c, vm, va + off);
        if (rc) {
            rollback_tables(c, vm, old_ntables);
            return rc;
        }
    }

    uint64_t bits = RDNA3_PTE_VALID;
    if (flags & RDNA3_VM_READ)  bits |= RDNA3_PTE_READABLE;
    if (flags & RDNA3_VM_WRITE) bits |= RDNA3_PTE_WRITEABLE;
    if (flags & RDNA3_VM_EXEC)  bits |= RDNA3_PTE_EXECUTABLE;
    if (flags & RDNA3_VM_SYSTEM) bits |= RDNA3_PTE_SYSTEM | RDNA3_PTE_SNOOPED;
    if (flags & RDNA3_VM_PRT)    bits |= RDNA3_PTE_PRT;
    {
        uint32_t mtype = RDNA3_MTYPE_NC;
        if (flags & RDNA3_VM_UNCACHED) mtype = RDNA3_MTYPE_UC;
        else if (flags & RDNA3_VM_MTYPE_CC) mtype = RDNA3_MTYPE_CC;
        else if (flags & RDNA3_VM_MTYPE_RW) mtype = RDNA3_MTYPE_RW;
        else if (flags & RDNA3_VM_MTYPE_NC) mtype = RDNA3_MTYPE_NC;
        bits |= RDNA3_PTE_MTYPE(mtype);
    }

    /* ... then fill the PTEs, which cannot fail. */
    for (uint64_t off = 0; off < size; off += RDNA3_GPU_PAGE_SIZE) {
        rdna3_table_t* ptb = find_ptb(vm, va + off);
        if (!ptb) {
            /* Should not happen (ensured above), but keep state consistent. */
            for (uint64_t roff = 0; roff < off; roff += RDNA3_GPU_PAGE_SIZE) {
                rdna3_table_t* r = find_ptb(vm, va + roff);
                if (r) r->cpu[idx_at(va + roff, PTB_LEVEL)] = empty_entry(PTB_LEVEL);
            }
            rollback_tables(c, vm, old_ntables);
            return RDNA3_E_IO;
        }
        ptb->cpu[idx_at(va + off, PTB_LEVEL)] = (pa + off) | bits;
    }
    /* Page table writes (CPU_OWNED -> GPU_OWNED) must be visible before TLB flush. */
    rdna3_dma_mb();
    vm->mapped_pages += (size / RDNA3_GPU_PAGE_SIZE);
    return RDNA3_OK;
}

int rdna3_vm_pt_unmap(rdna3_vm_t* vm, uint64_t va, uint64_t size)
{
    uint64_t pte;
    if (!vm || !vm->used || !range_ok_vm(vm, va, size)) return RDNA3_E_INVAL;
    if (size > (uint64_t)RDNA3_VM_MAX_TABLES * PTB_SPAN) return RDNA3_E_NOENT;
    for (uint64_t off = 0; off < size; off += RDNA3_GPU_PAGE_SIZE)
        if (rdna3_vm_pt_lookup(vm, va + off, &pte)) return RDNA3_E_NOENT;
    for (uint64_t off = 0; off < size; off += RDNA3_GPU_PAGE_SIZE)
        find_ptb(vm, va + off)->cpu[idx_at(va + off, PTB_LEVEL)] = empty_entry(PTB_LEVEL);
    /* Publish cleared PTEs before TLB invalidation; caller must flush TLB. */
    rdna3_dma_mb();
    {
        uint64_t pages = size / RDNA3_GPU_PAGE_SIZE;
        vm->mapped_pages = (vm->mapped_pages >= pages) ? (vm->mapped_pages - pages) : 0;
    }
    return RDNA3_OK;
}

int rdna3_vm_pt_ensure(rdna3_core_t* c, rdna3_vm_t* vm, uint64_t va, uint64_t size)
{
    if (!c || !vm || !vm->used || !range_ok_vm(vm, va, size)) return RDNA3_E_INVAL;
    const uint16_t old_ntables = vm->ntables;
    for (uint64_t off = 0; off < size; off += RDNA3_GPU_PAGE_SIZE) {
        int rc = ensure_ptb(c, vm, va + off);
        if (rc) {
            rollback_tables(c, vm, old_ntables);
            return rc;
        }
    }
    return RDNA3_OK;
}

int rdna3_vm_pt_count_mapped(const rdna3_vm_t* vm, uint64_t va, uint64_t size, uint64_t* count)
{
    uint64_t pte;
    uint64_t n = 0;
    if (!vm || !vm->used || !count || !range_ok_vm(vm, va, size)) return RDNA3_E_INVAL;
    for (uint64_t off = 0; off < size; off += RDNA3_GPU_PAGE_SIZE) {
        if (rdna3_vm_pt_lookup(vm, va + off, &pte) == RDNA3_OK) n++;
    }
    *count = n;
    return RDNA3_OK;
}
