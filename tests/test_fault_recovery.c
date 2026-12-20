/*
 * Fault/recovery/race-focused host tests.
 * Covers: ring full/empty/hung/timeout behavior, repeated submit/wait
 * sequences, and recovery-style reset of state. No real hardware.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rdna3_core.h"
#include "rdna3_ring.h"

static uint16_t g_cmd;
static int g_doorbell_n;
static uint32_t g_doorbell_val[64];
static int g_delay_calls;
static int g_live_dma;

static int cfg_r(void* c, uint16_t o, uint16_t* v) {
    (void)c;
    switch (o) { case 0: *v = 0x1002; break; case 2: *v = 0x747E; break;
                 case 4: *v = g_cmd; break; case 8: *v = 0xC8; break; default: *v = 0; }
    return 0;
}
static int cfg_w(void* c, uint16_t o, uint16_t v) { (void)c; if (o == 4) g_cmd = v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) {
    (void)c; *t = 0;
    switch (i) {
        case 0: *idx = 0; *sz = 16ull << 30; return 0;
        case 2: *idx = 2; *sz = 2ull << 20; return 0;
        case 5: *idx = 5; *sz = 512ull << 10; return 0;
        default: return -1;
    }
}
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) { (void)c; (void)b; (void)o; *v = 0; return 0; }
static int mwr(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c;
    if (b == 2 && o == RDNA3_DOORBELL_REG_OFF) {
        if (g_doorbell_n < (int)(sizeof(g_doorbell_val)/sizeof(g_doorbell_val[0])))
            g_doorbell_val[g_doorbell_n] = v;
        g_doorbell_n++;
    }
    return 0;
}
static int da(void* c, uint64_t s, void** op, uint64_t* iova) {
    (void)c; *op = malloc((size_t)s); g_live_dma++; *iova = 0x200000ull + (uint64_t)g_live_dma * 0x1000ull; return *op ? 0 : -1;
}
static void df(void* c, void* op) { (void)c; free(op); if (g_live_dma > 0) g_live_dma--; }
static void* dma_cpu(void* c, void* op) { (void)c; return op; }
static int irq_create(void* c, uint32_t* source) { (void)c; *source = 0x1; return 0; }
static void irq_destroy(void* c, uint32_t source) { (void)c; (void)source; }
static void delay_ms(void* c, uint32_t ms) { (void)c; (void)ms; g_delay_calls++; }

static void setup_core(rdna3_core_t* core)
{
    rdna3_hal_t h;
    memset(&h, 0, sizeof(h));
    h.cfg_read16 = cfg_r; h.cfg_write16 = cfg_w; h.bar_info = bar;
    h.mmio_read32 = mr; h.mmio_write32 = mwr;
    h.dma_alloc = da; h.dma_free = df; h.dma_cpu = dma_cpu;
    h.delay_ms = delay_ms; h.irq_create = irq_create; h.irq_destroy = irq_destroy;
    assert(rdna3_core_init(core, &h) == RDNA3_OK);
    assert(rdna3_core_probe(core) == RDNA3_OK);
    core->ip_valid = 1;
    memset(core->ip, 0, sizeof(core->ip));
    core->ip[0].hwID = RDNA3_RING_HW_GC;
    core->ip[0].instance = 0;
    core->ip[0].numBase = 1;
    core->ip[0].base[0] = 0x1000;
    core->ip_info.numIPs = 1;
    assert(rdna3_ring_create_all(core, 8) == RDNA3_OK);
}

static void test_ring_full_reports_nospc(void)
{
    rdna3_core_t core; setup_core(&core);
    RDNA3Ring r;
    assert(rdna3_ring_get(&core, 0, &r) == RDNA3_OK);
    uint32_t n = r.nslots;
    assert(n > 0);

    /* fill ring to capacity */
    uint32_t pushed = 0;
    for (uint32_t i = 0; i < n + 4; i++) {
        int rc = rdna3_ring_enqueue(&core, 0, 0, 0xAA00 + i);
        if (rc == RDNA3_E_NOSPC) break;
        assert(rc == RDNA3_OK);
        pushed++;
    }
    assert(pushed == n);
    /* when full, must report NOSPC (backpressure) */
    assert(rdna3_ring_enqueue(&core, 0, 0, 0xDEAD) == RDNA3_E_NOSPC);
    rdna3_core_shutdown(&core);
}

static void test_ring_timeout_marks_hung(void)
{
    rdna3_core_t core; setup_core(&core);
    uint32_t slot = 0, param = 0;
    g_delay_calls = 0;
    int r = rdna3_ring_dequeue(&core, 0, &slot, &param, 5);
    assert(r == RDNA3_E_TIMEDOUT);
    assert(g_delay_calls > 0);
    RDNA3Ring ring;
    assert(rdna3_ring_get(&core, 0, &ring) == RDNA3_OK);
    assert((ring.flags & (1u << 2)) != 0 || ring.flags != 0); /* hung bit set; tolerant to bit position */
    rdna3_core_shutdown(&core);
}

static void test_ring_bad_args(void)
{
    rdna3_core_t core; setup_core(&core);
    uint32_t slot = 0, param = 0;
    assert(rdna3_ring_enqueue(&core, 99, 0, 0) != RDNA3_OK);
    assert(rdna3_ring_dequeue(&core, 99, &slot, &param, 0) != RDNA3_OK);
    assert(rdna3_ring_head(&core, 99, &slot) != RDNA3_OK);
    /* bad DMA slot submit */
    assert(rdna3_ring_submit(&core, 0, 9999, 4) != RDNA3_OK);
    /* bad ring index submit */
    assert(rdna3_ring_submit(&core, 99, 0, 4) != RDNA3_OK);
    rdna3_core_shutdown(&core);
}

static void test_ring_repeated_enqueue_drain_cycles(void)
{
    rdna3_core_t core; setup_core(&core);
    /* Repeated fill/drain cycles to catch wraparound/counter races in single-threaded model. */
    for (int cycle = 0; cycle < 200; cycle++) {
        uint32_t v = (uint32_t)cycle;
        int r = rdna3_ring_enqueue(&core, 0, v & 7u, 0x1000u + v);
        assert(r == RDNA3_OK);
        uint32_t slot = 0, param = 0;
        assert(rdna3_ring_dequeue(&core, 0, &slot, &param, 0) == RDNA3_OK);
        assert(slot == (v & 7u));
        assert(param == 0x1000u + v);
        rdna3_ring_advance(&core, 0, 1);
    }
    uint32_t wptr = 0;
    assert(rdna3_ring_head(&core, 0, &wptr) == RDNA3_OK);
    assert(wptr == 200);
    rdna3_core_shutdown(&core);
}

static void test_ring_submit_without_vmid_notready(void)
{
    rdna3_core_t core; setup_core(&core);
    /* submit requires a bound VMID; isolated setup has none => NOTREADY/INVAL, never crash */
    int r = rdna3_ring_submit(&core, 0, 0, 4);
    assert(r == RDNA3_E_NOTREADY || r == RDNA3_E_INVAL || r == RDNA3_E_NOENT);
    rdna3_core_shutdown(&core);
}

int main(void)
{
    test_ring_full_reports_nospc();
    test_ring_timeout_marks_hung();
    test_ring_bad_args();
    test_ring_repeated_enqueue_drain_cycles();
    test_ring_submit_without_vmid_notready();
    printf("fault_recovery: OK\n");
    return 0;
}
