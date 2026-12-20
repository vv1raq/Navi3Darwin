#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <malloc.h>
#endif
#include "rdna3_vm.h"

#ifdef _WIN32
static void* taligned_alloc(size_t align, size_t size) { return _aligned_malloc(size, align); }
static void taligned_free(void* p) { _aligned_free(p); }
#else
static void* taligned_alloc(size_t align, size_t size) { return aligned_alloc(align, size); }
static void taligned_free(void* p) { free(p); }
#endif

static int live, fail_after = -1;

static int da(void* c, uint64_t size, void** op, uint64_t* iova)
{
    (void)c;
    if (fail_after == 0) return RDNA3_E_NOMEM;
    if (fail_after > 0) fail_after--;
    void* p = taligned_alloc(4096, size);
    assert(p);
    memset(p, 0xA5, size);
    *op = p; *iova = (uint64_t)(uintptr_t)p & RDNA3_PTE_ADDR_MASK;
    live++;
    return 0;
}
static void df(void* c, void* op) { (void)c; taligned_free(op); live--; }
static void* dc(void* c, void* op) { (void)c; return op; }

static rdna3_core_t core;
static rdna3_vm_t vm;

int main(void)
{
    uint64_t pte;
    core.hal.dma_alloc = da; core.hal.dma_free = df; core.hal.dma_cpu = dc;

    assert(rdna3_vm_pt_init(&core, &vm) == RDNA3_OK && vm.ntables == 1);
    assert(vm.tables[0].cpu[7] == RDNA3_PDE_PTE);

    /* Two pages straddling a 2 MB boundary need two PTBs. */
    uint64_t va = 0x123400200000ull - 0x1000;
    assert(rdna3_vm_pt_map(&core, &vm, va, 0xABC000, 0x2000,
                           RDNA3_VM_READ | RDNA3_VM_WRITE | RDNA3_VM_SYSTEM) == RDNA3_OK);
    assert(vm.ntables == 5);                 /* root, PDB1, PDB0, 2 x PTB */
    assert(rdna3_vm_pt_lookup(&vm, va, &pte) == RDNA3_OK);
    assert(pte == (0xABC000ull | 0x67));     /* V S SNOOPED R W */
    assert(rdna3_vm_pt_lookup(&vm, va + 0x1000, &pte) == RDNA3_OK && (pte & RDNA3_PTE_ADDR_MASK) == 0xABD000);

    /* PDE flags per level. */
    uint64_t pde0 = vm.tables[0].cpu[(va >> 39) & 511];
    assert((pde0 & ~RDNA3_PTE_ADDR_MASK) == 0x7);
    assert(vm.tables[1].level == 1 && vm.tables[1].cpu[(va >> 30) & 511] >> 59 == 9);
    assert(vm.tables[2].level == 2 && (vm.tables[2].cpu[(va >> 21) & 511] & RDNA3_PTE_TF));

    /* Overlap is refused and leaves nothing behind. */
    assert(rdna3_vm_pt_map(&core, &vm, va - 0x1000, 0, 0x2000, RDNA3_VM_READ) == RDNA3_E_NOSPC);
    assert(rdna3_vm_pt_lookup(&vm, va - 0x1000, &pte) == RDNA3_E_NOENT);

    /* Partial unmap of an unmapped page changes nothing. */
    assert(rdna3_vm_pt_unmap(&vm, va, 0x3000) == RDNA3_E_NOENT);
    assert(rdna3_vm_pt_lookup(&vm, va, &pte) == RDNA3_OK);
    assert(rdna3_vm_pt_unmap(&vm, va, 0x2000) == RDNA3_OK);
    assert(rdna3_vm_pt_lookup(&vm, va, &pte) == RDNA3_E_NOENT);

    /* PRT/sparse mapping: valid bit + PRT bit, can be used as sparse reservation. */
    uint64_t sparse_va = 0x500000000000ull;
    /* PRT is for VRAM sparse mappings; SYSTEM+PRT is rejected. */
    assert(rdna3_vm_pt_map(&core, &vm, sparse_va, 0x0, 0x2000,
                           RDNA3_VM_PRT | RDNA3_VM_READ | RDNA3_VM_SYSTEM) == RDNA3_E_INVAL);
    assert(rdna3_vm_pt_map(&core, &vm, sparse_va, 0x0, 0x2000,
                           RDNA3_VM_PRT | RDNA3_VM_READ) == RDNA3_OK);
    assert(rdna3_vm_pt_lookup(&vm, sparse_va, &pte) == RDNA3_OK);
    assert((pte & RDNA3_PTE_VALID) && (pte & RDNA3_PTE_PRT));
    assert((pte & RDNA3_PTE_READABLE) && !(pte & RDNA3_PTE_SYSTEM));
    assert(rdna3_vm_pt_lookup(&vm, sparse_va + 0x1000, &pte) == RDNA3_OK);
    assert((pte & RDNA3_PTE_PRT));
    assert(rdna3_vm_pt_unmap(&vm, sparse_va, 0x2000) == RDNA3_OK);
    assert(rdna3_vm_pt_lookup(&vm, sparse_va, &pte) == RDNA3_E_NOENT);

    /* Bad arguments. */
    assert(rdna3_vm_pt_map(&core, &vm, 0, 0, 0x1000, RDNA3_VM_READ) == RDNA3_E_INVAL);
    assert(rdna3_vm_pt_map(&core, &vm, 0x1001, 0, 0x1000, RDNA3_VM_READ) == RDNA3_E_INVAL);
    assert(rdna3_vm_pt_map(&core, &vm, RDNA3_VA_LIMIT - 0x1000, 0, 0x2000, RDNA3_VM_READ) == RDNA3_E_INVAL);
    assert(rdna3_vm_pt_map(&core, &vm, 0x1000, RDNA3_PTE_ADDR_MASK, 0x2000, RDNA3_VM_READ) == RDNA3_E_INVAL);
    assert(rdna3_vm_pt_map(&core, &vm, 0x1000, 0, 0x1000, 0) == RDNA3_E_INVAL);

    /* Allocation failure in the middle: nothing stays mapped. */
    fail_after = 1;
    assert(rdna3_vm_pt_map(&core, &vm, 0x400000000000ull, 0, 0x1000, RDNA3_VM_READ) == RDNA3_E_NOMEM);
    assert(rdna3_vm_pt_lookup(&vm, 0x400000000000ull, &pte) == RDNA3_E_NOENT);
    fail_after = -1;

    rdna3_vm_pt_fini(&core, &vm);
    assert(live == 0);
    puts("vm: OK");
    return 0;
}
