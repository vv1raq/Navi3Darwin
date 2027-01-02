#include "rdna3_gmc.h"
#include "rdna3_coherency.h"
#include <string.h>

#define CNTL3_GC_11_0_0   0x80120007u
#define CNTL3_DEFAULT     0x80100007u   /* GC 11.0.3 and MMHUB 3.0.x */
#define CNTL4_DEFAULT     0x000000c1u
#define CNTL5_DEFAULT     0x00003fe0u
#define NUM_CONTEXTS      16u
#define NUM_INV_ENGINES   18u

#define FM(reg, f)          RDNA3_M_##reg##__##f
#define FS(reg, f)          RDNA3_S_##reg##__##f
#define SET(v, reg, f, x)   (v) = ((v) & ~FM(reg, f)) | (((uint32_t)(x) << FS(reg, f)) & FM(reg, f))
#define LO(x)               ((uint32_t)(x))
#define HI(x)               ((uint32_t)((x) >> 32))

/* Register access with a sticky error, so that sequences read like the amdgpu ones. */
typedef struct { rdna3_core_t* c; const rdna3_hub_t* h; int rc; } io_t;

static uint32_t reg_off(const rdna3_hub_t* h, int r, uint32_t inst)
{
    return (h->base[h->regs[r].idx] + h->regs[r].off + inst) * 4;
}

static uint32_t rd(io_t* io, int r, uint32_t inst)
{
    uint32_t v = 0;
    if (!io->rc) io->rc = rdna3_reg_read(io->c, reg_off(io->h, r, inst), &v);
    return v;
}

static void wr(io_t* io, int r, uint32_t inst, uint32_t v)
{
    if (!io->rc) io->rc = rdna3_reg_write(io->c, reg_off(io->h, r, inst), v);
}

/* Distance between the per-context copies of a register. */
static uint32_t stride(const rdna3_hub_t* h, int first, int second)
{
    return (uint32_t)(h->regs[second].off - h->regs[first].off);
}

static void set_root(io_t* io, uint32_t vmid, uint64_t root)
{
    uint32_t d = vmid * stride(io->h, HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32,
                               HR_VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32);
    wr(io, HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32, d, LO(root));
    wr(io, HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32, d, HI(root));
}

/* ---------- hub programming ---------- */

static void program_apertures(io_t* io, const rdna3_gmc_t* g)
{
    const RDNA3GMCInfo* i = &g->info;

    set_root(io, 0, g->gart.iova | RDNA3_PTE_VALID | RDNA3_PTE_SYSTEM | RDNA3_PTE_SNOOPED);
    wr(io, HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32, 0, LO(i->gartStart >> 12));
    wr(io, HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32, 0, HI(i->gartStart >> 12));
    wr(io, HR_VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32, 0, LO(i->gartEnd >> 12));
    wr(io, HR_VM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32, 0, HI(i->gartEnd >> 12));

    /* AGP disabled: bottom above top. */
    wr(io, HR_MC_VM_AGP_BASE, 0, 0);
    wr(io, HR_MC_VM_AGP_BOT, 0, 0x00FFFFFFu);
    wr(io, HR_MC_VM_AGP_TOP, 0, 0);

    wr(io, HR_MC_VM_SYSTEM_APERTURE_LOW_ADDR, 0, (uint32_t)(i->sysApertureLow >> 18));
    wr(io, HR_MC_VM_SYSTEM_APERTURE_HIGH_ADDR, 0, (uint32_t)(i->sysApertureHigh >> 18));
    wr(io, HR_MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB, 0, (uint32_t)(g->scratch_pa >> 12));
    wr(io, HR_MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB, 0, (uint32_t)(g->scratch_pa >> 44));

    wr(io, HR_VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32, 0, (uint32_t)(g->dummy.iova >> 12));
    wr(io, HR_VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32, 0, (uint32_t)(g->dummy.iova >> 44));

    uint32_t v = rd(io, HR_VM_L2_PROTECTION_FAULT_CNTL2, 0);
    SET(v, VM_L2_PROTECTION_FAULT_CNTL2, ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY, 1);
    SET(v, VM_L2_PROTECTION_FAULT_CNTL2, ENABLE_RETRY_FAULT_INTERRUPT, 1);
    wr(io, HR_VM_L2_PROTECTION_FAULT_CNTL2, 0, v);
}

static void program_caches(io_t* io, uint32_t cntl3)
{
    uint32_t v = rd(io, HR_MC_VM_MX_L1_TLB_CNTL, 0);
    SET(v, MC_VM_MX_L1_TLB_CNTL, ENABLE_L1_TLB, 1);
    SET(v, MC_VM_MX_L1_TLB_CNTL, SYSTEM_ACCESS_MODE, 3);
    SET(v, MC_VM_MX_L1_TLB_CNTL, ENABLE_ADVANCED_DRIVER_MODEL, 1);
    SET(v, MC_VM_MX_L1_TLB_CNTL, SYSTEM_APERTURE_UNMAPPED_ACCESS, 0);
    SET(v, MC_VM_MX_L1_TLB_CNTL, ECO_BITS, 0);
    SET(v, MC_VM_MX_L1_TLB_CNTL, MTYPE, RDNA3_MTYPE_UC);
    wr(io, HR_MC_VM_MX_L1_TLB_CNTL, 0, v);

    v = rd(io, HR_VM_L2_CNTL, 0);
    SET(v, VM_L2_CNTL, ENABLE_L2_CACHE, 1);
    SET(v, VM_L2_CNTL, ENABLE_L2_FRAGMENT_PROCESSING, 0);
    SET(v, VM_L2_CNTL, ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY, 1);
    SET(v, VM_L2_CNTL, L2_PDE0_CACHE_TAG_GENERATION_MODE, 0);
    SET(v, VM_L2_CNTL, PDE_FAULT_CLASSIFICATION, 0);
    SET(v, VM_L2_CNTL, CONTEXT1_IDENTITY_ACCESS_MODE, 1);
    SET(v, VM_L2_CNTL, IDENTITY_MODE_FRAGMENT_SIZE, 0);
    wr(io, HR_VM_L2_CNTL, 0, v);

    v = rd(io, HR_VM_L2_CNTL2, 0);
    SET(v, VM_L2_CNTL2, INVALIDATE_ALL_L1_TLBS, 1);
    SET(v, VM_L2_CNTL2, INVALIDATE_L2_CACHE, 1);
    wr(io, HR_VM_L2_CNTL2, 0, v);

    v = cntl3;
    SET(v, VM_L2_CNTL3, BANK_SELECT, 12);
    SET(v, VM_L2_CNTL3, L2_CACHE_BIGK_FRAGMENT_SIZE, 9);
    wr(io, HR_VM_L2_CNTL3, 0, v);

    v = CNTL4_DEFAULT;
    SET(v, VM_L2_CNTL4, VMC_TAP_PDE_REQUEST_PHYSICAL, 0);
    SET(v, VM_L2_CNTL4, VMC_TAP_PTE_REQUEST_PHYSICAL, 0);
    wr(io, HR_VM_L2_CNTL4, 0, v);

    v = CNTL5_DEFAULT;
    SET(v, VM_L2_CNTL5, L2_CACHE_SMALLK_FRAGMENT_SIZE, 0);
    wr(io, HR_VM_L2_CNTL5, 0, v);
}

