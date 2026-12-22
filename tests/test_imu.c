/* Direct IMU load/start against a mock register file. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "rdna3_core.h"
#include "rdna3_gfx.h"

#define R(x) (0x1000u + (x)) /* gc_base1 = 0x1000 */

static uint32_t regs[0x8000], iram[8], dram[8];
static int ni, nd, stuck;
static uint8_t fwbuf[4096];

static int rd(void* x, uint8_t b, uint32_t o, uint32_t* v) { (void)x; (void)b; *v = regs[o / 4]; return 0; }
static int wr(void* x, uint8_t b, uint32_t o, uint32_t v)
{
    (void)x; (void)b;
    uint32_t r = o / 4;
    if (r == R(0x5f91)) { assert(ni < 8); iram[ni++] = v; }
    if (r == R(0x40fd)) { assert(nd < 8); dram[nd++] = v; }
    regs[r] = v;
    if (r == R(0x40b6) && !(v & 1u) && !stuck) regs[R(0x40bc)] = 0x1f;
    return 0;
}
static int da(void* x, uint64_t s, void** o, uint64_t* a) { (void)x; (void)s; *o = fwbuf; *a = 0x100000; return 0; }
static void df(void* x, void* o) { (void)x; (void)o; }
static void* cpu(void* x, void* o) { (void)x; return o; }
static void delay(void* x, uint32_t ms) { (void)x; (void)ms; }
static int cr16(void* c, uint16_t o, uint16_t* v) { (void)c; (void)o; *v = 0; return 0; }
static int cw16(void* c, uint16_t o, uint16_t v) { (void)c; (void)o; (void)v; return 0; }
static int cr32(void* c, uint16_t o, uint32_t* v) { (void)c; (void)o; *v = 0; return 0; }
static int cw32(void* c, uint16_t o, uint32_t v) { (void)c; (void)o; (void)v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* x, uint64_t* s, uint8_t* t) { (void)c; if (x) *x = i; if (s) *s = 1 << 20; if (t) *t = 0; return 0; }

int main(void)
{
    static rdna3_core_t c;
    static rdna3_gfx_t g;
    rdna3_hal_t h;
    memset(&h, 0, sizeof(h));
    h.cfg_read16 = cr16; h.cfg_write16 = cw16; h.cfg_read32 = cr32; h.cfg_write32 = cw32;
    h.bar_info = bar; h.mmio_read32 = rd; h.mmio_write32 = wr;
    h.dma_alloc = da; h.dma_free = df; h.dma_cpu = cpu; h.delay_ms = delay;
    assert(rdna3_core_init(&c, &h) == RDNA3_OK);
    c.mmio_bar = 0; c.mmio_size = sizeof(regs);
    g.gc_base1 = 0x1000; g.gc_num_base = 2; g.stage = RDNA3_GFX_STAGE_RLC;

    uint32_t slot; uint64_t iova;
    assert(rdna3_dma_alloc(&c, 4096, &slot, &iova) == RDNA3_OK);
    uint32_t hdr[] = { 72, 48, 1, 0, 7, 24, 48, 0, 16, 0, 8, 0, 1, 2, 3, 4, 5, 6 };
    memcpy(fwbuf, hdr, sizeof(hdr));

    regs[R(0x40b6)] = 1; /* held in reset */
    assert(rdna3_gfx_load_imu(&c, &g, slot, 72) == RDNA3_OK);
    assert(ni == 4 && nd == 2 && iram[3] == 4 && dram[1] == 6);
    assert(regs[R(0x5f90)] == 7 && regs[R(0x40fc)] == 7);
    assert((regs[R(0x4072)] & 0x10007u) == 0x10007u && !(regs[R(0x40b6)] & 1u));
    assert((regs[R(0x5c10)] & 8u) && (regs[R(0x5c11)] & 8u));

    /* already running: nothing is rewritten */
    assert(rdna3_gfx_load_imu(&c, &g, slot, 72) == RDNA3_OK && ni == 4);

    regs[R(0x40b6)] = 1; regs[R(0x40bc)] = 0; stuck = 1; ni = nd = 0;
    assert(rdna3_gfx_load_imu(&c, &g, slot, 72) == RDNA3_E_TIMEDOUT);

    assert(rdna3_gfx_load_imu(&c, &g, slot, 40) == RDNA3_E_INVAL); /* truncated */
    g.stage = RDNA3_GFX_STAGE_PFP;
    assert(rdna3_gfx_load_imu(&c, &g, slot, 72) == RDNA3_E_NOTREADY);
    puts("imu: OK");
    return 0;
}
