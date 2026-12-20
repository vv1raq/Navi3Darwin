#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <malloc.h>
#endif
#include "rdna3_gmc.h"

#ifdef _WIN32
static void* taligned_alloc(size_t align, size_t size) { return _aligned_malloc(size, align); }
static void taligned_free(void* p) { _aligned_free(p); }
#else
static void* taligned_alloc(size_t align, size_t size) { return aligned_alloc(align, size); }
static void taligned_free(void* p) { free(p); }
#endif

#define MMIO_DW (512 * 1024 / 4)
static uint32_t regs[MMIO_DW];
static int live, ack_dead, gone, writes;
static rdna3_core_t core;
static rdna3_gmc_t gmc;

/* dword addresses of the mock hubs */
static uint32_t at(unsigned hub, int r)
{
    return gmc.hub[hub].base[gmc.hub[hub].regs[r].idx] + gmc.hub[hub].regs[r].off;
}

static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v)
{
    (void)c; (void)b;
    uint32_t d = o / 4;
    *v = gone ? 0xFFFFFFFFu : regs[d];
    if (gmc.hub[0].regs) {
        for (unsigned h = 0; h < 2; h++) {
            if (d == at(h, HR_VM_INVALIDATE_ENG0_SEM) + 17) *v = 1;
            if (d == at(h, HR_VM_INVALIDATE_ENG0_ACK) + 17)
                *v = ack_dead ? 0 : regs[at(h, HR_VM_INVALIDATE_ENG0_REQ) + 17] & 0xFFFF;
        }
    }
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) { (void)c; (void)b; writes++; if (!gone) regs[o / 4] = v; return 0; }
static int da(void* c, uint64_t size, void** op, uint64_t* iova)
{
    (void)c;
    void* p = taligned_alloc(4096, size);
    assert(p);
    *op = p; *iova = (uint64_t)(uintptr_t)p & RDNA3_PTE_ADDR_MASK;
    live++;
    return 0;
}
static void df(void* c, void* op) { (void)c; taligned_free(op); live--; }
static void* dc(void* c, void* op) { (void)c; return op; }

static void add_ip(uint16_t id, uint8_t maj, uint8_t rev, uint32_t b0, uint32_t b1)
{
    RDNA3IPEntry* e = &core.ip[core.ip_info.numIPs++];
    e->hwID = id; e->major = maj; e->revision = rev; e->numBase = 2; e->base[0] = b0; e->base[1] = b1;
}

static void setup(uint8_t gc_rev, uint8_t mm_rev)
{
    memset(&core, 0, sizeof(core)); memset(&gmc, 0, sizeof(gmc)); memset(regs, 0, sizeof(regs));
    gone = ack_dead = writes = 0;
    core.hal.mmio_read32 = mr; core.hal.mmio_write32 = mw;
    core.hal.dma_alloc = da; core.hal.dma_free = df; core.hal.dma_cpu = dc;
    core.mmio_bar = 5; core.mmio_size = sizeof(regs);
    core.info.barSize[0] = 256ull << 20;
    core.ip_valid = 1; core.ip_info.vramSizeMB = 16384;
    add_ip(RDNA3_HWID_GC, 11, gc_rev, 0x1260, 0xA000);
    add_ip(RDNA3_HWID_MMHUB, 3, mm_rev, 0x1A000, 0x1A000);
    /* what the firmware left: VRAM at 0x8000000000 */
    const rdna3_regdef_t* m = mm_rev == 2 ? rdna3_regs_mmhub_3_0_2 : rdna3_regs_mmhub_3_0_0;
    const rdna3_regdef_t* gr = (gc_rev == 3) ? rdna3_regs_gc_11_0_3 : rdna3_regs_gc_11_0_0;
    regs[0x1260 + gr[HR_MC_VM_FB_LOCATION_BASE].off] = 0x8000;
    regs[0x1A000 + m[HR_MC_VM_FB_LOCATION_BASE].off] = 0x8000;
    regs[0x1A000 + m[HR_MC_VM_FB_LOCATION_TOP].off] = 0x83FF;
}

