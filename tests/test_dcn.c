/* Host test of the DCN 3.2 boot-display module: make test-c
 * A mock register file emulates a firmware-lit pipe 0 (1920x1080, ARGB8888) and checks that the
 * probe is strictly read-only and that set_scanout follows lock -> HIGH -> LOW -> unlock. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "rdna3_dcn.h"
#include "rdna3_dcn_replay.h"
#include "rdna3_ih.h"
#include "rdna3_vram.h"
#include "mode_timing.h"

#define DCN_BASE 0x0034C0u            /* base[2] of the DMU block, dwords */
#define BYTE(reg) ((DCN_BASE + (reg)) * 4u)
#define DCCG(reg) (0x34u + (reg))            /* base[1] of the DMU block */

static void test_replay(void);

static uint16_t g_cmd;
static uint32_t g_regs[0x80000 / 4];
static int      g_writes, g_gone, g_fail_write_off, g_seq_n;
static uint32_t g_seq[16];            /* byte offsets of writes, in order */
static uint32_t g_seq_val[16];
static int      g_dmub_alive;         /* mock DMCUB firmware */
static uint8_t  g_vram[24u << 20];    /* mock BAR0 */

static int cfg_r(void* c, uint16_t o, uint16_t* v) {
    (void)c;
    switch (o) { case 0: *v = 0x1002; break; case 2: *v = 0x744C; break; case 4: *v = g_cmd; break;
                 case 8: *v = 0xC8; break; default: *v = 0; }
    return 0;
}
static int cfg_w(void* c, uint16_t o, uint16_t v) { (void)c; if (o == 4) g_cmd = v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) {
    (void)c; *t = 0;
    if (i == 0) { *idx = 0; *sz = 256ull << 20; return 0; }
    if (i == 2) { *idx = 2; *sz = 2ull << 20; return 0; }
    if (i == 5) { *idx = 5; *sz = 512ull << 10; return 0; }
    return -1;
}
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) {
    (void)c;
    if (b == 0) { assert(o + 4u <= sizeof(g_vram)); memcpy(v, g_vram + o, 4); return 0; }
    assert(b == 5);
    *v = g_gone ? 0xFFFFFFFFu : g_regs[o / 4];
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c;
    if (b == 0) { assert(o + 4u <= sizeof(g_vram)); memcpy(g_vram + o, &v, 4); return 0; }
    assert(b == 5);
    if (g_fail_write_off && o == (uint32_t)g_fail_write_off) return -1;
    if (g_seq_n < 16) { g_seq[g_seq_n] = o; g_seq_val[g_seq_n] = v; }
    g_seq_n++; g_writes++;
    g_regs[o / 4] = v;
    if (g_dmub_alive && o == BYTE(RDNA3_DCN_DMCUB_INBOX1_WPTR))
        g_regs[BYTE(RDNA3_DCN_DMCUB_INBOX1_RPTR) / 4] = v;
    if (g_dmub_alive && o == BYTE(RDNA3_DCN_DMCUB_CNTL2) && !(v & 1u))
        g_regs[BYTE(RDNA3_DCN_DMCUB_SCRATCH0) / 4] = 1;
    return 0;
}
static int da(void* c, uint64_t s, void** op, uint64_t* iova) { (void)c; (void)s; (void)op; (void)iova; return -1; }
static void df(void* c, void* op) { (void)c; (void)op; }

static rdna3_core_t g_core;

#define FB_START   0x8000000000ull    /* MC address of VRAM offset 0 */
#define FB_VRAM_OFF 0x00100000ull
#define W 1920u
#define H 1080u

static void set_pipe(uint32_t p, int otg_on, int hubp_blank, uint64_t mc, uint32_t fmt, uint32_t w, uint32_t h, uint32_t pitch)
{
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_CONTROL(p)) / 4] = otg_on ? 0x00010001u : 0;
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_H_TOTAL(p)) / 4] = 2200 - 1;
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_V_TOTAL(p)) / 4] = 1125 - 1;
    /* blank_start = total - front porch, blank_end = blank_start - active (amdgpu convention) */
    uint32_t hs = 2200 - 88, vs = 1125 - 4;
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_H_BLANK_START_END(p)) / 4] = hs | ((hs - w) << 16);
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_V_BLANK_START_END(p)) / 4] = vs | ((vs - h) << 16);
    g_regs[BYTE(RDNA3_DCN_HUBP_DCHUBP_CNTL(p)) / 4] = hubp_blank ? 1 : 0;
    g_regs[BYTE(RDNA3_DCN_HUBP_DCSURF_SURFACE_CONFIG(p)) / 4] = fmt;
    g_regs[BYTE(RDNA3_DCN_HUBP_DCSURF_PRI_VIEWPORT_DIMENSION(p)) / 4] = w | (h << 16);
    g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_PITCH(p)) / 4] = pitch - 1;
    g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(p)) / 4] = (uint32_t)mc;
    g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(p)) / 4] = (uint32_t)(mc >> 32);
}

static void setup(int with_dmu, uint8_t major, uint8_t minor, uint8_t nbase)
{
    rdna3_hal_t hal = { 0, cfg_r, cfg_w, bar, mr, mw, da, df, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    memset(g_regs, 0, sizeof(g_regs));
    g_writes = g_gone = g_fail_write_off = g_seq_n = 0;
    assert(rdna3_core_init(&g_core, &hal) == RDNA3_OK);
    assert(rdna3_core_probe(&g_core) == RDNA3_OK);
    g_core.ip_valid = 1;
    g_core.ip_info.numIPs = with_dmu ? 2 : 1;
    g_core.ip_info.vramSizeMB = 16384;
    memset(g_core.ip, 0, sizeof(g_core.ip));
    g_core.ip[0].hwID = RDNA3_HWID_GC; g_core.ip[0].numBase = 1; g_core.ip[0].major = 11;
    if (with_dmu) {
        g_core.ip[1].hwID = RDNA3_HWID_DMU; g_core.ip[1].numBase = nbase;
        g_core.ip[1].major = major; g_core.ip[1].minor = minor; g_core.ip[1].revision = 1;
        g_core.ip[1].base[0] = 0x12; g_core.ip[1].base[1] = 0x34; g_core.ip[1].base[2] = DCN_BASE;
    }
    g_core.vram_aperture_valid = 1; g_core.vram_fb_start = FB_START; g_core.vram_visible = 256ull << 20;
    set_pipe(0, 1, 0, FB_START + FB_VRAM_OFF, RDNA3_DCN_FMT_ARGB8888, W, H, 2048);
}

static void test_probe(void)
{
    rdna3_dcn_info_t i;
    setup(1, 3, 2, 3);
    assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_OK);
    assert(g_writes == 0);                                   /* strictly read-only */
    assert(i.major == 3 && i.minor == 2 && i.base == DCN_BASE && i.npipes == 4);
    assert(i.active_pipes == 1);
    const rdna3_dcn_pipe_t* p = &i.pipe[0];
    assert(p->otg_enabled && p->hubp_active && p->bpp == 32);
    assert(p->h_total == 2200 && p->v_total == 1125);
    assert(p->h_active == W && p->v_active == H);
    assert(p->pitch_pixels == 2048 && p->viewport_w == W && p->viewport_h == H);
    assert(p->surface_mc == FB_START + FB_VRAM_OFF);
    assert(p->in_vram && p->vram_offset == FB_VRAM_OFF && p->cpu_visible);
    assert(!i.pipe[1].otg_enabled && !i.pipe[1].hubp_active && i.pipe[1].surface_mc == 0);
}

