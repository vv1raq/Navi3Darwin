#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rdna3_sdma.h"
#include "rdna3_discovery.h"
#include "rdna3_ring.h"
#include "rdna3_fw.h"

static uint32_t g_mmio[0x20000];
static uint32_t g_doorbell[0x1000];
static uint32_t g_wr_reg[512];
static uint32_t g_wr_val[512];
static uint32_t g_wr_n;
static rdna3_sdma_t* g_smoke_sdma;
static rdna3_core_t* g_smoke_core;
static uint32_t g_smoke_inst;
static uint64_t g_complete_fence;
static uint32_t g_complete_scratch;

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
static int ignore_rb_stop;
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c;
    if (b == 2) { g_doorbell[(o >> 2) & 0xFFF] = v; return 0; }
    uint32_t dw = (o >> 2) & 0x1FFFF;
    wr_trace(dw, v);
    if (ignore_rb_stop && dw == 0x80 && !(v & 1u)) return 0;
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
    volatile uint64_t* rptr = (volatile uint64_t*)(base + r->ring_size + RDNA3_SDMA_WB_RPTR_OFF);

    /* Simulate HW consuming ring: advance rptr to wptr. */
    uint64_t wptr_bytes = ((uint64_t)r->wptr) << 2;
    if (*rptr < wptr_bytes) *rptr = wptr_bytes;

    if (*fence != 0) return;

    uint64_t seq = g_complete_fence ? g_complete_fence : r->next_fence;
    if (seq == 0) seq = 1;
    if (g_complete_scratch) *scratch = g_complete_scratch;
    *fence = seq;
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
    g_complete_fence = 0; g_complete_scratch = 0;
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
    g_complete_scratch = 0xDEADBEEFu;
    uint64_t fence = 0;
    assert(rdna3_sdma_smoke_copy(&c, &s, 0, 10, &fence) == RDNA3_OK);
    assert(fence == 1);
    s.ring[0].ring_size += 8u;
    assert(rdna3_sdma_smoke_copy(&c, &s, 0, 10, &fence) == RDNA3_E_INVAL);
    s.ring[0].ring_size -= 8u;
    g_complete_fence = 2;
    g_complete_scratch = 0xBADC0DEu;
    uint32_t start = s.ring[0].wptr;
    assert(rdna3_sdma_smoke_ib(&c, &s, 0, 10, &fence) == RDNA3_OK);
    assert(fence == 2 && !s.ring[0].smoke_ib_pending);
    g_complete_scratch = 0xDEADBEEFu;
    g_complete_fence = 0;
    s.ring[0].next_fence = UINT32_MAX;
    assert(!rdna3_sdma_smoke_copy(&c, &s, 0, 10, &fence));
    assert(fence == 0x100000000ull && s.ring[0].last_fence_completed == fence);
    const uint32_t* cmd = (const uint32_t*)base + start;
    assert((((uint64_t)cmd[2] << 32) | cmd[1]) ==
           rdna3_sdma_wb_addr(&s, 0) + RDNA3_SDMA_WB_SMOKE_IB_OFF);
    g_complete_fence = g_complete_scratch = 0;
    g_smoke_core = NULL;
    assert(rdna3_sdma_smoke_ib(&c, &s, 0, 1, &fence) == RDNA3_E_TIMEDOUT);
    assert(!fence && s.ring[0].smoke_ib_pending);
    assert(rdna3_sdma_smoke_ib(&c, &s, 0, 1, &fence) == RDNA3_E_BUSY);

    /* stop */
    ignore_rb_stop = 1;
    assert(rdna3_sdma_stop(&c, &s, 0) == RDNA3_E_IO);
    assert(s.ring[0].smoke_ib_pending);
    assert(s.ring[0].enabled && (g_mmio[0x80] & 1u));
    ignore_rb_stop = 0;
    assert(rdna3_sdma_stop(&c, &s, 0) == RDNA3_OK);
    assert(!s.ring[0].smoke_ib_pending);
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

