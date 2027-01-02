#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

#include "rdna3_gfx.h"
#include "rdna3_mes.h"
#include "rdna3_gmc.h"
#include "rdna3_vm.h"
#include "rdna3_discovery.h"
#include "rdna3_n48n.h"

static uint32_t g_mmio[512 * 1024 / 4];
static uint32_t g_db[2 * 1024 * 1024 / 4];
static uint64_t g_next_iova = 0x100000;
static struct { uint8_t* cpu; uint64_t iova; uint32_t size; int used; } g_dma[128];
static int g_fail_mec_status;
static int g_delay_calls __attribute__((unused));

static int cfg_r(void* c, uint16_t o, uint16_t* v) { (void)c; if (o==0)*v=0x1002; else if(o==2)*v=0x747E; else *v=0; return 0; }
static int cfg_w(void* c, uint16_t o, uint16_t v) { (void)c; (void)o; (void)v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) {
    (void)c;
    if (i == 0) { *idx=0; *sz=16ull<<30; *t=0; return 0; }
    if (i == 2) { *idx=2; *sz=2u<<20; *t=0; return 0; }
    if (i == 5) { *idx=5; *sz=512u<<10; *t=0; return 0; }
    return -1;
}
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) {
    (void)c;
    if (b == 2) { *v = (o/4 < (uint32_t)(sizeof(g_db)/4)) ? g_db[o/4] : 0; return 0; }
    if (b != 5 || o/4 >= (uint32_t)(sizeof(g_mmio)/4)) return RDNA3_E_INVAL;
    *v = g_mmio[o/4];
    if (g_fail_mec_status && o == (0x1000u + 0x2904u) * 4u) *v = 0x00010000u; /* halt bit set */
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c;
    if (b == 2) { if (o/4 < (uint32_t)(sizeof(g_db)/4)) g_db[o/4] = v; return 0; }
    if (b != 5 || o/4 >= (uint32_t)(sizeof(g_mmio)/4)) return RDNA3_E_INVAL;
    g_mmio[o/4] = v;
    return 0;
}
static int da(void* c, uint64_t s, void** op, uint64_t* iova) {
    (void)c;
    for (int i=0;i<128;i++) {
        if (g_dma[i].used) continue;
        g_dma[i].cpu = (uint8_t*)calloc(1, (size_t)s);
        if (!g_dma[i].cpu) return RDNA3_E_NOMEM;
        g_dma[i].iova = g_next_iova; g_next_iova += (s + 0xFFFu) & ~0xFFFull;
        g_dma[i].size = (uint32_t)s; g_dma[i].used = 1;
        *op = g_dma[i].cpu; *iova = g_dma[i].iova; return 0;
    }
    return RDNA3_E_NOSPC;
}
static void df(void* c, void* op) {
    (void)c;
    for (int i=0;i<128;i++) if (g_dma[i].used && g_dma[i].cpu == op) { free(g_dma[i].cpu); g_dma[i].cpu=NULL; g_dma[i].used=0; return; }
}
static void* dcpu(void* c, void* op) { (void)c; return op; }

static uint64_t load_u64_le(const uint8_t* p) {
    uint64_t v = 0;
    for (int i=0;i<8;i++) v |= ((uint64_t)p[i]) << (8*i);
    return v;
}

static void complete_wb(uint8_t* wb, uint32_t size, uint8_t* ring_base, uint32_t ring_bytes) {
    if (size < 0x20) return;
    volatile uint64_t* rptr = (volatile uint64_t*)(void*)(wb + 0x00);
    volatile uint64_t* wptr = (volatile uint64_t*)(void*)(wb + 0x08);
    volatile uint64_t* fence = (volatile uint64_t*)(void*)(wb + 0x10);
    volatile uint64_t* ring_fence = (volatile uint64_t*)(void*)(wb + 0x18);
    if (*wptr <= *rptr || *fence != 0) return;

    uint64_t seq = *wptr;
    /* MES ring completion: query frame is last 64 dwords, fence value stored at dword 4/5. */
    if (ring_base && ring_bytes >= 64*4) {
        uint32_t ring_dwords = ring_bytes / 4;
        uint32_t w = (uint32_t)(*wptr);
        if (w >= 64) {
            uint32_t qstart = (w - 64) % ring_dwords;
            uint64_t qf = load_u64_le(ring_base + (size_t)qstart * 4 + 4*4);
            if (qf != 0) seq = qf;
        }
        *fence = seq;
        if (*ring_fence == 0) *ring_fence = seq;
    } else {
        /* Standalone compute/GFX WB: satisfy any seq check. */
        *fence = UINT64_MAX;
    }
    *rptr = *wptr;
}

