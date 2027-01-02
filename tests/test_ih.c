/* Host test of the interrupt handler: vector decoding, OSSSYS/NBIF programming against a mock
 * register file, ring processing (wrap-around, overflow, batch limit), handler dispatch, the
 * default CP/VM handlers and teardown.  make test-c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rdna3_core.h"
#include "rdna3_discovery.h"
#include "rdna3_ih.h"
#include "rdna3_ring.h"

/* ---- mock hardware ---------------------------------------------------------------------- */

#define OSS_BASE   0x1260u          /* dwords */
#define NBIF_B2    0x0D20u
#define GC_BASE    0x2000u
#define R(off)     (OSS_BASE + (off))
#define NBIF(off)  (NBIF_B2 + (off))

static uint32_t g_regs[0x20000];    /* 512 KB BAR5 */
static uint16_t g_cmd;
static int g_live_dma;
static int g_fail_writes;           /* every register write fails */
static int g_ignore_control;

#define CNTL_LOG_MAX 256
static uint32_t g_cntl_log[CNTL_LOG_MAX];
static int g_cntl_n;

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
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) {
    (void)c;
    if (b != 5) { *v = 0; return 0; }
    assert((o >> 2) < sizeof(g_regs) / sizeof(g_regs[0]));
    *v = g_regs[o >> 2];
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c;
    if (b != 5) return 0;                       /* doorbell BAR */
    if (g_fail_writes) return -1;
    if (g_ignore_control && (o >> 2) == R(0x80)) return 0;
    assert((o >> 2) < sizeof(g_regs) / sizeof(g_regs[0]));
    if ((o >> 2) == R(0x80)) { assert(g_cntl_n < CNTL_LOG_MAX); g_cntl_log[g_cntl_n++] = v; }
    g_regs[o >> 2] = v;
    /* a 1 on WPTR_OVERFLOW_CLEAR drops the overflow flag of the WPTR register */
    if ((o >> 2) == R(0x80) && (v >> 31)) g_regs[R(0x84)] &= ~1u;
    return 0;
}
static int da(void* c, uint64_t s, void** op, uint64_t* iova) {
    (void)c;
    static uint64_t next = 0x10000000ull;
    *op = calloc(1, s);
    if (!*op) return RDNA3_E_NOMEM;
    g_live_dma++;
    *iova = next;
    next += (s + 0xFFFFFull) & ~0xFFFFFull;
    return 0;
}
static void df(void* c, void* op) { (void)c; free(op); g_live_dma--; }
static void* dc(void* c, void* op) { (void)c; return op; }

static void put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* ---- the "GPU" side of the ring --------------------------------------------------------- */

static uint32_t g_hw_wptr;

static void hw_emit(rdna3_ih_ring_t* ih, uint8_t client, uint8_t source, uint8_t ring_id,
                    uint8_t vmid, uint16_t pasid, uint32_t c0, uint32_t c1)
{
    uint8_t* e = ih->ring_cpu + (g_hw_wptr & ih->ptr_mask);
    memset(e, 0, RDNA3_IH_ENTRY_SIZE);
    put32(e + 0, ((uint32_t)vmid << 24) | ((uint32_t)ring_id << 16) |
                 ((uint32_t)source << 8) | client);
    put32(e + 4, g_hw_wptr);                    /* timestamp: recognisable */
    put32(e + 12, pasid);
    put32(e + 16, c0);
    put32(e + 20, c1);
    g_hw_wptr = (g_hw_wptr + RDNA3_IH_ENTRY_SIZE) & ih->ptr_mask;
}
static void hw_publish(rdna3_ih_ring_t* ih, uint32_t overflow)
{
    __atomic_store_n(ih->wptr_cpu, g_hw_wptr | overflow, __ATOMIC_RELEASE);
}

/* ---- handlers used by the test ---------------------------------------------------------- */

static int g_seen_n;
static RDNA3IHEntry g_seen[4096];
static void* g_seen_ctx;
static void record(rdna3_core_t* c, void* ctx, const RDNA3IHEntry* e)
{
    (void)c;
    g_seen_ctx = ctx;
    assert(g_seen_n < 4096);
    g_seen[g_seen_n++] = *e;
}
static int g_any_n;
static void count_any(rdna3_core_t* c, void* ctx, const RDNA3IHEntry* e)
{
    (void)c; (void)e;
    (*(int*)ctx)++;
}

/* ---- setup ------------------------------------------------------------------------------ */

static rdna3_core_t core;

static void setup(void)
{
    rdna3_hal_t h = {
        .ctx = 0, .cfg_read16 = cfg_r, .cfg_write16 = cfg_w, .bar_info = bar,
        .mmio_read32 = mr, .mmio_write32 = mw, .dma_alloc = da, .dma_free = df,
        .dma_cpu = dc,
    };
    memset(g_regs, 0, sizeof(g_regs));
    g_cntl_n = 0;
    g_fail_writes = 0;
    g_hw_wptr = 0;
    g_seen_n = 0;
    memset(&core, 0, sizeof(core));
    assert(rdna3_core_init(&core, &h) == RDNA3_OK);
    assert(rdna3_core_probe(&core) == RDNA3_OK);

    core.ip_valid = 1;
    core.ip_info.numIPs = 3;
    core.ip[0].hwID = RDNA3_HWID_OSSSYS; core.ip[0].numBase = 1; core.ip[0].base[0] = OSS_BASE;
    core.ip[1].hwID = RDNA3_HWID_NBIF;   core.ip[1].numBase = 3;
    core.ip[1].base[0] = 0; core.ip[1].base[1] = 0x14; core.ip[1].base[2] = NBIF_B2;
    core.ip[2].hwID = RDNA3_HWID_GC;     core.ip[2].numBase = 1; core.ip[2].base[0] = GC_BASE;
}

