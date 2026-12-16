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

static uint32_t B0 = 0x0000; /* GC base 0 */
static uint32_t B1 = 0x1000; /* GC base 1 */

static uint32_t mmio_get(uint32_t off_dw) { return g_gone ? 0xFFFFFFFFu : g_mmio[off_dw]; }
static void mmio_set(uint32_t off_dw, uint32_t v)
{
    if (off_dw == B0 + 0x0da8) { assert(g_grbm_n < 16); g_grbm[g_grbm_n++] = v; }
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

    /* --- PFP load (v1 JT) --- */
    g_mmio[B1 + 0x0803] = 0; /* CP_ME_CNTL starts clear */
    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_PFP, slot_pfp, 4096) == RDNA3_OK);
    assert(gfx.pfp_loaded && gfx.stage == RDNA3_GFX_STAGE_ME);
    assert((g_mmio[B1 + 0x0803] & 0x14000000u) == 0x14000000u); /* ME_HALT|PFP_HALT set during load */
    assert(g_mmio[B1 + 0x5814] == 0x1234); /* PFP ucode version */
    assert(g_mmio[B1 + 0x5815] == 0x1003); /* last JT dword */

    /* --- ME load --- */
    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_ME, slot_me, 4096) == RDNA3_OK);
    assert(gfx.me_loaded && gfx.stage == RDNA3_GFX_STAGE_MEC);
    assert(g_mmio[B1 + 0x5816] == 0x1234);
    assert(g_mmio[B1 + 0x5817] == 0x1003);

    /* --- MEC load (MEC1 only) --- */
    g_mmio[B1 + 0x0802] = 0;
    assert(rdna3_gfx_load_ucode(&c, &gfx, RDNA3_FW_MEC, slot_mec, 4096) == RDNA3_OK);
    assert(gfx.mec_loaded && gfx.stage == RDNA3_GFX_STAGE_RING);
    assert((g_mmio[B1 + 0x0802] & 0x50000000u) == 0x50000000u); /* MEC_ME1/ME2 halt set */
    assert(g_mmio[B1 + 0x581a] == 0x1234);
    assert(g_mmio[B1 + 0x581b] == 0x1003);
    /* no MEC2 write */
    assert(g_mmio[B1 + 0x581c] == 0);
    assert(g_mmio[B1 + 0x581d] == 0);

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
        rdna3_gfx_stop(&c, &small);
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

    rdna3_gfx_stop(&c, &gfx);
    assert(g_mmio[B0 + 0x1de1] == 0 && g_mmio[B0 + 0x1f40] == 0);
    assert(!gfx.gfx_enabled && gfx.ring_slot == 0xFFFFFFFFu);

    rdna3_dma_free(&c, slot_rlc);
    rdna3_dma_free(&c, slot_pfp);
    rdna3_dma_free(&c, slot_me);
    rdna3_dma_free(&c, slot_mec);
    rdna3_core_shutdown(&c);
    puts("gfx: OK");
    return 0;
}
