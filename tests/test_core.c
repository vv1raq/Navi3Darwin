/* Host-side test of the core using a mock HAL:  make test-c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "rdna3_core.h"

static uint16_t g_cmd;
static uint16_t device_id = 0x744C;
static uint32_t g_regs[0x20000];       /* 512 KB */
static int g_live_dma;

static int cfg_r(void* c, uint16_t o, uint16_t* v) {
    (void)c;
    switch (o) { case 0: *v = 0x1002; break; case 2: *v = device_id; break;
                 case 4: *v = g_cmd; break; case 8: *v = 0xC8; break; default: *v = 0; }
    return 0;
}
static int cfg_w(void* c, uint16_t o, uint16_t v) { (void)c; if (o == 4) g_cmd = v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) {
    (void)c; *t = 0;
    switch (i) {
        case 0: *idx = 0; *sz = 16ull << 30; return 0;      /* VRAM */
        case 2: *idx = 2; *sz = 2ull << 20;  return 0;      /* doorbell (2 MB) */
        case 5: *idx = 5; *sz = 512ull << 10; return 0;     /* MMIO */
        default: return -1;
    }
}
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) { (void)c; assert(b == 5); *v = g_regs[o / 4]; return 0; }
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) { (void)c; assert(b == 5); g_regs[o / 4] = v; return 0; }
static int da(void* c, uint64_t s, void** op, uint64_t* iova) { (void)c; *op = malloc(8); *iova = 0x100000 + s; g_live_dma++; return 0; }
static void df(void* c, void* op) { (void)c; free(op); g_live_dma--; }

/* rdna3_bar_write64(): native 64-bit store, or the 32-bit fallback with the low dword last */
static int g_n32, g_n64;
static struct { uint8_t bar; uint32_t off, val; } g_w32[4];
static uint64_t g_v64;
static int mw_log(void* c, uint8_t b, uint32_t o, uint32_t v)
{
    (void)c; assert(g_n32 < 4);
    g_w32[g_n32].bar = b; g_w32[g_n32].off = o; g_w32[g_n32].val = v; g_n32++;
    return 0;
}
static int mw64(void* c, uint8_t b, uint32_t o, uint64_t v) { (void)c; (void)b; (void)o; g_v64 = v; g_n64++; return o == 0x7F8 ? -1 : 0; }

static void test_write64(void)
{
    rdna3_core_t c = {0};
    c.hal.mmio_write32 = mw_log;
    assert(rdna3_bar_write64(&c, 2, 0x118, 0x1122334455667788ull) == RDNA3_OK);
    assert(g_n32 == 2);
    assert(g_w32[0].bar == 2 && g_w32[0].off == 0x11C && g_w32[0].val == 0x11223344u);   /* high first */
    assert(g_w32[1].bar == 2 && g_w32[1].off == 0x118 && g_w32[1].val == 0x55667788u);   /* low last */
    assert(rdna3_bar_write64(&c, 2, 0x11C, 0) == RDNA3_E_INVAL);                          /* 8-byte aligned */
    assert(g_n32 == 2);

    c.hal.mmio_write64 = mw64;                                                            /* native store wins */
    assert(rdna3_bar_write64(&c, 2, 0x118, 0xAABBCCDDEEFF0011ull) == RDNA3_OK);
    assert(g_n64 == 1 && g_v64 == 0xAABBCCDDEEFF0011ull && g_n32 == 2);
    assert(rdna3_bar_write64(&c, 2, 0x7F8, 1) == RDNA3_E_IO);                             /* HAL error is reported */
}

int main(void)
{
    rdna3_hal_t hal = { 0, cfg_r, cfg_w, bar, mr, mw, da, df, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    rdna3_core_t core;
    assert(rdna3_core_init(&core, &hal) == RDNA3_OK);
    assert(rdna3_core_probe_passive(&core) == RDNA3_OK);
    assert(core.info.deviceID == 0x744C && core.mmio_bar == 5 && !g_cmd && !g_live_dma);
    assert(rdna3_mmio_range_valid(16, 12, 4));
    assert(rdna3_mmio_range_valid(16, 8, 8));
    assert(!rdna3_mmio_range_valid(15, 8, 8));
    assert(!rdna3_mmio_range_valid(16, 4, 8));
    assert(!rdna3_mmio_range_valid(3, 0, 4));
    assert(!rdna3_mmio_range_valid(16, UINT32_MAX - 3, 4));
    device_id = 0x747E;
    assert(rdna3_core_probe(&core) == RDNA3_OK);
    assert(core.info.deviceID == 0x747E && core.info.revision == 0xC8);
    assert(core.mmio_bar == 5);                 /* the doorbell BAR2 must not be selected */
    assert((g_cmd & 6) == 6);

    uint32_t v;
    assert(rdna3_reg_write(&core, 0x100, 0xDEADBEEF) == RDNA3_OK);
    assert(rdna3_reg_read(&core, 0x100, &v) == RDNA3_OK && v == 0xDEADBEEF);
    assert(rdna3_reg_read(&core, 0x101, &v) == RDNA3_E_INVAL);          /* unaligned */
    assert(rdna3_reg_read(&core, 512 * 1024, &v) == RDNA3_E_INVAL);     /* out of bounds */

    uint32_t slot; uint64_t iova; void* op;
    assert(rdna3_dma_alloc(&core, 100, &slot, &iova) == RDNA3_OK);
    assert(iova == 0x100000 + 4096);                                    /* rounded up to a page */
    assert(rdna3_dma_get(&core, slot, &op) == RDNA3_OK);
    assert(rdna3_dma_pin(&core, slot) == RDNA3_OK);
    assert(rdna3_dma_free(&core, slot) == RDNA3_E_REJECT); /* active GPU reference */
    assert(rdna3_dma_unpin(&core, slot) == RDNA3_OK);
    assert(rdna3_dma_alloc(&core, 0, &slot, &iova) == RDNA3_E_INVAL);
    assert(rdna3_dma_free(&core, slot) == RDNA3_OK);
    assert(rdna3_dma_free(&core, slot) == RDNA3_E_NOENT);

    uint32_t large[4];
    for (unsigned i = 0; i < 4; i++)
        assert(rdna3_dma_alloc(&core, RDNA3_DMA_MAX_SIZE, &large[i], &iova) == RDNA3_OK);
    assert(rdna3_dma_alloc(&core, 4096, &slot, &iova) == RDNA3_E_NOSPC); /* 1 GiB device-wide */
    for (unsigned i = 0; i < 4; i++) assert(rdna3_dma_free(&core, large[i]) == RDNA3_OK);

    for (int i = 0; i < RDNA3_MAX_DMA; i++) assert(rdna3_dma_alloc(&core, 4096, &slot, &iova) == RDNA3_OK);
    assert(rdna3_dma_alloc(&core, 4096, &slot, &iova) == RDNA3_E_NOSPC);
    rdna3_core_shutdown(&core);
    assert(g_live_dma == 0);
    test_write64();
    puts("core: OK");
    return 0;
}
