#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rdna3_gfx.h"
#include "rdna3_fw.h"
#include "rdna3_discovery.h"

static uint32_t g_regs[0x10000];
static int g_gone;                      /* the device reads as all ones */
static uint32_t g_grbm[8];              /* every write to GRBM_SOFT_RESET */
static int g_grbm_n;

static int cfg_r(void* c, uint16_t o, uint16_t* v) {
    (void)c;
    if (o == 0) *v = 0x1002;
    else if (o == 2) *v = 0x747E;
    else *v = 0;
    return 0;
}
static int cfg_w(void* c, uint16_t o, uint16_t v) { (void)c; (void)o; (void)v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) {
    (void)c; (void)t;
    if (i == 5) { *idx = 5; *sz = 512u << 10; *t = 0; return 0; }
    if (i == 2) { *idx = 2; *sz = 2u << 20; *t = 0; return 0; }
    if (i == 0) { *idx = 0; *sz = 16ull << 30; *t = 0; return 0; }
    return -1;
}
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) {
    (void)c; (void)b;
    assert((o >> 2) < sizeof(g_regs) / sizeof(g_regs[0]));
    *v = g_gone ? 0xFFFFFFFFu : g_regs[o >> 2];
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c; (void)b;
    assert((o >> 2) < sizeof(g_regs) / sizeof(g_regs[0]));
    if ((o >> 2) == 0x2000 + 0x0da8) { assert(g_grbm_n < 8); g_grbm[g_grbm_n++] = v; }
    g_regs[o >> 2] = v;
    return 0;
}
static int da(void* c, uint64_t s, void** op, uint64_t* iova) {
    (void)c;
    static uint64_t next = 0x1000000;
    *op = calloc(1, s);
    *iova = next;
    next += (s + 0xFFFFFu) & ~0xFFFFFull;
    return *op ? 0 : RDNA3_E_NOMEM;
}
static void df(void* c, void* op) { (void)c; free(op); }
static void* dc(void* c, void* op) { (void)c; return op; }

static void put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

