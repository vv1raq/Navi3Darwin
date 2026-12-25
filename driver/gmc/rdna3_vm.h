/* GPUVM page tables (GFX11 / Navi 3x) and the VMID allocator. No register access here:
 * rdna3_gmc.c points the hardware at these tables and flushes the TLBs.
 *
 * 48-bit virtual addresses, 4 KB pages, four levels of 512 entries:
 *     PDB2 (VA[47:39]) -> PDB1 (VA[38:30]) -> PDB0 (VA[29:21]) -> PTB (VA[20:12])
 * The entry flags follow amdgpu (gmc_v11_0.c with "translate further").
 * The tables live in system memory, one DMA allocation per 4 KB table. */
#ifndef RDNA3_VM_H
#define RDNA3_VM_H

#include <stdint.h>
#include "rdna3_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_GPU_PAGE_SIZE   4096ull
#define RDNA3_PT_ENTRIES      512u

/* PTE / PDE bits */
#define RDNA3_PTE_VALID       (1ull << 0)
#define RDNA3_PTE_SYSTEM      (1ull << 1)    /* address is a bus address, not VRAM */
#define RDNA3_PTE_SNOOPED     (1ull << 2)    /* snoop the CPU caches */
#define RDNA3_PTE_EXECUTABLE  (1ull << 4)
#define RDNA3_PTE_READABLE    (1ull << 5)
#define RDNA3_PTE_WRITEABLE   (1ull << 6)
#define RDNA3_PTE_MTYPE(m)    ((uint64_t)((m) & 0x7u) << 48)
#define RDNA3_PTE_PRT         (1ull << 51)   /* partially resident / sparse */
#define RDNA3_PDE_PTE         (1ull << 54)
#define RDNA3_PTE_TF          (1ull << 56)   /* in a PDB0 PDE: translate further */
#define RDNA3_PDE_BFS(n)      ((uint64_t)(n) << 59)
#define RDNA3_PTE_ADDR_MASK   0x0000FFFFFFFFF000ull
/* GFX11 MTYPE (PTE[50:48]) */
#define RDNA3_MTYPE_NC        0u  /* non-cached (MMIO/uncached/shared buffers) */
#define RDNA3_MTYPE_RW        1u  /* cached read/write (VRAM) */
#define RDNA3_MTYPE_CC        2u  /* cache-coherent / snooped (MTLStorageModeShared system memory) */
#define RDNA3_MTYPE_UC        3u  /* uncached */

/* Mapping flags of rdna3_vm_pt_map(). */
#define RDNA3_VM_READ         (1u << 0)
#define RDNA3_VM_WRITE        (1u << 1)
#define RDNA3_VM_EXEC         (1u << 2)
#define RDNA3_VM_SYSTEM       (1u << 3)      /* system memory (snooped); otherwise VRAM */
#define RDNA3_VM_UNCACHED     (1u << 4)
#define RDNA3_VM_PRT          (1u << 5)      /* sparse/partially-resident mapping */
/* Explicit MTYPE selection (overrides default). */
#define RDNA3_VM_MTYPE_NC     (1u << 8)
#define RDNA3_VM_MTYPE_RW     (1u << 9)
#define RDNA3_VM_MTYPE_CC     (1u << 10)

#define RDNA3_VA_MIN          0x1000ull                /* page 0 is never mapped */
#define RDNA3_VA_LIMIT        0x0001000000000000ull    /* 48 bits; callers pass canonical VAs masked */

/* VMID 0 is the kernel/GART context. 1..7 are handed out here; 8..15 are left to the
 * MES firmware, as amdgpu does. */
#define RDNA3_VMID_FIRST      1u
#define RDNA3_VMID_COUNT      7u
#define RDNA3_VM_MAX_TABLES   2048u  /* per VM; enough to map about 4 GB densely */

typedef struct {
    void*     opaque;    /* dma_alloc handle */
    uint64_t  iova;
    uint64_t* cpu;
    uint8_t   level;     /* 0 = PDB2 ... 3 = PTB */
} rdna3_table_t;

typedef struct {
    uint8_t       used;
    uint8_t       reserved;                      /* 1 = VMID/context reserved, not handed out */
    uint16_t      ntables;                       /* tables[0] is the root */
    uint32_t      generation;                    /* bumps on create/destroy to detect stale handles */
    uint64_t      va_limit;                      /* soft limit (bytes), <= RDNA3_VA_LIMIT */
    uint64_t      mapped_pages;                  /* number of mapped 4KB pages */
    rdna3_table_t tables[RDNA3_VM_MAX_TABLES];
} rdna3_vm_t;

typedef struct {
    uint32_t vmid;
    uint32_t generation;
    uint64_t va;
    uint64_t size;
    uint32_t flags;
    int      status; /* 0 = ok/unmapped, negative = error */
} rdna3_vm_fault_t;

typedef void (*rdna3_vm_fault_cb)(void* ctx, const rdna3_vm_fault_t* fault);

/* Table allocation (zeroed CPU view is not assumed). Shared with the GART. */
int  rdna3_table_alloc(rdna3_core_t* c, uint64_t size, rdna3_table_t* t);
void rdna3_table_free(rdna3_core_t* c, rdna3_table_t* t);

int  rdna3_vm_pt_init(rdna3_core_t* c, rdna3_vm_t* vm);
void rdna3_vm_pt_fini(rdna3_core_t* c, rdna3_vm_t* vm);   /* the GPU must not use it anymore */

/* va, pa and size must be page aligned. Fails with RDNA3_E_INVAL on bad ranges,
 * RDNA3_E_NOSPC if any page is already mapped or the table limit is hit; on failure no
 * page of the request stays mapped. Empty tables are kept until rdna3_vm_pt_fini(). */
int  rdna3_vm_pt_map(rdna3_core_t* c, rdna3_vm_t* vm, uint64_t va, uint64_t pa,
                     uint64_t size, uint32_t flags);
/* Every page of the range must be mapped, else RDNA3_E_NOENT and nothing changes. */
int  rdna3_vm_pt_unmap(rdna3_vm_t* vm, uint64_t va, uint64_t size);
/* Software walk: the PTE of va, RDNA3_E_NOENT if not mapped. */
int  rdna3_vm_pt_lookup(const rdna3_vm_t* vm, uint64_t va, uint64_t* pte);
/* Ensure page-table structures exist for [va, va+size). Does not create leaf mappings.
 * Useful as VM "resize/grow" preparation before mapping sparse/resident ranges. */
int  rdna3_vm_pt_ensure(rdna3_core_t* c, rdna3_vm_t* vm, uint64_t va, uint64_t size);
/* Count mapped leaf PTEs in [va, va+size). Returns RDNA3_OK and writes *count. */
int  rdna3_vm_pt_count_mapped(const rdna3_vm_t* vm, uint64_t va, uint64_t size, uint64_t* count);

#ifdef __cplusplus
}
#endif
#endif