static void test_variants(void)
{
    rdna3_dcn_info_t i;

    /* OTG running but HUBP blanked: not active. */
    setup(1, 3, 2, 3); set_pipe(0, 1, 1, FB_START + FB_VRAM_OFF, 8, W, H, 2048);
    assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_OK && i.active_pipes == 0 && i.pipe[0].otg_enabled);
    /* only OTG_MASTER_EN without the CURRENT state bit: timing generator is not really running. */
    setup(1, 3, 2, 3); g_regs[BYTE(RDNA3_DCN_OTG_OTG_CONTROL(0)) / 4] = 1;
    assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_OK && !i.pipe[0].otg_enabled && i.active_pipes == 0);
    /* surface beyond the BAR0 window: found in VRAM but not CPU visible. */
    setup(1, 3, 2, 3); set_pipe(0, 1, 0, FB_START + (512ull << 20), 8, W, H, 2048);
    assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_OK);
    assert(i.pipe[0].in_vram && !i.pipe[0].cpu_visible && i.pipe[0].vram_offset == (512ull << 20));
    /* surface outside VRAM (system memory): not in_vram. */
    setup(1, 3, 2, 3); set_pipe(0, 1, 0, 0x1000000ull, 8, W, H, 2048);
    assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_OK && i.pipe[0].hubp_active && !i.pipe[0].in_vram);
    /* GMC aperture not probed: no VRAM claims. */
    setup(1, 3, 2, 3); g_core.vram_aperture_valid = 0;
    assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_OK && !i.pipe[0].in_vram && !i.pipe[0].cpu_visible);
    /* 16 bpp and 64 bit address bits above 32. */
    setup(1, 3, 2, 3); set_pipe(0, 1, 0, FB_START + FB_VRAM_OFF, RDNA3_DCN_FMT_RGB565, 800, 600, 800);
    assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_OK && i.pipe[0].bpp == 16 && i.pipe[0].h_active == 800);
    assert(i.pipe[0].surface_mc >> 32 == 0x80);
    assert(rdna3_dcn_format_bpp(26) == 64 && rdna3_dcn_format_bpp(10) == 32 && rdna3_dcn_format_bpp(65) == 0);
}

static void test_errors(void)
{
    rdna3_dcn_info_t i;
    assert(rdna3_dcn_probe(NULL, &i) == RDNA3_E_INVAL);
    setup(0, 0, 0, 0); assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_E_NOENT);
    setup(1, 3, 1, 3); assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_E_UNSUPP);    /* DCN 3.1 */
    setup(1, 2, 1, 3); assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_E_UNSUPP);    /* DCN 2.1 */
    setup(1, 3, 2, 2); assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_E_DATA);      /* no base idx 2 */
    setup(1, 3, 2, 3); g_gone = 1;
    assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_E_NODEV);
    assert(g_writes == 0);
}

static void test_set_scanout_conflicts(void)
{
    rdna3_vram_layout_t layout;
    uint64_t nb = FB_START + 0x04000000ull; /* 64 MB into VRAM, free */
    uint64_t scanout1_off = 0x02000000ull;  /* pipe 1 active scanout */

    setup(1, 3, 2, 3);
    rdna3_vram_layout_init(&layout, 16ull << 30, g_core.vram_visible, g_core.vram_fb_start, 0, 0);
    assert(rdna3_vram_layout_add(&layout, 0, 1ull << 20, RDNA3_VRAM_REGION_FIRMWARE, 0) == RDNA3_OK);
    assert(rdna3_vram_layout_add(&layout, 0x00400000ull, 0x1000, RDNA3_VRAM_REGION_SCRATCH, 0) == RDNA3_OK);
    /* Pipe 0 current scanout (from setup) and pipe 1 active scanout. */
    assert(rdna3_vram_layout_add(&layout, FB_VRAM_OFF, 0x01000000ull, RDNA3_VRAM_REGION_SCANOUT, 0) == RDNA3_OK);
    assert(rdna3_vram_layout_add(&layout, scanout1_off, 0x01000000ull, RDNA3_VRAM_REGION_SCANOUT, 1) == RDNA3_OK);
    assert(rdna3_vram_layout_add(&layout, 0x06000000ull, 0x00100000ull, RDNA3_VRAM_REGION_PSP_STAGING, 0) == RDNA3_OK);
    g_core.vram_layout = &layout;

    /* Moving into another active scanout is rejected (clear conflict). */
    assert(rdna3_dcn_set_scanout(&g_core, 0, FB_START + scanout1_off, NULL) == RDNA3_E_NOSPC);
    assert(g_writes == 0);

    /* Moving into PSP staging is rejected. */
    assert(rdna3_dcn_set_scanout(&g_core, 0, FB_START + 0x06000000ull, NULL) == RDNA3_E_NOSPC);
    assert(g_writes == 0);

    /* Moving into firmware/scratch reserved range is rejected. */
    assert(rdna3_dcn_set_scanout(&g_core, 0, FB_START + 0x1000, NULL) == RDNA3_E_NOSPC);
    assert(rdna3_dcn_set_scanout(&g_core, 0, FB_START + 0x00400000ull, NULL) == RDNA3_E_NOSPC);
    assert(g_writes == 0);

    /* Moving to own current scanout range is allowed (same pipe). */
    assert(rdna3_dcn_set_scanout(&g_core, 0, FB_START + FB_VRAM_OFF, NULL) == RDNA3_OK);

    /* Moving to a free range is allowed. */
    setup(1, 3, 2, 3);
    g_core.vram_layout = &layout;
    assert(rdna3_dcn_set_scanout(&g_core, 0, nb, NULL) == RDNA3_OK);
    g_core.vram_layout = NULL;
}

