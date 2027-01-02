/* Host-side test of the rings: BAR2 (doorbell) mapping, ring create/get,
 * wptr/rptr progress, enqueue/dequeue, fencing, timeout and hang detection,
 * interrupt attach/dispatch, destroy.  make test-c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rdna3_core.h"
#include "rdna3_ring.h"

static uint16_t g_cmd;
static int g_doorbell_n;
static uint32_t g_doorbell_val[16];
static int g_fence_writes;
static int g_delay_calls __attribute__((unused));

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
        case 2: *idx = 2; *sz = 2ull << 20; return 0;      /* doorbell BAR (2 MB) */
        case 5: *idx = 5; *sz = 512ull << 10; return 0;
        default: return -1;
    }
}
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) { (void)c; (void)b; (void)o; *v = 0; return 0; }

static int g_live_dma;

static int da(void* c, uint64_t s, void** op, uint64_t* iova) {
    (void)c;
    *op = malloc(s); g_live_dma++;
    *iova = 0x100000ull + (uint64_t)g_live_dma * 0x100000ull;
    return 0;
}
static void df(void* c, void* op) { (void)c; free(op); g_live_dma--; }
static void* dma_cpu(void* c, void* op) { (void)c; return op; }

static int mwr(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c; (void)b;
    if (b == 2) {
        if (o == RDNA3_DOORBELL_REG_OFF) { assert(g_doorbell_n < 16); g_doorbell_val[g_doorbell_n++] = v; return 0; }
        if (o == RDNA3_DOORBELL_FENCE_OFF) { g_fence_writes++; return 0; }
    }
    return 0;
}

static int irq_create(void* c, uint32_t* source) { (void)c; *source = 0xABCD; return 0; }
static void irq_destroy(void* c, uint32_t source) { (void)c; (void)source; }
static void delay_ms(void* c, uint32_t ms) { (void)c; (void)ms; g_delay_calls++; }