static void run(uint8_t gc_rev, uint8_t mm_rev)
{
    setup(gc_rev, mm_rev);
    assert(rdna3_gmc_init(&core, &gmc, 0) == RDNA3_OK);
    const RDNA3GMCInfo* i = &gmc.info;
    assert(i->fbStart == 0x8000000000ull && i->fbEnd == 0x8000000000ull + (16ull << 30) - 1);
    assert(i->gartStart == 0x7FFFE0000000ull && i->gartEnd == 0x7FFFFFFFFFFFull);
    assert(i->visibleVramSize == 256ull << 20 && !(i->flags & kRDNA3GMCFlagLargeBAR));
    assert(rdna3_gmc_vram_cpu_visible(&gmc, 0, 4096));
    assert(!rdna3_gmc_vram_cpu_visible(&gmc, 256ull << 20, 1));

    for (unsigned h = 0; h < 2; h++) {
        assert(regs[at(h, HR_MC_VM_SYSTEM_APERTURE_LOW_ADDR)] == 0x8000000000ull >> 18);
        assert(regs[at(h, HR_MC_VM_SYSTEM_APERTURE_HIGH_ADDR)] == (uint32_t)(i->fbEnd >> 18));
        assert(regs[at(h, HR_MC_VM_AGP_BOT)] > regs[at(h, HR_MC_VM_AGP_TOP)]);
        assert(regs[at(h, HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32)] == (uint32_t)(i->gartStart >> 12));
        assert(regs[at(h, HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32)] == ((uint32_t)gmc.gart.iova | 7));
        assert((regs[at(h, HR_VM_CONTEXT0_CNTL)] & 7) == 1);         /* enabled, depth 0 */
        assert((regs[at(h, HR_VM_CONTEXT1_CNTL)] & 7) == 7);         /* enabled, depth 3 */
    }

    /* GART */
    uint64_t pages[2] = { 0x1000000, 0x5000000 }, a, b;
    assert(rdna3_gart_map(&core, &gmc, pages, 2, &a) == RDNA3_OK && a == i->gartStart);
    assert((gmc.gart.cpu[1] & RDNA3_PTE_ADDR_MASK) == 0x5000000);
    assert(rdna3_gart_validate_range(&gmc, a, 8192) == RDNA3_OK);
    assert(rdna3_gart_validate_range(&gmc, a + 4090, 20) == RDNA3_OK);
    assert(rdna3_gart_validate_range(&gmc, a + 0x4000, 4096) == RDNA3_E_NOENT);
    assert(rdna3_gart_map(&core, &gmc, pages, 2, &b) == RDNA3_OK && b == a + 0x2000);
    assert(rdna3_gart_unmap(&core, &gmc, a, 2) == RDNA3_OK && gmc.gart.cpu[0] == 0);
    assert(rdna3_gart_validate_range(&gmc, a, 4096) == RDNA3_E_NOENT);
    assert(rdna3_gart_unmap(&core, &gmc, a, 2) == RDNA3_E_NOENT);
    assert(rdna3_gart_map(&core, &gmc, pages, 2, &a) == RDNA3_OK && a == i->gartStart);

    /* VMIDs */
    uint32_t id[RDNA3_VMID_COUNT], extra;
    for (unsigned n = 0; n < RDNA3_VMID_COUNT; n++)
        assert(rdna3_vm_create(&core, &gmc, &id[n]) == RDNA3_OK && id[n] == n + 1);
    assert(rdna3_vm_create(&core, &gmc, &extra) == RDNA3_E_NOSPC);
    for (unsigned h = 0; h < 2; h++)
        assert(regs[at(h, HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32) + 2 * 7] ==
               ((uint32_t)gmc.vm[6].tables[0].iova | 7));

    uint64_t pte;
    assert(rdna3_vm_map(&core, &gmc, 1, 0x10000, 0x200000, 0x1000, RDNA3_VM_READ) == RDNA3_OK);
    assert(rdna3_vm_pt_lookup(&gmc.vm[0], 0x10000, &pte) == RDNA3_OK && !(pte & RDNA3_PTE_SYSTEM));
    assert(rdna3_vm_map(&core, &gmc, 1, 0x20000, i->vramSize, 0x1000, RDNA3_VM_READ) == RDNA3_E_INVAL);
    assert(rdna3_vm_unmap(&core, &gmc, 1, 0x10000, 0x1000) == RDNA3_OK);

    /* A hub that never acknowledges. */
    ack_dead = 1;
    assert(rdna3_vm_map(&core, &gmc, 1, 0x10000, 0, 0x1000, RDNA3_VM_READ) == RDNA3_E_TIMEDOUT);
    assert(rdna3_vm_pt_lookup(&gmc.vm[0], 0x10000, &pte) == RDNA3_E_NOENT);
    assert(rdna3_vm_destroy(&core, &gmc, 2) == RDNA3_E_TIMEDOUT && gmc.vm[1].used);
    ack_dead = 0;
    assert(rdna3_vm_destroy(&core, &gmc, 2) == RDNA3_OK);
    assert(rdna3_vm_destroy(&core, &gmc, 2) == RDNA3_E_INVAL);
    assert(rdna3_vm_destroy(&core, &gmc, 0) == RDNA3_E_INVAL);

    assert(rdna3_gmc_fini(&core, &gmc) == RDNA3_OK && live == 0);
    for (unsigned h = 0; h < 2; h++) assert(regs[at(h, HR_VM_CONTEXT0_CNTL)] == 0);
}