static void test_set_scanout(void)
{
    rdna3_dcn_pipe_t after;
    const uint64_t nb = FB_START + 0x04000000ull;           /* 64 MB into VRAM */
    uint32_t fc = BYTE(RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(0));
    uint32_t hi = BYTE(RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(0));
    uint32_t lo = BYTE(RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(0));

    setup(1, 3, 2, 3);
    assert(rdna3_dcn_set_scanout(&g_core, 0, nb, &after) == RDNA3_OK);
    assert(g_seq_n == 4);                                       /* lock, HIGH, LOW, unlock */
    assert(g_seq[0] == fc && (g_seq_val[0] & 1u));
    assert(g_seq[1] == hi && g_seq_val[1] == (uint32_t)(nb >> 32));
    assert(g_seq[2] == lo && g_seq_val[2] == (uint32_t)nb);
    assert(g_seq[3] == fc && !(g_seq_val[3] & 1u));
    assert(after.surface_mc == nb && after.vram_offset == 0x04000000ull);
    assert(after.h_active == W && after.pitch_pixels == 2048);   /* geometry untouched */
    /* only the three registers of pipe 0's HUBPREQ were touched */
    for (int k = 0; k < 4; k++) assert(g_seq[k] == fc || g_seq[k] == hi || g_seq[k] == lo);

    /* argument checks: nothing is written */
    setup(1, 3, 2, 3);
    assert(rdna3_dcn_set_scanout(&g_core, 4, nb, NULL) == RDNA3_E_INVAL);
    assert(rdna3_dcn_set_scanout(&g_core, 0, nb + 4, NULL) == RDNA3_E_INVAL);         /* misaligned */
    assert(rdna3_dcn_set_scanout(&g_core, 0, 0, NULL) == RDNA3_E_INVAL);
    assert(rdna3_dcn_set_scanout(&g_core, 0, 1ull << 48, NULL) == RDNA3_E_INVAL);     /* > 48 bit */
    assert(rdna3_dcn_set_scanout(&g_core, 0, FB_START - 0x10000ull, NULL) == RDNA3_E_INVAL); /* before VRAM */
    assert(rdna3_dcn_set_scanout(&g_core, 0, FB_START + g_core.vram_visible - 256, NULL) == RDNA3_E_INVAL); /* footprint past aperture */
    assert(rdna3_dcn_set_scanout(&g_core, 1, nb, NULL) == RDNA3_E_NOTREADY);          /* pipe 1 is off */
    assert(g_writes == 0);

    /* someone else holds the update lock: refuse, do not touch it */
    g_regs[fc / 4] = 1;
    assert(rdna3_dcn_set_scanout(&g_core, 0, nb, NULL) == RDNA3_E_NOTREADY && g_writes == 0);
    g_regs[fc / 4] = 0;

    /* a failing address write still releases the lock */
    g_fail_write_off = (int)lo;
    assert(rdna3_dcn_set_scanout(&g_core, 0, nb, NULL) == RDNA3_E_IO);
    assert(!(g_regs[fc / 4] & 1u));
    g_fail_write_off = 0;

    /* all-ones device */
    g_gone = 1; g_writes = 0;
    assert(rdna3_dcn_set_scanout(&g_core, 0, nb, NULL) == RDNA3_E_NODEV && g_writes == 0);
}

static void test_tiling_dcc(void)
{
    rdna3_dcn_info_t i;
    rdna3_vram_layout_t layout;
    uint64_t nb = FB_START + 0x04000000ull;
    setup(1, 3, 2, 3);
    g_regs[BYTE(RDNA3_DCN_HUBP_DCSURF_TILING_CONFIG(0)) / 4] = 5u;
    g_regs[BYTE(RDNA3_DCN_HUBP_DCSURF_ADDR_CONFIG(0)) / 4] = (2u << 0) | (1u << 6);
    g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_CONTROL(0)) / 4] = RDNA3_DCN_M_DCSURF_SURFACE_CONTROL__PRIMARY_SURFACE_DCC_EN;
    g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS(0)) / 4] = 0x00200000u;
    g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH(0)) / 4] = 0x80u;
    assert(rdna3_dcn_probe(&g_core, &i) == RDNA3_OK);
    assert(i.pipe[0].sw_mode == 5);
    assert(i.pipe[0].dcc_enable == 1);
    assert(i.pipe[0].num_pipes == 2);
    assert(i.pipe[0].pipe_interleave == 1);
    assert(i.pipe[0].meta_surface_mc == (FB_START + 0x00200000ull));
    assert(i.pipe[0].in_vram == 1);
    assert(i.pipe[0].cpu_visible == 0);
    assert(rdna3_dcn_surface_span_bytes(&i.pipe[0]) == 0);

    assert(rdna3_dcn_set_scanout(&g_core, 0, FB_START + FB_VRAM_OFF, NULL) == RDNA3_OK);

    rdna3_vram_layout_init(&layout, 16ull << 30, g_core.vram_visible, g_core.vram_fb_start, 0, 0);
    assert(rdna3_vram_layout_add(&layout, 0x04000000ull, 0x00100000ull, RDNA3_VRAM_REGION_PSP_STAGING, 0) == RDNA3_OK);
    g_core.vram_layout = &layout;
    assert(rdna3_dcn_set_scanout(&g_core, 0, nb, NULL) == RDNA3_E_NOSPC);
    g_core.vram_layout = NULL;
}

static void test_set_mode(void)
{
    rdna3_dcn_timing_t tm;
    uint64_t nb = FB_START + 0x05000000ull;
    uint32_t fc = BYTE(RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(0));
    memset(&tm, 0, sizeof(tm));
    tm.h_active = 1920; tm.v_active = 1080; tm.h_total = 2200; tm.v_total = 1125;
    tm.h_sync_start = 2008; tm.h_sync_end = 2052;
    tm.v_sync_start = 1084; tm.v_sync_end = 1089;
    tm.pixel_format = RDNA3_DCN_FMT_ARGB8888;
    tm.pitch_pixels = 2048;

    setup(1, 3, 2, 3);
    assert(rdna3_dcn_set_mode(&g_core, 0, &tm, nb, 0, NULL) == RDNA3_E_INVAL);
    assert(g_writes == 0);

    assert(rdna3_dcn_set_mode(&g_core, 0, &tm, nb, RDNA3_DCN_BRINGUP_MODESET, NULL) == RDNA3_OK);
    assert(g_writes > 0);
    assert(g_regs[BYTE(RDNA3_DCN_OTG_OTG_H_TOTAL(0)) / 4] == (2200 - 1));
    assert(g_regs[BYTE(RDNA3_DCN_OTG_OTG_V_TOTAL(0)) / 4] == (1125 - 1));
    assert(g_regs[BYTE(RDNA3_DCN_HUBP_DCSURF_PRI_VIEWPORT_DIMENSION(0)) / 4] == (1920u | (1080u << 16)));
    assert(g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_PITCH(0)) / 4] == (2048 - 1));
    assert((g_regs[BYTE(RDNA3_DCN_HUBP_DCSURF_SURFACE_CONFIG(0)) / 4] & 0x7Fu) == RDNA3_DCN_FMT_ARGB8888);
    assert(g_regs[BYTE(RDNA3_DCN_HUBP_DCSURF_TILING_CONFIG(0)) / 4] == 0);
    assert(g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_CONTROL(0)) / 4] == 0);
    assert(g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(0)) / 4] == (uint32_t)nb);
    assert(!(g_regs[fc / 4] & 1u));
    assert(g_regs[BYTE(RDNA3_DCN_OTG_OTG_CONTROL(0)) / 4] & RDNA3_DCN_M_OTG_CONTROL__OTG_MASTER_EN);
    assert((g_regs[BYTE(RDNA3_DCN_HUBP_DCHUBP_CNTL(0)) / 4] & RDNA3_DCN_M_DCHUBP_CNTL__HUBP_BLANK_EN) == 0);
}