static void mock_delay_ms(void* ctx, uint32_t ms) {
    (void)ctx; (void)ms; g_delay_calls++;
    for (int i=0;i<128;i++) {
        if (!g_dma[i].used || !g_dma[i].cpu || g_dma[i].size < 0x20) continue;
        /* Standalone WB at start */
        complete_wb(g_dma[i].cpu, g_dma[i].size, NULL, 0);
        /* Ring+WB layout: WB at page 1 (MES hw init layout) */
        if (g_dma[i].size >= 8192) {
            complete_wb(g_dma[i].cpu + 4096, 4096, g_dma[i].cpu, 4096);
        }
        /* Ring+WB layout: WB at end-4KB */
        if (g_dma[i].size > 4096) {
            uint8_t* wb = g_dma[i].cpu + g_dma[i].size - 4096;
            complete_wb(wb, 4096, g_dma[i].cpu, g_dma[i].size - 4096);
        }
    }
}

static rdna3_hal_t make_hal(void) {
    rdna3_hal_t h; memset(&h, 0, sizeof(h));
    h.cfg_read16 = cfg_r; h.cfg_write16 = cfg_w;
    h.bar_info = bar; h.mmio_read32 = mr; h.mmio_write32 = mw;
    h.dma_alloc = da; h.dma_free = df; h.dma_cpu = dcpu;
    h.delay_ms = mock_delay_ms;
    return h;
}

static void reset_state(void) {
    memset(g_mmio, 0, sizeof(g_mmio));
    memset(g_db, 0, sizeof(g_db));
    memset(g_dma, 0, sizeof(g_dma));
    g_next_iova = 0x100000; g_fail_mec_status = 0; g_delay_calls = 0;
}

static void setup_core(rdna3_core_t* c) {
    reset_state();
    rdna3_hal_t h = make_hal();
    assert(rdna3_core_init(c, &h) == RDNA3_OK);
    /* Minimal fake discovery for GFX/MES tests. */
    c->ip_valid = 1;
    memset(&c->ip_info, 0, sizeof(c->ip_info));
    c->ip_info.numIPs = 2;
    memset(c->ip, 0, sizeof(c->ip));
    c->ip[0].hwID = RDNA3_HWID_GC; c->ip[0].numBase = 2; c->ip[0].base[0] = 0x00002000; c->ip[0].base[1] = 0x00001000;
    c->ip[1].hwID = RDNA3_HWID_NBIF; c->ip[1].major=4; c->ip[1].minor=3; c->ip[1].numBase=4;
    c->ip[1].base[1]=0x0003B400/4; c->ip[1].base[2]=0x00034000/4; c->ip[1].base[3]=0;
    c->mmio_bar = 5; c->doorbell_bar = 2;
    c->mmio_size = 512u << 10;
    c->doorbell_bar_size = 2u << 20;
    c->info.barIndex[2] = 2; c->info.barSize[2] = 2u << 20;
}

