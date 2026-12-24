/* Mock Navi 31 for the N48N tests: VM hubs that acknowledge invalidations, DMA memory
 * whose bus address is its CPU address, and a fake CP that executes the two packets the
 * server emits, translating every address through the page tables the server built. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <malloc.h>
#endif
#include "rdna3_n48n.h"

#ifdef _WIN32
static void* taligned_alloc(size_t align, size_t size) { return _aligned_malloc(size, align); }
static void taligned_free(void* p) { _aligned_free(p); }
#else
static void* taligned_alloc(size_t align, size_t size) { return aligned_alloc(align, size); }
static void taligned_free(void* p) { free(p); }
#endif

#define MMIO_DW (512 * 1024 / 4)
#define GC_BASE 0x1260u
static uint32_t regs[MMIO_DW];
static int live, cp_stall;
static rdna3_core_t core;
static rdna3_gmc_t gmc;
static rdna3_n48n_t srv;
static struct { uint32_t calls, ibs, ib_dw, vmid, first_dword; uint32_t sdma_packets; uint32_t sdma_fences; uint32_t last_op; uint32_t last_dw[64]; uint32_t last_n; } cp;

static uint32_t at(unsigned h, int r) { return gmc.hub[h].base[gmc.hub[h].regs[r].idx] + gmc.hub[h].regs[r].off; }
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v)
{
    (void)c; (void)b;
    uint32_t d = o / 4;
    *v = regs[d];
    for (unsigned h = 0; gmc.hub[0].regs && h < 2; h++) {
        if (d == at(h, HR_VM_INVALIDATE_ENG0_SEM) + 17) *v = 1;
        if (d == at(h, HR_VM_INVALIDATE_ENG0_ACK) + 17) *v = regs[at(h, HR_VM_INVALIDATE_ENG0_REQ) + 17] & 0xFFFF;
    }
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) { (void)c; (void)b; regs[o / 4] = v; return 0; }
static int da(void* c, uint64_t size, void** op, uint64_t* iova)
{
    (void)c;
    void* p = taligned_alloc(4096, size);
    assert(p);
    *op = p; *iova = (uint64_t)(uintptr_t)p;
    assert(!(*iova & ~RDNA3_PTE_ADDR_MASK));
    live++;
    return 0;
}
static void df(void* c, void* op) { (void)c; taligned_free(op); live--; }
static void* dc(void* c, void* op) { (void)c; return op; }
static void dly(void* c, uint32_t ms) { (void)c; (void)ms; }

static void* gart_ptr(uint64_t a)
{
    assert(a >= gmc.info.gartStart && a <= gmc.info.gartEnd);
    uint64_t pte = gmc.gart.cpu[(a - gmc.info.gartStart) >> 12];
    assert(pte & RDNA3_PTE_VALID);
    return (void*)(uintptr_t)((pte & RDNA3_PTE_ADDR_MASK) | (a & 0xFFF));
}
static void* vm_ptr(uint32_t vmid, uint64_t va)
{
    uint64_t pte;
    assert(rdna3_vm_pt_lookup(&gmc.vm[vmid - 1], va & ~0xFFFull, &pte) == RDNA3_OK);
    return (void*)(uintptr_t)((pte & RDNA3_PTE_ADDR_MASK) | (va & 0xFFF));
}
static uint32_t sdma_op_len(uint32_t op)
{
    switch (op) {
    case 0: return 1; /* NOP */
    case 1: return 7; /* COPY */
    case 2: return 5; /* WRITE (1 dword payload case used in tests) */
    case 4: return 6; /* INDIRECT */
    case 5: return 4; /* FENCE */
    case 6: return 2; /* TRAP */
    default: return 1;
    }
}

