/* GMC (graphics memory controller) of Navi 3x: VRAM / system apertures, GART, VMIDs and
 * TLB invalidation on the two VM hubs, GFXHUB (in GC) and MMHUB.
 *
 * Programming sequence follows amdgpu (gmc_v11_0.c, gfxhub_v3_0.c / v3_0_3.c,
 * mmhub_v3_0.c / v3_0_2.c). Register bases come from IP discovery.
 *
 * GPU address space:
 *     VRAM aperture   where the firmware put it (MC_VM_FB_LOCATION_BASE), not moved
 *     AGP aperture    disabled
 *     GART            top of the lower 47 bits, VMID 0, one flat table in system memory
 *     VMID 1..7       per-process 4-level tables (rdna3_vm.h)
 *
 * Nothing here is thread safe: the caller serialises all calls on one rdna3_gmc_t. */
#ifndef RDNA3_GMC_H
#define RDNA3_GMC_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_discovery.h"
#include "rdna3_gmc_regs.h"
#include "rdna3_vm.h"
#include "rdna3_vram.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_GART_DEFAULT_SIZE   (512ull << 20)
#define RDNA3_GART_MAX_SIZE       (512ull << 20)
#define RDNA3_GART_MAX_PAGES      (RDNA3_GART_MAX_SIZE / RDNA3_GPU_PAGE_SIZE)
#define RDNA3_GMC_TOP             0x0000800000000000ull   /* GART ends right below */

#define RDNA3_HUB_GFX     0u
#define RDNA3_HUB_MM      1u
#define RDNA3_NUM_HUBS    2u

#define RDNA3_INV_ENGINE      17u     /* the invalidation engine amdgpu uses for CPU flushes */
#define RDNA3_GMC_POLL_MAX    2000u
#define RDNA3_GMC_POLL_DELAY_ITERS 64u /* start sleeping after this many busy polls */
/* Legacy explicit scratch placement hint (distance from end of VRAM). Not used by
 * default: when scratch_vram_offset is 0 rdna3_gmc_init() allocates a safe VRAM page
 * through the allocator after reserved ranges are carved out. */
#define RDNA3_GMC_SCRATCH_FROM_END   (64ull << 20)

typedef struct {
    uint64_t offset;
    uint64_t size;
} rdna3_gmc_reserved_t;

typedef struct {
    uint64_t gart_size;              /* 0 = default; multiple of 2 MB, <= max */
    /* Scratch/default VM fault page. 0 = auto-pick a safe 4KB VRAM page via the
     * allocator (after reserved ranges are carved out). Non-zero = explicit VRAM
     * offset (page-aligned), validated against VRAM bounds and reserved layout. */
    uint64_t scratch_vram_offset;
    void*    bar0_cpu;               /* optional CPU mapping of BAR0/visible VRAM */
    uint64_t bar0_cpu_size;          /* bytes valid at bar0_cpu */
    const rdna3_gmc_reserved_t* reserved;
    uint32_t reserved_count;
} rdna3_gmc_config_t;

typedef struct {
    const rdna3_regdef_t* regs;      /* table matching the IP version */
    uint32_t base[2];                /* register bases (dwords) by base index */
} rdna3_hub_t;

#define RDNA3_VM_PAGES    (1ull << 36)  /* 48-bit space in 4 KB pages */

typedef struct {
    uint8_t       ready;
    RDNA3GMCInfo  info;
    uint32_t      l2_cntl3_default[RDNA3_NUM_HUBS];
    rdna3_hub_t   hub[RDNA3_NUM_HUBS];
    uint32_t      vm_context_cntl;   /* VM_CONTEXT1_CNTL as programmed; MES ADD_QUEUE needs it */
    uint64_t      scratch_pa;        /* default page of the system aperture */
    rdna3_table_t dummy;             /* target of faulting accesses */
    rdna3_table_t gart;              /* GART page table */
    uint32_t      gart_pages;
    uint32_t      gart_used[RDNA3_GART_MAX_PAGES / 32];
    rdna3_vm_t    vm[RDNA3_VMID_COUNT];   /* index = VMID - RDNA3_VMID_FIRST */
    uint32_t      vm_generation[RDNA3_VMID_COUNT]; /* last issued generation per slot */
    rdna3_vram_t  vram;                /* physical VRAM allocator (offsets within VRAM) */
    rdna3_vram_layout_t layout;        /* single source of truth for reserved VRAM regions */
    void*         bar0_cpu;            /* optional CPU view of BAR0 */
    uint64_t      bar0_cpu_size;
    rdna3_vm_fault_cb fault_cb;        /* optional fault hook (software-reported) */
    void*         fault_cb_ctx;
} rdna3_gmc_t;

/* Read-only: record the MC address of VRAM offset 0 and the BAR0-visible VRAM size
 * in c->vram_*. Does not program anything, so it is safe before the PSP SOS is up.
 * Needs IP discovery. Returns RDNA3_E_NOENT without MMHUB/VRAM or a zero BAR0. */
int rdna3_gmc_probe_aperture(rdna3_core_t* c);

/* Needs IP discovery and hal.dma_cpu. Writes hardware registers: bring-up mode only.
 * cfg may be NULL. `g` must be zeroed (or finished with rdna3_gmc_fini()). */
int rdna3_gmc_init(rdna3_core_t* c, rdna3_gmc_t* g, const rdna3_gmc_config_t* cfg);
/* Disable translation on both hubs, then free the tables. If the hubs cannot be disabled
 * the memory is deliberately kept (the GPU may still be reading it) and an error returned. */
int rdna3_gmc_fini(rdna3_core_t* c, rdna3_gmc_t* g);

