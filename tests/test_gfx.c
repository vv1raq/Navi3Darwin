#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rdna3_gfx.h"
#include "rdna3_fw.h"
#include "rdna3_discovery.h"
#include "rdna3_ring.h"

/* Separate register spaces: MMIO BAR (BAR5) and doorbell BAR (BAR2). */
static uint32_t g_mmio[0x20000];
static uint32_t g_doorbell[0x1000];
static int g_gone;
static uint32_t g_grbm[16];
static int g_grbm_n;
static int g_rb_active_stuck;

/* RS64 hardware model: cache operations complete at once unless g_stuck. */
static int g_stuck;
static uint32_t g_mdbase_sel[8];
static int g_mdbase_n;

/* Mock "CP" completion for smoke tests: delay_ms completes the fence/scratch. */
static rdna3_gfx_t* g_smoke_gfx;
static rdna3_core_t* g_smoke_core;
static void mock_delay_ms(void* ctx, uint32_t ms)
{
    (void)ctx; (void)ms;
    if (!g_smoke_gfx || !g_smoke_core || g_smoke_gfx->ring_slot >= RDNA3_MAX_DMA) return;
    void* op = NULL;
    if (rdna3_dma_get(g_smoke_core, g_smoke_gfx->ring_slot, &op) != RDNA3_OK || !op) return;
    uint8_t* base = (uint8_t*)op;
    volatile uint64_t* fence = (volatile uint64_t*)(base + g_smoke_gfx->ring_size + RDNA3_GFX_WB_FENCE_OFF);
    volatile uint64_t* scratch = (volatile uint64_t*)(base + g_smoke_gfx->ring_size + RDNA3_GFX_WB_SCRATCH_OFF);
    /* smoke_submit clears fence/scratch to 0 then emits seq=1. Complete it. */
    if (*fence == 0 && *scratch == 0) {
        *scratch = 0xCAFEBABE00000001ull;
        *fence = 1;
    }
}

static uint32_t g_wr_reg[256];
static uint32_t g_wr_val[256];
static uint32_t g_wr_n;
static void wr_trace(uint32_t off_dw, uint32_t v)
{
    if (g_wr_n < 256) { g_wr_reg[g_wr_n] = off_dw; g_wr_val[g_wr_n] = v; g_wr_n++; }
}
static void wr_reset(void) { g_wr_n = 0; }
static int wr_find(uint32_t off_dw, uint32_t from)
{
    for (uint32_t i = from; i < g_wr_n; i++)
        if (g_wr_reg[i] == off_dw) return (int)i;
    return -1;
}

static uint32_t B0 = 0x0000; /* GC base 0 */
static uint32_t B1 = 0x1000; /* GC base 1 */

static uint32_t mmio_get(uint32_t off_dw)
{
    if (g_gone) return 0xFFFFFFFFu;
    if (g_rb_active_stuck && off_dw == B0 + 0x1f40) return 0;
    return g_mmio[off_dw];
}
/* Order of RLC writes: E=enable, D=disable, G/I/R/P/V=first word of a sub-image. */
static char g_rlc[32];
static void rlc_trace(uint32_t off, uint32_t v)
{
    char t = 0;
    if (off == 0x1000 + 0x4c00) t = (v & 1u) ? 'E' : 'D';
    if (off == 0x1000 + 0x5b61) t = 'G';
    if (off == 0x1000 + 0x5b6b) t = 'I';
    if (off == 0x1000 + 0x5b69) t = 'R';
    if (off == 0x1000 + 0x5b6d) t = 'P';
    if (off == 0x1000 + 0x5b49) t = 'V';
    size_t n = strlen(g_rlc);
    if (t && (!n || g_rlc[n - 1] != t) && n + 1 < sizeof(g_rlc)) g_rlc[n] = t;
}