static void test_dmub_boot(void)
{
    uint8_t* ring = g_vram + 0x1300000;
    rdna3_dcn_dmub_t d;
    rdna3_dcn_dmub_params_t p = {
        { FB_START + 0x1000000, 0x40000 }, { FB_START + 0x1100000, 0x40000 },
        { FB_START + 0x1200000, 0x40000 }, { FB_START + 0x1300000, 0x10000 },
        { FB_START + 0x1400000, 0x10000 }, { FB_START + 0x1500000, 0x10000 } };
    setup(1, 3, 2, 4);
    assert(rdna3_dcn_dmub_boot(&g_core, &p, &d, 0) == RDNA3_E_INVAL);
    assert(g_writes == 0);
    g_regs[BYTE(RDNA3_DCN_DCN_VM_FB_LOCATION_BASE) / 4] = (uint32_t)(FB_START >> 24);
    /* Firmware never reports ready. */
    assert(rdna3_dcn_dmub_boot(&g_core, &p, &d, RDNA3_DCN_BRINGUP_DMUB) == RDNA3_E_TIMEDOUT);
    assert(!d.ready);
    g_dmub_alive = 1;
    assert(rdna3_dcn_dmub_boot(&g_core, &p, &d, RDNA3_DCN_BRINGUP_DMUB) == RDNA3_OK);
    assert(d.ready);
    assert(g_regs[BYTE(RDNA3_DCN_DMCUB_REGION3_CW0_OFFSET) / 4] == 0x1000000u);
    assert(g_regs[BYTE(RDNA3_DCN_DMCUB_REGION3_CW0_TOP_ADDRESS) / 4] == (0x8003FFFFu));
    assert(g_regs[BYTE(RDNA3_DCN_DMCUB_REGION3_CW4_OFFSET_HIGH) / 4] == (uint32_t)(FB_START >> 32));
    assert(g_regs[BYTE(RDNA3_DCN_DMCUB_INBOX1_SIZE) / 4] == RDNA3_DCN_DMUB_RB_SIZE);
    assert(!(g_regs[BYTE(RDNA3_DCN_DMCUB_CNTL2) / 4] & 1u));

    /* Cold DP path: the mock sink reports zero capabilities, so training is refused and
     * the PHY is switched off again. Checks the DMUB command stream. */
    rdna3_dcn_dp_config_t k = { .otg = 1, .opp = 1, .dpp = 1, .dig = 1, .phy = 2, .lane_count = 4,
                                .link_rate = 0x0A, .pixclk_100hz = 1485000, .bpc = 8, .dprefclk_khz = 600000 };
    g_regs[BYTE(RDNA3_DCN_AUX_SW_STATUS(0)) / 4] = RDNA3_DCN_M_AUX_SW_STATUS__AUX_SW_DONE |
        (1u << RDNA3_DCN_S_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT);
    assert(rdna3_dcn_dp_enable(&g_core, &d, &k, 0) == RDNA3_E_INVAL);
    assert(rdna3_dcn_dp_enable(&g_core, &d, &k, RDNA3_DCN_BRINGUP_ALL) == RDNA3_E_UNSUPP);
    assert(ring[0] == 128 && ring[1] == 0);    /* DIGX_ENCODER_CONTROL */
    assert(ring[64 + 1] == 1 && ring[64 + 4] == 2 && ring[64 + 5] == 1); /* PHY enable */
    assert(ring[128 + 1] == 1 && ring[128 + 5] == 0);                    /* PHY disable */
    assert(d.wptr == 3 * RDNA3_DCN_DMUB_CMD_SIZE);
    assert(g_regs[DCCG(RDNA3_DCN_DP_DTO_PHASE(1))] == 148500000u);
    assert(g_regs[DCCG(RDNA3_DCN_DP_DTO_MODULO(1))] == 600000000u);
    k.lane_count = 1; k.link_rate = 0x06;       /* 1080p60 does not fit RBR x1 */
    assert(rdna3_dcn_dp_enable(&g_core, &d, &k, RDNA3_DCN_BRINGUP_ALL) == RDNA3_E_INVAL);
    g_dmub_alive = 0;
}

static void test_pipe_setup(void)
{
    rdna3_dcn_watermarks_t w = { 4000, 4000, 8000, 7000, 20000, 20000, 0x100, 0x100 };
    setup(1, 3, 2, 4);
    assert(rdna3_dcn_dccg_set_dppclk(&g_core, 1, 300000, 600000, 0) == RDNA3_E_INVAL);
    assert(rdna3_dcn_hubbub_set_watermarks(&g_core, &w, 100, 0) == RDNA3_E_INVAL);
    assert(g_writes == 0);
    assert(rdna3_dcn_dccg_set_dppclk(&g_core, 1, 300000, 600000, RDNA3_DCN_BRINGUP_DCCG) == RDNA3_OK);
    assert(g_regs[DCCG(RDNA3_DCN_DPPCLK_DTO_PARAM(1))] == (128u | (255u << 16)));
    assert(g_regs[DCCG(RDNA3_DCN_DPPCLK_DTO_CTRL)] == 0x10u);
    assert(rdna3_dcn_hubbub_set_watermarks(&g_core, &w, 100, RDNA3_DCN_BRINGUP_MODESET) == RDNA3_OK);
    for (uint32_t s = 0; s < 4; s++)
        assert(g_regs[BYTE(RDNA3_DCN_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK(s)) / 4] == 400u);
    assert(rdna3_dcn_dpp_setup(&g_core, 1, 1920, 1080, RDNA3_DCN_BRINGUP_MODESET) == RDNA3_OK);
    assert(g_regs[BYTE(RDNA3_DCN_MPC_SIZE(1)) / 4] == (1920u | (1080u << 16)));
    assert(g_regs[BYTE(RDNA3_DCN_SCL_MODE(1)) / 4] == 6u);
    assert(rdna3_dcn_opp_setup(&g_core, 1, 1920, RDNA3_DCN_BRINGUP_MODESET) == RDNA3_OK);
    assert(g_regs[BYTE(RDNA3_DCN_OPTC_WIDTH_CONTROL(1)) / 4] == 1920u);
}

