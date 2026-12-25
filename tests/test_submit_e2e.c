#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <malloc.h>
#endif

#include "rdna3_core.h"
#include "rdna3_ring.h"
#include "rdna3_vm.h"
#include "rdna3_ih.h"
#include "rdna3_regs/pm4_packets.h"

#ifdef _WIN32
static void* taligned_alloc(size_t align, size_t size) { return _aligned_malloc(size, align); }
static void taligned_free(void* p) { _aligned_free(p); }
#else
static void* taligned_alloc(size_t align, size_t size) { return aligned_alloc(align, size); }
static void taligned_free(void* p) { free(p); }
#endif

typedef struct {
    uint8_t* bar2; size_t bar2_size;
    uint8_t* mmio; size_t mmio_size;
} mock_hw_t;

static int live_allocs;
static int da(void* c, uint64_t size, void** op, uint64_t* iova) {
    (void)c;
    void* p = taligned_alloc(4096, (size_t)size);
    if (!p) return RDNA3_E_NOMEM;
    memset(p, 0, (size_t)size);
    *op = p;
    *iova = (uint64_t)(uintptr_t)p & RDNA3_PTE_ADDR_MASK;
    live_allocs++;
    return RDNA3_OK;
}
static void df(void* c, void* op) { (void)c; taligned_free(op); live_allocs--; }
static void* dc(void* c, void* op) { (void)c; return op; }

static int mmio_read32(void* ctx, uint8_t bar, uint32_t off, uint32_t* v) {
    mock_hw_t* hw = (mock_hw_t*)ctx;
    if (bar == 2) {
        if ((uint64_t)off + 4 > hw->bar2_size) return -1;
        memcpy(v, hw->bar2 + off, 4);
        return 0;
    }
    if (bar == 5) {
        if ((uint64_t)off + 4 > hw->mmio_size) return -1;
        memcpy(v, hw->mmio + off, 4);
        return 0;
    }
    *v = 0;
    return 0;
}
static int mmio_write32(void* ctx, uint8_t bar, uint32_t off, uint32_t v) {
    mock_hw_t* hw = (mock_hw_t*)ctx;
    if (bar == 2) {
        if ((uint64_t)off + 4 > hw->bar2_size) return -1;
        memcpy(hw->bar2 + off, &v, 4);
        return 0;
    }
    if (bar == 5) {
        if ((uint64_t)off + 4 > hw->mmio_size) return -1;
        memcpy(hw->mmio + off, &v, 4);
        return 0;
    }
    return 0;
}
static int mmio_write64(void* ctx, uint8_t bar, uint32_t off, uint64_t v) {
    int r = mmio_write32(ctx, bar, off, (uint32_t)v); if (r) return r;
    return mmio_write32(ctx, bar, off+4, (uint32_t)(v>>32));
}
static int cfg_read16(void* c, uint16_t o, uint16_t* v) { (void)c; if(o==0)*v=0x1002; else if(o==2)*v=0x744C; else *v=0; return 0; }
static int cfg_read32(void* c, uint16_t o, uint32_t* v) { (void)c; (void)o; *v=0; return 0; }
static int cfg_write16(void* c, uint16_t o, uint16_t v) { (void)c; (void)o; (void)v; return 0; }
static int cfg_write32(void* c, uint16_t o, uint32_t v) { (void)c; (void)o; (void)v; return 0; }
static int bar_info(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) {
    (void)c;
    if (i == 0) { *idx=0; *sz=256ull<<20; *t=0; return 0; } /* VRAM aperture */
    if (i == 2) { *idx=2; *sz=2ull<<20; *t=0; return 0; }   /* doorbell BAR2 */
    if (i == 5) { *idx=5; *sz=512ull<<10; *t=0; return 0; } /* MMIO BAR5 */
    return RDNA3_E_NOENT;
}