static void mmio_set(uint32_t off_dw, uint32_t v)
{
    wr_trace(off_dw, v);
    if (off_dw == B0 + 0x0da8) { assert(g_grbm_n < 16); g_grbm[g_grbm_n++] = v; }
    if (!g_stuck) {
        /* writing the PFP/ME IC base registers invalidates the cache */
        if (off_dw == 0x1000 + 0x5842) g_mmio[0x1000 + 0x5843] |= 0x2u;
        if (off_dw == 0x1000 + 0x5846) g_mmio[0x1000 + 0x5847] |= 0x2u;
        if ((off_dw == 0x1000 + 0x5843 || off_dw == 0x1000 + 0x5847) && (v & 0x10u)) v |= 0x20u;
        if ((off_dw == 0x1000 + 0x2a09 || off_dw == 0x1000 + 0x290c || off_dw == 0x1000 + 0x297a) &&
            (v & 0x1u)) v |= 0x2u;
    }
    if (off_dw == 0x1000 + 0x5870) {
        /* Always count (tests assert the exact count after resetting it); only record the first 8. */
        if (g_mdbase_n < 8) g_mdbase_sel[g_mdbase_n] = g_mmio[0x1000 + 0x0900];
        g_mdbase_n++;
    }
    rlc_trace(off_dw, v);
    g_mmio[off_dw] = v;
}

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
    if (i == 2) { *idx = 2; *sz = 2u << 20; *t = 0; return 0; } /* doorbell */
    if (i == 0) { *idx = 0; *sz = 16ull << 30; *t = 0; return 0; }
    return -1;
}
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) {
    (void)c;
    if (b == 2) { *v = g_doorbell[(o >> 2) & 0xFFF]; return 0; }
    assert((o >> 2) < (uint32_t)(sizeof(g_mmio) / 4));
    *v = mmio_get(o >> 2);
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c;
    if (b == 2) { g_doorbell[(o >> 2) & 0xFFF] = v; return 0; }
    assert((o >> 2) < (uint32_t)(sizeof(g_mmio) / 4));
    mmio_set(o >> 2, v);
    return 0;
}
static int da(void* c, uint64_t s, void** op, uint64_t* iova) {
    (void)c;
    static uint64_t next = 0x1000000;
    *op = calloc(1, (size_t)s);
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
static void put16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static void build_gfx_v1(uint8_t* image, uint32_t image_size,
                         uint32_t payload_dwords)
{
    memset(image, 0, image_size);
    uint32_t header_size = 44;
    uint32_t ucode_offset = 64;
    uint32_t ucode_size = payload_dwords * 4;
    assert(ucode_offset + ucode_size <= image_size);
    put32(image + 0, image_size);   /* size_bytes */
    put32(image + 4, header_size);  /* header_size_bytes */
    put16(image + 8, 1);            /* header_version_major */
    put16(image + 10, 0);           /* header_version_minor */
    put16(image + 12, 0);           /* ip_version_major */
    put16(image + 14, 0);           /* ip_version_minor */
    put32(image + 16, 0x1234);      /* ucode_version */
    put32(image + 20, ucode_size);
    put32(image + 24, ucode_offset);
    put32(image + 32, 0xBEEF);      /* ucode_feature_version */
    put32(image + 36, 0);           /* jt_offset (dwords) */
    put32(image + 40, payload_dwords); /* jt_size (dwords) */
    /* payload */
    for (uint32_t i = 0; i < payload_dwords; i++)
        put32(image + ucode_offset + i * 4, 0x1000u + i);
}

static void build_rlc_v2(uint8_t* image, uint32_t image_size, uint32_t payload_dwords)
{
    memset(image, 0, image_size);
    uint32_t header_size = 100; /* >= v2_0 size */
    uint32_t ucode_offset = 128;
    uint32_t ucode_size = payload_dwords * 4;
    assert(ucode_offset + ucode_size <= image_size);
    put32(image + 0, image_size);
    put32(image + 4, header_size);
    put16(image + 8, 2);  /* major */
    put16(image + 10, 0); /* minor */
    put32(image + 16, 0x5678); /* ucode_version */
    put32(image + 20, ucode_size);
    put32(image + 24, ucode_offset);
    for (uint32_t i = 0; i < payload_dwords; i++)
        put32(image + ucode_offset + i * 4, 0x2000u + i);
}
/* ---------- RS64 ---------- */

#define GPU_BASE 0x00007FFF00003000ull      /* page aligned, deliberately not 64 KB aligned */
static int g_maps, g_unmaps, g_map_fail;
static uint64_t g_map_next = GPU_BASE;

static int gpu_map(void* c, uint64_t iova, uint32_t npages, uint64_t* gpu)
{
    (void)c;
    assert(iova && npages);
    if (g_map_fail) return RDNA3_E_NOSPC;
    *gpu = g_map_next;
    g_map_next += (uint64_t)npages << 12;
    g_maps++;
    return RDNA3_OK;
}
static void gpu_unmap(void* c, uint64_t gpu, uint32_t npages)
{
    (void)c; assert(gpu >= GPU_BASE && npages); g_unmaps++;
}

#define RS64_CODE 0x10010u                  /* more than 64 KB, so data moves to the next one */
#define RS64_DATA 0x200u
#define RS64_LEN  (256u + RS64_CODE + RS64_DATA)

static void build_rs64(uint8_t* img)
{
    memset(img, 0, RS64_LEN);
    put32(img + 0, RS64_LEN);
    put32(img + 4, 60);
    put16(img + 8, 2);   /* header_major */
    put16(img + 10, 0);  /* header_minor */
    put16(img + 12, 11); /* ip_major (GC11) */
    put16(img + 14, 0);  /* ip_minor */
    put32(img + 16, 0xA96);
    put32(img + 32, 0x1d);
    put32(img + 36, RS64_CODE);
    put32(img + 40, 256);
    put32(img + 44, RS64_DATA);
    put32(img + 48, 256 + RS64_CODE);
    put32(img + 52, 0x3000);
    put32(img + 56, 0x70000);
    for (uint32_t i = 0; i < RS64_CODE; i++) img[256 + i] = (uint8_t)(i * 7 + 1);
    for (uint32_t i = 0; i < RS64_DATA; i++) img[256 + RS64_CODE + i] = (uint8_t)(i * 3 + 5);
}

static uint64_t reg64(uint32_t lo, uint32_t hi)
{
    return (uint64_t)g_mmio[lo] | ((uint64_t)g_mmio[hi] << 32);
}

/* The staged buffer holds code and data at the addresses that were programmed. */
static void check_staged(rdna3_core_t* c, const rdna3_gfx_t* gfx, int i, const uint8_t* img,
                         uint64_t code, uint64_t data)
{
    const rdna3_gfx_fwbuf_t* b = &gfx->rs64[i];
    assert((code & 0xFFFFu) == 0 && (data & 0xFFFFu) == 0);
    assert(code >= b->gpu_addr && data >= code + RS64_CODE);
    assert(data + RS64_DATA <= b->gpu_addr + ((uint64_t)b->npages << 12));
    void* op = NULL;
    assert(rdna3_dma_get(c, b->slot, &op) == RDNA3_OK);
    const uint8_t* cpu = op;
    assert(!memcmp(cpu + (code - b->gpu_addr), img + 256, RS64_CODE));
    assert(!memcmp(cpu + (data - b->gpu_addr), img + 256 + RS64_CODE, RS64_DATA));
}

static int used_slots(const rdna3_core_t* c)
{
    int n = 0;
    for (int i = 0; i < RDNA3_MAX_DMA; i++) n += c->dma[i].used;
    return n;
}

static void test_rs64(rdna3_core_t* c)
{
    static uint8_t img[RS64_LEN];
    build_rs64(img);

    rdna3_fw_rs64_t fw;
    assert(rdna3_fw_parse_rs64(img, RS64_LEN, &fw) == RDNA3_OK);
    assert(fw.ucode_size == RS64_CODE && fw.data_size == RS64_DATA);
    assert(fw.start_addr == 0x0007000000003000ull && fw.ucode_version == 0xA96);
    /* new: wrong ip_major rejected */
    put16(img + 12, 10);
    assert(rdna3_fw_parse_rs64(img, RS64_LEN, &fw) == RDNA3_E_UNSUPP);
    build_rs64(img);
    assert(rdna3_fw_parse_rs64(img, 59, &fw) == RDNA3_E_DATA);
    assert(rdna3_fw_parse_rs64(img, RS64_LEN - 1, &fw) == RDNA3_E_DATA);
    put32(img + 44, RS64_DATA + 4);                 /* data runs past the end */
    assert(rdna3_fw_parse_rs64(img, RS64_LEN, &fw) == RDNA3_E_DATA);
    put32(img + 44, 0xFFFFFFFCu);                   /* offset + size would wrap */
    assert(rdna3_fw_parse_rs64(img, RS64_LEN, &fw) == RDNA3_E_DATA);
    build_rs64(img);
    put16(img + 8, 1);
    assert(rdna3_fw_parse_rs64(img, RS64_LEN, &fw) == RDNA3_E_UNSUPP);
    build_rs64(img);

    rdna3_gfx_t gfx;
    assert(rdna3_gfx_probe(c, &gfx) == RDNA3_OK);
    /* PSP-loaded CP: program counters set, engines marked loaded. */
    g_mmio[B0 + 0x0f40] = 0;
    g_grbm_n = 0;
    assert(rdna3_gfx_adopt_psp(c, &gfx, &fw, &fw, NULL) == RDNA3_E_INVAL);
    assert(rdna3_gfx_adopt_psp(c, &gfx, &fw, &fw, &fw) == RDNA3_OK);
    assert(g_mmio[B0 + 0x1e44] == (uint32_t)(fw.start_addr >> 2));
    g_grbm_n = 0;
    assert(gfx.pfp_loaded && gfx.me_loaded && gfx.mec_loaded && gfx.rlc_loaded);
    assert(rdna3_gfx_probe(c, &gfx) == RDNA3_OK);
    uint32_t slot;
    uint64_t iova;
    void* op = NULL;
    assert(rdna3_dma_alloc(c, RS64_LEN, &slot, &iova) == RDNA3_OK);
    assert(rdna3_dma_get(c, slot, &op) == RDNA3_OK);
    memcpy(op, img, RS64_LEN);
    const int base_slots = used_slots(c);
    /* map/unmap counters are global; earlier tests leave maps behind, so compare deltas. */
    const int maps0 = g_maps, unmaps0 = g_unmaps;

    /* CP_STAT must read idle for halt to complete; earlier tests may leave it busy. */
    g_mmio[B0 + 0x0f40] = 0;

    /* no mapper: refused before the engine is touched */
    g_mmio[B1 + 0x0803] = 0;
    assert(rdna3_gfx_load_ucode(c, &gfx, RDNA3_FW_PFP, slot, RS64_LEN) == RDNA3_E_NOTREADY);
    assert(g_mmio[B1 + 0x0803] == 0 && used_slots(c) == base_slots);
    gfx.mapper.map = gpu_map;
    gfx.mapper.unmap = gpu_unmap;

    g_map_fail = 1;
    assert(rdna3_gfx_load_ucode(c, &gfx, RDNA3_FW_PFP, slot, RS64_LEN) == RDNA3_E_NOSPC);
    assert(!gfx.pfp_loaded && used_slots(c) == base_slots);
    g_map_fail = 0;

    /* PFP */
    assert(rdna3_gfx_load_ucode(c, &gfx, RDNA3_FW_PFP, slot, RS64_LEN) == RDNA3_OK);
    assert(gfx.pfp_loaded && !gfx.me_loaded);
    uint64_t pfp_code = reg64(B1 + 0x5840, B1 + 0x5841);
    check_staged(c, &gfx, 0, img, pfp_code, reg64(B1 + 0x5863, B1 + 0x5865));
    assert(reg64(B0 + 0x1e44, B0 + 0x1e59) == 0x0007000000003000ull >> 2);
    assert((g_mmio[B1 + 0x0803] & 0x14000000u) == 0x14000000u);   /* still halted */
    assert((g_mmio[B1 + 0x0803] & 0x003C0000u) == 0);             /* reset released */
    assert(g_mmio[B1 + 0x0900] == 0);

    /* ME */
    assert(rdna3_gfx_load_ucode(c, &gfx, RDNA3_FW_ME, slot, RS64_LEN) == RDNA3_OK);
    check_staged(c, &gfx, 1, img, reg64(B1 + 0x5844, B1 + 0x5845), reg64(B1 + 0x5864, B1 + 0x5866));
    assert(reg64(B0 + 0x1e45, B0 + 0x1e79) == 0x0007000000003000ull >> 2);
    assert(reg64(B1 + 0x5840, B1 + 0x5841) == pfp_code);          /* PFP untouched */

    /* MEC: four pipes of ME 1, left halted and in reset */
    g_mdbase_n = 0;
    g_mmio[B1 + 0x2904] = 0x3C000000u;
    assert(rdna3_gfx_load_ucode(c, &gfx, RDNA3_FW_MEC, slot, RS64_LEN) == RDNA3_OK);
    assert(g_mdbase_n == 4);
    for (int i = 0; i < 4; i++) assert(g_mdbase_sel[i] == (4u | (uint32_t)i));
    check_staged(c, &gfx, 2, img, reg64(B1 + 0x584c, B1 + 0x584d), reg64(B1 + 0x5870, B1 + 0x5871));
    assert(reg64(B1 + 0x2900, B1 + 0x2938) == 0x0007000000003000ull >> 2);
    assert(g_mmio[B1 + 0x2904] == 0x400F0010u);
    assert(g_mmio[B1 + 0x0900] == 0);
    assert(gfx.mec_loaded && used_slots(c) == base_slots + 3);

    /* reload replaces the buffer instead of leaking it */
    int unmaps = g_unmaps;
    assert(rdna3_gfx_load_ucode(c, &gfx, RDNA3_FW_PFP, slot, RS64_LEN) == RDNA3_OK);
    assert(g_unmaps == unmaps + 1 && used_slots(c) == base_slots + 3);

    /* a cache that never completes is a timeout; the image is not reported as loaded */
    g_stuck = 1;
    g_mmio[B1 + 0x5843] = g_mmio[B1 + 0x290c] = 0;
    assert(rdna3_gfx_load_ucode(c, &gfx, RDNA3_FW_PFP, slot, RS64_LEN) == RDNA3_E_TIMEDOUT);
    assert(!gfx.pfp_loaded && g_mmio[B1 + 0x0900] == 0);
    assert(rdna3_gfx_load_ucode(c, &gfx, RDNA3_FW_MEC, slot, RS64_LEN) == RDNA3_E_TIMEDOUT);
    assert(!gfx.mec_loaded && g_mmio[B1 + 0x0900] == 0);
    g_stuck = 0;

    assert(rdna3_gfx_stop(c, &gfx) == RDNA3_OK);
    assert(g_maps - maps0 == g_unmaps - unmaps0 && used_slots(c) == base_slots);
    assert(!gfx.pfp_loaded && !gfx.me_loaded && !gfx.mec_loaded);
    rdna3_dma_free(c, slot);
}

/* ---------- RLC v2.3 ---------- */

#define RLC23_LEN (204u + 5u * 8u)

/* v2.4: header_minor=4, header_size=244, adds 5 tap delay segments at 204..244 */
#define RLC24_LEN (244u + 5u * 8u + 5u * 8u)  /* header + 5 segments + 5 payloads */

static void build_rlc23(uint8_t* img)
{
    static const uint32_t size_at[5] = { 20, 156, 164, 180, 196 };
    static const uint32_t off_at[5]  = { 24, 160, 168, 184, 200 };
    memset(img, 0, RLC23_LEN);
    put32(img + 0, RLC23_LEN);
    put32(img + 4, 204);
    put16(img + 8, 2);
    put16(img + 10, 3);
    put32(img + 16, 0x77);
    for (uint32_t i = 0; i < 5; i++) {
        put32(img + size_at[i], 8);
        put32(img + off_at[i], 204 + i * 8);
        put32(img + 204 + i * 8, 0x100 * (i + 1));
        put32(img + 208 + i * 8, 0x100 * (i + 1) + 1);
    }
}

static void build_rlc24(uint8_t* img)
{
    /* v2.4 header: 244 bytes, then 5 tap delay segments (global, se0, se1, se2, se3) */
    memset(img, 0, RLC24_LEN);
    put32(img + 0, RLC24_LEN);
    put32(img + 4, 244);      /* header_size */
    put16(img + 8, 2);        /* major */
    put16(img + 10, 4);       /* minor = 4 (v2.4) */
    put32(img + 16, 0x88);    /* ucode_version */
    put32(img + 20, 8);       /* ucode_size (g segment) */
    put32(img + 24, 244);     /* ucode_offset */
    /* v2.0 fields */
    put32(img + 32, 0xCAFE);  /* ucode_feature_version */
    put32(img + 36, 0);       /* jt_offset */
    put32(img + 40, 2);       /* jt_size */
    /* v2.1 fields (save/restore lists) - parser expects at 116..152 (optional, zero OK) */
    put32(img + 116, 0);      /* save_restore_list_cntl_size */
    put32(img + 120, 0);      /* save_restore_list_cntl_offset */
    put32(img + 132, 0);      /* save_restore_list_gpm_size */
    put32(img + 136, 0);      /* save_restore_list_gpm_offset */
    put32(img + 148, 0);      /* save_restore_list_srm_size */
    put32(img + 152, 0);      /* save_restore_list_srm_offset */
    /* v2.2 fields (iram/dram) - parser expects at 156..168 (REQUIRED, must be non-zero) */
    put32(img + 156, 8);      /* iram_size */
    put32(img + 160, 244);    /* iram_offset */
    put32(img + 164, 8);      /* dram_size */
    put32(img + 168, 252);    /* dram_offset */
    /* v2.3 fields (rlcp/rlcv) - parser expects at 180..200 (optional, zero OK) */
    put32(img + 180, 0);      /* rlcp_size */
    put32(img + 184, 0);      /* rlcp_offset */
    put32(img + 196, 0);      /* rlcv_size */
    put32(img + 200, 0);      /* rlcv_offset */
    /* v2.4 tap delays: 5 segments at header+204 .. header+244 */
    /* global_tap_delays - offset points to payload at 252 */
    put32(img + 204, 8);      /* size */
    put32(img + 208, 252);    /* offset = 252 (tap delay payload base) */
    /* se0_tap_delays - offset = 260 */
    put32(img + 212, 8);
    put32(img + 216, 260);
    /* se1_tap_delays - offset = 268 */
    put32(img + 220, 8);
    put32(img + 224, 268);
    /* se2_tap_delays - offset = 276 */
    put32(img + 228, 8);
    put32(img + 232, 276);
    /* se3_tap_delays - offset = 284 */
    put32(img + 236, 8);
    put32(img + 240, 284);

    /* payloads */
    /* g segment payload at ucode_offset (244), size 8 bytes */
    put32(img + 244, 0x2000);
    put32(img + 248, 0x2001);
    /* tap delay payloads start after g segment (at 252) */
    uint32_t tap_payload_base = 252;
    for (uint32_t i = 0; i < 5; i++) {
        uint32_t off = tap_payload_base + i * 8;
        put32(img + off, 0x300 * (i + 1));
        put32(img + off + 4, 0x300 * (i + 1) + 1);
    }
}

static void test_rlc(rdna3_core_t* c)
{
    uint8_t img[RLC23_LEN];
    build_rlc23(img);
    rdna3_fw_rlc_t fw;
    assert(rdna3_fw_parse_rlc(img, RLC23_LEN, &fw) == RDNA3_OK);
    assert(fw.g.size == 8 && fw.rlcv.offset == 236);
    put32(img + 196, 12);                            /* RLCV past the end */
    assert(rdna3_fw_parse_rlc(img, RLC23_LEN, &fw) == RDNA3_E_DATA);
    build_rlc23(img);
    put32(img + 156, 0);                             /* v2.3 without IRAM */
    assert(rdna3_fw_parse_rlc(img, RLC23_LEN, &fw) == RDNA3_E_DATA);
    build_rlc23(img);
    assert(rdna3_fw_parse_rlc(img, 203, &fw) == RDNA3_E_DATA);

    rdna3_gfx_t gfx;
    assert(rdna3_gfx_probe(c, &gfx) == RDNA3_OK);
    uint32_t slot;
    uint64_t iova;
    void* op = NULL;
    assert(rdna3_dma_alloc(c, 4096, &slot, &iova) == RDNA3_OK);
    assert(rdna3_dma_get(c, slot, &op) == RDNA3_OK);
    memcpy(op, img, RLC23_LEN);

    g_mmio[B1 + 0x4c00] = 1;                         /* RLC left running */
    g_mmio[B1 + 0x4d80] = 1;                         /* LX6 in reset */
    g_mmio[B1 + 0x4c49] = g_mmio[B1 + 0x4c43] = 0xFF;
    memset(g_rlc, 0, sizeof(g_rlc));
    assert(rdna3_gfx_load_ucode(c, &gfx, RDNA3_FW_RLC, slot, RLC23_LEN) == RDNA3_OK);
    assert(!strcmp(g_rlc, "DGIRPVE"));               /* stop, load everything, start */
    assert(gfx.rlc_loaded && gfx.rlc_running);
    assert(g_mmio[B1 + 0x5b61] == 0x101 && g_mmio[B1 + 0x5b6b] == 0x201);
    assert(g_mmio[B1 + 0x5b69] == 0x301 && g_mmio[B1 + 0x5b6d] == 0x401);
    assert(g_mmio[B1 + 0x5b49] == 0x501);
    assert(g_mmio[B1 + 0x4d80] == 4);                /* BRESET off, PDEBUG on */
    assert(g_mmio[B1 + 0x4c45] & 2u);
    assert(g_mmio[B1 + 0x5b46] & 1u);
    assert(g_mmio[B1 + 0x4c49] == 0 && g_mmio[B1 + 0x4c43] == 0x00800000u);

    assert(rdna3_gfx_stop(c, &gfx) == RDNA3_OK);
    assert(!(g_mmio[B1 + 0x4c00] & 1u) && !gfx.rlc_running && !gfx.rlc_loaded);
    rdna3_dma_free(c, slot);
}

static void test_rlc_v24_tap_delays(rdna3_core_t* c)
{
    uint8_t img[RLC24_LEN];
    build_rlc24(img);
    rdna3_fw_rlc_t fw;
    assert(rdna3_fw_parse_rlc(img, RLC24_LEN, &fw) == RDNA3_OK);
    assert(fw.header_minor == 4);
    assert(fw.global_tap_delays.size == 8 && fw.global_tap_delays.offset == 252);
    assert(fw.se0_tap_delays.size == 8 && fw.se0_tap_delays.offset == 260);
    assert(fw.se1_tap_delays.size == 8 && fw.se1_tap_delays.offset == 268);
    assert(fw.se2_tap_delays.size == 8 && fw.se2_tap_delays.offset == 276);
    assert(fw.se3_tap_delays.size == 8 && fw.se3_tap_delays.offset == 284);
    assert(fw.clear_state_size == 2);  /* jt_size in dwords */

    /* Truncated header should fail */
    assert(rdna3_fw_parse_rlc(img, 243, &fw) == RDNA3_E_DATA);

    /* Test loading v2.4 with tap delays */
    rdna3_gfx_t gfx;
    assert(rdna3_gfx_probe(c, &gfx) == RDNA3_OK);
    uint32_t slot;
    uint64_t iova;
    void* op = NULL;
    assert(rdna3_dma_alloc(c, 4096, &slot, &iova) == RDNA3_OK);
    assert(rdna3_dma_get(c, slot, &op) == RDNA3_OK);
    memcpy(op, img, RLC24_LEN);

    g_mmio[B1 + 0x4c00] = 1;                         /* RLC left running */
    g_mmio[B1 + 0x4d80] = 1;                         /* LX6 in reset */
    g_mmio[B1 + 0x4c49] = g_mmio[B1 + 0x4c43] = 0xFF;
    memset(g_rlc, 0, sizeof(g_rlc));
    assert(rdna3_gfx_load_ucode(c, &gfx, RDNA3_FW_RLC, slot, RLC24_LEN) == RDNA3_OK);
    assert(gfx.rlc_loaded && gfx.rlc_running);

    /* Verify tap delay registers were written */
    /* global_tap_delays: addr 0x5b70, data 0x5b71 */
    /* Driver writes start=0 to addr_reg, then payload dwords to data_reg */
    assert(g_mmio[B1 + 0x5b70] == 0);       /* start value written to addr reg */
    assert(g_mmio[B1 + 0x5b71] == 0x301);   /* last dword of global_tap_delays */

    /* se0_tap_delays: addr 0x5b72, data 0x5b73 */
    assert(g_mmio[B1 + 0x5b72] == 0);
    assert(g_mmio[B1 + 0x5b73] == 0x601);

    /* se1_tap_delays: addr 0x5b74, data 0x5b75 */
    assert(g_mmio[B1 + 0x5b74] == 0);
    assert(g_mmio[B1 + 0x5b75] == 0x901);

    /* se2_tap_delays: addr 0x5b76, data 0x5b77 */
    assert(g_mmio[B1 + 0x5b76] == 0);
    assert(g_mmio[B1 + 0x5b77] == 0xC01);

    /* se3_tap_delays: addr 0x5b78, data 0x5b79 */
    assert(g_mmio[B1 + 0x5b78] == 0);
    assert(g_mmio[B1 + 0x5b79] == 0xF01);

    assert(rdna3_gfx_stop(c, &gfx) == RDNA3_OK);
    assert(!(g_mmio[B1 + 0x4c00] & 1u) && !gfx.rlc_running && !gfx.rlc_loaded);
    rdna3_dma_free(c, slot);
}

/* Helper to release CSIB (exposed from rdna3_gfx.c static) */
static void gfx_csib_release(rdna3_core_t* c, rdna3_gfx_t* gfx);

static void test_csib_load(rdna3_core_t* c)
{
    rdna3_gfx_t gfx;
    assert(rdna3_gfx_probe(c, &gfx) == RDNA3_OK);
    gfx.mapper.map = gpu_map;
    gfx.mapper.unmap = gpu_unmap;

    /* Allocate a DMA slot for CSIB payload */
    uint32_t slot;
    uint64_t iova;
    void* op = NULL;
    assert(rdna3_dma_alloc(c, 4096, &slot, &iova) == RDNA3_OK);
    assert(rdna3_dma_get(c, slot, &op) == RDNA3_OK);

    /* Create a simple clear-state payload (8 dwords) */
    uint32_t csib_dwords = 8;
    uint32_t csib_bytes = csib_dwords * 4;
    for (uint32_t i = 0; i < csib_dwords; i++) {
        put32((uint8_t*)op + i * 4, 0xDEADBEE0 + i);
    }

    /* Load CSIB from DMA slot */
    assert(rdna3_gfx_load_csib(c, &gfx, slot, csib_bytes) == RDNA3_OK);
    assert(gfx.csib_gpu != 0);
    assert(gfx.csib_dw == csib_dwords);
    assert(gfx.rlc_csib_loaded == 1);

    /* Verify RLC_CSIB registers were programmed */
    uint64_t csib_addr = ((uint64_t)g_mmio[B1 + 0x4c5e] << 32) | g_mmio[B1 + 0x4c5d];
    uint32_t csib_len = g_mmio[B1 + 0x4c5f];
    assert(csib_addr == gfx.csib_gpu);
    assert(csib_len == csib_dwords);

    /* Verify the payload was copied to the mapped buffer */
    void* mapped_op = NULL;
    assert(rdna3_dma_get(c, gfx.csib_slot, &mapped_op) == RDNA3_OK);
    for (uint32_t i = 0; i < csib_dwords; i++) {
        uint32_t v = 0;
        const uint8_t* p = (const uint8_t*)mapped_op + i * 4;
        v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        assert(v == 0xDEADBEE0 + i);
    }

    /* Cleanup */
    gfx_csib_release(c, &gfx);
    assert(gfx.csib_slot == 0xFFFFFFFFu && gfx.csib_gpu == 0 && gfx.csib_dw == 0);
    rdna3_dma_free(c, slot);
}

/* Helper to release CSIB (exposed from rdna3_gfx.c static) */
static void gfx_csib_release(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return;
    if (gfx->csib_gpu && gfx->csib_npages && gfx->mapper.unmap)
        gfx->mapper.unmap(gfx->mapper.ctx, gfx->csib_gpu, gfx->csib_npages);
    if (gfx->csib_slot < RDNA3_MAX_DMA) {
        (void)rdna3_dma_unpin(c, gfx->csib_slot);
        (void)rdna3_dma_free(c, gfx->csib_slot);
    }
    gfx->csib_slot = 0xFFFFFFFFu;
    gfx->csib_gpu = 0;
    gfx->csib_dw = 0;
    gfx->csib_npages = 0;
    gfx->rlc_csib_loaded = 0;
}

static void test_full_sequence_smoke_submit(void)
{
    rdna3_hal_t h = {
        .cfg_read16 = cfg_r, .cfg_write16 = cfg_w,
        .bar_info = bar, .mmio_read32 = mr, .mmio_write32 = mw,
        .dma_alloc = da, .dma_free = df, .dma_cpu = dc,
        .delay_ms = mock_delay_ms
    };
    rdna3_core_t c;
    assert(rdna3_core_init(&c, &h) == RDNA3_OK);
    assert(rdna3_core_probe(&c) == RDNA3_OK);

    c.ip_valid = 1;
    c.ip_info.numIPs = 1;
    c.ip[0].hwID = RDNA3_HWID_GC;
    c.ip[0].numBase = 2;
    c.ip[0].base[0] = B0;
    c.ip[0].base[1] = B1;
    c.ip[0].major = 11;
    c.ip[0].minor = 0;
    c.ip[0].revision = 3;

    memset(g_mmio, 0, sizeof(g_mmio));
    memset(g_doorbell, 0, sizeof(g_doorbell));
    g_gone = 0; g_rb_active_stuck = 0; g_stuck = 0; g_wr_n = 0; g_grbm_n = 0;

    rdna3_gfx_t gfx;
    assert(rdna3_gfx_probe(&c, &gfx) == RDNA3_OK);
    gfx.mapper.map = gpu_map;
    gfx.mapper.unmap = gpu_unmap;
    gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;

    /* Full sequence: RLC -> PFP -> ME -> MEC -> ring -> start. */
    uint8_t rlc[RLC23_LEN];
    build_rlc23(rlc);
    uint32_t slot_rlc = 0; uint64_t iova = 0; void* op = NULL;
    assert(rdna3_dma_alloc(&c, 4096, &slot_rlc, &iova) == RDNA3_OK);
    assert(rdna3_dma_get(&c, slot_rlc, &op) == RDNA3_OK);
    memcpy(op, rlc, RLC23_LEN);
    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_RLC, slot_rlc, RLC23_LEN) == RDNA3_OK);
    assert(gfx.stage == RDNA3_GFX_STAGE_PFP);

    static uint8_t rs64[RS64_LEN];
    build_rs64(rs64);
    uint32_t slot_fw = 0; uint64_t iova2 = 0; void* op2 = NULL;
    assert(rdna3_dma_alloc(&c, RS64_LEN, &slot_fw, &iova2) == RDNA3_OK);
    assert(rdna3_dma_get(&c, slot_fw, &op2) == RDNA3_OK);
    memcpy(op2, rs64, RS64_LEN);

    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_PFP, slot_fw, RS64_LEN) == RDNA3_OK);
    assert(gfx.stage == RDNA3_GFX_STAGE_ME);
    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_ME, slot_fw, RS64_LEN) == RDNA3_OK);
    assert(gfx.stage == RDNA3_GFX_STAGE_MEC);
    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_MEC, slot_fw, RS64_LEN) == RDNA3_OK);
    assert(gfx.stage == RDNA3_GFX_STAGE_RING);
    assert(gfx.rlc_loaded && gfx.pfp_loaded && gfx.me_loaded && gfx.mec_loaded);

    assert(rdna3_gfx_init_ring(&c, &gfx, RDNA3_GFX_RING_SIZE) == RDNA3_OK);
    assert(gfx.ring_slot < RDNA3_MAX_DMA);
    assert(gfx.ring_size == RDNA3_GFX_RING_SIZE);
    assert(gfx.wb_iova == gfx.ring_iova + RDNA3_GFX_RING_SIZE);

    /* Start must program CP_RB regs and make ring active. */
    g_mmio[B0 + 0x0f40] = 0;
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_OK);
    assert(gfx.stage == RDNA3_GFX_STAGE_READY);
    assert(gfx.gfx_enabled == 1);
    assert(g_mmio[B0 + 0x1f40] == 1); /* CP_RB_ACTIVE */
    assert(g_mmio[B0 + 0x1df4] == 0); /* RB0_WPTR */
    assert(g_mmio[B0 + 0x1df5] == 0); /* RB0_WPTR_HI */
    /* WPTR poll / RPTR writeback addresses programmed */
    {
        uint64_t wb = rdna3_gfx_wb_addr(&gfx);
        uint64_t rptr_addr = wb + RDNA3_GFX_WB_RPTR_OFF;
        uint64_t wptr_poll = wb + RDNA3_GFX_WB_WPTR_OFF;
        assert(g_mmio[B0 + 0x1de3] == (uint32_t)(rptr_addr & ~3u));
        assert(g_mmio[B0 + 0x1e8b] == (uint32_t)wptr_poll);
        assert(g_mmio[B0 + 0x1e8c] == (uint32_t)(wptr_poll >> 32));
    }
    /* doorbell control enabled */
    assert(g_mmio[B0 + 0x1e8d] & 0x40000000u);

    rdna3_gfx_ring_t ring = {0};
    assert(rdna3_gfx_ring_init(&ring, &c, &gfx) == RDNA3_OK);
    assert(ring.doorbell_bar_valid);

    /* Emit must be gated on active CP. */
    assert(rdna3_gfx_ring_active(&c, &gfx) == RDNA3_OK);
    {
        rdna3_gfx_t inactive = gfx;
        inactive.gfx_enabled = 0;
        inactive.stage = RDNA3_GFX_STAGE_RING;
        assert(rdna3_gfx_ring_active(&c, &inactive) == RDNA3_E_NOTREADY);
    }

    /* Minimal PM4 smoke: NOP + WRITE_DATA + RELEASE_MEM/EOP, fence completion. */
    g_smoke_core = &c;
    g_smoke_gfx = &gfx;
    uint64_t fence = 0;
    assert(rdna3_gfx_smoke_submit(&c, &gfx, &ring, 100, &fence) == RDNA3_OK);
    assert(fence == 1);
    assert(ring.wptr == 16);
    void* ring_mem = NULL;
    assert(rdna3_dma_get(&c, gfx.ring_slot, &ring_mem) == RDNA3_OK);
    const uint32_t* cmd = (const uint32_t*)ring_mem;
    const uint64_t wb = rdna3_gfx_wb_addr(&gfx);
    assert(cmd[0] == 0xffff1000u && cmd[15] == 0xffff1000u);
    assert(cmd[1] == 0xc0043700u && cmd[2] == 0x00100500u);
    assert((((uint64_t)cmd[4] << 32) | cmd[3]) == wb + RDNA3_GFX_WB_SCRATCH_OFF);
    assert(cmd[5] == fence && cmd[6] == 0xcafebabeu);
    assert(cmd[7] == 0xc0064900u && cmd[9] == (2u << 29));
    assert((((uint64_t)cmd[11] << 32) | cmd[10]) == wb + RDNA3_GFX_WB_FENCE_OFF);
    assert(cmd[12] == fence && cmd[13] == 0 && cmd[14] == 0);
    rdna3_gfx_ring_t rebound;
    memset(&rebound, 0xA5, sizeof(rebound));
    assert(!rdna3_gfx_ring_init(&rebound, &c, &gfx));
    assert(rebound.wptr == ring.wptr);
    rdna3_gfx_t oversized = gfx;
    oversized.ring_size += 8u;
    assert(rdna3_gfx_ring_init(&rebound, &c, &oversized) == RDNA3_E_INVAL);
    /* doorbell was rung */
    assert(g_doorbell[RDNA3_GFX_DOORBELL_INDEX] == ring.wptr);

    /* Verify WB contents from the smoke. */
    {
        void* rop = NULL;
        assert(rdna3_dma_get(&c, gfx.ring_slot, &rop) == RDNA3_OK);
        uint8_t* base = (uint8_t*)rop;
        volatile uint64_t* wf = (volatile uint64_t*)(base + gfx.ring_size + RDNA3_GFX_WB_FENCE_OFF);
        volatile uint64_t* ws = (volatile uint64_t*)(base + gfx.ring_size + RDNA3_GFX_WB_SCRATCH_OFF);
        assert(*wf == 1);
        assert(*ws == (0xCAFEBABE00000000ull | 1u));
    }

    /* Stop cleans up. */
    assert(rdna3_gfx_stop(&c, &gfx) == RDNA3_OK);
    assert(!gfx.gfx_enabled);
    assert(gfx.stage == RDNA3_GFX_STAGE_NONE);

    g_smoke_core = NULL;
    g_smoke_gfx = NULL;
    rdna3_dma_free(&c, slot_fw);
    rdna3_dma_free(&c, slot_rlc);
    rdna3_core_shutdown(&c);
}