static void test_scanout_wsi_vram(void)
{
    setup(0, 0);
    assert(rdna3_gmc_init(&core, &gmc, 0) == RDNA3_OK);

    /* Visible allocation for scanout/WSI must be inside BAR0. */
    uint64_t off = 0;
    assert(rdna3_gmc_vram_alloc_visible(&gmc, 0x4000, 0x10000, &off) == RDNA3_OK);
    assert((off % 0x10000) == 0);
    assert(rdna3_gmc_vram_cpu_visible(&gmc, off, 0x4000));
    /* Allocated range is visible but now occupied, so a conflict check reports NOSPC. */
    assert(rdna3_gmc_vram_check_visible(&gmc, off, 0x4000, NULL) == RDNA3_E_NOSPC);

    /* Map visible VRAM into VM (WSI/scanout path). */
    uint32_t vmid = 0;
    uint64_t pte = 0;
    assert(rdna3_vm_create(&core, &gmc, &vmid) == RDNA3_OK);
    assert(rdna3_gmc_vm_map_vram_visible(&core, &gmc, vmid, 0x900000, off, 0x4000,
                                          RDNA3_VM_READ | RDNA3_VM_WRITE) == RDNA3_OK);
    assert(rdna3_vm_pt_lookup(&gmc.vm[vmid - 1], 0x900000, &pte) == RDNA3_OK);
    assert(!(pte & RDNA3_PTE_SYSTEM));
    assert((pte & RDNA3_PTE_ADDR_MASK) == gmc.info.fbOffset + off);

    /* Non-visible range rejected by visible mapping helper. */
    assert(rdna3_gmc_vm_map_vram_visible(&core, &gmc, vmid, 0xA00000, gmc.info.visibleVramSize,
                                          0x1000, RDNA3_VM_READ) == RDNA3_E_INVAL);

    assert(rdna3_vm_unmap(&core, &gmc, vmid, 0x900000, 0x4000) == RDNA3_OK);
    assert(rdna3_vm_destroy(&core, &gmc, vmid) == RDNA3_OK);
    assert(rdna3_gmc_vram_free(&gmc, off, 0x4000) == RDNA3_OK);

    /* Visible allocation cannot exceed BAR0 window. */
    assert(rdna3_gmc_vram_alloc_visible(&gmc, gmc.info.visibleVramSize + 0x1000, 0x1000, &off) == RDNA3_E_NOSPC);

    assert(rdna3_gmc_fini(&core, &gmc) == RDNA3_OK && live == 0);
}

/* The read-only aperture probe runs before the PSP and must not program anything. */
static void test_probe_aperture(void)
{
    setup(0, 0);
    writes = 0;
    assert(rdna3_gmc_probe_aperture(&core) == RDNA3_OK);
    assert(core.vram_aperture_valid);
    assert(core.vram_fb_start == 0x8000000000ull);
    assert(core.vram_visible == 256ull << 20);
    assert(writes == 0);                    /* read-only */

    /* Large BAR: the whole VRAM is visible, capped by the real size. */
    setup(0, 0);
    core.info.barSize[0] = 64ull << 30;
    assert(rdna3_gmc_probe_aperture(&core) == RDNA3_OK);
    assert(core.vram_visible == 16ull << 30);

    /* Navi 33 MMHUB 3.0.2 uses another register set. */
    setup(2, 2);
    assert(rdna3_gmc_probe_aperture(&core) == RDNA3_OK);
    assert(core.vram_fb_start == 0x8000000000ull && core.vram_visible == 256ull << 20);

    /* No IP discovery / no MMHUB: not ready, flag stays clear. */
    setup(0, 0); core.ip_valid = 0;
    assert(rdna3_gmc_probe_aperture(&core) == RDNA3_E_NOENT && !core.vram_aperture_valid);
    setup(0, 0); core.ip_info.numIPs = 1;   /* GC only */
    assert(rdna3_gmc_probe_aperture(&core) == RDNA3_E_NOENT && !core.vram_aperture_valid);

    /* Device gone: the all-ones read is reported, not used as an address. */
    setup(0, 0); gone = 1;
    assert(rdna3_gmc_probe_aperture(&core) == RDNA3_E_NODEV && !core.vram_aperture_valid);

    /* No BAR0 (nothing visible): refuse rather than stage out of range. */
    setup(0, 0); core.info.barSize[0] = 0;
    assert(rdna3_gmc_probe_aperture(&core) == RDNA3_E_NOENT && !core.vram_aperture_valid);
}

int main(void)
{
    test_probe_aperture();
    test_scanout_wsi_vram();

    run(0, 0);     /* Navi 31 */
    run(2, 2);     /* Navi 33 */
    run(3, 0);     /* Navi 32 */

    /* Unsupported IP versions and a powered-off device: not a single write. */
    setup(1, 0);
    assert(rdna3_gmc_init(&core, &gmc, 0) == RDNA3_E_UNSUPP && writes == 0);
    setup(0, 0); gone = 1;
    assert(rdna3_gmc_init(&core, &gmc, 0) == RDNA3_E_NODEV && writes == 0 && live == 0);

    /* Flush fails during init: hubs disabled, memory returned. */
    setup(0, 0); ack_dead = 1;
    assert(rdna3_gmc_init(&core, &gmc, 0) == RDNA3_E_TIMEDOUT && !gmc.ready && live == 0);

    /* Large BAR. */
    setup(0, 0); core.info.barSize[0] = 16ull << 30;
    assert(rdna3_gmc_init(&core, &gmc, 0) == RDNA3_OK && (gmc.info.flags & kRDNA3GMCFlagLargeBAR));
    assert(rdna3_gmc_fini(&core, &gmc) == RDNA3_OK && live == 0);

    puts("gmc: OK");
    return 0;
}