int main(void)
{
    rdna3_hal_t h = {
        .ctx = 0,
        .cfg_read16 = cfg_r, .cfg_write16 = cfg_w,
        .bar_info = bar, .mmio_read32 = mr, .mmio_write32 = mwr,
        .dma_alloc = da, .dma_free = df,
        .delay_ms = delay_ms,
        .dma_cpu = dma_cpu,
        .irq_create = irq_create, .irq_destroy = irq_destroy, .irq_dispatch = 0,
    };
    rdna3_core_t core;
    assert(rdna3_core_init(&core, &h) == RDNA3_OK);
    assert(rdna3_core_probe(&core) == RDNA3_OK);
    assert(core.mmio_bar == 5);                 /* the 2 MB doorbell BAR must not be MMIO */

    /* ring-capable IP (GFX, hw id 11) */
    core.ip_valid = 1;
    RDNA3IPEntry e = {};
    e.hwID = RDNA3_RING_HW_GC;
    e.instance = 0;
    e.numBase = 1;
    e.base[0] = 0x1234;
    core.ip[0] = e;
    core.ip_info.numIPs = 1;

    assert(rdna3_ring_find_ip(&core) == 0);

    /* Direct SDMA submission is unsupported on RDNA 3; MES owns queue mapping. */
    RDNA3IPEntry sdma = {};
    sdma.hwID = RDNA3_RING_HW_SDMA0;
    sdma.instance = 0;
    sdma.numBase = 1;
    sdma.base[0] = 0x2000;
    core.ip[1] = sdma;
    core.ip_info.numIPs = 2;
    uint32_t unsupported_index = 0;
    assert(rdna3_ring_create(&core, 1, 4, &unsupported_index) == RDNA3_E_UNSUPP);
    assert(rdna3_ring_find_ip(&core) == 0);

    uint32_t idx = 0;
    assert(rdna3_ring_create(&core, -1, 4, &idx) == RDNA3_OK);
    assert(idx == 0);

    RDNA3Ring r = {};
    assert(rdna3_ring_get(&core, idx, &r) == RDNA3_OK);
    assert(r.used == 1 && r.ip_index == 0 && r.base == 0x1234);
    assert(r.nslots == 4 && r.size == 4 * RDNA3_RING_SLOT_SIZE);
    assert(r.doorbell == 2);                   /* mapped to the doorbell BAR */
    assert(r.flags & kRDNA3RingFlagDoorbell);

    /* enqueue/dequeue round trip */
    assert(rdna3_ring_enqueue(&core, idx, 1, 0x55) == RDNA3_OK);
    RDNA3Ring r2 = {};
    assert(rdna3_ring_get(&core, idx, &r2) == RDNA3_OK);
    assert(r2.wptr == 1);
    assert(g_doorbell_n == 1 && g_doorbell_val[0] == 1);   /* doorbell wrote wptr=1 */
    uint32_t slot = 0, param = 0;
    assert(rdna3_ring_dequeue(&core, idx, &slot, &param, 0) == RDNA3_OK);
    assert(slot == 1 && param == 0x55);
    RDNA3Ring r3 = {};
    assert(rdna3_ring_get(&core, idx, &r3) == RDNA3_OK && r3.rptr == 1);

    /* more enqueues and dequeues */
    assert(rdna3_ring_enqueue(&core, idx, 0, 1) == RDNA3_OK);
    assert(rdna3_ring_enqueue(&core, idx, 2, 2) == RDNA3_OK);
    assert(rdna3_ring_dequeue(&core, idx, &slot, &param, 0) == RDNA3_OK);
    assert(slot == 0 && param == 1);
    assert(rdna3_ring_dequeue(&core, idx, &slot, &param, 0) == RDNA3_OK);
    assert(slot == 2 && param == 2);

    /* fencing */
    assert(rdna3_ring_fence(&core, idx) == RDNA3_OK);
    assert(g_fence_writes == 1);

    /* VMID binding (PM4 indirect buffers of that VM) */
    assert(rdna3_ring_bind_vmid(&core, idx, 3) == RDNA3_OK);
    RDNA3Ring r4 = {};
    assert(rdna3_ring_get(&core, idx, &r4) == RDNA3_OK && r4.vmid == 3);

    /* submit: needs a bound VMID (done above) and a DMA slot big enough for the dwords */
    uint32_t dslot = 0; uint64_t diova = 0;
    assert(rdna3_dma_alloc(&core, 4096, &dslot, &diova) == RDNA3_OK);
    uint32_t head0 = 0, head1 = 0;
    assert(rdna3_ring_head(&core, idx, &head0) == RDNA3_OK);
    int db0 = g_doorbell_n;
    assert(rdna3_ring_submit(&core, idx, dslot, 0) == RDNA3_E_INVAL);          /* no dwords */
    assert(rdna3_ring_submit(&core, idx, dslot, 1025) == RDNA3_E_INVAL);       /* 4100 B > 4096 B slot */
    assert(rdna3_ring_submit(&core, idx, 0xFFFF, 4) == RDNA3_E_INVAL);         /* unknown DMA slot */
    assert(rdna3_ring_submit(&core, 99, dslot, 4) == RDNA3_E_INVAL);           /* bad ring index */
    assert(rdna3_ring_submit(&core, idx, dslot, 1024) == RDNA3_OK);            /* exactly fits */
    assert(rdna3_ring_head(&core, idx, &head1) == RDNA3_OK && head1 == head0 + 1);
    assert(g_doorbell_n == db0 + 1 && g_doorbell_val[g_doorbell_n - 1] == head1);
    assert(rdna3_dma_free(&core, dslot) == RDNA3_E_REJECT); /* in-flight: GPU may still fetch submitted IB */
    assert(rdna3_ring_dequeue(&core, idx, &slot, &param, 0) == RDNA3_OK);
    assert(slot == dslot && param == 1024);                                     /* {dma slot, dwords} */
    assert(rdna3_dma_free(&core, dslot) == RDNA3_OK); /* retired on completion (rptr advanced past submit) */
    /* Re-alloc for remaining negative tests that need a valid non-ring slot. */
    assert(rdna3_dma_alloc(&core, 4096, &dslot, &diova) == RDNA3_OK);
    assert(rdna3_ring_head(&core, 99, &head1) == RDNA3_E_NOENT);               /* unknown ring */
    assert(rdna3_ring_head(&core, idx, NULL) == RDNA3_E_INVAL);
    assert(rdna3_ring_bind_vmid(&core, idx, 16) == RDNA3_E_INVAL);             /* out of range */
    assert(rdna3_ring_bind_vmid(&core, idx, 0xFFFFFFFFu) == RDNA3_E_INVAL);
    assert(rdna3_ring_bind_vmid(&core, idx, 15) == RDNA3_OK);
    assert(rdna3_ring_bind_vmid(&core, idx, 0) == RDNA3_OK);                   /* unbind */
    assert(rdna3_ring_submit(&core, idx, dslot, 4) == RDNA3_E_NOTREADY);
    assert(rdna3_ring_bind_vmid(&core, idx, 3) == RDNA3_OK);
    {   /* a ring's own buffer is not a valid submit slot */
        RDNA3Ring self = {};
        assert(rdna3_ring_get(&core, idx, &self) == RDNA3_OK);
        assert(rdna3_ring_submit(&core, idx, self.slot, 4) == RDNA3_E_INVAL);
    }
    assert(rdna3_dma_free(&core, dslot) == RDNA3_OK);

    /* ring buffer address */
    assert(rdna3_ring_slot_addr(&r4, 0) == r4.iova);
    assert(rdna3_ring_slot_addr(&r4, r4.nslots) == 0);

    /* interrupts: attach via the HAL irq callbacks, dispatch identifies the ring */
    assert(rdna3_ring_irq_attach(&core, idx) == RDNA3_OK);
    RDNA3Ring r5 = {};
    assert(rdna3_ring_get(&core, idx, &r5) == RDNA3_OK);
    assert(r5.irq_source == 0xABCD && r5.irq_index == idx);
    assert(!(r5.flags & kRDNA3RingFlagIrq));
    rdna3_ring_irq_dispatch(&core, 0xABCD, idx);
    assert(rdna3_ring_get(&core, idx, &r5) == RDNA3_OK && (r5.flags & kRDNA3RingFlagIrq));
    core.rings[idx].flags &= ~kRDNA3RingFlagIrq;
    rdna3_ring_irq_dispatch(&core, 0x1234, idx);
    assert(rdna3_ring_get(&core, idx, &r5) == RDNA3_OK && !(r5.flags & kRDNA3RingFlagIrq));
    rdna3_ring_irq_detach(&core, idx);
    assert(rdna3_ring_get(&core, idx, &r5) == RDNA3_OK && !(r5.flags & kRDNA3RingFlagIrq));

    /* hang detection: a 2 slot ring with no producer within the timeout */
    uint32_t idx2 = 1;
    assert(rdna3_ring_create(&core, -1, 2, &idx2) == RDNA3_OK);
    uint32_t s2 = 0, p2 = 0;
    assert(rdna3_ring_dequeue(&core, idx2, &s2, &p2, 5) == RDNA3_E_TIMEDOUT);
    RDNA3Ring r6 = {};
    assert(rdna3_ring_get(&core, idx2, &r6) == RDNA3_OK);
    assert(r6.flags & kRDNA3RingFlagHung);

    /* ring full: a 2 slot ring takes 2 enqueues, the third is NOSPC */
    assert(rdna3_ring_enqueue(&core, idx2, 0, 10) == RDNA3_OK);
    assert(rdna3_ring_enqueue(&core, idx2, 1, 11) == RDNA3_OK);
    assert(rdna3_ring_enqueue(&core, idx2, 0, 12) == RDNA3_E_NOSPC);
    assert(rdna3_ring_enqueue(&core, idx2, 2, 0) == RDNA3_E_INVAL);

    /* destroy */
    rdna3_ring_destroy(&core, idx2);
    rdna3_ring_destroy(&core, idx);
    RDNA3Ring r7 = {};
    assert(rdna3_ring_get(&core, idx, &r7) == RDNA3_E_NOENT);
    assert(core.nrings == 0);
    assert(g_live_dma == 0);

    /* ---- submit / retire / free (mock HAL) ---- */
    {
        uint32_t r0 = 0, r1 = 0;
        uint32_t s0 = 0, s1 = 0;
        uint64_t i0 = 0, i1 = 0;
        uint32_t out_slot = 0, out_param = 0;

        assert(rdna3_ring_create(&core, -1, 4, &r0) == RDNA3_OK);
        assert(rdna3_ring_bind_vmid(&core, r0, 1) == RDNA3_OK);
        assert(rdna3_dma_alloc(&core, 4096, &s0, &i0) == RDNA3_OK);
        assert(rdna3_dma_alloc(&core, 4096, &s1, &i1) == RDNA3_OK);

        /* In-flight submit: FreeDMA must reject until completion is retired. */
        assert(rdna3_ring_submit(&core, r0, s0, 16) == RDNA3_OK);
        assert(rdna3_dma_free(&core, s0) == RDNA3_E_REJECT);
        assert(rdna3_ring_get(&core, r0, &r6) == RDNA3_OK && r6.rptr == 0 && r6.wptr == 1);

        /* Explicit retire before completion is a no-op (rptr not advanced). */
        assert(rdna3_ring_retire(&core, r0) == RDNA3_OK);
        assert(rdna3_dma_free(&core, s0) == RDNA3_E_REJECT);

        /* Completion via consumer advance (rptr/wptr sequence): slot becomes freeable. */
        rdna3_ring_advance(&core, r0, 1);
        assert(rdna3_ring_get(&core, r0, &r6) == RDNA3_OK && r6.rptr == 1);
        assert(rdna3_dma_free(&core, s0) == RDNA3_OK);

        /* Multiple in-flight submissions of the same DMA slot are refcounted. */
        assert(rdna3_dma_alloc(&core, 4096, &s0, &i0) == RDNA3_OK);
        assert(rdna3_ring_submit(&core, r0, s0, 4) == RDNA3_OK);
        assert(rdna3_ring_submit(&core, r0, s0, 8) == RDNA3_OK);
        assert(rdna3_dma_free(&core, s0) == RDNA3_E_REJECT);
        rdna3_ring_advance(&core, r0, 1); /* retires first submit only */
        assert(rdna3_dma_free(&core, s0) == RDNA3_E_REJECT);
        rdna3_ring_advance(&core, r0, 1); /* retires second submit */
        assert(rdna3_dma_free(&core, s0) == RDNA3_OK);

        /* FIFO retirement across different slots; dequeue is a completion signal. */
        assert(rdna3_dma_alloc(&core, 4096, &s0, &i0) == RDNA3_OK);
        assert(rdna3_ring_submit(&core, r0, s0, 4) == RDNA3_OK);
        assert(rdna3_ring_submit(&core, r0, s1, 8) == RDNA3_OK);
        assert(rdna3_dma_free(&core, s0) == RDNA3_E_REJECT);
        assert(rdna3_dma_free(&core, s1) == RDNA3_E_REJECT);
        assert(rdna3_ring_dequeue(&core, r0, &out_slot, &out_param, 0) == RDNA3_OK);
        assert(out_slot == s0 && out_param == 4);
        assert(rdna3_dma_free(&core, s0) == RDNA3_OK);
        assert(rdna3_dma_free(&core, s1) == RDNA3_E_REJECT);
        assert(rdna3_ring_dequeue(&core, r0, &out_slot, &out_param, 0) == RDNA3_OK);
        assert(out_slot == s1 && out_param == 8);
        assert(rdna3_dma_free(&core, s1) == RDNA3_OK);

        /* Teardown safety net: unretired in-flight submissions are released on destroy. */
        assert(rdna3_dma_alloc(&core, 4096, &s0, &i0) == RDNA3_OK);
        assert(rdna3_ring_submit(&core, r0, s0, 4) == RDNA3_OK);
        assert(rdna3_dma_free(&core, s0) == RDNA3_E_REJECT);
        rdna3_ring_destroy(&core, r0);
        assert(rdna3_dma_free(&core, s0) == RDNA3_OK);

        /* Retire is predictable for bad/idle rings. */
        assert(rdna3_ring_retire(&core, 99) == RDNA3_E_NOENT);
        assert(rdna3_ring_create(&core, -1, 4, &r1) == RDNA3_OK);
        assert(rdna3_ring_bind_vmid(&core, r1, 1) == RDNA3_OK);
        assert(rdna3_ring_retire(&core, r1) == RDNA3_OK); /* idle, nothing to retire */
        rdna3_ring_destroy(&core, r1);

        assert(g_live_dma == 0);
    }

    /* Error paths must not advance wptr or ring the doorbell. */
    {
        uint32_t ei = 0;
        uint32_t w0 = 0, w1 = 0;
        int db_before = g_doorbell_n;
        uint32_t dslot = 0; uint64_t diova = 0;
        assert(rdna3_ring_create(&core, -1, 2, &ei) == RDNA3_OK);
        assert(rdna3_ring_head(&core, ei, &w0) == RDNA3_OK);
        assert(rdna3_ring_enqueue(&core, ei, 99, 0) == RDNA3_E_INVAL); /* bad slot */
        assert(rdna3_ring_enqueue(&core, 99, 0, 0) == RDNA3_E_INVAL);   /* bad ring */
        /* submit without VMID must fail cleanly (inactive/not ready for submission) */
        assert(rdna3_dma_alloc(&core, 4096, &dslot, &diova) == RDNA3_OK);
        assert(rdna3_ring_submit(&core, ei, dslot, 4) == RDNA3_E_NOTREADY);
        assert(rdna3_ring_head(&core, ei, &w1) == RDNA3_OK);
        assert(w1 == w0);
        assert(g_doorbell_n == db_before); /* no doorbell on failed ops */
        rdna3_dma_free(&core, dslot);
        rdna3_ring_destroy(&core, ei);
    }

    puts("ring: OK");
    return 0;
}