static void test_dmub_load(void)
{
    static uint8_t fw[0x100 + 0x400];
    const uint32_t len = sizeof(fw), hdr = 0x100, inst = 0x400, off = 16u << 20;
    rdna3_dcn_dmub_t d;
    setup(1, 3, 2, 4);
    g_regs[BYTE(RDNA3_DCN_DCN_VM_FB_LOCATION_BASE) / 4] = (uint32_t)(FB_START >> 24);
    g_dmub_alive = 1;
    memset(fw, 0, sizeof(fw)); memset(g_vram, 0, sizeof(g_vram));
    uint32_t hsz = 40;
    memcpy(fw, &len, 4); memcpy(fw + 4, &hsz, 4); fw[8] = 1;
    memcpy(fw + 24, &hdr, 4); memcpy(fw + 32, &inst, 4);
    fw[0x200] = 0x5A;                                 /* first byte after the PSP header */
    /* No VBIOS yet. */
    assert(rdna3_dcn_dmub_load(&g_core, fw, len, off, &d, RDNA3_DCN_BRINGUP_DMUB) == RDNA3_E_NOENT);
    g_vram[0] = 0x55; g_vram[1] = 0xAA; g_vram[2] = 2; g_vram[0x48] = 0x80;
    memcpy(g_vram + 0x84, "ATOM", 4);
    /* Overlapping the boot framebuffer or the VBIOS prefix is refused. */
    assert(rdna3_dcn_dmub_load(&g_core, fw, len, 0, &d, RDNA3_DCN_BRINGUP_DMUB) == RDNA3_E_INVAL);
    assert(rdna3_dcn_dmub_load(&g_core, fw, len, FB_VRAM_OFF, &d, RDNA3_DCN_BRINGUP_DMUB) == RDNA3_E_NOSPC);
    assert(g_writes == 0);
    assert(rdna3_dcn_dmub_load(&g_core, fw, len, off, &d, RDNA3_DCN_BRINGUP_DMUB) == RDNA3_OK);
    assert(d.ready && g_vram[off] == 0x5A);
    assert(!memcmp(g_vram + off + 0x2C0000, g_vram, 1024));
    assert(g_regs[BYTE(RDNA3_DCN_DMCUB_REGION3_CW0_TOP_ADDRESS) / 4] == 0x800001FFu);
    /* PSP path: no code copy, secure windows and SEC_CNTL untouched. */
    g_regs[BYTE(RDNA3_DCN_DMCUB_REGION3_CW0_TOP_ADDRESS) / 4] = 0x1234u;
    g_regs[BYTE(RDNA3_DCN_DMCUB_REGION3_CW1_TOP_ADDRESS) / 4] = 0x5678u;
    g_regs[BYTE(RDNA3_DCN_DMCUB_SEC_CNTL) / 4] = 0xABCDu;
    g_regs[BYTE(RDNA3_DCN_DMCUB_SCRATCH0) / 4] = 0;
    assert(rdna3_dcn_dmub_start_psp(&g_core, fw, len, off, &d, RDNA3_DCN_BRINGUP_DMUB) == RDNA3_OK);
    assert(d.ready && g_vram[off] == 0);
    assert(g_regs[BYTE(RDNA3_DCN_DMCUB_REGION3_CW0_TOP_ADDRESS) / 4] == 0x1234u);
    assert(g_regs[BYTE(RDNA3_DCN_DMCUB_REGION3_CW1_TOP_ADDRESS) / 4] == 0x5678u);
    assert(g_regs[BYTE(RDNA3_DCN_DMCUB_SEC_CNTL) / 4] == 0xABCDu);
    fw[8] = 2;
    assert(rdna3_dcn_dmub_load(&g_core, fw, len, off, &d, RDNA3_DCN_BRINGUP_DMUB) == RDNA3_E_DATA);
    g_dmub_alive = 0;
}

static void test_aux_dpcd_edid(void)
{
    uint8_t dpcd[4] = {0};
    uint8_t edid[128];
    rdna3_dcn_aux_reply_t r;
    setup(1, 3, 2, 3);
    g_regs[BYTE(RDNA3_DCN_AUX_SW_STATUS(0)) / 4] = RDNA3_DCN_M_AUX_SW_STATUS__AUX_SW_DONE | (1u << RDNA3_DCN_S_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT);
    g_regs[BYTE(RDNA3_DCN_AUX_SW_DATA(0)) / 4] = 0x00000000u;

    assert(rdna3_dcn_aux_transfer(&g_core, 0, 0x9, 0x0000, NULL, 1, &r, 0) == RDNA3_E_INVAL);
    assert(rdna3_dcn_dpcd_read(&g_core, 0, 0x0000, dpcd, 4, 0) == RDNA3_E_INVAL);
    assert(rdna3_dcn_edid_read(&g_core, 0, edid, 0) == RDNA3_E_INVAL);

    g_writes = 0;
    assert(rdna3_dcn_aux_transfer(&g_core, 0, 0x9, 0x0100, NULL, 1, &r, RDNA3_DCN_BRINGUP_LINK) == RDNA3_OK);
    assert(g_writes > 0);
    assert(g_regs[BYTE(RDNA3_DCN_AUX_CONTROL(0)) / 4] & RDNA3_DCN_M_AUX_CONTROL__AUX_EN);
    assert(g_regs[BYTE(RDNA3_DCN_AUX_SW_CONTROL(0)) / 4] & RDNA3_DCN_M_AUX_SW_CONTROL__AUX_SW_GO);

    memset(edid, 0xAA, sizeof(edid));
    assert(rdna3_dcn_dpcd_read(&g_core, 0, 0x0000, dpcd, sizeof(dpcd), RDNA3_DCN_BRINGUP_LINK) == RDNA3_OK);
    assert(rdna3_dcn_edid_read(&g_core, 0, edid, RDNA3_DCN_BRINGUP_LINK) == RDNA3_OK);
}

static void test_link_train(void)
{
    setup(1, 3, 2, 3);
    g_regs[BYTE(RDNA3_DCN_AUX_SW_STATUS(0)) / 4] = RDNA3_DCN_M_AUX_SW_STATUS__AUX_SW_DONE | (1u << RDNA3_DCN_S_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT);
    g_regs[BYTE(RDNA3_DCN_AUX_SW_DATA(0)) / 4] = 0;
    assert(rdna3_dcn_link_train_dp(&g_core, 0, 4, 0x14, 0) == RDNA3_E_INVAL);
    g_writes = 0;
    assert(rdna3_dcn_link_train_dp(&g_core, 0, 4, 0x14, RDNA3_DCN_BRINGUP_LINK) == RDNA3_OK);
    assert(g_writes > 0);
    assert(g_regs[BYTE(RDNA3_DCN_AUX_SW_CONTROL(0)) / 4] & RDNA3_DCN_M_AUX_SW_CONTROL__AUX_SW_GO);
}

static void test_dccg_init(void)
{
    setup(1, 3, 2, 3);
    g_regs[DCCG(RDNA3_DCN_DCCG_GATE_DISABLE_CNTL2)] = RDNA3_DCN_M_DCCG_GATE_DISABLE_CNTL2__DISPCLK_DCCG_GATE_DISABLE | 0x2;
    assert(rdna3_dcn_dccg_init(&g_core, 0) == RDNA3_E_INVAL);
    assert(rdna3_dcn_dccg_init(&g_core, RDNA3_DCN_BRINGUP_DCCG) == RDNA3_OK);
    assert((g_regs[DCCG(RDNA3_DCN_DCCG_GATE_DISABLE_CNTL2)] & RDNA3_DCN_M_DCCG_GATE_DISABLE_CNTL2__DISPCLK_DCCG_GATE_DISABLE) == 0);
    assert(g_regs[DCCG(RDNA3_DCN_DCCG_GATE_DISABLE_CNTL2)] & 0x2);
}