/* Invalidate the TLBs of one VMID (0..15) on both hubs. */
int rdna3_gmc_flush_tlb(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid);
/* Invalidate TLBs for a VA range in a VMID on both hubs. Range is page-aligned. */
int rdna3_gmc_flush_tlb_range(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid,
                              uint64_t va, uint64_t size);
/* Register/unregister a software fault hook (called by driver when it reports faults). */
void rdna3_gmc_set_fault_hook(rdna3_gmc_t* g, rdna3_vm_fault_cb cb, void* ctx);
/* Report a VM fault through the hook (no-op if no hook). */
void rdna3_gmc_report_fault(rdna3_gmc_t* g, const rdna3_vm_fault_t* fault);

/* Map system pages (bus addresses) into the GART; returns the contiguous GPU address. */
int rdna3_gart_map(rdna3_core_t* c, rdna3_gmc_t* g, const uint64_t* pages, uint32_t npages,
                   uint64_t* gpu_addr);
int rdna3_gart_map_contiguous(rdna3_core_t* c, rdna3_gmc_t* g, uint64_t iova,
                              uint32_t npages, uint64_t* gpu_addr);
int rdna3_gart_unmap(rdna3_core_t* c, rdna3_gmc_t* g, uint64_t gpu_addr, uint32_t npages);
/* Verify that every GART page touched by [gpu_addr, gpu_addr + size) is mapped. */
int rdna3_gart_validate_range(const rdna3_gmc_t* g, uint64_t gpu_addr, uint64_t size);

/* VMIDs and their address spaces. */
int rdna3_vm_create(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t* vmid);
int rdna3_vm_destroy(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid);
/* Resize/prepare a VM address space: ensures page-table structures exist for [va, va+size)
 * and optionally bumps the VM soft VA limit. This does not map leaf PTEs. */
int rdna3_gmc_vm_resize(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid,
                        uint64_t va, uint64_t size, uint64_t new_va_limit);
/* Query VM state. generation is 0 when slot is unused. */
int rdna3_gmc_vm_query(const rdna3_gmc_t* g, uint32_t vmid, uint32_t* generation,
                       uint64_t* va_limit, uint64_t* mapped_pages, uint16_t* ntables);
/* addr is a bus address with RDNA3_VM_SYSTEM, otherwise an offset into VRAM. */
int rdna3_vm_map(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid, uint64_t va, uint64_t addr,
                 uint64_t size, uint32_t flags);
/* Map a BAR0-visible VRAM range into a VM (scanout/WSI). */
int rdna3_gmc_vm_map_vram_visible(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid, uint64_t va,
                                  uint64_t vram_offset, uint64_t size, uint32_t flags);
/* On a flush error the PTEs are already cleared but stale TLB entries may remain, so the
 * memory behind the range must not be reused. */
int rdna3_vm_unmap(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid, uint64_t va, uint64_t size);

/* Is [offset, offset+size) of VRAM reachable by the CPU through BAR0? */
int rdna3_gmc_vram_cpu_visible(const rdna3_gmc_t* g, uint64_t offset, uint64_t size);

/* Physical VRAM allocation (offsets within VRAM; MC address = fbOffset + offset). */
int rdna3_gmc_vram_alloc(rdna3_gmc_t* g, uint64_t size, uint64_t align, uint64_t* offset);
/* Allocate VRAM that is CPU-visible through BAR0 (scanout/WSI surfaces). */
int rdna3_gmc_vram_alloc_visible(rdna3_gmc_t* g, uint64_t size, uint64_t align, uint64_t* offset);
/* Allocate with explicit domain/policy (see rdna3_vram_domain_t/policy_t). */
int rdna3_gmc_vram_alloc_ex(rdna3_gmc_t* g, uint64_t size, uint64_t align,
                            rdna3_vram_domain_t domain, rdna3_vram_policy_t policy,
                            uint64_t* offset);
int rdna3_gmc_vram_free(rdna3_gmc_t* g, uint64_t offset, uint64_t size);
/* Coalesce adjacent free VRAM blocks; returns number of merges. */
uint32_t rdna3_gmc_vram_defragment(rdna3_gmc_t* g);
/* Snapshot VRAM allocator stats (fragmentation/limits/usage). */
int rdna3_gmc_vram_get_stats(const rdna3_gmc_t* g, rdna3_vram_stats_t* out);
/* CPU pointer for a visible VRAM range, or NULL when not safely mappable. */
void* rdna3_gmc_vram_cpu_ptr(const rdna3_gmc_t* g, uint64_t offset, uint64_t size);

/* Single source of truth reservation checks.
 * Checks [offset, offset+size) against VRAM bounds and all named reserved regions
 * recorded in the layout, and also against allocated/used VRAM blocks.
 * On conflict returns RDNA3_E_NOSPC and fills *conflict (if non-NULL) with the
 * conflicting region/kind. Returns RDNA3_E_INVAL for bad args or out-of-bounds. */
int rdna3_gmc_vram_check_range(const rdna3_gmc_t* g, uint64_t offset, uint64_t size,
                               rdna3_vram_region_t* conflict);
/* Like check_range but also requires the range to fit inside BAR0-visible VRAM. */
int rdna3_gmc_vram_check_visible(const rdna3_gmc_t* g, uint64_t offset, uint64_t size,
                                 rdna3_vram_region_t* conflict);
/* Reserve a named VRAM range in both the allocator and the layout. */
int rdna3_gmc_vram_reserve(rdna3_gmc_t* g, uint64_t offset, uint64_t size,
                           rdna3_vram_region_kind_t kind, uint8_t id);

#ifdef __cplusplus
}
#endif
#endif



