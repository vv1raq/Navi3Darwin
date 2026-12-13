/* Host-side test of the core using a mock HAL:  make test-c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "rdna3_core.h"

static uint16_t g_cmd;
static uint32_t g_regs[0x20000];       /* 512 KB */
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

int main(void)
{
    rdna3_hal_t hal = { 0, cfg_r, cfg_w, bar, mr, mw, da, df, 0, 0, 0, 0, 0, 0, 0, 0 };
    rdna3_core_t core;
    assert(rdna3_core_init(&core, &hal) == RDNA3_OK);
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
    assert(rdna3_dma_alloc(&core, 0, &slot, &iova) == RDNA3_E_INVAL);
    assert(rdna3_dma_free(&core, slot) == RDNA3_OK);
    assert(rdna3_dma_free(&core, slot) == RDNA3_E_NOENT);

    for (int i = 0; i < RDNA3_MAX_DMA; i++) assert(rdna3_dma_alloc(&core, 4096, &slot, &iova) == RDNA3_OK);
    assert(rdna3_dma_alloc(&core, 4096, &slot, &iova) == RDNA3_E_NOSPC);
    rdna3_core_shutdown(&core);
    assert(g_live_dma == 0);
    puts("core: OK");
    return 0;
}