static void test_page_flip_vblank_hpd_outputs(void)
{
    rdna3_dcn_flip_status_t fs;
    rdna3_dcn_vblank_t vb;
    rdna3_dcn_hpd_t hpd;
    rdna3_dcn_outputs_t outs;
    const uint64_t nb = FB_START + 0x04000000ull;
    uint32_t fc = BYTE(RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(0));

    setup(1, 3, 2, 3);
    /* Page flip: behaves like scanout and records state. */
    assert(rdna3_dcn_page_flip(&g_core, 0, nb, 0, &fs) == RDNA3_OK);
    assert(fs.pipe == 0 && fs.pending == 0 && fs.locked == 0);
    assert(fs.current_mc == nb && fs.requested_mc == nb && fs.flip_count == 1);
    assert(g_core.dcn_flip_count[0] == 1 && g_core.dcn_requested_mc[0] == nb);

    /* get_flip_status reads back HW state. */
    assert(rdna3_dcn_get_flip_status(&g_core, 0, &fs) == RDNA3_OK);
    assert(fs.current_mc == nb && fs.flip_count == 1);

    /* wait/clear pending: simulate pending then clear on first poll iteration. */
    g_regs[fc / 4] = RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING;
    /* dcn_wait_flip_clear polls; we clear pending via fail-safe: make it already clear by zeroing */
    g_regs[fc / 4] = 0;
    assert(rdna3_dcn_page_flip(&g_core, 0, FB_START + FB_VRAM_OFF, 0, &fs) == RDNA3_OK);
    assert(fs.requested_mc == FB_START + FB_VRAM_OFF && fs.flip_count == 2);

    /* invalid pipe/args */
    assert(rdna3_dcn_page_flip(&g_core, 4, nb, 0, &fs) == RDNA3_E_INVAL);
    assert(rdna3_dcn_get_flip_status(&g_core, 4, &fs) == RDNA3_E_INVAL);

    /* Vblank: mock OTG_STATUS / STATUS_POSITION. */
    setup(1, 3, 2, 3);
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_STATUS(0)) / 4] = RDNA3_DCN_M_OTG_STATUS__OTG_V_BLANK;
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_STATUS_POSITION(0)) / 4] = (123u << 16) | 456u;
    assert(rdna3_dcn_get_vblank(&g_core, 0, &vb) == RDNA3_OK);
    assert(vb.pipe == 0 && vb.in_vblank == 1 && vb.in_active == 0);
    assert(vb.v_count == 123 && vb.h_count == 456);
    assert(vb.vblank_count == 1); /* rising edge */

    /* same state -> no new edge */
    assert(rdna3_dcn_get_vblank(&g_core, 0, &vb) == RDNA3_OK);
    assert(vb.vblank_count == 1);
    /* leave vblank then enter again -> edge */
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_STATUS(0)) / 4] = 0;
    assert(rdna3_dcn_get_vblank(&g_core, 0, &vb) == RDNA3_OK && vb.in_vblank == 0);
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_STATUS(0)) / 4] = RDNA3_DCN_M_OTG_STATUS__OTG_V_BLANK;
    assert(rdna3_dcn_get_vblank(&g_core, 0, &vb) == RDNA3_OK && vb.vblank_count == 2);

    /* wait_vblank: no edge within bounded iters -> timeout (no delay_ms in mock). */
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_STATUS(0)) / 4] = RDNA3_DCN_M_OTG_STATUS__OTG_V_BLANK;
    assert(rdna3_dcn_get_vblank(&g_core, 0, &vb) == RDNA3_OK);
    /* stays in vblank -> no rising edge */
    assert(rdna3_dcn_wait_vblank(&g_core, 0, 2, &vb) == RDNA3_E_TIMEDOUT);
    assert(vb.in_vblank == 1);

    /* HPD read. */
    setup(1, 3, 2, 3);
    g_regs[BYTE(RDNA3_DCN_HPD_DC_HPD_INT_STATUS(1)) / 4] = RDNA3_DCN_M_DC_HPD_INT_STATUS__DC_HPD_SENSE_DELAYED;
    g_regs[BYTE(RDNA3_DCN_HPD_DC_HPD_CONTROL(1)) / 4] = RDNA3_DCN_M_DC_HPD_CONTROL__DC_HPD_EN;
    assert(rdna3_dcn_hpd_read(&g_core, 1, &hpd) == RDNA3_OK);
    assert(hpd.hpd == 1 && hpd.connected == 1 && hpd.enabled == 1);
    assert(rdna3_dcn_hpd_read(&g_core, RDNA3_DCN_MAX_HPD, &hpd) == RDNA3_E_INVAL);

    /* Outputs list: static mapping, marks active pipe 0. */
    setup(1, 3, 2, 3);
    assert(rdna3_dcn_list_outputs(&g_core, &outs) == RDNA3_OK);
    assert(outs.count == RDNA3_DCN_MAX_OUTPUTS);
    assert(outs.out[0].pipe == 0 && outs.out[0].connected == 1);
    assert(outs.out[1].pipe == -1);
    /* HPD sense can mark output connected even without active pipe. */
    g_regs[BYTE(RDNA3_DCN_HPD_DC_HPD_INT_STATUS(2)) / 4] = RDNA3_DCN_M_DC_HPD_INT_STATUS__DC_HPD_SENSE_DELAYED;
    assert(rdna3_dcn_list_outputs(&g_core, &outs) == RDNA3_OK);
    assert(outs.out[2].connected == 1);

    /* Disable pipe (bringup gated). */
    setup(1, 3, 2, 3);
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_CONTROL(0)) / 4] = RDNA3_DCN_M_OTG_CONTROL__OTG_MASTER_EN;
    g_regs[BYTE(RDNA3_DCN_HUBP_DCHUBP_CNTL(0)) / 4] = 0;
    assert(rdna3_dcn_disable_pipe(&g_core, 0, 0) == RDNA3_E_INVAL);
    assert(rdna3_dcn_disable_pipe(&g_core, 0, RDNA3_DCN_BRINGUP_MODESET) == RDNA3_OK);
    assert((g_regs[BYTE(RDNA3_DCN_OTG_OTG_CONTROL(0)) / 4] & RDNA3_DCN_M_OTG_CONTROL__OTG_MASTER_EN) == 0);
    assert((g_regs[BYTE(RDNA3_DCN_HUBP_DCHUBP_CNTL(0)) / 4] & RDNA3_DCN_M_DCHUBP_CNTL__HUBP_BLANK_EN) != 0);
}

