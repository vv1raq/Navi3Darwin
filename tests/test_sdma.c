#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rdna3_sdma.h"
#include "rdna3_discovery.h"
#include "rdna3_ring.h"

static uint32_t g_mmio[0x20000];
static uint32_t g_doorbell[0x1000];
static uint32_t g_wr_reg[512];
static uint32_t g_wr_val[512];
static uint32_t g_wr_n;
static rdna3_sdma_t* g_smoke_sdma;
static rdna3_core_t* g_smoke_core;
static uint32_t g_smoke_inst;

static void wr_trace(uint32_t off_dw, uint32_t v)
{
    if (g_wr_n < 512) { g_wr_reg[g_wr_n] = off_dw; g_wr_val[g_wr_n] = v; g_wr_n++; }
}
static void wr_reset(void) { g_wr_n = 0; }
static int wr_find(uint32_t off_dw, uint32_t from)
{
    for (uint32_t i = from; i < g_wr_n; i++) if (g_wr_reg[i] == off_dw) return (int)i;
    return -1;
}

static int cfg_r(void* c, uint16_t o, uint16_t* v) {
    (void)c; if (o == 0) *v = 0x1002; else if (o == 2) *v = 0x7480; else *v = 0; return 0;
}
static int cfg_w(void* c, uint16_t o, uint16_t v) { (void)c; (void)o; (void)v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) {
    (void)c; *t = 0;
    if (i == 5) { *idx = 5; *sz = 512u << 10; return 0; }
    if (i == 2) { *idx = 2; *sz = 2u << 20; return 0; }
    if (i == 0) { *idx = 0; *sz = 16ull << 30; return 0; }
    return -1;
}
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) {
    (void)c;
    if (b == 2) { *v = g_doorbell[(o >> 2) & 0xFFF]; return 0; }
    *v = g_mmio[(o >> 2) & 0x1FFFF];
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c;
    if (b == 2) { g_doorbell[(o >> 2) & 0xFFF] = v; return 0; }
    uint32_t dw = (o >> 2) & 0x1FFFF;
    wr_trace(dw, v);
    g_mmio[dw] = v;
    return 0;
}
static int da(void* c, uint64_t s, void** op, uint64_t* iova) {
    (void)c; static uint64_t next = 0x2000000;
    *op = calloc(1, (size_t)s); *iova = next; next += (s + 0xFFFFFu) & ~0xFFFFFull; return *op ? 0 : RDNA3_E_NOMEM;
}
static void df(void* c, void* op) { (void)c; free(op); }
static void* dcpu(void* c, void* op) { (void)c; return op; }

static void mock_delay_ms(void* ctx, uint32_t ms)
{
    (void)ctx; (void)ms;
    if (!g_smoke_sdma || !g_smoke_core || g_smoke_inst >= g_smoke_sdma->num_instances) return;
    const rdna3_sdma_ring_t* r = &g_smoke_sdma->ring[g_smoke_inst];
    if (r->ring_slot >= RDNA3_MAX_DMA) return;
    void* op = NULL;
    if (rdna3_dma_get(g_smoke_core, r->ring_slot, &op) != RDNA3_OK || !op) return;
    uint8_t* base = (uint8_t*)op;
    volatile uint32_t* scratch = (volatile uint32_t*)(base + r->ring_size + RDNA3_SDMA_WB_SCRATCH_OFF);
    volatile uint64_t* fence = (volatile uint64_t*)(base + r->ring_size + RDNA3_SDMA_WB_FENCE_OFF);
    /* smoke submits scratch=0xDEADBEEF then fence=1 */
    if (*scratch == 0 && *fence == 0) {
        *scratch = 0xDEADBEEFu;
        *fence = 1u;
    }
}

static void add_ip(rdna3_core_t* c, uint16_t hw, uint8_t inst, uint8_t maj, uint32_t b0, uint32_t b1)
{
    RDNA3IPEntry* e = &c->ip[c->ip_info.numIPs++];
    e->hwID = hw; e->instance = inst; e->major = maj; e->numBase = 2; e->base[0] = b0; e->base[1] = b1;
}