static struct { uint64_t iova; uint32_t pages; uint64_t gpu; int used; } g_maps[256];
static uint64_t g_next_gpu = 0x800000;
static int g_fail_map = 0;
static int map_cb(void* ctx, uint64_t iova, uint32_t npages, uint64_t* gpu_addr) {
    (void)ctx;
    if (g_fail_map) return RDNA3_E_NOSPC;
    for (int i=0;i<256;i++) if (!g_maps[i].used) {
        g_maps[i].used=1; g_maps[i].iova=iova; g_maps[i].pages=npages; g_maps[i].gpu=g_next_gpu;
        g_next_gpu += (uint64_t)npages * 4096u;
        *gpu_addr = g_maps[i].gpu; return 0;
    }
    return RDNA3_E_NOSPC;
}
static void unmap_cb(void* ctx, uint64_t gpu_addr, uint32_t npages) {
    (void)ctx;
    for (int i=0;i<256;i++) if (g_maps[i].used && g_maps[i].gpu==gpu_addr && g_maps[i].pages==npages) { g_maps[i].used=0; return; }
}
static void reset_mapper(void) { memset(g_maps,0,sizeof(g_maps)); g_next_gpu=0x800000; g_fail_map=0; }

static void setup_gfx(rdna3_core_t* c, rdna3_gfx_t* gfx) {
    memset(gfx, 0, sizeof(*gfx));
    gfx->gc_base = 0x00002000;
    gfx->gc_base1 = 0x00001000;
    gfx->gc_num_base = 2;
    gfx->mapper.ctx = NULL; gfx->mapper.map = map_cb; gfx->mapper.unmap = unmap_cb;
    (void)c;
}

static void alloc_dma(rdna3_core_t* c, uint32_t size, uint32_t* slot, uint64_t* iova, void** cpu) {
    void* op = NULL;
    assert(rdna3_dma_alloc(c, size, slot, iova) == RDNA3_OK);
    assert(rdna3_dma_get(c, *slot, &op) == RDNA3_OK);
    memset(op, 0, size);
    if (cpu) *cpu = op;
}

static void test_mec_start_and_status(void) {
    rdna3_core_t c; rdna3_gfx_t gfx;
    setup_core(&c); reset_mapper(); setup_gfx(&c, &gfx);
    gfx.mec_loaded = 1;

    /* Successful start: readback shows active, no halt/reset. */
    g_mmio[0x1000 + 0x2904] = 0xF; /* active bits set, halt/reset clear */
    assert(rdna3_gfx_mec_start(&c, &gfx) == RDNA3_OK);

    /* Error: MEC not loaded. */
    gfx.mec_loaded = 0;
    assert(rdna3_gfx_mec_start(&c, &gfx) == RDNA3_E_NOTREADY);

    /* Error: status shows halt bit after start. */
    gfx.mec_loaded = 1;
    g_fail_mec_status = 1;
    assert(rdna3_gfx_mec_start(&c, &gfx) == RDNA3_E_IO);
}

static void setup_mes_ready(rdna3_core_t* c, rdna3_gmc_t* gmc, rdna3_mes_t* mes,
                            uint64_t* root_iova_out, uint32_t* root_slot_out, uint32_t* mes_ring_slot_out) {
    memset(gmc, 0, sizeof(*gmc));
    gmc->ready = 1;
    gmc->vm[0].used = 1;
    /* Allocate a dummy root page table DMA so iova doesn't overlap queue buffers. */
    uint32_t slot=0; uint64_t iova=0; void* cpu=NULL;
    alloc_dma(c, 4096, &slot, &iova, &cpu);
    gmc->vm[0].tables[0].iova = iova;
    gmc->vm[0].tables[0].cpu = (uint64_t*)cpu;
    gmc->vm[0].ntables = 1;
    if (root_iova_out) *root_iova_out = iova;
    if (root_slot_out) *root_slot_out = slot;

    memset(mes, 0, sizeof(*mes));
    mes->ready = 1;
    mes->booted = 1;
    mes->running = 1;
    mes->hw_resources_set = 1;
    mes->doorbell_configured = 1;
    mes->doorbell_bar = 2;
    mes->doorbell_offset = RDNA3_MES_DOORBELL_OFFSET;
    /* MES ring/context block (mock): large enough for PG_* context pages used by add_queue. */
    uint32_t ring_slot=0; uint64_t ring_iova=0; void* ring_cpu=NULL;
    const uint32_t mes_pages = 128;
    alloc_dma(c, mes_pages * 4096u, &ring_slot, &ring_iova, &ring_cpu);
    mes->mes_ring_slot = ring_slot;
    mes->mes_ring_iova = ring_iova;
    mes->mes_ring_gpu = ring_iova; /* identity for mock */
    mes->mes_ring_size = 4096;
    mes->mapped_pages = mes_pages;
    mes->mapper.ctx = NULL; mes->mapper.map = map_cb; mes->mapper.unmap = unmap_cb;
    if (mes_ring_slot_out) *mes_ring_slot_out = ring_slot;
}