static void setup_core(rdna3_core_t* core, mock_hw_t* hw) {
    memset(core, 0, sizeof(*core));
    memset(hw, 0, sizeof(*hw));
    hw->bar2_size = 2*1024*1024;
    hw->mmio_size = 512*1024;
    hw->bar2 = (uint8_t*)calloc(1, hw->bar2_size);
    hw->mmio = (uint8_t*)calloc(1, hw->mmio_size);
    assert(hw->bar2 && hw->mmio);
    core->hal.ctx = hw;
    core->hal.cfg_read16 = cfg_read16;
    core->hal.cfg_read32 = cfg_read32;
    core->hal.cfg_write16 = cfg_write16;
    core->hal.cfg_write32 = cfg_write32;
    core->hal.bar_info = bar_info;
    core->hal.mmio_read32 = mmio_read32;
    core->hal.mmio_write32 = mmio_write32;
    core->hal.mmio_write64 = mmio_write64;
    core->hal.dma_alloc = da;
    core->hal.dma_free = df;
    core->hal.dma_cpu = dc;
    core->mmio_bar = 5;
    core->mmio_size = hw->mmio_size;
    core->vram_bar = 0;
    core->vram_bar_size = 256ull<<20;
    core->doorbell_bar = 2;
    core->doorbell_bar_size = 2ull<<20;
    /* make BAR info visible to ring code */
    core->info.barIndex[0]=0; core->info.barSize[0]=256ull<<20; core->info.barType[0]=0;
    core->info.barIndex[2]=2; core->info.barSize[2]=2ull<<20;   core->info.barType[2]=0;
    core->info.barIndex[5]=5; core->info.barSize[5]=512ull<<10; core->info.barType[5]=0;
}