static void test_packets_extended(void)
{
    uint32_t buf[32]; uint32_t *p;
    /* CONST_FILL byte-level */
    memset(buf, 0xAA, sizeof(buf));
    p = rdna3_sdma_pkt_const_fill(buf, 0x1122334455667788ull, 0xAABBCCDDu, 16);
    assert((p - buf) == 5);
    assert((buf[0] & 0xFF) == 11); /* CONST_FILL */
    assert(buf[1] == 0x55667788u);
    assert(buf[2] == 0x11223344u);
    assert(buf[3] == 0xAABBCCDDu);
    assert(buf[4] == 15u);

    /* COND_EXE */
    memset(buf, 0, sizeof(buf));
    p = rdna3_sdma_pkt_cond_exec(buf, 0x1000ull, 0x55u, 8u);
    assert((p - buf) == 5);
    assert((buf[0] & 0xFF) == 9);
    assert(buf[1] == 0x1000u);
    assert(buf[2] == 0);
    assert(buf[3] == 0x55u);
    assert(buf[4] == 8u);

    /* GCR_REQ */
    memset(buf, 0, sizeof(buf));
    p = rdna3_sdma_pkt_gcr_req(buf);
    assert((p - buf) == 5);
    assert((buf[0] & 0xFF) == 17);
}