static void test_compute_queue_fence_map_submit(void) {
    rdna3_core_t c; rdna3_gmc_t gmc; rdna3_mes_t mes;
    setup_core(&c); reset_mapper();
    uint64_t root_iova = 0;
    uint32_t root_slot=0, mes_ring_slot=0;
    setup_mes_ready(&c, &gmc, &mes, &root_iova, &root_slot, &mes_ring_slot);

    rdna3_gfx_mapper_t mapper = { NULL, map_cb, unmap_cb };
    rdna3_mes_computeq_t q;
    assert(rdna3_mes_computeq_init(&c, &mes, &mapper, 0, 0, 1, 100, 0x200, 1024, &q) == RDNA3_OK);
    assert(q.initialized == 1);

    /* Map queue via MES (HQD/MQD programming path). */
    int _rc = rdna3_mes_computeq_map(&c, &mes, &gmc, &q);
    if (_rc != RDNA3_OK) { fprintf(stderr, "map rc=%d\n", _rc); }
    assert(_rc == RDNA3_OK);
    assert(q.mapped == 1);

    /* Submit IB + fence; mock delay completes fence. */
    uint64_t fence = 0;
    int rc2 = rdna3_mes_computeq_submit_ib(&c, &q, 0x100000u, 16u, 10, &fence);
    if (rc2 != RDNA3_OK) fprintf(stderr, "submit rc=%d fence=%llu wptr=%u\n", rc2, (unsigned long long)fence, q.wptr);
    assert(rc2 == RDNA3_OK);
    assert(fence == 1);

    /* Repeat submit after completion. */
    fence = 0;
    rc2 = rdna3_mes_computeq_submit_ib(&c, &q, 0x100000u, 16u, 10, &fence);
    if (rc2 != RDNA3_OK) fprintf(stderr, "submit2 rc=%d fence=%llu wptr=%u\n", rc2, (unsigned long long)fence, q.wptr);
    assert(rc2 == RDNA3_OK);
    assert(fence >= 1);

    assert(rdna3_mes_computeq_unmap(&c, &mes, &q) == RDNA3_OK);
    assert(rdna3_mes_computeq_fini(&c, &mes, &q) == RDNA3_OK);
    rdna3_dma_free(&c, mes_ring_slot);
    rdna3_dma_free(&c, root_slot);
}