static void test_new_dcn_features(void)
{
    rdna3_dcn_surface_layout_t layout;
    rdna3_dcn_hpd_event_t_out ev;
    rdna3_dcn_hpd_event_t_out evs[RDNA3_DCN_MAX_HPD];
    uint32_t count = 0;
    rdna3_dcn_vblank_t snaps[RDNA3_DCN_MAX_PIPES];
    uint32_t active = 0;
    rdna3_dcn_link_train_result_t tr;
    rdna3_dcn_cursor_t cur;
    uint8_t edid[256];
    uint32_t blocks = 0;

    setup(1, 3, 2, 3);

    /* Plane layout programming (bringup gated). */
    memset(&layout, 0, sizeof(layout));
    layout.sw_mode = 5;
    layout.num_pipes = 2;
    layout.pipe_interleave = 1;
    layout.dcc_enable = 1;
    layout.dcc_ind_blk = 2;
    layout.meta_surface_mc = FB_START + 0x00200000ull;
    assert(rdna3_dcn_set_plane_layout(&g_core, 0, &layout, 0) == RDNA3_E_INVAL);
    assert(rdna3_dcn_set_plane_layout(&g_core, 0, &layout, RDNA3_DCN_BRINGUP_MODESET) == RDNA3_OK);
    assert(g_regs[BYTE(RDNA3_DCN_HUBP_DCSURF_TILING_CONFIG(0)) / 4] == 5u);
    assert((g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_CONTROL(0)) / 4] & RDNA3_DCN_M_DCSURF_SURFACE_CONTROL__PRIMARY_SURFACE_DCC_EN) != 0);
    assert(g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS(0)) / 4] == 0x00200000u);

    /* HPD poll/event + ack. */
    g_regs[BYTE(RDNA3_DCN_HPD_DC_HPD_INT_STATUS(0)) / 4] = RDNA3_DCN_M_DC_HPD_INT_STATUS__DC_HPD_SENSE_DELAYED |
                                                        RDNA3_DCN_M_DC_HPD_INT_STATUS__DC_HPD_RX_INT_DELAYED;
    assert(rdna3_dcn_hpd_poll_event(&g_core, 0, 0, &ev) == RDNA3_OK);
    assert(ev.hpd == 0 && ev.connected == 1 && ev.rx_int == 1 && ev.event == RDNA3_DCN_HPD_RX);
    assert(rdna3_dcn_hpd_poll_event(&g_core, 0, 1, &ev) == RDNA3_OK);
    /* ack writes status back */
    assert(g_regs[BYTE(RDNA3_DCN_HPD_DC_HPD_INT_STATUS(0)) / 4] == (RDNA3_DCN_M_DC_HPD_INT_STATUS__DC_HPD_SENSE_DELAYED |
                                                                    RDNA3_DCN_M_DC_HPD_INT_STATUS__DC_HPD_RX_INT_DELAYED));

    assert(rdna3_dcn_poll_hotplug(&g_core, 0, evs, RDNA3_DCN_MAX_HPD, &count) == RDNA3_OK);
    assert(count == RDNA3_DCN_MAX_HPD);

    /* Vblank snapshot across pipes. */
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_STATUS(0)) / 4] = RDNA3_DCN_M_OTG_STATUS__OTG_V_ACTIVE_DISP;
    g_regs[BYTE(RDNA3_DCN_OTG_OTG_STATUS(1)) / 4] = RDNA3_DCN_M_OTG_STATUS__OTG_V_BLANK;
    assert(rdna3_dcn_snapshot_vblank(&g_core, snaps, &active) == RDNA3_OK);
    assert(active >= 1);
    assert(snaps[1].in_vblank == 1);

    /* Link training ex. */
    g_regs[BYTE(RDNA3_DCN_AUX_SW_STATUS(0)) / 4] = RDNA3_DCN_M_AUX_SW_STATUS__AUX_SW_DONE | (1u << RDNA3_DCN_S_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT);
    g_regs[BYTE(RDNA3_DCN_AUX_SW_DATA(0)) / 4] = 0;
    memset(&tr, 0xAA, sizeof(tr));
    assert(rdna3_dcn_link_train_dp_ex(&g_core, 0, 4, 0x14, 2, 2, &tr, 0) == RDNA3_E_INVAL);
    assert(rdna3_dcn_link_train_dp_ex(&g_core, 0, 4, 0x14, 2, 2, &tr, RDNA3_DCN_BRINGUP_LINK) == RDNA3_OK);
    assert(tr.lane_count == 4 && tr.link_rate == 0x14);

    /* EDID ext read (base block only with ext=0). */
    memset(edid, 0xCC, sizeof(edid));
    g_regs[BYTE(RDNA3_DCN_AUX_SW_STATUS(0)) / 4] = RDNA3_DCN_M_AUX_SW_STATUS__AUX_SW_DONE | (1u << RDNA3_DCN_S_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT);
    assert(rdna3_dcn_edid_read_ext(&g_core, 0, edid, sizeof(edid), &blocks, RDNA3_DCN_BRINGUP_LINK) == RDNA3_OK);
    assert(blocks >= 1);

    /* Cursor API: offsets unverified => UNSUPP, but args validated. */
    memset(&cur, 0, sizeof(cur));
    cur.enabled = 1;
    cur.surface_mc = FB_START + 0x00100000ull;
    cur.width = 64; cur.height = 64; cur.pitch_pixels = 64; cur.format = RDNA3_DCN_FMT_ARGB8888;
    assert(rdna3_dcn_cursor_set(&g_core, 0, &cur, 0) == RDNA3_E_INVAL);
    assert(rdna3_dcn_cursor_set(&g_core, 0, &cur, RDNA3_DCN_BRINGUP_MODESET) == RDNA3_E_UNSUPP);
    assert(rdna3_dcn_cursor_move(&g_core, 0, 10, 20, RDNA3_DCN_BRINGUP_MODESET) == RDNA3_E_UNSUPP);
    /* disable clears software state and returns OK (no MMIO). */
    g_core.dcn_cursor_enabled[0] = 1;
    g_core.dcn_cursor_mc[0] = cur.surface_mc;
    assert(rdna3_dcn_cursor_disable(&g_core, 0, RDNA3_DCN_BRINGUP_MODESET) == RDNA3_OK);
    assert(g_core.dcn_cursor_enabled[0] == 0 && g_core.dcn_cursor_mc[0] == 0);

    /* wait flip pending clear: already clear. */
    g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(0)) / 4] = 0;
    assert(rdna3_dcn_wait_flip_pending_clear(&g_core, 0, 10) == RDNA3_OK);
}

static void test_sm_modeset_flip_hotplug(void)
{
    rdna3_dcn_state_t st;
    rdna3_dcn_mock_clock_t clk;
    rdna3_dcn_timing_t tm;
    rdna3_dcn_flip_status_t fs;
    const uint64_t surf = FB_START + FB_VRAM_OFF;
    const uint64_t surf2 = FB_START + 0x02000000ull;

    setup(1, 3, 2, 3);
    rdna3_dcn_mock_clock_init(&clk);
    {
        rdna3_dcn_clock_if_t cif;
        rdna3_dcn_mock_clock_if(&clk, &cif);
        rdna3_dcn_state_init(&st, &cif, 100);
    }

    memset(&tm, 0, sizeof(tm));
    tm.h_active = W; tm.v_active = H;
    tm.h_total = 2200; tm.v_total = 1125;
    tm.pixel_format = RDNA3_DCN_FMT_ARGB8888;
    tm.pitch_pixels = 2048;

    /* Successful modeset. */
    assert(rdna3_dcn_modeset_sm(&g_core, &st, 0, 0, &tm, surf, RDNA3_DCN_BRINGUP_ALL) == RDNA3_OK);
    assert(st.pipe[0].state == RDNA3_DCN_PIPE_ENABLED);
    assert(st.pipe[0].committed_mc == surf);
    assert(st.pipe[0].last_good_mc == surf);
    assert(st.pipe[0].modeset_count == 1);
    assert(st.pipe[0].calc.valid == 1);
    assert(clk.dispclk_calls >= 1);
    assert(clk.dppclk_calls[0] >= 1);

    /* Invalid mode rejected. */
    {
        rdna3_dcn_timing_t bad = tm;
        bad.h_active = 0;
        assert(rdna3_dcn_modeset_sm(&g_core, &st, 0, 0, &bad, surf, RDNA3_DCN_BRINGUP_ALL) == RDNA3_E_INVAL);
        assert(st.pipe[0].state == RDNA3_DCN_PIPE_ENABLED); /* previous state preserved */
        assert(st.pipe[0].committed_mc == surf);
    }

    /* Repeated modeset. */
    assert(rdna3_dcn_modeset_sm(&g_core, &st, 0, 0, &tm, surf2, RDNA3_DCN_BRINGUP_ALL) == RDNA3_OK);
    assert(st.pipe[0].modeset_count == 2);
    assert(st.pipe[0].last_good_mc == surf2);
    assert(st.pipe[0].committed_mc == surf2);

    /* Atomic flip success. */
    memset(&fs, 0, sizeof(fs));
    assert(rdna3_dcn_atomic_flip_sm(&g_core, &st, 0, surf, 0, 0, &fs) == RDNA3_OK);
    assert(st.pipe[0].committed_mc == surf);
    assert(st.pipe[0].last_good_mc == surf);
    assert(fs.current_mc == surf);

    /* Flip timeout: force pending bit so wait cannot clear. */
    g_regs[BYTE(RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(0)) / 4] = RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING;
    assert(rdna3_dcn_atomic_flip_sm(&g_core, &st, 0, surf2, 1, 2, &fs) == RDNA3_E_TIMEDOUT);
    /* Recovery must restore last good surface. */
    assert(st.pipe[0].last_good_mc == surf);
    assert(st.pipe[0].committed_mc == surf);
    assert(st.pipe[0].recovery_count >= 1);
    assert(st.pipe[0].flip_timeouts >= 1);

    /* Hotplug IRQ handling. */
    g_regs[BYTE(RDNA3_DCN_HPD_DC_HPD_INT_STATUS(1)) / 4] = RDNA3_DCN_M_DC_HPD_INT_STATUS__DC_HPD_SENSE_DELAYED;
    assert(rdna3_dcn_hotplug_irq_handle(&g_core, &st, (1u << 1), 1) == RDNA3_OK);
    assert(st.output[1].connected == 1);
    assert(st.output[1].hotplug_count >= 1);
    assert(st.hotplug_irq_events >= 1);
    /* Disconnect event. */
    g_regs[BYTE(RDNA3_DCN_HPD_DC_HPD_INT_STATUS(1)) / 4] = 0;
    assert(rdna3_dcn_hotplug_irq_handle(&g_core, &st, (1u << 1), 1) == RDNA3_OK);
    assert(st.output[1].connected == 0);
    assert(st.output[1].hotplug_count >= 2);

    /* Invalid mode must not leave half-configured state: force DCCG init failure by bad bringup flag logic? */
    /* Use bad clock to force failure before commit. */
    clk.fail_dispclk = 1;
    assert(rdna3_dcn_modeset_sm(&g_core, &st, 0, 0, &tm, surf2, RDNA3_DCN_BRINGUP_ALL) == RDNA3_E_REJECT);
    /* Committed/last_good must remain the previous good surface. */
    assert(st.pipe[0].last_good_mc == surf);
    assert(st.pipe[0].committed_mc == surf);
    clk.fail_dispclk = 0;
}

