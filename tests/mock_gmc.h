#pragma once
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
    void* p = taligned_alloc(4096, (size + 4095u) & ~4095ull);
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