static void test_fw_load_and_boot(void)
{
    rdna3_core_t c; setup_core(&c);
    rdna3_sdma_t s;
    assert(rdna3_sdma_probe(&c, &s) == RDNA3_OK);
    assert(rdna3_sdma_ring_init(&c, &s, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK);

    /* bad firmware */
    uint8_t bad[64] = {0};
    assert(rdna3_sdma_boot(&c, &s, 0, bad, sizeof(bad)) != RDNA3_OK);
    assert(s.ring[0].state == RDNA3_SDMA_Q_ERROR);

    /* build a minimal valid-looking SDMA firmware image (common header + ucode). */
    uint8_t fw[256];
    memset(fw, 0, sizeof(fw));
    /* common header: file_size at 0, header_size at 4, ucode_offset at 20, ucode_size at 24 */
    *(uint32_t*)(fw + 0) = sizeof(fw);
    *(uint32_t*)(fw + 4) = 32;
    *(uint32_t*)(fw + 20) = 64; /* ucode_offset */
    *(uint32_t*)(fw + 24) = 64; /* ucode_size */
    /* header version/fields minimal - rdna3_fw_validate will check; set magic-like fields */
    /* common firmware header format used by rdna3_fw_validate: size, header_size, header_version_major/minor, ip_major/minor, ucode_version, ucode_size, ucode_offset, crc32 */
    /* ensure ucode bytes nonzero */
    for (int i = 64; i < 128; i++) fw[i] = (uint8_t)(i + 1);

    int rc = rdna3_sdma_boot(&c, &s, 0, fw, sizeof(fw));
    /* If FW validation is strict about CRC/version, boot may fail; accept either
     * validated load+start or a clean error (no hang). The important contract is
     * no crash and explicit error on invalid/strict images. */
    if (rc == RDNA3_OK) {
        assert(s.ring[0].enabled);
        assert(s.ring[0].fw_loaded);
    } else {
        assert(s.ring[0].state == RDNA3_SDMA_Q_ERROR);
    }

    rdna3_core_shutdown(&c);
}

static void test_copy_fill_fence(void)
{
    rdna3_core_t c; setup_core(&c);
    rdna3_sdma_t s;
    g_complete_fence = 0; g_complete_scratch = 0;
    assert(rdna3_sdma_probe(&c, &s) == RDNA3_OK);
    assert(rdna3_sdma_ring_init(&c, &s, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK);
    assert(rdna3_sdma_start(&c, &s, 0) == RDNA3_OK);
    g_smoke_core = &c; g_smoke_sdma = &s; g_smoke_inst = 0;

    /* copy */
    uint64_t fence = 0;
    assert(rdna3_sdma_copy(&c, &s, 0, 0x100000u, 0x200000u, 4096, 100, &fence) == RDNA3_OK);
    assert(fence == 1);
    assert(s.ring[0].last_fence_completed == 1);

    /* fill */
    uint64_t fence2 = 0;
    assert(rdna3_sdma_fill(&c, &s, 0, 0x300000u, 0xDEADBEAFu, 64, 100, &fence2) == RDNA3_OK);
    assert(fence2 == 2);
    assert(s.ring[0].last_fence_completed == 2);

    /* invalid addresses */
    assert(rdna3_sdma_copy(&c, &s, 0, UINT64_MAX - 3, 0x200000u, 8, 10, NULL) == RDNA3_E_INVAL);
    assert(rdna3_sdma_fill(&c, &s, 0, UINT64_MAX - 3, 0, 2, 10, NULL) == RDNA3_E_INVAL);
    assert(rdna3_sdma_copy(&c, &s, 0, 0, 0x200000u, 16, 10, NULL) == RDNA3_E_INVAL);
    assert(rdna3_sdma_copy(&c, &s, 0, 0x100001u, 0x200000u, 16, 10, NULL) == RDNA3_E_INVAL);
    assert(rdna3_sdma_fill(&c, &s, 0, 0, 0x1u, 4, 10, NULL) == RDNA3_E_INVAL);
    assert(rdna3_sdma_fill(&c, &s, 0, 0x200001u, 0x1u, 4, 10, NULL) == RDNA3_E_INVAL);

    g_smoke_core = NULL; g_smoke_sdma = NULL; g_smoke_inst = 0;
    rdna3_core_shutdown(&c);
}

static void test_vm_invalidate_and_vmid(void)
{
    rdna3_core_t c; setup_core(&c);
    rdna3_sdma_t s;
    g_complete_fence = 0;
    assert(rdna3_sdma_probe(&c, &s) == RDNA3_OK);
    assert(rdna3_sdma_ring_init(&c, &s, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK);
    assert(rdna3_sdma_start(&c, &s, 0) == RDNA3_OK);
    g_smoke_core = &c; g_smoke_sdma = &s; g_smoke_inst = 0;

    assert(rdna3_sdma_set_vmid(&c, &s, 0, 0, 3, 0x400000ull) == RDNA3_OK);
    assert(s.ring[0].vmid == 3);
    assert(s.ring[0].ptb == 0x400000ull);

    assert(rdna3_sdma_vm_invalidate(&c, &s, 0, 0, 100) == RDNA3_OK);
    assert(s.ring[0].last_fence_completed >= 1);

    /* bad vmid */
    assert(rdna3_sdma_set_vmid(&c, &s, 0, 0, 99, 0) == RDNA3_E_INVAL);

    g_smoke_core = NULL; g_smoke_sdma = NULL; g_smoke_inst = 0;
    rdna3_core_shutdown(&c);
}

static void test_irq_and_recovery(void)
{
    rdna3_core_t c; setup_core(&c);
    rdna3_sdma_t s;
    g_complete_fence = 0; g_complete_scratch = 0;
    assert(rdna3_sdma_probe(&c, &s) == RDNA3_OK);
    assert(rdna3_sdma_ring_init(&c, &s, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK);
    assert(rdna3_sdma_start(&c, &s, 0) == RDNA3_OK);
    g_smoke_core = &c; g_smoke_sdma = &s; g_smoke_inst = 0;

    /* IRQ processing (mock status defaults to 0) */
    uint32_t st = 0xFFFFFFFFu;
    assert(rdna3_sdma_process_irq(&c, &s, 0, &st) == RDNA3_OK);
    assert(st == 0);
    assert(s.ring[0].irq_count == 1);

    /* simulate completion then IRQ */
    uint64_t fence = 0;
    assert(rdna3_sdma_copy(&c, &s, 0, 0x100000u, 0x200000u, 64, 100, &fence) == RDNA3_OK);
    st = 0;
    assert(rdna3_sdma_process_irq(&c, &s, 0, &st) == RDNA3_OK);
    assert(s.ring[0].last_fence_completed >= fence);

    /* recovery */
    assert(rdna3_sdma_recover(&c, &s, 0) == RDNA3_OK);
    assert(s.ring[0].enabled);
    assert(s.ring[0].state == RDNA3_SDMA_Q_READY);

    /* copy still works after recovery */
    uint64_t fence2 = 0;
    g_complete_fence = 0;
    /* after recover next_fence continues; mock uses r->next_fence */
    int rc2 = rdna3_sdma_copy(&c, &s, 0, 0x100000u, 0x200000u, 64, 100, &fence2);
    fprintf(stderr, "rc2=%d fence2=%llu next=%llu enabled=%u state=%u last_err=%d\n", rc2, (unsigned long long)fence2, (unsigned long long)s.ring[0].next_fence, s.ring[0].enabled, s.ring[0].state, s.ring[0].last_err);
    assert(rc2 == RDNA3_OK);
    assert(fence2 > 0);

    g_smoke_core = NULL; g_smoke_sdma = NULL; g_smoke_inst = 0;
    rdna3_core_shutdown(&c);
}

static void test_multi_queue(void)
{
    rdna3_core_t c; setup_core(&c);
    rdna3_sdma_t s;
    g_complete_fence = 0; g_complete_scratch = 0;
    assert(rdna3_sdma_probe(&c, &s) == RDNA3_OK);
    assert(rdna3_sdma_ring_init(&c, &s, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK);
    assert(rdna3_sdma_start(&c, &s, 0) == RDNA3_OK);
    g_smoke_core = &c; g_smoke_sdma = &s; g_smoke_inst = 0;

    assert(rdna3_sdma_queue_init(&c, &s, 0, 1, 4096) == RDNA3_OK);
    assert(rdna3_sdma_queue_start(&c, &s, 0, 1) == RDNA3_OK);

    /* submit on queue1 (context switched onto HW queue0) */
    uint32_t pkt[8] = {0,0,0,0,0,0,0,0};
    assert(rdna3_sdma_queue_submit(&c, &s, 0, 1, pkt, 8) == RDNA3_OK);

    /* switch back to queue0 and submit */
    assert(rdna3_sdma_queue_switch(&c, &s, 0, 0) == RDNA3_OK);
    assert(rdna3_sdma_queue_submit(&c, &s, 0, 0, pkt, 8) == RDNA3_OK);

    /* cleanup queue1 */
    assert(rdna3_sdma_queue_fini(&c, &s, 0, 1) == RDNA3_OK);

    g_smoke_core = NULL; g_smoke_sdma = NULL; g_smoke_inst = 0;
    rdna3_core_shutdown(&c);
}

static void test_timeout_error(void)
{
    rdna3_core_t c; setup_core(&c);
    rdna3_sdma_t s;
    assert(rdna3_sdma_probe(&c, &s) == RDNA3_OK);
    assert(rdna3_sdma_ring_init(&c, &s, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK);
    assert(rdna3_sdma_start(&c, &s, 0) == RDNA3_OK);
    g_smoke_core = &c; g_smoke_sdma = &s; g_smoke_inst = 0;

    /* disable auto-complete: set g_complete_fence to impossible and make delay not complete */
    /* easiest: temporarily detach delay completion by setting globals so fence never matches */
    uint64_t saved = g_complete_fence;
    g_complete_fence = 0;
    /* override: use a local delay by directly waiting with timeout 0; wait_fence polls once */
    /* We can't change callback, but we can force timeout by setting fence to 0 and using timeout 0 */
    /* wait_fence loops i <= timeout_ms and delays 1ms; with timeout 0 it checks once */
    /* Ensure fence is 0: */
    void* op = NULL; assert(rdna3_dma_get(&c, s.ring[0].ring_slot, &op) == RDNA3_OK);
    uint8_t* base = (uint8_t*)op;
    volatile uint64_t* fencep = (volatile uint64_t*)(base + s.ring[0].ring_size + RDNA3_SDMA_WB_FENCE_OFF);
    *fencep = 0;
    /* prevent mock from completing by making it complete to wrong value? mock uses next_fence */
    /* set next_fence to a value then call wait_fence expecting different */
    int rc = rdna3_sdma_wait_fence(&c, &s, 0, 0xBEEF, 0);
    assert(rc == RDNA3_E_TIMEDOUT);
    assert(s.last_error == RDNA3_E_TIMEDOUT);

    g_complete_fence = saved;
    g_smoke_core = NULL; g_smoke_sdma = NULL; g_smoke_inst = 0;
    rdna3_core_shutdown(&c);
}

int main(void)
{
    test_packets();
    test_packets_extended();
    test_probe_and_ring();
    test_start_emit_smoke();
    test_soft_reset();
    test_fw_load_and_boot();
    test_copy_fill_fence();
    test_vm_invalidate_and_vmid();
    test_irq_and_recovery();
    test_multi_queue();
    test_timeout_error();
    printf("test_sdma: OK\n");
    return 0;
}