static void setup_core(rdna3_core_t* c)
{
    memset(g_mmio, 0, sizeof(g_mmio));
    memset(g_doorbell, 0, sizeof(g_doorbell));
    wr_reset();
    rdna3_hal_t h = {0};
    h.cfg_read16 = cfg_r; h.cfg_write16 = cfg_w; h.bar_info = bar;
    h.mmio_read32 = mr; h.mmio_write32 = mw; h.dma_alloc = da; h.dma_free = df;
    h.dma_cpu = dcpu; h.delay_ms = mock_delay_ms;
    assert(rdna3_core_init(c, &h) == RDNA3_OK);
    assert(rdna3_core_probe(c) == RDNA3_OK);
    c->ip_valid = 1;
    c->ip_info.numIPs = 0;
    add_ip(c, RDNA3_HWID_GC, 0, 11, 0x0000, 0x1000);   /* GC base0/base1 in dword indices */
    add_ip(c, RDNA3_HWID_SDMA0, 0, 6, 0, 0);
    add_ip(c, RDNA3_HWID_SDMA1, 0, 6, 0, 0);
}

static void test_probe_and_ring(void)
{
    rdna3_core_t c; setup_core(&c);
    rdna3_sdma_t s;
    assert(rdna3_sdma_probe(&c, &s) == RDNA3_OK);
    assert(s.num_instances == 2);
    assert(s.gc_base == 0x0000 && s.gc_base1 == 0x1000);
    assert(s.ring[0].doorbell_index == (0x100u << 1));
    assert(s.ring[1].doorbell_index == (0x10Au << 1));

    assert(rdna3_sdma_ring_init(&c, &s, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK);
    assert(s.ring[0].ring_slot != 0xFFFFFFFFu);
    assert(s.ring[0].ring_size == RDNA3_SDMA_RING_SIZE);
    assert(s.ring[0].wb_iova == s.ring[0].ring_iova + RDNA3_SDMA_RING_SIZE);
    assert(s.ring[0].doorbell_bar_valid && s.ring[0].doorbell_bar == 2);

    /* bad ring size */
    assert(rdna3_sdma_ring_init(&c, &s, 0, 3000) == RDNA3_E_INVAL);

    rdna3_core_shutdown(&c);
}

static void test_start_emit_smoke(void)
{
    rdna3_core_t c; setup_core(&c);
    rdna3_sdma_t s;
    assert(rdna3_sdma_probe(&c, &s) == RDNA3_OK);
    assert(rdna3_sdma_ring_init(&c, &s, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK);
    wr_reset();
    assert(rdna3_sdma_start(&c, &s, 0) == RDNA3_OK);
    assert(s.ring[0].enabled);

    /* RB_CNTL programmed and enabled */
    uint32_t rb_cntl = g_mmio[0x0000 + 0x0080];
    assert(rb_cntl & 1u); /* RB_ENABLE */
    assert(((rb_cntl >> 1) & 0x3Fu) == 14u); /* 64KB/4 = 16384 dwords, order_base_2 = 14 */

    /* Doorbell enabled and offset programmed */
    uint32_t doorbell = g_mmio[0x0000 + 0x0092];
    uint32_t doorbell_offset = g_mmio[0x0000 + 0x00ab];
    assert(doorbell & (1u << 28));
    assert((doorbell_offset & 0x0FFFFFFCu) == ((s.ring[0].doorbell_index << 2) & 0x0FFFFFFCu));

    /* RPTR/WPTR writeback/poll addresses */
    uint64_t wb_gpu = rdna3_sdma_wb_addr(&s, 0);
    uint32_t rptr_lo = g_mmio[0x0000 + 0x0089];
    uint32_t rptr_hi = g_mmio[0x0000 + 0x0088];
    assert(((uint64_t)rptr_hi << 32 | rptr_lo) == (wb_gpu + RDNA3_SDMA_WB_RPTR_OFF));
    uint32_t wptr_poll_lo = g_mmio[0x0000 + 0x00b3];
    uint32_t wptr_poll_hi = g_mmio[0x0000 + 0x00b2];
    assert(((uint64_t)wptr_poll_hi << 32 | wptr_poll_lo) == (wb_gpu + RDNA3_SDMA_WB_WPTR_OFF));

    /* Emit: writes WB shadow and doorbell as wptr<<2 */
    rdna3_sdma_emit_t emit;
    assert(rdna3_sdma_emit_init(&emit, &c, &s, 0) == RDNA3_OK);
    uint32_t pkt[8] = { 0,0,0,0,0,0,0,0 }; /* NOPs */
    assert(rdna3_sdma_ring_emit(&emit, pkt, 8) == RDNA3_OK);
    assert(s.ring[0].wptr == 8);

    void* op = NULL; assert(rdna3_dma_get(&c, s.ring[0].ring_slot, &op) == RDNA3_OK);
    uint8_t* base = (uint8_t*)op;
    volatile uint64_t* wb_wptr = (volatile uint64_t*)(base + s.ring[0].ring_size + RDNA3_SDMA_WB_WPTR_OFF);
    assert(*wb_wptr == ((uint64_t)8 << 2));
    uint32_t db_off_dw = s.ring[0].doorbell_index;
    assert(g_doorbell[db_off_dw] == (8u << 2));
    assert(g_doorbell[db_off_dw + 1] == 0);

    /* Smoke */
    g_smoke_core = &c; g_smoke_sdma = &s; g_smoke_inst = 0;
    uint64_t fence = 0;
    assert(rdna3_sdma_smoke_copy(&c, &s, 0, 10, &fence) == RDNA3_OK);
    assert(fence == 1);

    /* stop */
    assert(rdna3_sdma_stop(&c, &s, 0) == RDNA3_OK);
    assert(!s.ring[0].enabled);
    uint32_t rb_cntl_after = g_mmio[0x0000 + 0x0080];
    assert((rb_cntl_after & 1u) == 0);

    g_smoke_core = NULL;
    g_smoke_sdma = NULL;
    g_smoke_inst = 0;
    rdna3_core_shutdown(&c);
}

static void test_packets(void)
{
    uint32_t buf[32];
    uint32_t* p = buf;
    p = rdna3_sdma_pkt_nop(p, 1);
    assert(buf[0] == 0); /* op 0 */

    p = buf;
    p = rdna3_sdma_pkt_copy_linear(p, 0x1000, 0x2000, 0x40);
    assert((buf[0] & 0xFF) == 1); /* COPY */
    assert(((buf[0] >> 8) & 0xFF) == 0); /* subop LINEAR */
    assert(buf[1] == 0x3Fu);
    assert(buf[3] == 0x1000 && buf[4] == 0);
    assert(buf[5] == 0x2000 && buf[6] == 0);
    assert((p - buf) == 7);

    p = buf;
    p = rdna3_sdma_pkt_write(p, 0x3000, 0xDEADBEEFu);
    assert((buf[0] & 0xFF) == 2 && ((buf[0] >> 8) & 0xFF) == 0);
    assert(buf[1] == 0x3000 && buf[2] == 0);
    assert(buf[3] == 0);
    assert(buf[4] == 0xDEADBEEFu);
    assert((p - buf) == 5);

    p = buf;
    p = rdna3_sdma_pkt_fence(p, 0x4000, 0x55);
    assert((buf[0] & 0xFF) == 5);
    assert(((buf[0] >> 16) & 0x7) == 3);
    assert(buf[1] == 0x4000 && buf[3] == 0x55);
    assert((p - buf) == 4);

    p = buf;
    p = rdna3_sdma_pkt_indirect(p, 0x8000, 16, 2);
    assert((buf[0] & 0xFF) == 4);
    assert(((buf[0] >> 16) & 0xF) == 2);
    assert((buf[1] & 0x1F) == 0); /* 32-byte aligned */
    assert(buf[3] == 16);
    assert((p - buf) == 6);

    p = buf;
    p = rdna3_sdma_pkt_fence64(p, 0x5000, 0x1122334455667788ull);
    assert((p - buf) == 8);
    assert(buf[3] == 0x55667788u);
    assert(buf[7] == 0x11223344u);

    /* pad8 */
    uint32_t* start = buf;
    p = buf;
    *p++ = 1; *p++ = 2; *p++ = 3;
    p = rdna3_sdma_pkt_pad8(p, start);
    assert((p - buf) == 8);
    for (int i = 3; i < 8; i++) assert(buf[i] == 0);
}

static void test_soft_reset(void)
{
    rdna3_core_t c; setup_core(&c);
    rdna3_sdma_t s;
    assert(rdna3_sdma_probe(&c, &s) == RDNA3_OK);
    assert(rdna3_sdma_ring_init(&c, &s, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK);
    assert(rdna3_sdma_start(&c, &s, 0) == RDNA3_OK);
    wr_reset();
    assert(rdna3_sdma_soft_reset(&c, &s, 0) == RDNA3_OK);
    assert(!s.ring[0].enabled);
    /* GRBM_SOFT_RESET wrote mask then 0 (dw offset 0x0da8) */
    int i0 = wr_find(0x0da8, 0);
    assert(i0 >= 0);
    assert(g_wr_val[i0] == 0x00800000u);
    int i1 = wr_find(0x0da8, (uint32_t)i0 + 1);
    assert(i1 >= 0);
    assert(g_wr_val[i1] == 0);
    rdna3_core_shutdown(&c);
}

int main(void)
{
    test_packets();
    test_probe_and_ring();
    test_start_emit_smoke();
    test_soft_reset();
    printf("test_sdma: OK\n");
    return 0;
}