static int cp_emit(void* c, const uint32_t* dw, uint32_t n)
{
    (void)c;
    cp.calls++;
    if (cp_stall) return 0;                     /* accepted, never executed */
    cp.last_n = n < 64 ? n : 64;
    for (uint32_t i = 0; i < cp.last_n; i++) cp.last_dw[i] = dw[i];
    for (uint32_t i = 0; i < n; ) {
        if ((dw[i] >> 30) == 3) {
            uint32_t op = (dw[i] >> 8) & 0xFF, len = ((dw[i] >> 16) & 0x3FFF) + 2;
            uint64_t lo = dw[i + 1], hi = dw[i + 2];
            if (op == 0x3F) {
                cp.ibs++;
                cp.ib_dw = dw[i + 3] & 0xFFFFF;
                cp.vmid = dw[i + 3] >> 24;
                cp.first_dword = *(uint32_t*)vm_ptr(cp.vmid, lo | hi << 32);
            } else {
                assert(op == 0x49 && len == 8);
                uint64_t addr = dw[i + 3] | (uint64_t)dw[i + 4] << 32;
                *(uint64_t*)gart_ptr(addr) = dw[i + 5] | (uint64_t)dw[i + 6] << 32;
            }
            i += len;
        } else {
            uint32_t op = dw[i] & 0xFF;
            uint32_t len = sdma_op_len(op);
            cp.last_op = op;
            if (op == 4) { /* INDIRECT */
                cp.sdma_packets++;
                cp.ib_dw = dw[i + 3] & 0xFFFFF;
                cp.vmid = (dw[i] >> 16) & 0xF;
            } else if (op == 5) { /* FENCE */
                uint64_t addr = dw[i + 1] | (uint64_t)dw[i + 2] << 32;
                uint64_t v = dw[i + 3];
                /* store low dword; 64-bit fences come as two packets */
                uint64_t* dst = (uint64_t*)gart_ptr(addr & ~7ull);
                if ((addr & 7u) == 0) *dst = (*dst & 0xFFFFFFFF00000000ull) | v;
                else *dst = (*dst & 0x00000000FFFFFFFFull) | ((uint64_t)v << 32);
                cp.sdma_fences++;
            }
            /* NOP (0) and others ignored */
            i += len;
        }
    }
    return 0;
}

static void add_ip(uint16_t id, uint8_t maj, uint32_t b0, uint32_t b1)
{
    RDNA3IPEntry* e = &core.ip[core.ip_info.numIPs++];
    e->hwID = id; e->major = maj; e->numBase = 2; e->base[0] = b0; e->base[1] = b1;
}

static void mock_setup(int with_ring)
{
    cp_stall = 0;                                /* fresh mock: CP executes emits */
    core.hal.mmio_read32 = mr; core.hal.mmio_write32 = mw;
    core.hal.dma_alloc = da; core.hal.dma_free = df; core.hal.dma_cpu = dc; core.hal.delay_ms = dly;
    core.mmio_bar = 5; core.mmio_size = sizeof(regs);
    core.info.barSize[0] = 256ull << 20;
    core.ip_valid = 1; core.ip_info.vramSizeMB = 16384;
    add_ip(RDNA3_HWID_GC, 11, GC_BASE, 0xA000);
    add_ip(RDNA3_HWID_MMHUB, 3, 0x1A000, 0x1A000);
    regs[GC_BASE + rdna3_regs_gc_11_0_0[HR_MC_VM_FB_LOCATION_BASE].off] = 0x8000;
    regs[0x1A000 + rdna3_regs_mmhub_3_0_0[HR_MC_VM_FB_LOCATION_BASE].off] = 0x8000;
    regs[0x1A000 + rdna3_regs_mmhub_3_0_0[HR_MC_VM_FB_LOCATION_TOP].off] = 0x83FF;
    regs[GC_BASE + 0x13de] = 0x00000545;        /* any live value */
    assert(rdna3_gmc_init(&core, &gmc, 0) == RDNA3_OK);
    rdna3_n48n_ring_t ring = { 0, cp_emit };
    assert(rdna3_n48n_open(&srv, &core, &gmc, with_ring ? &ring : 0) == RDNA3_OK);
}