static void test_init_constants(void)
{
    rdna3_hal_t h = {
        .cfg_read16 = cfg_r, .cfg_write16 = cfg_w,
        .bar_info = bar, .mmio_read32 = mr, .mmio_write32 = mw,
        .dma_alloc = da, .dma_free = df, .dma_cpu = dc,
        .delay_ms = mock_delay_ms
    };
    rdna3_core_t c;
    assert(rdna3_core_init(&c, &h) == RDNA3_OK);
    assert(rdna3_core_probe(&c) == RDNA3_OK);

    c.ip_valid = 1;
    c.ip_info.numIPs = 1;
    c.ip[0].hwID = RDNA3_HWID_GC;
    c.ip[0].major = 11;
    c.ip[0].numBase = 2;
    c.ip[0].base[0] = B0;
    c.ip[0].base[1] = B1;

    rdna3_gfx_t gfx;
    assert(rdna3_gfx_probe(&c, &gfx) == RDNA3_OK);

    memset(g_mmio, 0, sizeof(g_mmio));

    /* Bad bringup flag / null args are rejected. */
    assert(rdna3_gfx_init_constants(NULL, &gfx) == RDNA3_E_INVAL);
    assert(rdna3_gfx_init_constants(&c, NULL) == RDNA3_E_INVAL);
    /* Probe with only one base: SH_MEM registers are on base 1. */
    {
        rdna3_gfx_t g1;
        c.ip[0].numBase = 1;
        assert(rdna3_gfx_probe(&c, &g1) == RDNA3_OK);
        assert(rdna3_gfx_init_constants(&c, &g1) == RDNA3_E_UNSUPP);
        c.ip[0].numBase = 2;
    }

    /* Pre-set read values the code RMWs: GRBM_CNTL, TCP_CNTL, DB_RING_CONTROL. */
    g_mmio[B0 + 0x0da0] = 0x00000012u;   /* GRBM_CNTL: a non-max READ_TIMEOUT */
    g_mmio[B1 + 0x19a2] = 0x00000000u;   /* TCP_CNTL: golden bit 29 clear */
    g_mmio[B0 + 0x13bb] = 0x30000000u;   /* DB_RING_CONTROL: COUNTER_CONTROL=3 */

    assert(rdna3_gfx_init_constants(&c, &gfx) == RDNA3_OK);
    assert(gfx.constants_initialized == 1);

    /* GRBM read timeout set to 0xFF in the low mask. */
    assert((g_mmio[B0 + 0x0da0] & 0xFFFFu) == 0xFFu);
    /* Golden: TCP_CNTL bit 29 set; DB_RING_CONTROL COUNTER_CONTROL cleared. */
    assert(g_mmio[B1 + 0x19a2] & 0x20000000u);
    assert((g_mmio[B0 + 0x13bb] & 0x30000000u) == 0);

    /* Per-VMID programming: the SH_MEM registers are reached through the
     * GRBM_GFX_CNTL selector, which the mock records as VMID writes.
     * After the loop the selector is back at VMID 0. */
    assert((g_mmio[B1 + 0x0900] & 0xF0u) == 0u);
    /* Every VMID got the default SH_MEM_CONFIG (base 1, 0x09e4). */
    assert(g_mmio[B1 + 0x09e4] == ((0u << 0) | (3u << 2) | (3u << 14)));
    /* Compute VMIDs (8..15) carry the LDS/scratch SH_MEM_BASES and the debug trap. */
    assert(g_mmio[B1 + 0x09e3] == ((1u << 16) | 2u));
    assert(g_mmio[B0 + 0x1f72] & 0x1u);   /* SPI_GDBG_PER_VMID_CNTL.TRAP_EN */

    /* Doorbell ranges: gfx 0x8B..0xFF, compute ..0x8A (byte offsets = idx*8). */
    assert(g_mmio[B0 + 0x1dfa] == (0x8Bu * 2u) << 2);
    assert(g_mmio[B0 + 0x1dfb] == (0xFFu * 2u) << 2);
    assert(g_mmio[B0 + 0x1dfc] == 0);
    assert(g_mmio[B0 + 0x1dfd] == (0x8Au * 2u) << 2);

    /* RLC SRM enabled with auto-increment. */
    assert((g_mmio[B1 + 0x4c80] & 3u) == 3u);

    /* GUI-idle interrupt enables masked on both rings (set a pattern first). */
    g_mmio[B0 + 0x1e0a] = 0x003C0000u;   /* all four GUI-idle bits on ring0 */
    {
        rdna3_gfx_t gfx2;
        assert(rdna3_gfx_probe(&c, &gfx2) == RDNA3_OK);
        assert(rdna3_gfx_init_constants(&c, &gfx2) == RDNA3_OK);
        assert((g_mmio[B0 + 0x1e0a] & 0x003C0000u) == 0);
        assert((g_mmio[B0 + 0x1e0b] & 0x003C0000u) == 0);
    }

    /* Idempotent: a second call writes nothing new and stays OK. */
    wr_reset();
    assert(rdna3_gfx_init_constants(&c, &gfx) == RDNA3_OK);
    assert(g_wr_n == 0);
}

