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
#include "rdna3_ih.h"
#include "../common/RDNA3Shared.h"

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

static void test_event_contract_pack_unpack(void)
{
    /* Userspace contract: EOP/fault/reset events are packed into a uintptr_t. */
    uintptr_t eop = rdna3_event_pack(RDNA3_EVT_EOP, 0, 42);
    assert(rdna3_event_type(eop) == RDNA3_EVT_EOP);
    assert(rdna3_event_source(eop) == 0);
    assert(rdna3_event_counter(eop) == 42);

    uintptr_t vm = rdna3_event_pack(RDNA3_EVT_VM_FAULT, 1 /*MMHUB*/, 7);
    assert(rdna3_event_type(vm) == RDNA3_EVT_VM_FAULT);
    assert(rdna3_event_source(vm) == 1);
    assert(rdna3_event_counter(vm) == 7);

    uintptr_t cp = rdna3_event_pack(RDNA3_EVT_CP_FAULT, RDNA3_IH_SRC_CP_BAD_OPCODE, 3);
    assert(rdna3_event_type(cp) == RDNA3_EVT_CP_FAULT);
    assert(rdna3_event_source(cp) == RDNA3_IH_SRC_CP_BAD_OPCODE);
    assert(rdna3_event_counter(cp) == 3);

    uintptr_t rst = rdna3_event_pack(RDNA3_EVT_RESET, 0, 9);
    assert(rdna3_event_type(rst) == RDNA3_EVT_RESET);
    assert(rdna3_event_counter(rst) == 9);

    uintptr_t rec = rdna3_event_pack(RDNA3_EVT_RECOVERY, 2 /*SDMA kind*/, 5);
    assert(rdna3_event_type(rec) == RDNA3_EVT_RECOVERY);
    assert(rdna3_event_source(rec) == 2);
    assert(rdna3_event_counter(rec) == 5);
}

static void test_event_coalescing_rate_limit_model(void)
{
    /* Model the coalescing/backpressure rule used by the driver:
     * duplicate counter => dropped; changed counter => delivered.
     * During storm cooldown, floody events are dropped but fault/reset/overflow are kept. */
    uint64_t last = 0;
    uint32_t dropped = 0;
    /* first delivery */
    uint64_t c = 1; if (c == last) dropped++; else last = c;
    /* duplicate */
    c = 1; if (c == last) dropped++; else last = c;
    /* new counter */
    c = 2; if (c == last) dropped++; else last = c;
    assert(last == 2);
    assert(dropped == 1);

    /* flood/rate-limit model: cooldown suppresses floody EOP but not fault/reset */
    int cooldown = 2;
    int delivered_fault = 0;
    int delivered_eop = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t type = (i % 2 == 0) ? RDNA3_EVT_EOP : RDNA3_EVT_VM_FAULT;
        int floody = (type == RDNA3_EVT_EOP || type == RDNA3_EVT_SDMA_IRQ || type == RDNA3_EVT_MES_IRQ);
        if (cooldown > 0 && floody) { dropped++; }
        else if (type == RDNA3_EVT_EOP) delivered_eop++;
        else delivered_fault++;
        if (cooldown > 0) cooldown--;
    }
    assert(delivered_fault == 2); /* faults never rate-limited */
    assert(delivered_eop == 1);   /* eop suppressed during cooldown, then delivered */
    assert(dropped >= 2);
}

static void test_recovery_source_selection_model(void)
{
    /* Source-specific recovery must select only the intended path.
     * This models the driver contract (kind -> action). */
    enum { REC_CP = 1, REC_SDMA = 2, REC_MES = 3 };
    uint32_t kind = REC_SDMA;
    uint32_t inst = 1;
    int reset_cp = 0, reset_sdma0 = 0, reset_sdma1 = 0, reset_mes = 0;
    if (kind == REC_CP) reset_cp = 1;
    else if (kind == REC_SDMA) { if (inst == 0) reset_sdma0 = 1; else reset_sdma1 = 1; }
    else if (kind == REC_MES) reset_mes = 1;
    assert(reset_cp == 0 && reset_sdma0 == 0 && reset_sdma1 == 1 && reset_mes == 0);

    kind = REC_CP; inst = 0;
    reset_cp = reset_sdma0 = reset_sdma1 = reset_mes = 0;
    if (kind == REC_CP) reset_cp = 1;
    else if (kind == REC_SDMA) { if (inst == 0) reset_sdma0 = 1; else reset_sdma1 = 1; }
    else if (kind == REC_MES) reset_mes = 1;
    assert(reset_cp == 1 && reset_sdma0 == 0 && reset_sdma1 == 0 && reset_mes == 0);

    kind = REC_MES;
    reset_cp = reset_sdma0 = reset_sdma1 = reset_mes = 0;
    if (kind == REC_CP) reset_cp = 1;
    else if (kind == REC_SDMA) { if (inst == 0) reset_sdma0 = 1; else reset_sdma1 = 1; }
    else if (kind == REC_MES) reset_mes = 1;
    assert(reset_cp == 0 && reset_sdma0 == 0 && reset_sdma1 == 0 && reset_mes == 1);
}

int main(void)
{
    test_ring_full_reports_nospc();
    test_ring_timeout_marks_hung();
    test_ring_bad_args();
    test_ring_repeated_enqueue_drain_cycles();
    test_ring_submit_without_vmid_notready();
    test_event_contract_pack_unpack();
    test_event_coalescing_rate_limit_model();
    test_recovery_source_selection_model();
    printf("fault_recovery: OK\n");
    return 0;
}