/* Returns the CONTEXT1_CNTL value written, the same for contexts 1..15. */
static uint32_t program_contexts(io_t* io)
{
    uint32_t context1 = 0;
    const rdna3_hub_t* h = io->h;
    uint32_t cd = stride(h, HR_VM_CONTEXT0_CNTL, HR_VM_CONTEXT1_CNTL);
    uint32_t ad = stride(h, HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32,
                         HR_VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32);

    /* Context 0 (GART): flat table. */
    uint32_t v = rd(io, HR_VM_CONTEXT0_CNTL, 0);
    SET(v, VM_CONTEXT0_CNTL, ENABLE_CONTEXT, 1);
    SET(v, VM_CONTEXT0_CNTL, PAGE_TABLE_DEPTH, 0);
    SET(v, VM_CONTEXT0_CNTL, RETRY_PERMISSION_OR_INVALID_PAGE_FAULT, 0);
    wr(io, HR_VM_CONTEXT0_CNTL, 0, v);

    /* No identity-mapped aperture: low above high. */
    wr(io, HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32, 0, 0xFFFFFFFFu);
    wr(io, HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_HI32, 0, 0x0000000Fu);
    wr(io, HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_LO32, 0, 0);
    wr(io, HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_HI32, 0, 0);
    wr(io, HR_VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32, 0, 0);
    wr(io, HR_VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_HI32, 0, 0);

    /* Contexts 1..15: four levels, faults go to the default page, no root yet. The
     * CONTEXT0 field masks apply to every context. */
    for (uint32_t n = 0; n < NUM_CONTEXTS - 1; n++) {
        v = rd(io, HR_VM_CONTEXT1_CNTL, n * cd);
        SET(v, VM_CONTEXT0_CNTL, ENABLE_CONTEXT, 1);
        SET(v, VM_CONTEXT0_CNTL, PAGE_TABLE_DEPTH, 3);
        SET(v, VM_CONTEXT0_CNTL, PAGE_TABLE_BLOCK_SIZE, 0);
        SET(v, VM_CONTEXT0_CNTL, RETRY_PERMISSION_OR_INVALID_PAGE_FAULT, 0);
        SET(v, VM_CONTEXT1_CNTL, RANGE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
        SET(v, VM_CONTEXT1_CNTL, DUMMY_PAGE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
        SET(v, VM_CONTEXT1_CNTL, PDE0_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
        SET(v, VM_CONTEXT1_CNTL, VALID_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
        SET(v, VM_CONTEXT1_CNTL, READ_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
        SET(v, VM_CONTEXT1_CNTL, WRITE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
        SET(v, VM_CONTEXT1_CNTL, EXECUTE_PROTECTION_FAULT_ENABLE_DEFAULT, 1);
        wr(io, HR_VM_CONTEXT1_CNTL, n * cd, v);
        if (!n) context1 = v;
        set_root(io, n + 1, 0);
        wr(io, HR_VM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32, n * ad, 0);
        wr(io, HR_VM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32, n * ad + 1, 0);        /* HI32 */
        wr(io, HR_VM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32, n * ad, LO(RDNA3_VM_PAGES - 1));
        wr(io, HR_VM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32, n * ad + 1, HI(RDNA3_VM_PAGES - 1));
    }

    uint32_t ed = stride(h, HR_VM_INVALIDATE_ENG0_ADDR_RANGE_LO32,
                         HR_VM_INVALIDATE_ENG1_ADDR_RANGE_LO32);
    for (uint32_t e = 0; e < NUM_INV_ENGINES; e++) {
        wr(io, HR_VM_INVALIDATE_ENG0_ADDR_RANGE_LO32, e * ed, 0xFFFFFFFFu);
        wr(io, HR_VM_INVALIDATE_ENG0_ADDR_RANGE_HI32, e * ed, 0x1Fu);
    }

    v = rd(io, HR_VM_L2_PROTECTION_FAULT_CNTL, 0);
#define FAULT_DEFAULT(f) SET(v, VM_L2_PROTECTION_FAULT_CNTL, f, 1)
    FAULT_DEFAULT(RANGE_PROTECTION_FAULT_ENABLE_DEFAULT);
    FAULT_DEFAULT(PDE0_PROTECTION_FAULT_ENABLE_DEFAULT);
    FAULT_DEFAULT(PDE1_PROTECTION_FAULT_ENABLE_DEFAULT);
    FAULT_DEFAULT(PDE2_PROTECTION_FAULT_ENABLE_DEFAULT);
    FAULT_DEFAULT(TRANSLATE_FURTHER_PROTECTION_FAULT_ENABLE_DEFAULT);
    FAULT_DEFAULT(NACK_PROTECTION_FAULT_ENABLE_DEFAULT);
    FAULT_DEFAULT(DUMMY_PAGE_PROTECTION_FAULT_ENABLE_DEFAULT);
    FAULT_DEFAULT(VALID_PROTECTION_FAULT_ENABLE_DEFAULT);
    FAULT_DEFAULT(READ_PROTECTION_FAULT_ENABLE_DEFAULT);
    FAULT_DEFAULT(WRITE_PROTECTION_FAULT_ENABLE_DEFAULT);
    FAULT_DEFAULT(EXECUTE_PROTECTION_FAULT_ENABLE_DEFAULT);
#undef FAULT_DEFAULT
    SET(v, VM_L2_PROTECTION_FAULT_CNTL, CRASH_ON_NO_RETRY_FAULT, 0);
    SET(v, VM_L2_PROTECTION_FAULT_CNTL, CRASH_ON_RETRY_FAULT, 0);
    wr(io, HR_VM_L2_PROTECTION_FAULT_CNTL, 0, v);
    return context1;
}

/* ---------- TLB invalidation ---------- */

static uint32_t inv_request(uint32_t vmid)
{
    uint32_t v = 0;
    SET(v, VM_INVALIDATE_ENG0_REQ, PER_VMID_INVALIDATE_REQ, 1u << vmid);
    SET(v, VM_INVALIDATE_ENG0_REQ, FLUSH_TYPE, 0);
    SET(v, VM_INVALIDATE_ENG0_REQ, INVALIDATE_L2_PTES, 1);
    SET(v, VM_INVALIDATE_ENG0_REQ, INVALIDATE_L2_PDE0, 1);
    SET(v, VM_INVALIDATE_ENG0_REQ, INVALIDATE_L2_PDE1, 1);
    SET(v, VM_INVALIDATE_ENG0_REQ, INVALIDATE_L2_PDE2, 1);
    SET(v, VM_INVALIDATE_ENG0_REQ, INVALIDATE_L1_PTES, 1);
    return v;
}

static int poll_bit(io_t* io, int r, uint32_t inst, uint32_t mask)
{
    for (uint32_t i = 0; i < RDNA3_GMC_POLL_MAX; i++) {
        uint32_t v = rd(io, r, inst);
        if (io->rc) return io->rc;
        if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV; /* hub powered off / device gone */
        if (v & mask) return RDNA3_OK;
        if (i >= RDNA3_GMC_POLL_DELAY_ITERS && io->c->hal.delay_ms)
            io->c->hal.delay_ms(io->c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

static void inv_set_range(io_t* io, uint32_t eng_d, uint64_t start_page, uint64_t last_page)
{
    wr(io, HR_VM_INVALIDATE_ENG0_ADDR_RANGE_LO32, eng_d, (uint32_t)start_page);
    wr(io, HR_VM_INVALIDATE_ENG0_ADDR_RANGE_HI32, eng_d, (uint32_t)(last_page >> 32) & 0x1Fu);
}

static int flush_hub_range(rdna3_core_t* c, const rdna3_gmc_t* g, unsigned hub, uint32_t vmid,
                           uint64_t start_page, uint64_t last_page, int range)
{
    io_t io = { c, &g->hub[hub], 0 };
    /* SEM, REQ and ACK of consecutive engines are one register apart. */
    uint32_t e = RDNA3_INV_ENGINE * stride(io.h, HR_VM_INVALIDATE_ENG0_SEM, HR_VM_INVALIDATE_ENG1_SEM);
    uint32_t ed = RDNA3_INV_ENGINE * stride(io.h, HR_VM_INVALIDATE_ENG0_ADDR_RANGE_LO32,
                                            HR_VM_INVALIDATE_ENG1_ADDR_RANGE_LO32);
    int sem = (hub == RDNA3_HUB_MM);    /* MMHUB only, as amdgpu does */
    int rc;

    /* A read returning 1 acquires the semaphore. */
    if (sem && (rc = poll_bit(&io, HR_VM_INVALIDATE_ENG0_SEM, e, 1))) return rc;
    if (range) inv_set_range(&io, ed, start_page, last_page);
    wr(&io, HR_VM_INVALIDATE_ENG0_REQ, e, inv_request(vmid));
    rc = io.rc ? io.rc : poll_bit(&io, HR_VM_INVALIDATE_ENG0_ACK, e, 1u << vmid);
    if (range) {
        /* Restore full-range invalidation default for subsequent whole-VMID flushes. */
        int saved_rc = rc;
        io.rc = 0;
        inv_set_range(&io, ed, 0ull, 0x1FFFFFFFFFull);
        if (!saved_rc) saved_rc = io.rc;
        rc = saved_rc;
    }
    if (sem) {
        /* Private L2 invalidation (RESERVED_CID2 bit 25) and the semaphore
         * release, as mmhub_v3_0_flush_gpu_tlb does: the engine acknowledge
         * alone does not guarantee a changed PTE is seen immediately. */
        if (!rc) {
            uint32_t v = rd(&io, HR_VM_L2_BANK_SELECT_RESERVED_CID2, 0);
            wr(&io, HR_VM_L2_BANK_SELECT_RESERVED_CID2, 0,
               v | RDNA3_M_VM_L2_BANK_SELECT_RESERVED_CID2__L2_INVALIDATE);
            (void)rd(&io, HR_VM_L2_BANK_SELECT_RESERVED_CID2, 0);   /* posted-write flush */
            rc = io.rc;
        }
        io.rc = 0;                      /* release even after an error */
        wr(&io, HR_VM_INVALIDATE_ENG0_SEM, e, 0);
        if (!rc) rc = io.rc;
    }
    return rc;
}

static int flush_hub(rdna3_core_t* c, const rdna3_gmc_t* g, unsigned hub, uint32_t vmid)
{
    return flush_hub_range(c, g, hub, vmid, 0, 0, 0);
}

int rdna3_gmc_flush_tlb(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid)
{
    if (!c || !g || !g->ready || vmid >= NUM_CONTEXTS) return RDNA3_E_INVAL;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    int a = flush_hub(c, g, RDNA3_HUB_GFX, vmid);
    int b = flush_hub(c, g, RDNA3_HUB_MM, vmid);
    return a ? a : b;
}

int rdna3_gmc_flush_tlb_range(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid,
                              uint64_t va, uint64_t size)
{
    if (!c || !g || !g->ready || vmid >= NUM_CONTEXTS) return RDNA3_E_INVAL;
    if (!size || (va | size) & (RDNA3_GPU_PAGE_SIZE - 1)) return RDNA3_E_INVAL;
    if (va >= RDNA3_VA_LIMIT || size > RDNA3_VA_LIMIT - va) return RDNA3_E_INVAL;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint64_t start = va >> 12;
    uint64_t last = (va + size - 1) >> 12;
    int a = flush_hub_range(c, g, RDNA3_HUB_GFX, vmid, start, last, 1);
    int b = flush_hub_range(c, g, RDNA3_HUB_MM, vmid, start, last, 1);
    return a ? a : b;
}

/* ---------- init / fini ---------- */

static int setup_hub(rdna3_core_t* c, rdna3_hub_t* h, const RDNA3IPEntry* ip,
                     const rdna3_regdef_t* regs)
{
    h->regs = regs;
    for (unsigned i = 0; i < 2; i++) h->base[i] = i < ip->numBase ? ip->base[i] : 0;
    /* Check every register up front, so programming cannot stop halfway on a bad offset. */
    for (int r = 0; r < HR_COUNT; r++) {
        if (regs[r].idx >= 2 || regs[r].idx >= ip->numBase) return RDNA3_E_DATA;
        /* 256 dwords of headroom for the per-context and per-engine copies. */
        uint64_t end = ((uint64_t)h->base[regs[r].idx] + regs[r].off + 256) * 4;
        if (end > c->mmio_size) return RDNA3_E_DATA;
    }
    return RDNA3_OK;
}

static uint32_t ip_version(const RDNA3IPEntry* e)
{
    return ((uint32_t)e->major << 16) | ((uint32_t)e->minor << 8) | e->revision;
}

static int identify(rdna3_core_t* c, rdna3_gmc_t* g)
{
    const RDNA3IPEntry *gc, *mm;
    const rdna3_regdef_t *gr, *mr;
    int rc;
    if ((rc = rdna3_ip_find(c, RDNA3_HWID_GC, 0, &gc)) ||
        (rc = rdna3_ip_find(c, RDNA3_HWID_MMHUB, 0, &mm)))
        return rc;

    g->info.gcVersion = ip_version(gc);
    g->info.mmhubVersion = ip_version(mm);
    g->l2_cntl3_default[RDNA3_HUB_MM] = CNTL3_DEFAULT;
    g->l2_cntl3_default[RDNA3_HUB_GFX] = CNTL3_GC_11_0_0;

    switch (g->info.gcVersion) {
        case 0x0B0000: case 0x0B0002: gr = rdna3_regs_gc_11_0_0; break;
        case 0x0B0003:
            gr = rdna3_regs_gc_11_0_3;
            g->l2_cntl3_default[RDNA3_HUB_GFX] = CNTL3_DEFAULT;
            break;
        default: return RDNA3_E_UNSUPP;
    }
    switch (g->info.mmhubVersion) {
        case 0x030000: mr = rdna3_regs_mmhub_3_0_0; break;
        case 0x030002: mr = rdna3_regs_mmhub_3_0_2; break;
        default: return RDNA3_E_UNSUPP;
    }
    if ((rc = setup_hub(c, &g->hub[RDNA3_HUB_GFX], gc, gr))) return rc;
    return setup_hub(c, &g->hub[RDNA3_HUB_MM], mm, mr);
}

/* Lay out the GPU address space around the VRAM aperture the firmware chose.
 * Sequence: read MMHUB FB location/offset (source of truth) and confirm GFXHUB sees
 * a sane FB base. A 0xFFFFFFFF read means the hub is powered off / unreachable. */
static int layout(rdna3_core_t* c, rdna3_gmc_t* g, const rdna3_gmc_config_t* cfg)
{
    RDNA3GMCInfo* i = &g->info;
    io_t mm = { c, &g->hub[RDNA3_HUB_MM], 0 }, gfx = { c, &g->hub[RDNA3_HUB_GFX], 0 };

    uint32_t base = rd(&mm, HR_MC_VM_FB_LOCATION_BASE, 0);
    uint32_t top = rd(&mm, HR_MC_VM_FB_LOCATION_TOP, 0);
    uint32_t fbo = rd(&mm, HR_MC_VM_FB_OFFSET, 0);
    uint32_t gbase = rd(&gfx, HR_MC_VM_FB_LOCATION_BASE, 0);
    if (mm.rc || gfx.rc) return mm.rc ? mm.rc : gfx.rc;
    /* All ones: the block is powered off or the device is gone. */
    if (base == 0xFFFFFFFFu || top == 0xFFFFFFFFu || fbo == 0xFFFFFFFFu || gbase == 0xFFFFFFFFu)
        return RDNA3_E_NODEV;

    base &= FM(MC_VM_FB_LOCATION_BASE, FB_BASE);
    top &= FM(MC_VM_FB_LOCATION_BASE, FB_BASE);
    gbase &= FM(MC_VM_FB_LOCATION_BASE, FB_BASE);
    if (top < base) return RDNA3_E_DATA;
    /* GFXHUB/MMHUB must agree on the VRAM aperture base. */
    if (gbase != base) return RDNA3_E_DATA;

    uint64_t gart = cfg && cfg->gart_size ? cfg->gart_size : RDNA3_GART_DEFAULT_SIZE;
    if (gart > RDNA3_GART_MAX_SIZE || (gart & ((2ull << 20) - 1))) return RDNA3_E_INVAL;

    i->vramSize = (uint64_t)c->ip_info.vramSizeMB << 20;
    if (!i->vramSize) return RDNA3_E_DATA;
    i->fbStart = (uint64_t)base << 24;
    i->fbEnd = i->fbStart + i->vramSize - 1;
    i->fbOffset = (uint64_t)fbo << 24;
    i->gartStart = RDNA3_GMC_TOP - gart;
    i->gartEnd = RDNA3_GMC_TOP - 1;
    if (i->fbEnd >= i->gartStart) return RDNA3_E_DATA;
    i->sysApertureLow = i->fbStart;
    i->sysApertureHigh = i->fbEnd;
    uint64_t bar0_visible = (c->vram_bar != 0xFF && c->vram_bar_size) ? c->vram_bar_size : c->info.barSize[0];
    i->visibleVramSize = bar0_visible < i->vramSize ? bar0_visible : i->vramSize;
    if (bar0_visible >= i->vramSize) i->flags |= kRDNA3GMCFlagLargeBAR;
    i->numVMIDs = RDNA3_VMID_COUNT;
    g->gart_pages = (uint32_t)(gart / RDNA3_GPU_PAGE_SIZE);
    g->scratch_pa = 0; /* selected in rdna3_gmc_init() after reservations are known */
    return RDNA3_OK;
}

static int disable_hub(rdna3_core_t* c, const rdna3_hub_t* h)
{
    io_t io = { c, h, 0 };
    uint32_t cd = stride(h, HR_VM_CONTEXT0_CNTL, HR_VM_CONTEXT1_CNTL);
    for (uint32_t n = 0; n < NUM_CONTEXTS; n++) wr(&io, HR_VM_CONTEXT0_CNTL, n * cd, 0);

    uint32_t v = rd(&io, HR_MC_VM_MX_L1_TLB_CNTL, 0);
    SET(v, MC_VM_MX_L1_TLB_CNTL, ENABLE_L1_TLB, 0);
    SET(v, MC_VM_MX_L1_TLB_CNTL, ENABLE_ADVANCED_DRIVER_MODEL, 0);
    wr(&io, HR_MC_VM_MX_L1_TLB_CNTL, 0, v);
    v = rd(&io, HR_VM_L2_CNTL, 0);
    SET(v, VM_L2_CNTL, ENABLE_L2_CACHE, 0);
    wr(&io, HR_VM_L2_CNTL, 0, v);
    wr(&io, HR_VM_L2_CNTL3, 0, 0);

    /* Read back: a dead device would silently drop all of the above. */
    v = rd(&io, HR_VM_CONTEXT0_CNTL, 0);
    if (!io.rc && v == 0xFFFFFFFFu) io.rc = RDNA3_E_NODEV;
    if (!io.rc && v != 0) io.rc = RDNA3_E_IO;
    return io.rc;
}

static void free_memory(rdna3_core_t* c, rdna3_gmc_t* g)
{
    for (unsigned n = 0; n < RDNA3_VMID_COUNT; n++) rdna3_vm_pt_fini(c, &g->vm[n]);
    rdna3_table_free(c, &g->gart);
    rdna3_table_free(c, &g->dummy);
    rdna3_vram_fini(&g->vram);
}

int rdna3_gmc_probe_aperture(rdna3_core_t* c)
{
    const RDNA3IPEntry* mm;
    const rdna3_regdef_t* mr;
    /* A full GMC embeds all VM page-table metadata and cannot fit on
     * the kernel stack. This probe only needs the MMHUB registers. */
    rdna3_hub_t hub;
    int rc;

    if (!c) return RDNA3_E_INVAL;
    c->vram_aperture_valid = 0;
    if (!c->ip_valid) return RDNA3_E_NOENT;
    if ((rc = rdna3_ip_find(c, RDNA3_HWID_MMHUB, 0, &mm))) return rc;

    switch (ip_version(mm)) {
        case 0x030000: mr = rdna3_regs_mmhub_3_0_0; break;
        case 0x030002: mr = rdna3_regs_mmhub_3_0_2; break;
        default: return RDNA3_E_UNSUPP;
    }

    memset(&hub, 0, sizeof(hub));
    if ((rc = setup_hub(c, &hub, mm, mr))) return rc;

    io_t io = { c, &hub, 0 };
    uint32_t base = rd(&io, HR_MC_VM_FB_LOCATION_BASE, 0);
    if (io.rc) return io.rc;
    if (base == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    base &= FM(MC_VM_FB_LOCATION_BASE, FB_BASE);

    uint64_t vram = (uint64_t)c->ip_info.vramSizeMB << 20;
    uint64_t visible = (c->vram_bar != 0xFF && c->vram_bar_size) ? c->vram_bar_size : c->info.barSize[0];
    if (!vram) return RDNA3_E_DATA;
    if (visible > vram) visible = vram;
    if (!visible) return RDNA3_E_NOENT;

    c->vram_fb_start = (uint64_t)base << 24;
    c->vram_visible = visible;
    c->vram_aperture_valid = 1;
    return RDNA3_OK;
}

int rdna3_gmc_init(rdna3_core_t* c, rdna3_gmc_t* g, const rdna3_gmc_config_t* cfg)
{
    int rc;
    if (!c || !g || g->ready || g->gart.opaque) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    if (!c->ip_valid) return RDNA3_E_NOENT;
    memset(g, 0, sizeof(*g));

    if ((rc = identify(c, g)) || (rc = layout(c, g, cfg))) return rc;
    if ((rc = rdna3_table_alloc(c, RDNA3_GPU_PAGE_SIZE, &g->dummy)) ||
        (rc = rdna3_table_alloc(c, ((uint64_t)g->gart_pages * 8 + 4095) & ~4095ull, &g->gart))) {
        free_memory(c, g);
        return rc;
    }

    /* Physical VRAM allocator: offsets within VRAM (MC = fbOffset + offset). */
    if ((rc = rdna3_vram_init(&g->vram, g->info.vramSize, g->info.visibleVramSize))) {
        free_memory(c, g);
        return rc;
    }
    /* Single source of truth for VRAM reserved regions. */
    rdna3_vram_layout_init(&g->layout, g->info.vramSize, g->info.visibleVramSize,
                           g->info.fbOffset, g->info.gartStart, g->info.gartEnd);
    /* Record GART/system-reserved aperture (GPU VA space). */
    if (g->info.gartEnd >= g->info.gartStart) {
        rc = rdna3_vram_layout_add(&g->layout, g->info.gartStart,
                                   g->info.gartEnd - g->info.gartStart + 1,
                                   RDNA3_VRAM_REGION_GART, 0);
        if (rc) { free_memory(c, g); return rc; }
    }
    /* Reserve the first 1 MiB (VBIOS/firmware handoff guard, matches PSP staging). */
    if (g->info.vramSize >= (1ull << 20)) {
        rc = rdna3_vram_layout_add(&g->layout, 0, 1ull << 20, RDNA3_VRAM_REGION_FIRMWARE, 0);
        if (rc) { free_memory(c, g); return rc; }
        rc = rdna3_vram_reserve(&g->vram, 0, 1ull << 20);
        if (rc) { free_memory(c, g); return rc; }
    }
    /* Reserve active scanout/framebuffer surfaces reported by DCN probe. */
    for (uint8_t i = 0; i < c->vram_reserved_count && i < 4; i++) {
        uint64_t ro = c->vram_reserved[i].offset;
        uint64_t rs = c->vram_reserved[i].size;
        uint64_t rstart, rend;
        if (!rs) continue;
        /* Round to page bounds to keep allocator invariant. */
        rstart = ro & ~(RDNA3_VRAM_PAGE - 1);
        rend = (ro + rs + RDNA3_VRAM_PAGE - 1) & ~(RDNA3_VRAM_PAGE - 1);
        if (rend <= rstart || rend > g->info.vramSize) continue;
        rc = rdna3_vram_layout_add(&g->layout, rstart, rend - rstart, RDNA3_VRAM_REGION_SCANOUT, i);
        if (rc && rc != RDNA3_E_NOSPC) { free_memory(c, g); return rc; }
        rc = rdna3_vram_reserve(&g->vram, rstart, rend - rstart);
        if (rc && rc != RDNA3_E_NOSPC) { free_memory(c, g); return rc; }
        if (rc == RDNA3_E_NOSPC) {
            /* Overlap with an existing reserved range is tolerated. */
            rc = RDNA3_OK;
        }
    }
    if (cfg) {
        g->bar0_cpu = cfg->bar0_cpu;
        g->bar0_cpu_size = cfg->bar0_cpu_size;
        for (uint32_t i = 0; i < cfg->reserved_count && cfg->reserved; i++) {
            uint64_t ro = cfg->reserved[i].offset;
            uint64_t rs = cfg->reserved[i].size;
            if (!rs || (ro | rs) & (RDNA3_VRAM_PAGE - 1)) continue;
            if (ro >= g->info.vramSize || rs > g->info.vramSize - ro) continue;
            rc = rdna3_vram_layout_add(&g->layout, ro, rs, RDNA3_VRAM_REGION_USER_RESERVED, (uint8_t)i);
            if (rc && rc != RDNA3_E_NOSPC) { free_memory(c, g); return rc; }
            rc = rdna3_vram_reserve(&g->vram, ro, rs);
            if (rc && rc != RDNA3_E_NOSPC) { free_memory(c, g); return rc; }
            rc = RDNA3_OK;
        }
    }

    /* Select and reserve the scratch/default page used by the system aperture.
     * Default is NOT a hardcoded "64MB below end of VRAM": pick a safe page via the
     * allocator so it cannot overlap firmware/scanout/user reserved ranges. */
    {
        uint64_t scratch_off = 0;
        if (cfg && cfg->scratch_vram_offset) {
            scratch_off = cfg->scratch_vram_offset;
            if ((scratch_off & (RDNA3_GPU_PAGE_SIZE - 1)) ||
                scratch_off >= g->info.vramSize ||
                RDNA3_GPU_PAGE_SIZE > g->info.vramSize - scratch_off) {
                free_memory(c, g);
                return RDNA3_E_INVAL;
            }
            rc = rdna3_vram_layout_check(&g->layout, scratch_off, RDNA3_GPU_PAGE_SIZE, NULL);
            if (rc) { free_memory(c, g); return rc; }
            rc = rdna3_vram_layout_add(&g->layout, scratch_off, RDNA3_GPU_PAGE_SIZE,
                                       RDNA3_VRAM_REGION_SCRATCH, 0);
            if (rc) { free_memory(c, g); return rc; }
            rc = rdna3_vram_reserve(&g->vram, scratch_off, RDNA3_GPU_PAGE_SIZE);
            if (rc) { free_memory(c, g); return rc; }
        } else {
            /* Allocate a page from allocator (safe by construction). */
            rc = rdna3_vram_alloc(&g->vram, RDNA3_GPU_PAGE_SIZE, RDNA3_GPU_PAGE_SIZE, &scratch_off);
            if (rc) { free_memory(c, g); return rc; }
            /* Pin it so it is never handed out as a normal allocation. */
            rc = rdna3_vram_reserve(&g->vram, scratch_off, RDNA3_GPU_PAGE_SIZE);
            if (rc) { free_memory(c, g); return rc; }
            rc = rdna3_vram_layout_add(&g->layout, scratch_off, RDNA3_GPU_PAGE_SIZE,
                                       RDNA3_VRAM_REGION_SCRATCH, 0);
            if (rc) { free_memory(c, g); return rc; }
        }
        g->scratch_pa = g->info.fbOffset + scratch_off;
    }

    for (unsigned h = 0; h < RDNA3_NUM_HUBS && !rc; h++) {
        io_t io = { c, &g->hub[h], 0 };
        program_apertures(&io, g);
        program_caches(&io, g->l2_cntl3_default[h]);
        const uint32_t cntl = program_contexts(&io);
        if (h == RDNA3_HUB_GFX) g->vm_context_cntl = cntl;
        rc = io.rc;
    }
    if (!rc) {
        g->ready = 1;
        c->vram_layout = &g->layout;
        rc = rdna3_gmc_flush_tlb(c, g, 0);
    }
    if (rc) {
        g->ready = 1;                       /* let fini() disable what was programmed */
        (void)rdna3_gmc_fini(c, g);
    }
    return rc;
}

int rdna3_gmc_fini(rdna3_core_t* c, rdna3_gmc_t* g)
{
    if (!c || !g) return RDNA3_E_INVAL;
    if (!g->ready) return RDNA3_OK;
    int a = disable_hub(c, &g->hub[RDNA3_HUB_GFX]);
    int b = disable_hub(c, &g->hub[RDNA3_HUB_MM]);
    g->ready = 0;
    if (c->vram_layout == &g->layout) c->vram_layout = NULL;
    if (a || b) return a ? a : b;       /* keep the memory, see the header */
    free_memory(c, g);
    return RDNA3_OK;
}

/* ---------- GART ---------- */

static int gart_busy(const rdna3_gmc_t* g, uint32_t p) { return (g->gart_used[p / 32] >> (p % 32)) & 1u; }

static int map_pages(rdna3_core_t* c, rdna3_gmc_t* g, const uint64_t* pages,
                     uint64_t base, uint32_t npages, uint64_t* gpu_addr)
{
    if (!c || !g || !g->ready || !g->gart.cpu || !npages || !gpu_addr) return RDNA3_E_INVAL;
    if (npages > g->gart_pages) return RDNA3_E_NOSPC;
    if (!pages && base > UINT64_MAX - (uint64_t)(npages - 1) * RDNA3_GPU_PAGE_SIZE)
        return RDNA3_E_INVAL;
    for (uint32_t i = 0; i < npages; i++)
        if ((pages ? pages[i] : base + (uint64_t)i * RDNA3_GPU_PAGE_SIZE) & ~RDNA3_PTE_ADDR_MASK)
            return RDNA3_E_INVAL;

    uint32_t run = 0, first = 0;            /* first fit */
    for (uint32_t p = 0; p < g->gart_pages && run < npages; p++) {
        if (gart_busy(g, p)) { run = 0; continue; }
        if (!run++) first = p;
    }
    if (run < npages) return RDNA3_E_NOSPC;

    const uint64_t bits = RDNA3_PTE_VALID | RDNA3_PTE_SYSTEM | RDNA3_PTE_SNOOPED |
                          RDNA3_PTE_EXECUTABLE | RDNA3_PTE_READABLE | RDNA3_PTE_WRITEABLE |
                          RDNA3_PTE_MTYPE(RDNA3_MTYPE_UC);
    for (uint32_t i = 0; i < npages; i++) {
        uint32_t p = first + i;
        g->gart.cpu[p] = (pages ? pages[i] : base + (uint64_t)i * RDNA3_GPU_PAGE_SIZE) | bits;
        g->gart_used[p / 32] |= 1u << (p % 32);
    }
    /* Publish GART PTE writes before TLB invalidation. */
    rdna3_dma_mb();
    int rc = rdna3_gmc_flush_tlb(c, g, 0);
    if (rc) { (void)rdna3_gart_unmap(c, g, g->info.gartStart + first * RDNA3_GPU_PAGE_SIZE, npages); return rc; }
    *gpu_addr = g->info.gartStart + first * RDNA3_GPU_PAGE_SIZE;
    return RDNA3_OK;
}

int rdna3_gart_map(rdna3_core_t* c, rdna3_gmc_t* g, const uint64_t* pages,
                   uint32_t npages, uint64_t* gpu_addr)
{
    return pages ? map_pages(c, g, pages, 0, npages, gpu_addr) : RDNA3_E_INVAL;
}

int rdna3_gart_map_contiguous(rdna3_core_t* c, rdna3_gmc_t* g, uint64_t iova,
                              uint32_t npages, uint64_t* gpu_addr)
{
    return map_pages(c, g, NULL, iova, npages, gpu_addr);
}

int rdna3_gart_unmap(rdna3_core_t* c, rdna3_gmc_t* g, uint64_t gpu_addr, uint32_t npages)
{
    if (!c || !g || !g->ready || !npages || gpu_addr < g->info.gartStart ||
        (gpu_addr & (RDNA3_GPU_PAGE_SIZE - 1)))
        return RDNA3_E_INVAL;
    uint64_t first = (gpu_addr - g->info.gartStart) / RDNA3_GPU_PAGE_SIZE;
    if (first + npages < first) return RDNA3_E_INVAL;
    if (first >= g->gart_pages || npages > g->gart_pages - first) return RDNA3_E_INVAL;
    for (uint32_t i = 0; i < npages; i++)
        if (!gart_busy(g, (uint32_t)first + i)) return RDNA3_E_NOENT;
    for (uint32_t i = 0; i < npages; i++) {
        uint32_t p = (uint32_t)first + i;
        g->gart.cpu[p] = 0;
    }
    /* Publish cleared GART PTEs before TLB invalidation. */
    rdna3_dma_mb();
    int rc = rdna3_gmc_flush_tlb(c, g, 0);
    if (rc) {
        /* PTEs are already cleared but TLB may retain stale entries.
         * Keep bitmap marked used so the range is never reused. */
        return rc;
    }
    for (uint32_t i = 0; i < npages; i++) {
        uint32_t p = (uint32_t)first + i;
        g->gart_used[p / 32] &= ~(1u << (p % 32));
    }
    return RDNA3_OK;
}

int rdna3_gart_validate_range(const rdna3_gmc_t* g, uint64_t gpu_addr, uint64_t size)
{
    if (!g || !g->ready || !size || gpu_addr > UINT64_MAX - size) return RDNA3_E_INVAL;
    uint64_t end = gpu_addr + size;
    if (gpu_addr < g->info.gartStart || end - 1u > g->info.gartEnd) return RDNA3_E_INVAL;
    uint64_t first = (gpu_addr - g->info.gartStart) / RDNA3_GPU_PAGE_SIZE;
    uint64_t last = (end - 1u - g->info.gartStart) / RDNA3_GPU_PAGE_SIZE;
    if (last >= g->gart_pages) return RDNA3_E_INVAL;
    /* A failed TLB flush keeps the range reserved after clearing its PTEs. */
    if (!g->gart.cpu) return RDNA3_E_NOTREADY;
    for (uint64_t p = first; p <= last; p++)
        if (!gart_busy(g, (uint32_t)p) || !(g->gart.cpu[p] & RDNA3_PTE_VALID))
            return RDNA3_E_NOENT;
    return RDNA3_OK;
}

/* ---------- VMIDs ---------- */

static rdna3_vm_t* vm_of(rdna3_gmc_t* g, uint32_t vmid)
{
    if (!g || !g->ready || vmid < RDNA3_VMID_FIRST || vmid >= RDNA3_VMID_FIRST + RDNA3_VMID_COUNT)
        return 0;
    rdna3_vm_t* vm = &g->vm[vmid - RDNA3_VMID_FIRST];
    return vm->used ? vm : 0;
}

static int write_root(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid, uint64_t root)
{
    for (unsigned h = 0; h < RDNA3_NUM_HUBS; h++) {
        io_t io = { c, &g->hub[h], 0 };
        set_root(&io, vmid, root);
        if (io.rc) return io.rc;
    }
    return rdna3_gmc_flush_tlb(c, g, vmid);
}

int rdna3_vm_create(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t* vmid)
{
    if (!c || !g || !g->ready || !vmid) return RDNA3_E_INVAL;
    unsigned n = 0;
    while (n < RDNA3_VMID_COUNT && g->vm[n].used) n++;
    if (n == RDNA3_VMID_COUNT) return RDNA3_E_NOSPC;
    if (g->vm[n].reserved) return RDNA3_E_BUSY;

    /* Preserve generation across slot reuse for stale-handle detection. */
    g->vm[n].generation = g->vm_generation[n];
    int rc = rdna3_vm_pt_init(c, &g->vm[n]);
    if (rc) return rc;
    uint32_t id = RDNA3_VMID_FIRST + n;
    rc = write_root(c, g, id, g->vm[n].tables[0].iova |
                    RDNA3_PTE_VALID | RDNA3_PTE_SYSTEM | RDNA3_PTE_SNOOPED);
    if (rc) {
        /* Only reuse the memory if the hubs certainly let go of it. */
        if (!write_root(c, g, id, 0)) {
            rdna3_vm_pt_fini(c, &g->vm[n]);
            g->vm_generation[n] = g->vm[n].generation;
        }
        return rc;
    }
    g->vm_generation[n] = g->vm[n].generation;
    *vmid = id;
    return RDNA3_OK;
}

int rdna3_vm_destroy(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid)
{
    rdna3_vm_t* vm = vm_of(g, vmid);
    if (!c || !vm) return RDNA3_E_INVAL;
    /* Flush before tearing down mappings so in-flight walkers see either old valid
     * entries or cleared entries, never freed tables. */
    (void)rdna3_gmc_flush_tlb(c, g, vmid);
    int rc = write_root(c, g, vmid, 0);
    if (rc) return rc;                  /* VMID stays reserved, tables stay allocated */
    unsigned n = (unsigned)(vmid - RDNA3_VMID_FIRST);
    rdna3_vm_pt_fini(c, vm);
    g->vm_generation[n] = g->vm[n].generation;
    return RDNA3_OK;
}

int rdna3_gmc_vm_resize(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid,
                        uint64_t va, uint64_t size, uint64_t new_va_limit)
{
    rdna3_vm_t* vm = vm_of(g, vmid);
    if (!c || !vm) return RDNA3_E_INVAL;
    if (new_va_limit > RDNA3_VA_LIMIT) return RDNA3_E_INVAL;
    if (new_va_limit && new_va_limit < RDNA3_VA_MIN) return RDNA3_E_INVAL;
    if (new_va_limit) vm->va_limit = new_va_limit;
    if (size) {
        int rc = rdna3_vm_pt_ensure(c, vm, va, size);
        if (rc) return rc;
    }
    return RDNA3_OK;
}

int rdna3_gmc_vm_query(const rdna3_gmc_t* g, uint32_t vmid, uint32_t* generation,
                       uint64_t* va_limit, uint64_t* mapped_pages, uint16_t* ntables)
{
    if (!g) return RDNA3_E_INVAL;
    if (vmid < RDNA3_VMID_FIRST || vmid >= RDNA3_VMID_FIRST + RDNA3_VMID_COUNT)
        return RDNA3_E_INVAL;
    const rdna3_vm_t* vm = &g->vm[vmid - RDNA3_VMID_FIRST];
    if (generation) *generation = vm->generation;
    if (va_limit) *va_limit = vm->va_limit;
    if (mapped_pages) *mapped_pages = vm->mapped_pages;
    if (ntables) *ntables = vm->ntables;
    return vm->used ? RDNA3_OK : RDNA3_E_NOENT;
}

void rdna3_gmc_set_fault_hook(rdna3_gmc_t* g, rdna3_vm_fault_cb cb, void* ctx)
{
    if (!g) return;
    g->fault_cb = cb;
    g->fault_cb_ctx = ctx;
}

void rdna3_gmc_report_fault(rdna3_gmc_t* g, const rdna3_vm_fault_t* fault)
{
    if (!g || !g->fault_cb || !fault) return;
    g->fault_cb(g->fault_cb_ctx, fault);
}

int rdna3_vm_map(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid, uint64_t va, uint64_t addr,
                 uint64_t size, uint32_t flags)
{
    rdna3_vm_t* vm = vm_of(g, vmid);
    if (!c || !vm) return RDNA3_E_INVAL;
    if (!(flags & RDNA3_VM_SYSTEM)) {
        if (addr >= g->info.vramSize || size > g->info.vramSize - addr) return RDNA3_E_INVAL;
        addr += g->info.fbOffset;
    }
    int rc = rdna3_vm_pt_map(c, vm, va, addr, size, flags);
    if (rc) return rc;
    /* Range invalidate: only the affected VA range needs to be flushed. */
    if ((rc = rdna3_gmc_flush_tlb_range(c, g, vmid, va, size))) {
        /* Mapping was written but TLB may be stale; roll back PTEs and try to flush. */
        (void)rdna3_vm_pt_unmap(vm, va, size);
        (void)rdna3_gmc_flush_tlb_range(c, g, vmid, va, size);
    }
    return rc;
}

int rdna3_vm_unmap(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid, uint64_t va, uint64_t size)
{
    rdna3_vm_t* vm = vm_of(g, vmid);
    if (!c || !vm) return RDNA3_E_INVAL;
    int rc = rdna3_vm_pt_unmap(vm, va, size);
    if (rc) return rc;
    rc = rdna3_gmc_flush_tlb_range(c, g, vmid, va, size);
    if (rc) {
        /* PTEs are already cleared but TLB may retain stale entries.
         * Report fault-risk state; caller must not reuse backing memory. */
        rdna3_vm_fault_t f;
        memset(&f, 0, sizeof(f));
        f.vmid = vmid;
        f.generation = vm->generation;
        f.va = va;
        f.size = size;
        f.status = rc;
        rdna3_gmc_report_fault(g, &f);
    }
    return rc;
}

int rdna3_gmc_vm_map_vram_visible(rdna3_core_t* c, rdna3_gmc_t* g, uint32_t vmid, uint64_t va,
                                  uint64_t vram_offset, uint64_t size, uint32_t flags)
{
    if (!g) return RDNA3_E_INVAL;
    if (!rdna3_gmc_vram_cpu_visible(g, vram_offset, size)) return RDNA3_E_INVAL;
    return rdna3_vm_map(c, g, vmid, va, vram_offset, size, flags & ~RDNA3_VM_SYSTEM);
}

int rdna3_gmc_vram_cpu_visible(const rdna3_gmc_t* g, uint64_t offset, uint64_t size)
{
    return g && size && offset < g->info.visibleVramSize && size <= g->info.visibleVramSize - offset;
}


static int vram_blocks_conflict(const rdna3_vram_t* v, uint64_t offset, uint64_t size)
{
    uint64_t end;
    if (!v || !v->ready || !size || offset > UINT64_MAX - size) return 1;
    end = offset + size;
    for (uint32_t i = 0; i < v->nblocks; i++) {
        const rdna3_vram_block_t* b = &v->block[i];
        uint64_t b_end;
        if (!b->used || !b->size) continue;
        b_end = b->offset + b->size;
        if (offset < b_end && b->offset < end) return 1;
    }
    return 0;
}

int rdna3_gmc_vram_check_range(const rdna3_gmc_t* g, uint64_t offset, uint64_t size,
                               rdna3_vram_region_t* conflict)
{
    int rc;
    if (conflict) memset(conflict, 0, sizeof(*conflict));
    if (!g || !g->ready) return RDNA3_E_INVAL;
    rc = rdna3_vram_layout_check(&g->layout, offset, size, conflict);
    if (rc) return rc;
    if (vram_blocks_conflict(&g->vram, offset, size)) {
        if (conflict) {
            conflict->offset = offset;
            conflict->size = size;
            conflict->kind = (uint8_t)RDNA3_VRAM_REGION_USER_RESERVED;
            conflict->id = 0;
        }
        return RDNA3_E_NOSPC;
    }
    return RDNA3_OK;
}

int rdna3_gmc_vram_check_visible(const rdna3_gmc_t* g, uint64_t offset, uint64_t size,
                                 rdna3_vram_region_t* conflict)
{
    int rc;
    if (conflict) memset(conflict, 0, sizeof(*conflict));
    if (!g || !g->ready) return RDNA3_E_INVAL;
    rc = rdna3_vram_layout_check_visible(&g->layout, offset, size, conflict);
    if (rc) return rc;
    if (vram_blocks_conflict(&g->vram, offset, size)) {
        if (conflict) {
            conflict->offset = offset;
            conflict->size = size;
            conflict->kind = (uint8_t)RDNA3_VRAM_REGION_USER_RESERVED;
            conflict->id = 0;
        }
        return RDNA3_E_NOSPC;
    }
    return RDNA3_OK;
}

int rdna3_gmc_vram_reserve(rdna3_gmc_t* g, uint64_t offset, uint64_t size,
                           rdna3_vram_region_kind_t kind, uint8_t id)
{
    int rc;
    if (!g || !g->ready) return RDNA3_E_INVAL;
    /* Record in layout first (source of truth). */
    rc = rdna3_vram_layout_add(&g->layout, offset, size, kind, id);
    if (rc) return rc;
    rc = rdna3_vram_reserve(&g->vram, offset, size);
    if (rc == RDNA3_E_NOSPC) {
        /* If allocator already has it reserved (idempotent), keep layout. */
        /* Layout already accepted covered ranges; treat as ok. */
        return RDNA3_OK;
    }
    return rc;
}

int rdna3_gmc_vram_alloc(rdna3_gmc_t* g, uint64_t size, uint64_t align, uint64_t* offset)
{
    uint64_t off = 0;
    int rc;
    if (!g || !g->ready || !offset) return RDNA3_E_INVAL;
    rc = rdna3_vram_alloc(&g->vram, size, align, &off);
    if (rc) return rc;
    /* Safety: allocated range must not conflict with named reserved layout regions. */
    rc = rdna3_vram_layout_check(&g->layout, off, (size + RDNA3_VRAM_PAGE - 1) & ~(RDNA3_VRAM_PAGE - 1), NULL);
    if (rc) {
        (void)rdna3_vram_free(&g->vram, off, size);
        return rc;
    }
    *offset = off;
    return RDNA3_OK;
}

int rdna3_gmc_vram_alloc_visible(rdna3_gmc_t* g, uint64_t size, uint64_t align, uint64_t* offset)
{
    return rdna3_gmc_vram_alloc_ex(g, size, align, RDNA3_VRAM_DOMAIN_VISIBLE, RDNA3_VRAM_POLICY_BEST_FIT, offset);
}

int rdna3_gmc_vram_alloc_ex(rdna3_gmc_t* g, uint64_t size, uint64_t align,
                            rdna3_vram_domain_t domain, rdna3_vram_policy_t policy,
                            uint64_t* offset)
{
    uint64_t off = 0;
    uint64_t asize;
    int rc;
    if (!g || !g->ready || !offset) return RDNA3_E_INVAL;
    asize = (size + RDNA3_VRAM_PAGE - 1) & ~(RDNA3_VRAM_PAGE - 1);
    if (!asize) return RDNA3_E_INVAL;
    rc = rdna3_vram_alloc_ex(&g->vram, size, align, domain, policy, &off);
    if (rc) return rc;
    if (domain == RDNA3_VRAM_DOMAIN_VISIBLE)
        rc = rdna3_vram_layout_check_visible(&g->layout, off, asize, NULL);
    else
        rc = rdna3_vram_layout_check(&g->layout, off, asize, NULL);
    if (rc) {
        (void)rdna3_vram_free(&g->vram, off, size);
        return rc;
    }
    *offset = off;
    return RDNA3_OK;
}

int rdna3_gmc_vram_free(rdna3_gmc_t* g, uint64_t offset, uint64_t size)
{
    if (!g || !g->ready) return RDNA3_E_INVAL;
    return rdna3_vram_free(&g->vram, offset, size);
}

uint32_t rdna3_gmc_vram_defragment(rdna3_gmc_t* g)
{
    if (!g || !g->ready) return 0;
    return rdna3_vram_defragment(&g->vram);
}

int rdna3_gmc_vram_get_stats(const rdna3_gmc_t* g, rdna3_vram_stats_t* out)
{
    if (!g || !out) return RDNA3_E_INVAL;
    if (!g->ready) return RDNA3_E_INVAL;
    rdna3_vram_get_stats(&g->vram, out);
    return RDNA3_OK;
}

void* rdna3_gmc_vram_cpu_ptr(const rdna3_gmc_t* g, uint64_t offset, uint64_t size)
{
    if (!g || !g->ready || !g->bar0_cpu || !size) return 0;
    if (!rdna3_gmc_vram_cpu_visible(g, offset, size)) return 0;
    if (offset > g->bar0_cpu_size || size > g->bar0_cpu_size - offset) return 0;
    return (uint8_t*)g->bar0_cpu + offset;
}