int main(void)
{
    rdna3_hal_t h = {
        .cfg_read16 = cfg_r, .cfg_write16 = cfg_w,
        .bar_info = bar, .mmio_read32 = mr, .mmio_write32 = mw,
        .dma_alloc = da, .dma_free = df, .dma_cpu = dc
    };
    rdna3_core_t c;
    assert(rdna3_core_init(&c, &h) == RDNA3_OK);
    assert(rdna3_core_probe(&c) == RDNA3_OK);

    c.ip_valid = 1;
    c.ip_info.numIPs = 1;
    c.ip[0].hwID = RDNA3_HWID_GC;
    c.ip[0].major = 11;
    c.ip[0].minor = 0;
    c.ip[0].revision = 0;
    c.ip[0].numBase = 1;
    c.ip[0].base[0] = 0x2000;

    rdna3_gfx_t gfx;
    assert(rdna3_gfx_probe(&c, &gfx) == RDNA3_OK);
    assert(gfx.gc_base == 0x2000 && gfx.stage == RDNA3_GFX_STAGE_RLC);

    uint32_t slot;
    uint64_t iova;
    assert(rdna3_dma_alloc(&c, 4096, &slot, &iova) == RDNA3_OK);
    void* opaque;
    assert(rdna3_dma_get(&c, slot, &opaque) == RDNA3_OK);
    uint8_t* image = h.dma_cpu(h.ctx, opaque);
    memset(image, 0, 4096);
    put32(image, 64); put32(image + 4, 32); put32(image + 8, 1);
    put32(image + 10, 0); put32(image + 16, 0x1234);
    put32(image + 20, 16); put32(image + 24, 32);
    memcpy(image + 32, "abcdefghijklmnop", 16);

    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_PFP, slot, 64) == RDNA3_OK);
    assert(gfx.pfp_loaded && gfx.stage == RDNA3_GFX_STAGE_ME);
    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_MEC, slot, 64) == RDNA3_OK);
    assert(gfx.mec_loaded);
    /* MEC image is programmed into both GC11 MEC instruction memories. */
    assert(g_regs[0x2000 + 0x0cb8] == 0);
    assert(g_regs[0x2000 + 0x0ccc] == 0);
    assert(g_regs[0x2000 + 0x0cb9] == 0x706f6e6du);
    assert(g_regs[0x2000 + 0x0ccd] == 0x706f6e6du);

    /* the ring size must be a power of two, at least one page */
    assert(rdna3_gfx_init_ring(&c, &gfx, 3000) == RDNA3_E_INVAL);
    assert(rdna3_gfx_init_ring(&c, &gfx, 6144) == RDNA3_E_INVAL);
    gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
    assert(rdna3_gfx_init_ring(&c, &gfx, RDNA3_GFX_RING_SIZE) == RDNA3_OK);
    assert(gfx.wb_iova == gfx.ring_iova + RDNA3_GFX_RING_SIZE);     /* wb page follows the ring */
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_E_UNSUPP);
    gfx.rlc_loaded = 1;
    gfx.me_loaded = 1;
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_OK);
    assert(gfx.gfx_enabled && gfx.stage == RDNA3_GFX_STAGE_READY);

    /* CP programming: offsets from gc_11_0_0_offset.h, sequence of gfx_v11_0_cp_gfx_resume() */
    {
        const uint32_t B = 0x2000;
        assert(g_regs[B + 0x1de1] == (13u | (11u << 8)));           /* BUFSZ=log2(64K/8), BLKSZ=BUFSZ-2 */
        assert(g_regs[B + 0x1de0] == (uint32_t)(gfx.ring_iova >> 8));
        assert(g_regs[B + 0x1e51] == (uint32_t)(gfx.ring_iova >> 40));
        assert(g_regs[B + 0x1f40] == 1);                            /* CP_RB_ACTIVE */
        assert(g_regs[B + 0x1df4] == 0 && g_regs[B + 0x1df5] == 0); /* wptr */
        assert(g_regs[B + 0x1de3] == (uint32_t)(gfx.wb_iova + RDNA3_GFX_WB_RPTR_OFF));
        assert(g_regs[B + 0x1e8b] == (uint32_t)(gfx.wb_iova + RDNA3_GFX_WB_WPTR_OFF));
        uint32_t off = (RDNA3_GFX_DOORBELL_INDEX << 2) & 0x0FFFFFFCu;
        assert(g_regs[B + 0x1e8d] == (off | (1u << 30)));           /* DOORBELL_EN + OFFSET */
        assert(g_regs[B + 0x1dfa] == off && g_regs[B + 0x1dfb] == 0x0FFFFFFCu);
        assert(g_regs[B + 0x1e4e] == 7 && g_regs[B + 0x1deb] == 1);
        /* the legacy (wrong) offsets must stay untouched */
        assert(g_regs[B + 0x8001] == 0 && g_regs[B + 0x800c] == 0);
    }

    /* once the ring is mapped through the GART the CP must be pointed at that address */
    gfx.ring_gpu = 0x00007E0000010000ull;
    gfx.wb_gpu   = gfx.ring_gpu + RDNA3_GFX_RING_SIZE;
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_OK);
    assert(g_regs[0x2000 + 0x1de0] == (uint32_t)(gfx.ring_gpu >> 8));
    assert(g_regs[0x2000 + 0x1e51] == (uint32_t)(gfx.ring_gpu >> 40));
    gfx.ring_gpu += 0x80;                                           /* not 256-byte aligned */
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_E_INVAL);

    /* engine reset: ring off, GRBM_SOFT_RESET pulsed (set, then cleared), firmware must be reloaded */
    gfx.ring_gpu = 0;
    g_regs[0x2000 + 0x0da8] = 0x00000100u;                      /* unrelated bit stays untouched */
    assert(rdna3_gfx_soft_reset(&c, &gfx) == RDNA3_OK);
    assert(g_grbm_n == 2);
    assert(g_grbm[0] == (0x00000100u | 0x000F0001u));           /* CP|GFX|CPF|CPC|CPG set */
    assert(g_grbm[1] == 0x00000100u);                           /* and released */
    assert(g_regs[0x2000 + 0x1de1] == 0 && g_regs[0x2000 + 0x1f40] == 0 && g_regs[0x2000 + 0x1e8d] == 0);
    assert(!gfx.gfx_enabled && !gfx.rlc_loaded && !gfx.pfp_loaded && !gfx.me_loaded);
    assert(gfx.stage == RDNA3_GFX_STAGE_RLC && gfx.ring_slot != 0xFFFFFFFFu);
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_E_UNSUPP);        /* needs the microcode again */
    g_gone = 1;
    assert(rdna3_gfx_soft_reset(&c, &gfx) == RDNA3_E_NODEV && g_grbm_n == 2);   /* nothing written */
    g_gone = 0;
    gfx.rlc_loaded = gfx.pfp_loaded = gfx.me_loaded = 1;
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_OK);

    rdna3_gfx_stop(&c, &gfx);
    assert(g_regs[0x2000 + 0x1de1] == 0 && g_regs[0x2000 + 0x1f40] == 0);
    assert(!gfx.gfx_enabled && gfx.ring_slot == 0xFFFFFFFFu);
    rdna3_dma_free(&c, slot);
    rdna3_core_shutdown(&c);
    puts("gfx: OK");
    return 0;
}
