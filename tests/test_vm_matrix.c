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

static int live;
static int da(void* c, uint64_t size, void** op, uint64_t* iova) {
    (void)c;
    void* p = taligned_alloc(4096, (size_t)size);
    assert(p);
    memset(p, 0, (size_t)size);
    *op = p; *iova = (uint64_t)(uintptr_t)p & RDNA3_PTE_ADDR_MASK;
    live++;
    return RDNA3_OK;
}
static void df(void* c, void* op) { (void)c; taligned_free(op); live--; }
static void* dc(void* c, void* op) { (void)c; return op; }

static void test_mtype_bits(void) {
    /* GFX11 PTE MTYPE is encoded at bits [50:48] via RDNA3_PTE_MTYPE(). */
    assert(RDNA3_MTYPE_NC == 0u);
    assert(RDNA3_MTYPE_RW == 1u);
    assert(RDNA3_MTYPE_CC == 2u);
    assert(RDNA3_MTYPE_UC == 3u);
    assert(((RDNA3_PTE_MTYPE(RDNA3_MTYPE_NC) >> 48) & 0x7u) == RDNA3_MTYPE_NC);
    assert(((RDNA3_PTE_MTYPE(RDNA3_MTYPE_RW) >> 48) & 0x7u) == RDNA3_MTYPE_RW);
    assert(((RDNA3_PTE_MTYPE(RDNA3_MTYPE_CC) >> 48) & 0x7u) == RDNA3_MTYPE_CC);
    assert(((RDNA3_PTE_MTYPE(RDNA3_MTYPE_UC) >> 48) & 0x7u) == RDNA3_MTYPE_UC);
    printf("vm_matrix: mtype encoding OK\n");
}

static void test_4level_walk_vram_gtt_and_faults(void) {
    rdna3_core_t core; memset(&core, 0, sizeof(core));
    core.hal.dma_alloc = da; core.hal.dma_free = df; core.hal.dma_cpu = dc;
    rdna3_vm_t vm;
    assert(rdna3_vm_pt_init(&core, &vm) == RDNA3_OK);

    /* VRAM-like mapping (system bit clear) + executable + write + RW cached MTYPE */
    uint64_t va_vram = 0x000012345000ull; /* 48-bit VA, page-aligned */
    uint64_t pa_vram = 0x00123000ull;
    assert(rdna3_vm_pt_map(&core, &vm, va_vram, pa_vram, 4096,
                           RDNA3_VM_READ | RDNA3_VM_WRITE | RDNA3_VM_EXEC | RDNA3_VM_MTYPE_RW) == RDNA3_OK);

    /* GTT/system mapping (system bit set, snooped) + read-only + CC coherent MTYPE */
    uint64_t va_gtt = 0x0000ABCDE000ull;
    uint64_t pa_gtt = 0x80004000ull;
    assert(rdna3_vm_pt_map(&core, &vm, va_gtt, pa_gtt, 4096,
                           RDNA3_VM_READ | RDNA3_VM_SYSTEM | RDNA3_VM_MTYPE_CC) == RDNA3_OK);

    /* Uncached MMIO/system mapping (NC) */
    uint64_t va_mmio = 0x0000FEDCB000ull;
    uint64_t pa_mmio = 0x80008000ull;
    assert(rdna3_vm_pt_map(&core, &vm, va_mmio, pa_mmio, 4096,
                           RDNA3_VM_READ | RDNA3_VM_WRITE | RDNA3_VM_SYSTEM | RDNA3_VM_MTYPE_NC) == RDNA3_OK);

    uint64_t pte = 0;
    assert(rdna3_vm_pt_lookup(&vm, va_vram, &pte) == RDNA3_OK);
    assert((pte & RDNA3_PTE_VALID) != 0);
    assert((pte & RDNA3_PTE_SYSTEM) == 0);      /* VRAM */
    assert((pte & RDNA3_PTE_WRITEABLE) != 0);
    assert((pte & RDNA3_PTE_EXECUTABLE) != 0);
    assert((pte & RDNA3_PTE_READABLE) != 0);
    assert(((pte >> 48) & 0x7u) == RDNA3_MTYPE_RW);
    assert((pte & RDNA3_PTE_ADDR_MASK) == pa_vram);

    pte = 0;
    assert(rdna3_vm_pt_lookup(&vm, va_gtt, &pte) == RDNA3_OK);
    assert((pte & RDNA3_PTE_VALID) != 0);
    assert((pte & RDNA3_PTE_SYSTEM) != 0);      /* GTT/system */
    assert((pte & RDNA3_PTE_SNOOPED) != 0);
    assert((pte & RDNA3_PTE_WRITEABLE) == 0);
    assert((pte & RDNA3_PTE_EXECUTABLE) == 0);
    assert(((pte >> 48) & 0x7u) == RDNA3_MTYPE_CC);
    assert((pte & RDNA3_PTE_ADDR_MASK) == pa_gtt);

    pte = 0;
    assert(rdna3_vm_pt_lookup(&vm, va_mmio, &pte) == RDNA3_OK);
    assert((pte & RDNA3_PTE_VALID) != 0);
    assert((pte & RDNA3_PTE_SYSTEM) != 0);
    assert(((pte >> 48) & 0x7u) == RDNA3_MTYPE_NC);

    /* Unmapped fault detection */
    assert(rdna3_vm_pt_lookup(&vm, 0x0000DEAD0000ull, &pte) == RDNA3_E_NOENT);

    /* Verify 4-level structure exists (root->PDB1->PDB0->PTB) for mapped VA */
    assert(vm.ntables >= 4);
    uint64_t pde0 = vm.tables[0].cpu[(va_vram >> 39) & 0x1FF];
    assert((pde0 & RDNA3_PTE_VALID) != 0);
    assert((pde0 & RDNA3_PTE_SYSTEM) != 0);
    int saw_tf = 0;
    for (uint16_t i = 1; i < vm.ntables; i++) {
        if (vm.tables[i].level == 2) {
            uint64_t pde = vm.tables[i].cpu[(va_vram >> 21) & 0x1FF];
            if ((pde & RDNA3_PTE_VALID) && (pde & RDNA3_PTE_TF)) { saw_tf = 1; break; }
        }
    }
    assert(saw_tf);

    rdna3_vm_pt_fini(&core, &vm);
    assert(live == 0);
    printf("vm_matrix: 4-level walk VRAM/GTT + MTYPE + faults OK\n");
}

int main(void) {
    test_mtype_bits();
    test_4level_walk_vram_gtt_and_faults();
    printf("vm_matrix: OK\n");
    return 0;
}