static void test_start_order_and_errors(void)
{
    rdna3_hal_t h = {
        .cfg_read16 = cfg_r, .cfg_write16 = cfg_w,
        .bar_info = bar, .mmio_read32 = mr, .mmio_write32 = mw,
        .dma_alloc = da, .dma_free = df, .dma_cpu = dc,
        .delay_ms = mock_delay_ms
    };
    rdna3_core_t c;
    assert(rdna3_core_init(&c, &h) == RDNA3_OK);
    assert(rdna3_core_probe(&c) == RDNA3_OK);

    c.ip_valid = 1;
    c.ip_info.numIPs = 1;
    c.ip[0].hwID = RDNA3_HWID_GC;
    c.ip[0].major = 11;
    c.ip[0].numBase = 2;
    c.ip[0].base[0] = B0;
    c.ip[0].base[1] = B1;

    rdna3_gfx_t gfx;
    assert(rdna3_gfx_probe(&c, &gfx) == RDNA3_OK);
    gfx.mapper.map = gpu_map;
    gfx.mapper.unmap = gpu_unmap;

    static uint8_t img[RS64_LEN];
    build_rs64(img);
    uint32_t slot; uint64_t iova; void* op = NULL;
    assert(rdna3_dma_alloc(&c, RS64_LEN, &slot, &iova) == RDNA3_OK);
    assert(rdna3_dma_get(&c, slot, &op) == RDNA3_OK);
    memcpy(op, img, RS64_LEN);

    /* Load error: malformed RS64 must not advance stage or mark loaded. */
    memset(g_mmio, 0, sizeof(g_mmio));
    gfx.rlc_loaded = 1;
    gfx.stage = RDNA3_GFX_STAGE_PFP;
    uint8_t bad[RS64_LEN];
    memcpy(bad, img, RS64_LEN);
    put32(bad + 44, RS64_DATA + 4); /* data runs past end */
    memcpy(op, bad, RS64_LEN);
    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_PFP, slot, RS64_LEN) == RDNA3_E_DATA);
    assert(!gfx.pfp_loaded);
    assert(gfx.stage == RDNA3_GFX_STAGE_PFP);
    assert(gfx.fail_stage == RDNA3_GFX_STAGE_PFP);
    assert(gfx.last_error == RDNA3_E_DATA);

    /* Restore good image and load PFP/ME/MEC. */
    memcpy(op, img, RS64_LEN);
    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_PFP, slot, RS64_LEN) == RDNA3_OK);
    gfx.rlc_loaded = 1; /* RLC is loaded separately in real flow */
    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_ME, slot, RS64_LEN) == RDNA3_OK);
    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_MEC, slot, RS64_LEN) == RDNA3_OK);
    assert(gfx.stage == RDNA3_GFX_STAGE_RING);

    /* Start: verify key register programming order. */
    assert(rdna3_gfx_init_ring(&c, &gfx, RDNA3_GFX_RING_SIZE) == RDNA3_OK);
    gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
    wr_reset();
    g_mmio[B0 + 0x0f40] = 0; /* CP_STAT idle */
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_OK);
    {
        int i_cntl = wr_find(B0 + 0x1de1, 0);
        int i_base = wr_find(B0 + 0x1de0, 0);
        /* start() first writes RB_ACTIVE=0 (disable while reprogramming); look for the enabling write. */
        int i_active = -1;
        for (int i = wr_find(B0 + 0x1f40, 0); i >= 0 && i_active < 0;
             i = wr_find(B0 + 0x1f40, (uint32_t)i + 1))
            if (g_wr_val[i] == 1u) i_active = i;
        int i_db = wr_find(B0 + 0x1e8d, 0);
        int i_unhalt = wr_find(B1 + 0x0803, 0);
        assert(i_cntl >= 0 && i_base > i_cntl && i_active > i_base);
        assert(i_db > i_active);
        assert(i_unhalt > i_db);
        /* last ME_CNTL write clears halt bits */
        assert((g_wr_val[i_unhalt] & 0x14000000u) == 0);
    }

    /* Emit while inactive must fail and not move wptr/doorbell. */
    {
        rdna3_gfx_ring_t ring;
        uint32_t pkt[2] = { 0xC0001000u, 1u };
        void* rop = NULL;
        uint8_t* ring_cpu;
        volatile uint64_t* wb_wptr;
        uint32_t db_before = g_doorbell[RDNA3_GFX_DOORBELL_INDEX];
        assert(rdna3_gfx_ring_init(&ring, &c, &gfx) == RDNA3_OK);
        assert(rdna3_dma_get(&c, gfx.ring_slot, &rop) == RDNA3_OK);
        ring_cpu = (uint8_t*)h.dma_cpu(h.ctx, rop);
        wb_wptr = (volatile uint64_t*)(ring_cpu + gfx.ring_size + RDNA3_GFX_WB_WPTR_OFF);
        gfx.gfx_enabled = 0;
        *wb_wptr = 0;
        ring.wptr = 0;
        assert(rdna3_gfx_ring_emit(&ring, pkt, 2) == RDNA3_E_NOTREADY);
        assert(ring.wptr == 0);
        assert(*wb_wptr == 0);
        assert(g_doorbell[RDNA3_GFX_DOORBELL_INDEX] == db_before);
        gfx.gfx_enabled = 1;
    }

    /* Start failure: CP_RB_ACTIVE never becomes 1 => timeout, no false success, safe cleanup. */
    {
        rdna3_gfx_t bad = gfx;
        bad.gfx_enabled = 1;
        g_rb_active_stuck = 1;
        g_mmio[B0 + 0x0f40] = 0xDEAD; /* CP_STAT indicates not idle/busy */
        g_mmio[B1 + 0x0803] = 0;
        assert(rdna3_gfx_start(&c, &bad) == RDNA3_E_TIMEDOUT);
        g_rb_active_stuck = 0;
        assert(!bad.gfx_enabled);
        assert(bad.fail_stage == RDNA3_GFX_STAGE_RING);
        assert(bad.last_error == RDNA3_E_TIMEDOUT);
        assert(bad.last_rb_active == 0);
        assert(bad.last_cp_stat == 0xDEAD);
        assert(g_mmio[B0 + 0x1de1] == 0); /* ring disabled */
        assert(g_mmio[B0 + 0x1f40] == 0); /* RB_ACTIVE cleared by cleanup */
        assert((g_mmio[B1 + 0x0803] & 0x14000000u) == 0x14000000u); /* CP re-halted */
    }

    rdna3_gfx_stop(&c, &gfx);
    rdna3_dma_free(&c, slot);
    rdna3_core_shutdown(&c);
}