static void test_reset_during_work_and_recovery(void) {
    rdna3_core_t c; rdna3_gfx_t gfx; rdna3_gmc_t gmc; rdna3_mes_t mes;
    setup_core(&c); reset_mapper(); setup_gfx(&c, &gfx);
    uint32_t root_slot=0, mes_ring_slot=0;
    setup_mes_ready(&c, &gmc, &mes, NULL, &root_slot, &mes_ring_slot);
    rdna3_gfx_mapper_t mapper = { NULL, map_cb, unmap_cb };

    /* "Work": create/map compute queue. */
    rdna3_mes_computeq_t q;
    assert(rdna3_mes_computeq_init(&c, &mes, &mapper, 0, 1, 1, 42, 0x240, 1024, &q) == RDNA3_OK);
    assert(rdna3_mes_computeq_map(&c, &mes, &gmc, &q) == RDNA3_OK);

    /* Reset during work: stop MES (clears queues) and soft reset GFX. */
    assert(rdna3_mes_reset(&c, &mes) == RDNA3_OK);
    g_mmio[0x0000 + 0x0D50] = 0;
    gfx.rlc_loaded = gfx.pfp_loaded = gfx.me_loaded = gfx.mec_loaded = 1;
    gfx.gfx_enabled = 1;
    assert(rdna3_gfx_soft_reset(&c, &gfx) == RDNA3_OK);
    assert(gfx.mec_loaded == 0);

    /* After reset queue is no longer mapped in MES; local queue can be unmapped/freed safely. */
    q.mapped = 0;
    assert(rdna3_mes_computeq_fini(&c, &mes, &q) == RDNA3_OK);
    rdna3_dma_free(&c, mes_ring_slot);
    rdna3_dma_free(&c, root_slot);

    /* Recovery: restart MES and recreate queue, then submit again. */
    memset(&mes, 0, sizeof(mes));
    uint32_t root_slot2=0, mes_ring_slot2=0;
    setup_mes_ready(&c, &gmc, &mes, NULL, &root_slot2, &mes_ring_slot2);
    rdna3_mes_computeq_t q2;
    assert(rdna3_mes_computeq_init(&c, &mes, &mapper, 0, 1, 1, 42, 0x240, 1024, &q2) == RDNA3_OK);
    assert(rdna3_mes_computeq_map(&c, &mes, &gmc, &q2) == RDNA3_OK);
    uint64_t fence = 0;
    assert(rdna3_mes_computeq_submit_ib(&c, &q2, 0x100000u, 16u, 10, &fence) == RDNA3_OK);
    assert(fence == 1);
    assert(rdna3_mes_computeq_unmap(&c, &mes, &q2) == RDNA3_OK);
    assert(rdna3_mes_computeq_fini(&c, &mes, &q2) == RDNA3_OK);
    rdna3_dma_free(&c, mes_ring_slot2);
    rdna3_dma_free(&c, root_slot2);
}

static void test_multiple_clients_and_error(void) {
    rdna3_core_t c; rdna3_gmc_t gmc; rdna3_mes_t mes;
    setup_core(&c); reset_mapper();
    uint32_t root_slot=0, mes_ring_slot=0;
    setup_mes_ready(&c, &gmc, &mes, NULL, &root_slot, &mes_ring_slot);
    rdna3_gfx_mapper_t mapper = { NULL, map_cb, unmap_cb };

    rdna3_mes_computeq_t q1, q2;
    assert(rdna3_mes_computeq_init(&c, &mes, &mapper, 0, 0, 1, 1001, 0x200, 1024, &q1) == RDNA3_OK);
    assert(rdna3_mes_computeq_init(&c, &mes, &mapper, 0, 1, 1, 1002, 0x240, 1024, &q2) == RDNA3_OK);
    assert(rdna3_mes_computeq_map(&c, &mes, &gmc, &q1) == RDNA3_OK);
    assert(rdna3_mes_computeq_map(&c, &mes, &gmc, &q2) == RDNA3_OK);

    uint64_t f1=0,f2=0;
    assert(rdna3_mes_computeq_submit_ib(&c, &q1, 0x100000u, 8u, 10, &f1) == RDNA3_OK);
    assert(rdna3_mes_computeq_submit_ib(&c, &q2, 0x100000u, 8u, 10, &f2) == RDNA3_OK);

    /* Error on MEC start when not loaded (MEC launch error case). */
    rdna3_gfx_t gfx; setup_gfx(&c, &gfx);
    gfx.mec_loaded = 0;
    assert(rdna3_gfx_mec_start(&c, &gfx) == RDNA3_E_NOTREADY);

    /* Cleanup: unmap both, no hanging queues. */
    assert(rdna3_mes_computeq_unmap(&c, &mes, &q1) == RDNA3_OK);
    assert(rdna3_mes_computeq_unmap(&c, &mes, &q2) == RDNA3_OK);
    assert(rdna3_mes_computeq_fini(&c, &mes, &q1) == RDNA3_OK);
    assert(rdna3_mes_computeq_fini(&c, &mes, &q2) == RDNA3_OK);
    rdna3_dma_free(&c, mes_ring_slot);
    rdna3_dma_free(&c, root_slot);
}

int main(void) {
    test_mec_start_and_status();
    test_compute_queue_fence_map_submit();
    test_reset_during_work_and_recovery();
    test_multiple_clients_and_error();
    printf("test_mec_compute: OK\n");
    return 0;
}
