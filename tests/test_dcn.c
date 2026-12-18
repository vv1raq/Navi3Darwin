/* Host test of the DCN 3.2 boot-display module: make test-c
 * A mock register file emulates a firmware-lit pipe 0 (1920x1080, ARGB8888) and checks that the
 * probe is strictly read-only and that set_scanout follows lock -> HIGH -> LOW -> unlock. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "rdna3_dcn.h"
#include "rdna3_ih.h"
#include "rdna3_vram.h"

#define DCN_BASE 0x0034C0u            /* base[2] of the DMU block, dwords */
#define BYTE(reg) ((DCN_BASE + (reg)) * 4u)

static uint16_t g_cmd;
static uint32_t g_regs[0x80000 / 4];
static int      g_writes, g_gone, g_fail_write_off, g_seq_n;
static uint32_t g_seq[16];            /* byte offsets of writes, in order */
static uint32_t g_seq_val[16];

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
    (void)c; assert(b == 5);
    *v = g_gone ? 0xFFFFFFFFu : g_regs[o / 4];
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c; assert(b == 5);
    if (g_fail_write_off && o == (uint32_t)g_fail_write_off) return -1;
    if (g_seq_n < 16) { g_seq[g_seq_n] = o; g_seq_val[g_seq_n] = v; }
    g_seq_n++; g_writes++;
    g_regs[o / 4] = v;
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

int main(void)
{
    /* Shared ABI structs must match the core DCN structs exactly. */
    assert(sizeof(RDNA3DCNPipe) == sizeof(rdna3_dcn_pipe_t));
    assert(offsetof(RDNA3DCNPipe, surfaceMc) == offsetof(rdna3_dcn_pipe_t, surface_mc));
    assert(offsetof(RDNA3DCNPipe, vramOffset) == offsetof(rdna3_dcn_pipe_t, vram_offset));
    assert(sizeof(RDNA3DCNInfo) == sizeof(rdna3_dcn_info_t));
    assert(offsetof(RDNA3DCNInfo, base) == offsetof(rdna3_dcn_info_t, base));
    assert(offsetof(RDNA3DCNInfo, pipe) == offsetof(rdna3_dcn_info_t, pipe));
    assert(sizeof(RDNA3IHStats) == 72);
    assert(sizeof(rdna3_ih_stats_t) >= sizeof(RDNA3IHStats));
    assert(offsetof(RDNA3IHStats, batches) == offsetof(rdna3_ih_stats_t, batches));
    assert(offsetof(RDNA3IHStats, lastCpFaultSource) == offsetof(rdna3_ih_stats_t, last_cp_fault_source));
    test_probe();
    test_variants();
    test_errors();
    test_set_scanout();
    test_set_scanout_conflicts();
    puts("dcn: OK");
    return 0;
}