int main(void)
{
    test_init_constants();

    rdna3_hal_t h = {
        .cfg_read16 = cfg_r, .cfg_write16 = cfg_w,
        .bar_info = bar, .mmio_read32 = mr, .mmio_write32 = mw,
        .dma_alloc = da, .dma_free = df, .dma_cpu = dc,
        .delay_ms = mock_delay_ms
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
    c.ip[0].numBase = 2;
    c.ip[0].base[0] = B0;
    c.ip[0].base[1] = B1;

    rdna3_gfx_t gfx;
    assert(rdna3_gfx_probe(&c, &gfx) == RDNA3_OK);
    assert(gfx.gc_base == B0 && gfx.gc_base1 == B1 && gfx.stage == RDNA3_GFX_STAGE_RLC);

    /* --- firmware images --- */
    uint32_t slot_rlc, slot_pfp, slot_me, slot_mec;
    uint64_t iova_tmp;
    assert(rdna3_dma_alloc(&c, 4096, &slot_rlc, &iova_tmp) == RDNA3_OK);
    assert(rdna3_dma_alloc(&c, 4096, &slot_pfp, &iova_tmp) == RDNA3_OK);
    assert(rdna3_dma_alloc(&c, 4096, &slot_me,  &iova_tmp) == RDNA3_OK);
    assert(rdna3_dma_alloc(&c, 4096, &slot_mec, &iova_tmp) == RDNA3_OK);
    void* op;
    assert(rdna3_dma_get(&c, slot_rlc, &op) == RDNA3_OK);
    build_rlc_v2((uint8_t*)h.dma_cpu(h.ctx, op), 4096, 4);
    assert(rdna3_dma_get(&c, slot_pfp, &op) == RDNA3_OK);
    build_gfx_v1((uint8_t*)h.dma_cpu(h.ctx, op), 4096, 4);
    assert(rdna3_dma_get(&c, slot_me, &op) == RDNA3_OK);
    build_gfx_v1((uint8_t*)h.dma_cpu(h.ctx, op), 4096, 4);
    assert(rdna3_dma_get(&c, slot_mec, &op) == RDNA3_OK);
    build_gfx_v1((uint8_t*)h.dma_cpu(h.ctx, op), 4096, 4);

    /* --- RLC load (v2, base1 GPM) --- */
    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_RLC, slot_rlc, 4096) == RDNA3_OK);
    assert(gfx.rlc_loaded && gfx.stage == RDNA3_GFX_STAGE_PFP);
    assert(g_mmio[B1 + 0x5b60] == 0x5678); /* version written back to ADDR */
    assert(g_mmio[B1 + 0x5b61] == 0x2003); /* last dword streamed */

    /* --- legacy v1 PFP/ME/MEC images are refused before any register is written --- */
    {
        static const struct { rdna3_fw_kind_t kind; uint32_t slot_idx; uint32_t halt_reg, halt_bits; } legacy[] = {
            { RDNA3_FW_PFP, 0, 0x0803, 0x14000000u },
            { RDNA3_FW_ME,  1, 0x0803, 0x14000000u },
            { RDNA3_FW_MEC, 2, 0x0802, 0x50000000u },
        };
        uint32_t slots[3] = { slot_pfp, slot_me, slot_mec };
        for (unsigned i = 0; i < 3; i++) {
            g_mmio[B1 + legacy[i].halt_reg] = 0;
            assert(rdna3_gfx_load_ucode(&c, &gfx, legacy[i].kind, slots[legacy[i].slot_idx], 4096) == RDNA3_E_UNSUPP);
            assert(g_mmio[B1 + legacy[i].halt_reg] == 0);          /* CP/MEC not halted */
            assert(g_mmio[B1 + 0x5814] == 0 && g_mmio[B1 + 0x5815] == 0); /* no JT written */
            assert(g_mmio[B1 + 0x5816] == 0 && g_mmio[B1 + 0x5817] == 0);
            assert(g_mmio[B1 + 0x581a] == 0 && g_mmio[B1 + 0x581b] == 0);
            (void)legacy[i].halt_bits;
        }
        assert(!gfx.pfp_loaded && !gfx.me_loaded && !gfx.mec_loaded);
        assert(gfx.stage == RDNA3_GFX_STAGE_PFP);
    }

    /* RS64 loading is covered by test_rs64(); mark the engines loaded to exercise ring start. */
    gfx.pfp_loaded = gfx.me_loaded = gfx.mec_loaded = 1;
    gfx.stage = RDNA3_GFX_STAGE_RING;

    /* --- ring init/start --- */
    assert(rdna3_gfx_init_ring(&c, &gfx, 3000) == RDNA3_E_INVAL);
    assert(rdna3_gfx_init_ring(&c, &gfx, 6144) == RDNA3_E_INVAL);
    gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
    assert(rdna3_gfx_init_ring(&c, &gfx, RDNA3_GFX_RING_SIZE) == RDNA3_OK);
    assert(gfx.wb_iova == gfx.ring_iova + RDNA3_GFX_RING_SIZE);

    /* start should fail if firmware not fully loaded */
    {
        rdna3_gfx_t bad = gfx;
        bad.mec_loaded = 0;
        assert(rdna3_gfx_start(&c, &bad) == RDNA3_E_UNSUPP);
    }

    /* make CP_STAT read as 0 (already) and CP_RB_ACTIVE readable as written */
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_OK);
    assert(gfx.gfx_enabled && gfx.stage == RDNA3_GFX_STAGE_READY);

    /* CP ring programming (base0) */
    assert(g_mmio[B0 + 0x1de1] == (13u | (11u << 8) | (1u << 29))); /* BUFSZ/BLKSZ/KMD_QUEUE */
    assert(g_mmio[B0 + 0x1de0] == (uint32_t)(gfx.ring_iova >> 8));
    assert(g_mmio[B0 + 0x1e51] == (uint32_t)(gfx.ring_iova >> 40));
    assert(g_mmio[B0 + 0x1f40] == 1); /* CP_RB_ACTIVE */
    assert(g_mmio[B0 + 0x1df4] == 0 && g_mmio[B0 + 0x1df5] == 0);
    assert(g_mmio[B0 + 0x1de3] == (uint32_t)(gfx.wb_iova + RDNA3_GFX_WB_RPTR_OFF));
    assert(g_mmio[B0 + 0x1de4] == ((uint32_t)((gfx.wb_iova + RDNA3_GFX_WB_RPTR_OFF) >> 32) & 0xFFFFu));
    assert(g_mmio[B0 + 0x1e8b] == (uint32_t)(gfx.wb_iova + RDNA3_GFX_WB_WPTR_OFF));
    assert(g_mmio[B0 + 0x1e8c] == (uint32_t)((gfx.wb_iova + RDNA3_GFX_WB_WPTR_OFF) >> 32));
    uint32_t doff = (RDNA3_GFX_DOORBELL_INDEX << 2) & 0x0FFFFFFCu;
    assert((g_mmio[B0 + 0x1e8d] & 0x0FFFFFFCu) == doff);
    assert((g_mmio[B0 + 0x1e8d] & (1u << 30)) != 0);
    assert(g_mmio[B0 + 0x1dfa] == ((RDNA3_GFX_DOORBELL_INDEX << 2) & 0x00000FFCu));
    assert(g_mmio[B0 + 0x1dfb] == 0x00000FFCu);
    assert(g_mmio[B0 + 0x1e4e] == 7);
    assert(g_mmio[B0 + 0x1deb] == 1);
    /* GRBM_GFX_CNTL PIPEID cleared (base1) */
    assert((g_mmio[B1 + 0x0900] & 0x3u) == 0);
    /* CP unhalted (ME/PFP halt bits cleared) */
    assert((g_mmio[B1 + 0x0803] & 0x14000000u) == 0);

    /* mapped GPU address used by CP */
    gfx.ring_gpu = 0x00007E0000010000ull;
    gfx.wb_gpu = gfx.ring_gpu + RDNA3_GFX_RING_SIZE;
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_OK);
    assert(g_mmio[B0 + 0x1de0] == (uint32_t)(gfx.ring_gpu >> 8));
    assert(g_mmio[B0 + 0x1e51] == (uint32_t)(gfx.ring_gpu >> 40));
    gfx.ring_gpu += 0x80;
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_E_INVAL);
    gfx.ring_gpu = 0;
    gfx.wb_gpu = 0;
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_OK);
    /* --- ring emit --- */
    rdna3_gfx_ring_t ring;
    assert(rdna3_gfx_ring_init(&ring, &c, &gfx) == RDNA3_OK);
    assert(ring.doorbell_bar_valid && ring.doorbell_bar == 2);

    /* not enabled => not ready */
    {
        rdna3_gfx_t stopped = gfx;
        stopped.gfx_enabled = 0;
        rdna3_gfx_ring_t r2 = ring;
        r2.gfx = &stopped;
        uint32_t nop = 0;
        assert(rdna3_gfx_ring_emit(&r2, &nop, 1) == RDNA3_E_NOTREADY);
    }

    /* emit 2 dwords */
    uint32_t pkt[2] = { 0xC0001000u, 0x00000001u };
    void* rop = NULL;
    assert(rdna3_dma_get(&c, gfx.ring_slot, &rop) == RDNA3_OK);
    uint8_t* ring_cpu = (uint8_t*)h.dma_cpu(h.ctx, rop);
    uint32_t* ring_dw = (uint32_t*)ring_cpu;
    volatile uint32_t* wb_rptr = (volatile uint32_t*)(ring_cpu + gfx.ring_size + RDNA3_GFX_WB_RPTR_OFF);
    volatile uint64_t* wb_wptr = (volatile uint64_t*)(ring_cpu + gfx.ring_size + RDNA3_GFX_WB_WPTR_OFF);
    *wb_rptr = 0;
    *wb_wptr = 0;

    assert(rdna3_gfx_ring_emit(&ring, pkt, 2) == RDNA3_OK);
    assert(ring.wptr == 2);
    assert(*wb_wptr == 2);
    assert(ring_dw[0] == pkt[0] && ring_dw[1] == pkt[1]);
    /* doorbell written (bar2) - low dword last by fallback; we check final value */
    uint32_t db_off_dw = RDNA3_GFX_DOORBELL_INDEX;
    assert(g_doorbell[db_off_dw] == 2);
    assert(g_doorbell[db_off_dw + 1] == 0);

    /* wrap case */
    {
        rdna3_gfx_t small = gfx;
        /* create a small ring */
        assert(rdna3_gfx_init_ring(&c, &small, 4096) == RDNA3_OK);
        small.rlc_loaded = small.pfp_loaded = small.me_loaded = small.mec_loaded = 1;
        small.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
        assert(rdna3_gfx_start(&c, &small) == RDNA3_OK);
        rdna3_gfx_ring_t rs;
        assert(rdna3_gfx_ring_init(&rs, &c, &small) == RDNA3_OK);
        void* sop = NULL; assert(rdna3_dma_get(&c, small.ring_slot, &sop) == RDNA3_OK);
        uint32_t* sdw = (uint32_t*)h.dma_cpu(h.ctx, sop);
        volatile uint32_t* srptr = (volatile uint32_t*)((uint8_t*)sdw + small.ring_size + RDNA3_GFX_WB_RPTR_OFF);
        volatile uint64_t* swptr = (volatile uint64_t*)((uint8_t*)sdw + small.ring_size + RDNA3_GFX_WB_WPTR_OFF);
        /* advance wptr near end; consumer has caught up */
        rs.wptr = 1022; /* ring has 1024 dwords (4096 bytes) */
        *swptr = 1022;
        *srptr = 1022;
        uint32_t wrap_pkt[4] = { 0xA, 0xB, 0xC, 0xD };
        assert(rdna3_gfx_ring_emit(&rs, wrap_pkt, 4) == RDNA3_OK);
        assert(rs.wptr == 1026);
        assert(sdw[1022] == 0xA);
        assert(sdw[1023] == 0xB);
        assert(sdw[0] == 0xC);
        assert(sdw[1] == 0xD);
        assert(*swptr == 1026);

        /* full ring should fail */
        *srptr = rs.wptr - (1024 - 2); /* leave only 1 dword free */
        /* used = 1022, free = 1024-1022-1 = 1 */
        assert(rdna3_gfx_ring_emit(&rs, wrap_pkt, 2) == RDNA3_E_NOSPC);
        assert(rs.wptr == 1026); /* unchanged */

        rdna3_gfx_ring_fini(&rs);
        assert(rdna3_gfx_stop(&c, &small) == RDNA3_OK);
    }
    /* --- soft reset --- */
    gfx.ring_gpu = 0;
    gfx.wb_gpu = 0;
    g_mmio[B0 + 0x0da8] = 0x00000100u;
    g_grbm_n = 0;
    assert(rdna3_gfx_soft_reset(&c, &gfx) == RDNA3_OK);
    assert(g_grbm_n == 2);
    assert(g_grbm[0] == (0x00000100u | 0x000F0001u));
    assert(g_grbm[1] == 0x00000100u);
    assert(g_mmio[B0 + 0x1de1] == 0 && g_mmio[B0 + 0x1f40] == 0 && g_mmio[B0 + 0x1e8d] == 0);
    assert(!gfx.gfx_enabled && !gfx.rlc_loaded && !gfx.pfp_loaded && !gfx.me_loaded);
    assert(gfx.stage == RDNA3_GFX_STAGE_RLC && gfx.ring_slot != 0xFFFFFFFFu);
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_E_UNSUPP);

    g_gone = 1;
    assert(rdna3_gfx_soft_reset(&c, &gfx) == RDNA3_E_NODEV && g_grbm_n == 2);
    g_gone = 0;

    /* reload and restart */
    gfx.rlc_loaded = gfx.pfp_loaded = gfx.me_loaded = gfx.mec_loaded = 1;
    assert(rdna3_gfx_start(&c, &gfx) == RDNA3_OK);

    assert(rdna3_gfx_stop(&c, &gfx) == RDNA3_OK);
    assert(g_mmio[B0 + 0x1de1] == 0 && g_mmio[B0 + 0x1f40] == 0);
    assert(!gfx.gfx_enabled && gfx.ring_slot == 0xFFFFFFFFu);
    assert(gfx.wb_gpu == 0 && gfx.wb_iova == 0);

    test_start_order_and_errors();
    test_rlc(&c);
    test_rlc_v24_tap_delays(&c);
    test_csib_load(&c);
    test_rs64(&c);
    test_full_sequence_smoke_submit();

    rdna3_dma_free(&c, slot_rlc);
    rdna3_dma_free(&c, slot_pfp);
    rdna3_dma_free(&c, slot_me);
    rdna3_dma_free(&c, slot_mec);
    rdna3_core_shutdown(&c);
    puts("gfx: OK");
    return 0;
}