int main(void)
{
    /* Shared ABI structs must match the core DCN structs exactly. */
    assert(sizeof(RDNA3DCNPipe) == sizeof(rdna3_dcn_pipe_t));
    assert(offsetof(RDNA3DCNPipe, surfaceMc) == offsetof(rdna3_dcn_pipe_t, surface_mc));
    assert(offsetof(RDNA3DCNPipe, vramOffset) == offsetof(rdna3_dcn_pipe_t, vram_offset));
    assert(offsetof(RDNA3DCNPipe, swMode) == offsetof(rdna3_dcn_pipe_t, sw_mode));
    assert(offsetof(RDNA3DCNPipe, metaSurfaceMc) == offsetof(rdna3_dcn_pipe_t, meta_surface_mc));
    assert(sizeof(RDNA3DCNInfo) == sizeof(rdna3_dcn_info_t));
    assert(offsetof(RDNA3DCNInfo, base) == offsetof(rdna3_dcn_info_t, base));
    assert(offsetof(RDNA3DCNInfo, pipe) == offsetof(rdna3_dcn_info_t, pipe));
    assert(sizeof(RDNA3IHStats) == 160);
    assert(sizeof(rdna3_ih_stats_t) >= sizeof(RDNA3IHStats));
    assert(offsetof(RDNA3IHStats, batches) == offsetof(rdna3_ih_stats_t, batches));
    assert(offsetof(RDNA3IHStats, lastCpFaultSource) == offsetof(rdna3_ih_stats_t, last_cp_fault_source));
    assert(offsetof(RDNA3IHStats, ring1Entries) == offsetof(rdna3_ih_stats_t, ring1_entries));
    assert(offsetof(RDNA3IHStats, doorbellMode) == offsetof(rdna3_ih_stats_t, doorbell_mode));
    assert(offsetof(RDNA3IHStats, lastTimestamp) == offsetof(rdna3_ih_stats_t, last_timestamp));
    test_probe();
    test_variants();
    test_errors();
    test_set_scanout();
    test_set_scanout_conflicts();
    test_tiling_dcc();
    test_set_mode();
    test_dmub_boot();
    test_pipe_setup();
    test_dmub_load();
    test_aux_dpcd_edid();
    test_link_train();
    test_dccg_init();
    test_page_flip_vblank_hpd_outputs();
    test_new_dcn_features();
    test_sm_modeset_flip_hotplug();
    test_replay();
    puts("dcn: OK");
    return 0;
}

static void test_replay(void)
{
    struct navi3_mode mode;
    uint32_t expected = ((2200u - 1u) << 16) | (1920u - 1u); /* OTG_H_TOTAL recomputed */

    /* Bad arguments. */
    assert(rdna3_dcn_replay_pipe(NULL, 0, 0, NULL, RDNA3_DCN_BRINGUP_MODESET) == RDNA3_E_INVAL);
    assert(rdna3_dcn_replay_pipe(&g_core, RDNA3_DCN_MAX_PIPES, 0, NULL,
                                 RDNA3_DCN_BRINGUP_MODESET) == RDNA3_E_INVAL);
    assert(rdna3_dcn_replay_pipe(&g_core, 0, 0, NULL, 0) == RDNA3_E_INVAL);

    /* No DMU block in the discovery table -> E_NOENT. */
    setup(0, 3, 2, 3);
    assert(rdna3_dcn_replay_pipe(&g_core, 0, 0, NULL, RDNA3_DCN_BRINGUP_MODESET) == RDNA3_E_NOENT);

    /* Full replay on a firmware-lit pipe 0. */
    setup(1, 3, 2, 3);
    g_writes = g_seq_n = 0;
    assert(rdna3_dcn_replay_pipe(&g_core, 0, 0, NULL, RDNA3_DCN_BRINGUP_MODESET) == RDNA3_OK);
    assert(g_writes == (int)rdna3_dcn_replay_count);
    /* First capture entry: DP_DTO_PHASE at dword 0x81, pipe-relative base. */
    assert(g_seq[0] == BYTE(0x81u) && g_seq_val[0] == 0x046cf710u);

    /* Mode-dependent recomputation: OTG_H_TOTAL rescales to the new mode. */
    memset(&mode, 0, sizeof(mode));
    mode.h_active = 1920; mode.h_total = 2200;
    g_writes = g_seq_n = 0;
    assert(rdna3_dcn_replay_pipe(&g_core, 0, 0, &mode, RDNA3_DCN_BRINGUP_MODESET) == RDNA3_OK);
    assert(g_writes == (int)rdna3_dcn_replay_count);
    /* Find the OTG_H_TOTAL entry and verify it was recomputed. (g_seq only
     * records the first 16 writes; the recomputed one is early in the table.) */
    {
        int found = 0;
        for (int i = 0; i < g_seq_n && i < 16; i++) {
            if (g_seq[i] == BYTE(0x1b2au)) {
                assert(g_seq_val[i] == expected);
                found = 1;
                break;
            }
        }
        assert(found);
    }
}