int main(void) {
    mock_hw_t hw;
    rdna3_core_t core;
    setup_core(&core, &hw);

    /* 2) Allocate command buffer + fence memory (host-backed DMA mock). */
    uint32_t slot = 0; uint64_t cmdbuf_iova = 0;
    assert(rdna3_dma_alloc(&core, 4096, &slot, &cmdbuf_iova) == RDNA3_OK);
    uint32_t* pm4 = (uint32_t*)core.hal.dma_cpu(core.hal.ctx, core.dma[slot].opaque);
    uint32_t fence_slot = 0; uint64_t fence_iova = 0;
    assert(rdna3_dma_alloc(&core, 4096, &fence_slot, &fence_iova) == RDNA3_OK);
    volatile uint32_t* fence_cpu = (volatile uint32_t*)core.hal.dma_cpu(core.hal.ctx, core.dma[fence_slot].opaque);

    /* 1) GPUVM: map command buffer + fence pages (GFX11 4-level walk). */
    rdna3_vm_t vm;
    assert(rdna3_vm_pt_init(&core, &vm) == RDNA3_OK);
    uint64_t va_cmdbuf = 0x000100000000ull;
    uint64_t va_fence  = 0x000100001000ull;
    assert(rdna3_vm_pt_map(&core, &vm, va_cmdbuf, cmdbuf_iova, 4096,
                           RDNA3_VM_READ | RDNA3_VM_EXEC | RDNA3_VM_MTYPE_RW) == RDNA3_OK);
    assert(rdna3_vm_pt_map(&core, &vm, va_fence, fence_iova, 4096,
                           RDNA3_VM_READ | RDNA3_VM_WRITE | RDNA3_VM_MTYPE_RW) == RDNA3_OK);
    uint64_t pte = 0;
    assert(rdna3_vm_pt_lookup(&vm, va_fence, &pte) == RDNA3_OK);
    assert((pte & RDNA3_PTE_VALID) && (pte & RDNA3_PTE_WRITEABLE) && ((pte & RDNA3_PTE_ADDR_MASK) == fence_iova));
    assert(pm4);
    uint32_t i = 0;
    /* SET_SH_REG (1 reg) */
    pm4[i++] = pkt3_type3(PKT3_SET_SH_REG, 2); /* header: opcode + count (1 reg + 1 value => 2 dwords?) */
    pm4[i++] = 0; /* reg offset */
    pm4[i++] = 0x00000001u; /* value */
    /* DISPATCH_DIRECT (3 dwords: x,y,z) */
    pm4[i++] = pkt3_type3(PKT3_DISPATCH_DIRECT, 3);
    pm4[i++] = 1; pm4[i++] = 1; pm4[i++] = 1;
    /* RELEASE_MEM (6 dwords body after header for this encoding) */
    pm4[i++] = pkt3_type3(PKT3_RELEASE_MEM, 6);
    pm4[i++] = 0; /* event/index/dst_sel/int_sel/data_sel */
    pm4[i++] = 0; /* reserved */
    pm4[i++] = (uint32_t)(va_fence & 0xFFFFFFFCu); /* addr lo */
    pm4[i++] = (uint32_t)(va_fence >> 32);         /* addr hi */
    pm4[i++] = 0xDEADBEEFu; /* fence value lo */
    pm4[i++] = 0;           /* fence value hi */
    uint32_t pm4_dwords = i;

    /* 3) Ring + doorbell: enqueue/submit command buffer. */
    /* ensure a ring-capable IP exists for ring_create: fake a GC IP entry */
    core.ip_info.totalIPs = 1;
    core.ip_info.numIPs = 1;
    core.ip[0].hwID = RDNA3_RING_HW_GC;
    core.ip[0].numBase = 1;
    core.ip[0].base[0] = 0x00001000u;
    uint32_t ring_idx = 0;
    int rc = rdna3_ring_create(&core, 0, 16, &ring_idx);
    assert(rc == RDNA3_OK);
    /* bind VMID and submit (vmid 0 is reserved as "not bound" by ring submit) */
    assert(rdna3_ring_bind_vmid(&core, ring_idx, 1) == RDNA3_OK);
    rc = rdna3_ring_submit(&core, ring_idx, slot, pm4_dwords);
    assert(rc == RDNA3_OK);

    /* Doorbell rung: BAR2 should have been written with WPTR. */
    RDNA3Ring ring = {0};
    assert(rdna3_ring_get(&core, ring_idx, &ring) == RDNA3_OK);
    uint32_t doorbell_val = 0;
    memcpy(&doorbell_val, hw.bar2 + RDNA3_DOORBELL_REG_OFF, 4);
    assert(doorbell_val == ring.wptr);
    assert(ring.wptr > ring.rptr);

    /* 4) Simulate hardware execution: consume ring, write fence, emit CP EOP interrupt. */
    /* "GPU" reads submitted entry */
    uint32_t got_slot = 0, got_param = 0;
    rc = rdna3_ring_dequeue(&core, ring_idx, &got_slot, &got_param, 0);
    assert(rc == RDNA3_OK);
    assert(got_slot == slot);
    assert(got_param == pm4_dwords);
    rdna3_ring_advance(&core, ring_idx, 1);
    rdna3_ring_retire(&core, ring_idx);

    /* "GPU" writes fence memory (simulate RELEASE_MEM completion) */
    fence_cpu[0] = 0xDEADBEEFu;
    assert(fence_cpu[0] == 0xDEADBEEFu);

    /* 5) Simulated completion interrupt through IH decode path (CP EOP). */
    uint8_t ih_entry[RDNA3_IH_ENTRY_SIZE];
    memset(ih_entry, 0, sizeof(ih_entry));
    /* Encode a minimal CP EOP-like IV: client_id in DW0[7:0], source in DW0[15:8], ring in DW0[17:16]
     * (layout varies; for integration we use decoder and verify it parses non-zero fields). */
    ih_entry[0] = (uint8_t)RDNA3_IH_CLIENT_GRBM_CP; /* client */
    ih_entry[1] = (uint8_t)RDNA3_IH_SRC_CP_EOP;     /* source */
    RDNA3IHEntry decoded;
    memset(&decoded, 0, sizeof(decoded));
    rc = rdna3_ih_decode(ih_entry, (uint32_t)sizeof(ih_entry), &decoded);
    /* decode should succeed (or at least parse client/source fields) */
    assert(rc == RDNA3_OK);
    assert(decoded.client_id == RDNA3_IH_CLIENT_GRBM_CP);
    assert(decoded.source_id == RDNA3_IH_SRC_CP_EOP);

    /* 6) Verify fence completion and RPTR == WPTR. */
    RDNA3Ring ring2 = {0};
    assert(rdna3_ring_get(&core, ring_idx, &ring2) == RDNA3_OK);
    assert(ring2.rptr == ring2.wptr);

    rdna3_ring_destroy_all(&core);
    rdna3_vm_pt_fini(&core, &vm);
    rdna3_dma_free(&core, slot);
    rdna3_dma_free(&core, fence_slot);
    free(hw.bar2);
    free(hw.mmio);
    assert(live_allocs == 0);
    printf("submit_e2e: OK\n");
    return 0;
}