static uint32_t expected_cntl(uint32_t ring_size, uint32_t mc_space)
{
    uint32_t bufsz = 0;
    for (uint32_t v = ring_size / 4; v > 1; v >>= 1) bufsz++;
    return 1u | (bufsz << 1) | (1u << 8) | (1u << 16) | (1u << 17) | (1u << 20) | (1u << 21) |
           (mc_space << 28);
}

int main(void)
{
    /* ---- decode ---- */
    uint8_t raw[RDNA3_IH_ENTRY_SIZE] = { 0 };
    put32(raw + 0, 0x80000000u | (0xAu << 24) | (0x34u << 16) | (0x56u << 8) | 0x78u);
    put32(raw + 4, 0x89ABCDEFu);
    put32(raw + 8, 0x80001234u);
    put32(raw + 12, (0x9Au << 16) | 0xBCDEu);
    put32(raw + 16, 0x01020304u);
    put32(raw + 20, 0x11121314u);
    put32(raw + 24, 0x21222324u);
    put32(raw + 28, 0x31323334u);

    RDNA3IHEntry entry;
    assert(rdna3_ih_decode(raw, sizeof(raw), &entry) == 0);
    assert(entry.client_id == 0x78);
    assert(entry.source_id == 0x56);
    assert(entry.ring_id == 0x34);
    assert(entry.vmid == 0xA && entry.vmid_type == 1 && entry.timestamp_type == 1);
    assert(entry.timestamp == 0x123489ABCDEFULL);
    assert(entry.pasid == 0xBCDE && entry.node_id == 0x9A);
    assert(entry.context[0] == 0x01020304u && entry.context[3] == 0x31323334u);
    assert(rdna3_ih_decode(raw, sizeof(raw) - 1, &entry) != 0);
    assert(rdna3_ih_decode(NULL, sizeof(raw), &entry) != 0);
    assert(rdna3_ih_decode(raw, sizeof(raw), NULL) != 0);

    /* ---- init: argument checks, no hardware access ---- */
    setup();
    rdna3_ih_ring_t ih;
    assert(rdna3_ih_init(NULL, &ih, 4096, 0) == RDNA3_E_INVAL);
    assert(rdna3_ih_init(&core, NULL, 4096, 0) == RDNA3_E_INVAL);
    assert(rdna3_ih_init(&core, &ih, 0, 0) == RDNA3_E_INVAL);
    assert(rdna3_ih_init(&core, &ih, 4096 + 32, 0) == RDNA3_E_INVAL);     /* not a power of two */
    assert(rdna3_ih_init(&core, &ih, 2048, 0) == RDNA3_E_INVAL);          /* too small */
    /* doorbell index is now accepted (IH doorbell support). */
    assert(g_live_dma == 0);

    core.ip[0].hwID = 0;                                                  /* no OSSSYS */
    assert(rdna3_ih_init(&core, &ih, 4096, 0) == RDNA3_E_NOENT);
    core.ip[0].hwID = RDNA3_HWID_OSSSYS;
    core.ip[1].numBase = 2;                                               /* NBIF without base 2 */
    assert(rdna3_ih_init(&core, &ih, 4096, 0) == RDNA3_E_DATA);
    core.ip[1].numBase = 3;
    core.hal.dma_cpu = NULL;
    assert(rdna3_ih_init(&core, &ih, 4096, 0) == RDNA3_E_UNSUPP);
    core.hal.dma_cpu = dc;
    assert(g_live_dma == 0);

    assert(rdna3_ih_init(&core, &ih, 4096, 0) == RDNA3_OK);
    assert(ih.valid && !ih.enabled && ih.ring_size == 4096 && ih.ptr_mask == 4095);
    assert(ih.osssys_base == OSS_BASE && ih.nbif_base == NBIF_B2);
    assert(ih.wptr_iova == ih.ring_iova + 4096);
    assert(g_live_dma == 2);
    for (size_t i = 0; i < sizeof(g_regs) / sizeof(g_regs[0]); i++) assert(g_regs[i] == 0);
    assert(rdna3_ih_process(&core, &ih) == RDNA3_E_INVAL);                /* not enabled */
    assert(rdna3_ih_stop(&core, &ih) == RDNA3_OK);                        /* no hardware write */
    assert(g_live_dma == 0 && !ih.valid);
    for (size_t i = 0; i < sizeof(g_regs) / sizeof(g_regs[0]); i++) assert(g_regs[i] == 0);
    assert(rdna3_ih_stop(&core, &ih) == RDNA3_OK);                        /* idempotent */

    /* ---- enable, bus address mode ---- */
    assert(rdna3_ih_init(&core, &ih, 4096, 0) == RDNA3_OK);
    g_regs[NBIF(0xf1)] = 0xFFFFFFFFu;                                     /* both bits set */
    g_regs[R(0x18d)] = 0x00000003u;
    assert(rdna3_ih_enable(&core, &ih) == RDNA3_OK && ih.enabled);
    assert(g_regs[R(0x81)] == (uint32_t)(ih.ring_iova >> 8));
    assert(g_regs[R(0x82)] == (uint32_t)(ih.ring_iova >> 40));
    assert(g_regs[R(0x86)] == (uint32_t)ih.wptr_iova);
    assert(g_regs[R(0x85)] == (uint32_t)(ih.wptr_iova >> 32));
    assert(g_regs[R(0x83)] == 0 && g_regs[R(0x84)] == 0 && g_regs[R(0x87)] == 0);
    assert(g_regs[R(0x80)] == expected_cntl(4096, 2));                    /* bus MC_SPACE, CLEAR=0 */
    assert(g_regs[NBIF(0xf2)] == (uint32_t)(ih.dummy_iova >> 8));
    assert(g_regs[NBIF(0xf1)] == (0xFFFFFFFFu & ~((1u << 0) | (1u << 3))));
    assert(g_regs[R(0x18d)] == (0x3u | (1u << 4)));                       /* GPA enable, rest kept */
    /* OVERFLOW_CLEAR pulses 0 -> 1 -> 0 and the ring is switched on before ENABLE_INTR. */
    {
        int pulse = 0;
        for (int i = 1; i + 1 < g_cntl_n; i++)
            if (!(g_cntl_log[i - 1] >> 31) && (g_cntl_log[i] >> 31) == 1 &&
                (g_cntl_log[i] & 1u) && !(g_cntl_log[i + 1] >> 31) &&
                !(g_cntl_log[i] & (1u << 17)))
                pulse = 1;
        assert(pulse);
    }

    /* ring address checks */
    assert(rdna3_ih_enable(&core, &ih) == RDNA3_OK);                      /* re-enable */
    ih.ring_gpu = 0x00007E0000100080ull;                                  /* not 256-byte aligned */
    assert(rdna3_ih_enable(&core, &ih) == RDNA3_E_INVAL);
    ih.ring_gpu = 1ull << 48;                                             /* above 48 bits */
    assert(rdna3_ih_enable(&core, &ih) == RDNA3_E_INVAL);

    /* ---- enable, GART mode ---- */
    ih.ring_gpu = 0x00007E0000100000ull;
    g_regs[R(0x18d)] = 0;
    assert(rdna3_ih_enable(&core, &ih) == RDNA3_OK);
    assert(rdna3_ih_ring_addr(&ih) == ih.ring_gpu);
    assert(g_regs[R(0x81)] == (uint32_t)(ih.ring_gpu >> 8));
    assert(g_regs[R(0x82)] == (uint32_t)(ih.ring_gpu >> 40) && g_regs[R(0x82)] == 0x7E);
    assert(g_regs[R(0x86)] == (uint32_t)(ih.ring_gpu + 4096));
    assert(g_regs[R(0x85)] == (uint32_t)((ih.ring_gpu + 4096) >> 32));
    assert(g_regs[R(0x80)] == expected_cntl(4096, 4));                    /* GPU VA MC_SPACE */
    assert(g_regs[R(0x18d)] == 0);                                        /* chicken left to the PSP */
    ih.ring_gpu = 0;
    assert(rdna3_ih_enable(&core, &ih) == RDNA3_OK);

    /* ---- processing: handlers, order, wrap-around ---- */
    assert(rdna3_ih_register(&ih, 0x55, 0x10, record, &ih) == RDNA3_OK);
    assert(rdna3_ih_register(&ih, 0x55, 0x10, record, &ih) == RDNA3_E_INVAL);     /* duplicate */
    assert(rdna3_ih_register(&ih, 0x55, 0x11, NULL, &ih) == RDNA3_E_INVAL);
    assert(rdna3_ih_register(&ih, 0x55, 0x1FF, record, &ih) == RDNA3_E_INVAL);    /* bad source */
    assert(rdna3_ih_register(&ih, 0x66, RDNA3_IH_SRC_ANY, count_any, &g_any_n) == RDNA3_OK);

    g_hw_wptr = 0;
    assert(rdna3_ih_process(&core, &ih) == 0);                            /* empty ring */
    assert(g_regs[R(0x83)] == 0 && ih.stats.batches == 0);

    for (uint32_t i = 0; i < 5; i++) hw_emit(&ih, 0x55, 0x10, 0, 1, 100 + i, i, 0);
    hw_emit(&ih, 0x55, 0x99, 0, 0, 0, 0, 0);                              /* wrong source: unhandled */
    hw_emit(&ih, 0x66, 0x01, 0, 0, 0, 0, 0);
    hw_emit(&ih, 0x66, 0x02, 0, 0, 0, 0, 0);
    hw_emit(&ih, 0x77, 0x00, 0, 0, 0, 0, 0);                              /* wrong client: unhandled */
    hw_publish(&ih, 0);
    assert(rdna3_ih_process(&core, &ih) == 9);
    assert(g_seen_n == 5 && g_seen_ctx == &ih && g_any_n == 2);
    for (int i = 0; i < 5; i++) {
        assert(g_seen[i].pasid == 100 + i && g_seen[i].context[0] == (uint32_t)i);
        assert(g_seen[i].vmid == 1 && g_seen[i].timestamp == (uint64_t)i * 32);
    }
    assert(ih.rptr == 9 * 32 && g_regs[R(0x83)] == 9 * 32);
    assert(ih.stats.entries == 9 && ih.stats.batches == 1 && ih.stats.unhandled == 2);
    assert(rdna3_ih_process(&core, &ih) == 0);

    /* Fill past the end of the 4 KB (128 entry) ring: 119 more entries wrap exactly once. */
    g_seen_n = 0;
    for (uint32_t i = 0; i < 119; i++) hw_emit(&ih, 0x55, 0x10, 0, 0, 0, 1000 + i, 0);
    assert(g_hw_wptr == (9u + 119u) % 128u * 32u && g_hw_wptr == 0);
    hw_publish(&ih, 0);                                   /* wptr == 0: all 119 are ahead of rptr */
    assert(rdna3_ih_process(&core, &ih) == 119);
    assert(g_seen_n == 119 && g_seen[0].context[0] == 1000 && g_seen[118].context[0] == 1118);
    assert(ih.rptr == 0 && g_regs[R(0x83)] == 0);

    g_seen_n = 0;                                         /* a batch that crosses the end */
    for (uint32_t i = 0; i < 40; i++) hw_emit(&ih, 0x55, 0x10, 0, 0, 0, 2000 + i, 0);
    hw_publish(&ih, 0);
    assert(rdna3_ih_process(&core, &ih) == 40 && g_seen[39].context[0] == 2039);
    for (uint32_t i = 0; i < 100; i++) hw_emit(&ih, 0x55, 0x10, 0, 0, 0, 3000 + i, 0);
    hw_publish(&ih, 0);                                   /* 40 + 100 = 140 > 128: wraps */
    g_seen_n = 0;
    assert(rdna3_ih_process(&core, &ih) == 100);
    assert(g_seen[0].context[0] == 3000 && g_seen[99].context[0] == 3099);
    assert(ih.rptr == g_hw_wptr);

    /* ---- overflow ---- */
    {
        uint64_t ov = ih.stats.overflows;
        for (uint32_t i = 0; i < 128; i++) hw_emit(&ih, 0x55, 0x10, 0, 0, 0, 5000 + i, 0);
        /* the hardware wrapped over unread vectors: flag in the writeback and in the register */
        hw_publish(&ih, 1);
        g_regs[R(0x84)] = g_hw_wptr | 1u;
        g_cntl_n = 0;
        g_seen_n = 0;
        int n = rdna3_ih_process(&core, &ih);
        assert(n == 127);                                 /* the oldest survivor follows wptr */
        assert(ih.stats.overflows == ov + 1);
        assert(g_seen[126].context[0] == 5127 && g_seen[0].context[0] == 5001);
        assert(g_cntl_n >= 2 && (g_cntl_log[g_cntl_n - 2] >> 31) == 1 &&
               (g_cntl_log[g_cntl_n - 1] >> 31) == 0);    /* CLEAR pulsed on, then off */
        /* the register had the flag but the writeback does not: no overflow */
        hw_emit(&ih, 0x55, 0x10, 0, 0, 0, 1, 0);
        hw_publish(&ih, 1);
        g_regs[R(0x84)] = g_hw_wptr;                      /* register: no overflow */
        assert(rdna3_ih_process(&core, &ih) == 1 && ih.stats.overflows == ov + 1);
    }

    /* ---- batch limit ---- */
    assert(rdna3_ih_stop(&core, &ih) == RDNA3_OK);
    assert(rdna3_ih_init(&core, &ih, 64u << 10, 0) == RDNA3_OK);      /* 2048 vectors */
    assert(rdna3_ih_register(&ih, 0x55, 0x10, record, &ih) == RDNA3_OK);
    assert(rdna3_ih_enable(&core, &ih) == RDNA3_OK);
    g_hw_wptr = 0; g_seen_n = 0;
    for (uint32_t i = 0; i < 2000; i++) hw_emit(&ih, 0x55, 0x10, 0, 0, 0, i, 0);
    hw_publish(&ih, 0);
    assert(rdna3_ih_process(&core, &ih) == (int)RDNA3_IH_MAX_BATCH);
    assert(g_regs[R(0x83)] == RDNA3_IH_MAX_BATCH * 32u);                 /* rptr published anyway */
    assert(rdna3_ih_process(&core, &ih) == 2000 - (int)RDNA3_IH_MAX_BATCH);
    assert(g_seen_n == 2000 && g_seen[1999].context[0] == 1999);

    /* ---- handler table limit ---- */
    {
        rdna3_ih_ring_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        for (uint32_t i = 0; i < RDNA3_IH_MAX_HANDLERS; i++)
            assert(rdna3_ih_register(&tmp, 1, (uint16_t)i, count_any, NULL) == RDNA3_OK);
        assert(rdna3_ih_register(&tmp, 2, 0, count_any, NULL) == RDNA3_E_NOSPC);
    }

    /* ---- default handlers and the ring flags ---- */
    assert(rdna3_ih_stop(&core, &ih) == RDNA3_OK);
    assert(rdna3_ring_create_all(&core, 16) == RDNA3_OK && core.nrings == 1);
    assert(core.rings[0].ip_index == 2);
    assert(rdna3_ih_init(&core, &ih, 4096, 0) == RDNA3_OK);
    assert(rdna3_ih_install_default_handlers(&ih) == RDNA3_OK);
    assert(rdna3_ih_install_default_handlers(&ih) == RDNA3_E_INVAL);     /* already installed */
    assert(rdna3_ih_enable(&core, &ih) == RDNA3_OK);
    g_hw_wptr = 0;

    hw_emit(&ih, RDNA3_IH_CLIENT_GRBM_CP, RDNA3_IH_SRC_CP_EOP, 0x04, 0, 0, 0, 0);   /* ME 1 */
    hw_emit(&ih, RDNA3_IH_CLIENT_GRBM_CP, RDNA3_IH_SRC_CP_EOP, 0x0C, 0, 0, 0, 0);   /* ME 3 (MES) */
    hw_publish(&ih, 0);
    assert(rdna3_ih_process(&core, &ih) == 2);
    assert(ih.stats.cp_eop == 2 && !(core.rings[0].flags & kRDNA3RingFlagIrq));

    hw_emit(&ih, RDNA3_IH_CLIENT_GRBM_CP, RDNA3_IH_SRC_CP_EOP, 0x00, 0, 0, 0, 0);   /* gfx ring */
    hw_publish(&ih, 0);
    assert(rdna3_ih_process(&core, &ih) == 1);
    assert(ih.stats.cp_eop == 3 && (core.rings[0].flags & kRDNA3RingFlagIrq));
    assert(!(core.rings[0].flags & kRDNA3RingFlagHung));

    hw_emit(&ih, RDNA3_IH_CLIENT_GRBM_CP, RDNA3_IH_SRC_CP_PRIV_REG, 0, 0, 0, 0, 0);
    hw_publish(&ih, 0);
    assert(rdna3_ih_process(&core, &ih) == 1);
    assert(ih.stats.cp_faults == 1 && ih.stats.last_cp_fault_source == RDNA3_IH_SRC_CP_PRIV_REG);
    assert(core.rings[0].flags & kRDNA3RingFlagHung);

    hw_emit(&ih, RDNA3_IH_CLIENT_GFX, RDNA3_IH_SRC_VM_FAULT, 0, 2, 7, 0x12345, 0xA3);
    hw_publish(&ih, 0);
    assert(rdna3_ih_process(&core, &ih) == 1);
    assert(ih.stats.vm_faults == 1 && ih.stats.last_vm_fault_hub == 0);
    assert(ih.stats.last_vm_fault_addr == ((0x12345ull << 12) | (0x3ull << 44)));
    assert(ih.stats.last_vm_fault_pasid == 7 && ih.stats.last_vm_fault_vmid == 2);

    hw_emit(&ih, RDNA3_IH_CLIENT_VMC, RDNA3_IH_SRC_VM_FAULT, 0, 5, 9, 0x1, 0);
    hw_emit(&ih, 0x07, 0x09, 0, 0, 0, 0, 0);                                         /* RLC: nobody */
    hw_publish(&ih, 0);
    assert(rdna3_ih_process(&core, &ih) == 2);
    assert(ih.stats.vm_faults == 2 && ih.stats.last_vm_fault_hub == 1 &&
           ih.stats.last_vm_fault_addr == 0x1000 && ih.stats.unhandled == 1);

    /* ---- doorbell mode (ring0) ---- */
    {
        rdna3_ih_ring_t db;
        memset(&db, 0, sizeof(db));
        assert(rdna3_ih_init(&core, &db, 4096, 0x10) == RDNA3_OK);
        assert(db.doorbell_index == 0x10);
        assert(rdna3_ih_enable(&core, &db) == RDNA3_OK);
        assert((g_regs[R(0x87)] & (1u << 28)) != 0);
        assert((g_regs[R(0x87)] & 0x03FFFFFFu) == 0x10u);
        g_seen_n = 0;
        assert(rdna3_ih_register(&db, 0x55, 0x10, record, &db) == RDNA3_OK);
        /* emit on db ring */
        uint8_t* e = db.ring_cpu;
        memset(e, 0, RDNA3_IH_ENTRY_SIZE);
        put32(e + 0, (0u<<24) | (0u<<16) | (0x10u<<8) | 0x55u);
        put32(e + 16, 77);
        __atomic_store_n(db.wptr_cpu, 32u, __ATOMIC_RELEASE);
        assert(rdna3_ih_process(&core, &db) == 1);
        assert(g_seen_n == 1 && g_seen[0].context[0] == 77);
        assert(rdna3_ih_stop(&core, &db) == RDNA3_OK);
    }

    /* ---- ring1 (retry) init/enable/process/teardown ---- */
    {
        rdna3_ih_ring_t r1;
        memset(&r1, 0, sizeof(r1));
        assert(rdna3_ih_init(&core, &r1, 4096, 0) == RDNA3_OK);
        assert(rdna3_ih_init_ring1(&core, &r1, 4096, 0) == RDNA3_OK);
        assert(r1.ring1_valid && r1.ring1_size == 4096);
        r1.ring_gpu = 0x00007E0000100000ull;
        assert(rdna3_ih_enable(&core, &r1) == RDNA3_E_INVAL);
        assert(!r1.programmed && !r1.ring1_programmed);
        r1.ring_gpu = 0;
        assert(rdna3_ih_enable(&core, &r1) == RDNA3_OK);
        assert(r1.enabled && r1.ring1_enabled);
        g_seen_n = 0;
        assert(rdna3_ih_install_default_handlers(&r1) == RDNA3_OK);
        uint8_t* e = r1.ring1_cpu;
        memset(e, 0, RDNA3_IH_ENTRY_SIZE);
        put32(e + 0, (1u<<24) /*vmid*/ | (1u<<16) /*ring_id*/ | (0u<<8) | 0x0Au /*client*/);
        put32(e + 12, 0x55); /* pasid */
        put32(e + 16, 0x11223344u);
        put32(e + 20, 0x1u);
        __atomic_store_n(r1.ring1_wptr_cpu, 32u, __ATOMIC_RELEASE);
        assert(rdna3_ih_process(&core, &r1) == 1);
        assert(r1.stats.vm_faults == 1);
        assert(r1.stats.vm_fault_retries >= 1);
        assert(r1.stats.last_vm_fault_vmid == 1);
        assert(rdna3_ih_stop(&core, &r1) == RDNA3_OK);
        assert(!r1.valid && !r1.ring1_valid);
    }

    /* ---- SDMA / MES handlers ---- */
    {
        rdna3_ih_ring_t h;
        memset(&h, 0, sizeof(h));
        assert(rdna3_ih_init(&core, &h, 4096, 0) == RDNA3_OK);
        assert(rdna3_ih_install_default_handlers(&h) == RDNA3_OK);
        assert(rdna3_ih_enable(&core, &h) == RDNA3_OK);
        g_hw_wptr = 0;
        /* manually emit into ring0 of h */
        uint8_t* e0 = h.ring_cpu;
        memset(e0, 0, RDNA3_IH_ENTRY_SIZE);
        put32(e0 + 0, 0x01u); /* SDMA0 client, source 0 */
        uint8_t* e1 = h.ring_cpu + RDNA3_IH_ENTRY_SIZE;
        memset(e1, 0, RDNA3_IH_ENTRY_SIZE);
        put32(e1 + 0, 0x13u); /* MES client */
        __atomic_store_n(h.wptr_cpu, 64u, __ATOMIC_RELEASE);
        assert(rdna3_ih_process(&core, &h) == 2);
        assert(h.stats.sdma_irqs == 1);
        assert(h.stats.mes_irqs == 1);
        assert(rdna3_ih_stop(&core, &h) == RDNA3_OK);
    }

    /* ---- ring flag helper ---- */
    assert(rdna3_ring_flag_hw(&core, RDNA3_RING_HW_GC, 0) == 1);
    assert(rdna3_ring_flag_hw(&core, RDNA3_RING_HW_SDMA0, kRDNA3RingFlagIrq) == 0);
    assert(rdna3_ring_flag_hw(NULL, RDNA3_RING_HW_GC, 1) == 0);

    /* ---- retry CAM: dedupe / ack / replay / clear ---- */
    {
        rdna3_ih_ring_t r1;
        memset(&r1, 0, sizeof(r1));
        assert(rdna3_ih_init(&core, &r1, 4096, 0) == RDNA3_OK);
        assert(rdna3_ih_init_ring1(&core, &r1, 4096, 0) == RDNA3_OK);
        assert(rdna3_ih_install_default_handlers(&r1) == RDNA3_OK);
        assert(rdna3_ih_enable(&core, &r1) == RDNA3_OK);

        /* two identical retry faults must not create duplicate pending CAM work */
        for (int rep = 0; rep < 2; rep++) {
            uint8_t* e = r1.ring1_cpu + (rep * RDNA3_IH_ENTRY_SIZE);
            memset(e, 0, RDNA3_IH_ENTRY_SIZE);
            put32(e + 0, (3u<<24) /*vmid*/ | (1u<<16) /*ring_id*/ | (0u<<8) | RDNA3_IH_CLIENT_VMC);
            put32(e + 12, 0x77); /* pasid */
            put32(e + 16, 0xCAFEBABEu); /* addr low */
            put32(e + 20, 0x2u);        /* addr high nibble */
        }
        __atomic_store_n(r1.ring1_wptr_cpu, 64u, __ATOMIC_RELEASE);
        assert(rdna3_ih_process(&core, &r1) == 2);
        assert(r1.stats.vm_faults == 2);
        assert(r1.stats.vm_fault_retries == 2);
        assert(rdna3_ih_retry_cam_pending(&r1) == 1); /* deduped */
        rdna3_ih_retry_cam_t snap[4] = {};
        assert(rdna3_ih_retry_cam_snapshot(&r1, snap, 4) == 1);
        assert(snap[0].valid && snap[0].acked && !snap[0].replayed);
        assert(snap[0].hub == 1 && snap[0].vmid == 3 && snap[0].pasid == 0x77);
        assert(snap[0].addr == ((uint64_t)0xCAFEBABEu << 12 | ((uint64_t)0x2u << 44)));

        /* a different fault becomes a second pending entry */
        uint8_t* e2 = r1.ring1_cpu + 64;
        memset(e2, 0, RDNA3_IH_ENTRY_SIZE);
        put32(e2 + 0, (4u<<24) | (1u<<16) | (0u<<8) | RDNA3_IH_CLIENT_GFX);
        put32(e2 + 12, 0x88);
        put32(e2 + 16, 0x1000u);
        put32(e2 + 20, 0x0u);
        __atomic_store_n(r1.ring1_wptr_cpu, 96u, __ATOMIC_RELEASE);
        assert(rdna3_ih_process(&core, &r1) == 1);
        assert(rdna3_ih_retry_cam_pending(&r1) == 2);

        /* replay one, then replay all remaining */
        assert(rdna3_ih_retry_cam_replay_one(&r1, 0) == 1);
        assert(rdna3_ih_retry_cam_pending(&r1) == 1);
        assert(rdna3_ih_retry_cam_replay_one(&r1, 0) == 0); /* already replayed entry skipped by snapshot position */
        uint32_t replayed = rdna3_ih_retry_cam_replay_all(&r1);
        assert(replayed == 1);
        assert(rdna3_ih_retry_cam_pending(&r1) == 0);
        assert(r1.stats.retry_cam_serviced >= 2);

        /* clear */
        uint8_t* e3 = r1.ring1_cpu + 96;
        memset(e3, 0, RDNA3_IH_ENTRY_SIZE);
        put32(e3 + 0, (5u<<24) | (1u<<16) | (0u<<8) | RDNA3_IH_CLIENT_GFX);
        put32(e3 + 12, 0x99);
        put32(e3 + 16, 0x2000u);
        __atomic_store_n(r1.ring1_wptr_cpu, 128u, __ATOMIC_RELEASE);
        assert(rdna3_ih_process(&core, &r1) == 1);
        assert(rdna3_ih_retry_cam_pending(&r1) == 1);
        assert(rdna3_ih_retry_cam_clear_one(&r1, 0) == 1);
        assert(rdna3_ih_retry_cam_pending(&r1) == 0);
        rdna3_ih_retry_cam_clear_all(&r1);
        assert(rdna3_ih_retry_cam_pending(&r1) == 0);

        assert(rdna3_ih_stop(&core, &r1) == RDNA3_OK);
    }

    /* ---- MMHUB + GFXHUB fault status read/clear ---- */
    {
        /* Simulate latched fault status in both hub blocks. */
        const uint32_t mmhub_base = 0x3000u;
        core.ip[3].hwID = RDNA3_HWID_MMHUB;
        core.ip[3].numBase = 1;
        core.ip[3].base[0] = mmhub_base;
        core.ip_info.numIPs = 4;

        uint32_t gfx_reg = (GC_BASE + 0x00066Cu);
        uint32_t mm_reg  = (mmhub_base + 0x00066Cu);
        g_regs[gfx_reg] = 0xA5A50001u;
        g_regs[mm_reg]  = 0x5A5A0002u;
        uint32_t st_g = rdna3_ih_read_l2_fault_status(&core, 0);
        uint32_t st_m = rdna3_ih_read_l2_fault_status(&core, 1);
        assert(st_g == 0xA5A50001u);
        assert(st_m == 0x5A5A0002u);
        /* W1C: register was written back with read value */
        assert(g_regs[gfx_reg] == 0xA5A50001u);
        assert(g_regs[mm_reg]  == 0x5A5A0002u);

        /* clear-all helper reads/clears both and updates stats */
        g_regs[gfx_reg] = 0x11u;
        g_regs[mm_reg]  = 0x22u;
        rdna3_ih_ring_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        uint32_t both = rdna3_ih_read_clear_both_fault_status(&core, &tmp);
        assert(both == 0x3u);
        assert(tmp.stats.last_gfxhub_fault_status == 0x11u);
        assert(tmp.stats.last_mmhub_fault_status == 0x22u);

        /* restore IP table */
        memset(&core.ip[3], 0, sizeof(core.ip[3]));
        core.ip_info.numIPs = 3;
    }

    /* ---- doorbell BAR2/fallback diagnostics ---- */
    {
        rdna3_ih_ring_t db;
        memset(&db, 0, sizeof(db));
        /* No doorbell BAR classified in core => fallback expected. */
        core.doorbell_bar = 0xFF;
        core.doorbell_bar_size = 0;
        assert(rdna3_ih_init(&core, &db, 4096, 0x20) == RDNA3_OK);
        assert(rdna3_ih_enable(&core, &db) == RDNA3_OK);
        assert(db.stats.doorbell_fallback == 1);
        assert(db.stats.doorbell_mode == 1);
        assert(rdna3_ih_stop(&core, &db) == RDNA3_OK);

        /* Valid BAR2 mapping => no fallback. */
        memset(&db, 0, sizeof(db));
        core.doorbell_bar = 2;
        core.doorbell_bar_size = 2ull << 20;
        assert(rdna3_ih_init(&core, &db, 4096, 0x20) == RDNA3_OK);
        assert(rdna3_ih_enable(&core, &db) == RDNA3_OK);
        assert(db.stats.doorbell_fallback == 0);
        assert(db.stats.doorbell_mode == 1);
        /* process writes doorbell; should remain stable */
        g_seen_n = 0;
        assert(rdna3_ih_register(&db, 0x66, 0x01, record, &db) == RDNA3_OK);
        uint8_t* e = db.ring_cpu;
        memset(e, 0, RDNA3_IH_ENTRY_SIZE);
        put32(e + 0, (0u<<24) | (0u<<16) | (0x01u<<8) | 0x66u);
        __atomic_store_n(db.wptr_cpu, 32u, __ATOMIC_RELEASE);
        assert(rdna3_ih_process(&core, &db) == 1);
        assert(db.stats.doorbell_fallback == 0);
        assert(rdna3_ih_stop(&core, &db) == RDNA3_OK);
        core.doorbell_bar = 0xFF;
        core.doorbell_bar_size = 0;
    }

    /* ---- overflow/flood are bounded (no infinite loop) ---- */
    {
        rdna3_ih_ring_t ov;
        memset(&ov, 0, sizeof(ov));
        assert(rdna3_ih_init(&core, &ov, 4096, 0) == RDNA3_OK);
        assert(rdna3_ih_enable(&core, &ov) == RDNA3_OK);
        /* simulate overflow: wptr has overflow bit */
        __atomic_store_n(ov.wptr_cpu, (1u << 0), __ATOMIC_RELEASE); /* WPTR_RB_OVERFLOW */
        g_regs[R(0x84)] = (1u << 0); /* wptr reg overflow */
        int n = rdna3_ih_process(&core, &ov);
        assert(n >= 0);
        assert(ov.stats.overflows >= 1);
        (void)ov.stats.batches;
        /* storm threshold is bounded by MAX_BATCH; repeated process() must not loop forever */
        for (int i = 0; i < 8; i++) {
            int n2 = rdna3_ih_process(&core, &ov);
            assert(n2 >= 0 && n2 <= (int)RDNA3_IH_MAX_BATCH);
        }
        assert(rdna3_ih_stop(&core, &ov) == RDNA3_OK);
    }

    /* ---- fault from each source ---- */
    {
        rdna3_ih_ring_t fs;
        memset(&fs, 0, sizeof(fs));
        assert(rdna3_ih_init(&core, &fs, 4096, 0) == RDNA3_OK);
        assert(rdna3_ih_install_default_handlers(&fs) == RDNA3_OK);
        assert(rdna3_ih_enable(&core, &fs) == RDNA3_OK);
        /* CP EOP */
        uint8_t* e = fs.ring_cpu;
        memset(e, 0, RDNA3_IH_ENTRY_SIZE * 4);
        put32(e + 0, (0u<<24) | (0u<<16) | (RDNA3_IH_SRC_CP_EOP<<8) | RDNA3_IH_CLIENT_GRBM_CP);
        /* CP bad opcode */
        uint8_t* e1 = e + RDNA3_IH_ENTRY_SIZE;
        put32(e1 + 0, (0u<<24) | (0u<<16) | (RDNA3_IH_SRC_CP_BAD_OPCODE<<8) | RDNA3_IH_CLIENT_GRBM_CP);
        /* SDMA0 */
        uint8_t* e2 = e + RDNA3_IH_ENTRY_SIZE * 2;
        put32(e2 + 0, (0u<<24) | (0u<<16) | (0u<<8) | RDNA3_IH_CLIENT_SDMA0);
        /* MES */
        uint8_t* e3 = e + RDNA3_IH_ENTRY_SIZE * 3;
        put32(e3 + 0, (0u<<24) | (0u<<16) | (7u<<8) | RDNA3_IH_CLIENT_MES);
        __atomic_store_n(fs.wptr_cpu, (uint32_t)(RDNA3_IH_ENTRY_SIZE * 4), __ATOMIC_RELEASE);
        assert(rdna3_ih_process(&core, &fs) == 4);
        assert(fs.stats.cp_eop == 1);
        assert(fs.stats.cp_faults == 1);
        assert(fs.stats.sdma_irqs == 1);
        assert(fs.stats.last_sdma_client == RDNA3_IH_CLIENT_SDMA0);
        assert(fs.stats.mes_irqs == 1);
        assert(fs.stats.last_mes_source == 7);
        assert(rdna3_ih_stop(&core, &fs) == RDNA3_OK);
    }

    /* ---- teardown ---- */
    assert(rdna3_ih_disable(&core, &ih) == RDNA3_OK && !ih.enabled);
    assert(!(g_regs[R(0x80)] & 1u) && !(g_regs[R(0x80)] & (1u << 17)));
    assert(g_regs[R(0x83)] == 0 && g_regs[R(0x84)] == 0);
    assert(rdna3_ih_process(&core, &ih) == RDNA3_E_INVAL);

    assert(rdna3_ih_enable(&core, &ih) == RDNA3_OK);
    int dma_before = g_live_dma;
    g_ignore_control = 1;
    assert(rdna3_ih_stop(&core, &ih) == RDNA3_E_IO);
    assert(g_live_dma == dma_before && ih.enabled && ih.programmed);
    g_ignore_control = 0;
    uint32_t saved_control = g_regs[R(0x80)];
    g_regs[R(0x80)] = 0xffffffffu;
    assert(rdna3_ih_stop(&core, &ih) == RDNA3_E_IO);
    assert(g_regs[R(0x80)] == 0xffffffffu && g_live_dma == dma_before);
    g_regs[R(0x80)] = saved_control;
    g_fail_writes = 1;                                    /* the IH cannot be switched off */
    assert(rdna3_ih_stop(&core, &ih) == RDNA3_E_IO);
    assert(g_live_dma == dma_before && ih.valid);         /* memory kept, GPU may still write */
    g_fail_writes = 0;
    assert(rdna3_ih_stop(&core, &ih) == RDNA3_OK);
    assert(g_live_dma == dma_before - 2 && !ih.valid);

    /* failed enable leaves the ring off */
    assert(rdna3_ih_init(&core, &ih, 4096, 0) == RDNA3_OK);
    g_fail_writes = 1;
    assert(rdna3_ih_enable(&core, &ih) == RDNA3_E_IO && !ih.enabled);
    g_fail_writes = 0;
    assert(rdna3_ih_stop(&core, &ih) == RDNA3_OK);

    rdna3_core_shutdown(&core);
    assert(g_live_dma == 0);

    puts("ih: OK");
    return 0;
}
