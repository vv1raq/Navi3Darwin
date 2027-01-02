/* PSP KM ring against a mock PSP that parses frames as the firmware would. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rdna3_core.h"
#include "rdna3_discovery.h"
#include "rdna3_psp.h"

#define MP0(r) (((0x16000u + (r)) * 4u) / 4u)

static uint32_t regs[0x80000 / 4];
static uint8_t* bufs[256];
static uint64_t iovas[256];
static int live, nbuf, ncmd;
static int stall_control, stall_fence, fail_stop;
static uint32_t types[64], wptrs[64], fail_status;

static uint8_t* at(uint64_t gpu)
{
    for (int i = 0; i < nbuf; i++) if (bufs[i] && iovas[i] == gpu) return bufs[i];
    assert(!"unknown GPU address");
    return NULL;
}
static uint32_t le(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }

static int rd(void* x, uint8_t b, uint32_t o, uint32_t* v) { (void)x; (void)b; assert(o / 4 < 0x80000 / 4); *v = regs[o / 4]; return 0; }
static int wr(void* x, uint8_t b, uint32_t o, uint32_t v)
{
    (void)x; (void)b;
    if (o / 4 == MP0(RDNA3_MP0_SMN_C2PMSG_64)) {
        if (fail_stop && v == RDNA3_GFX_CTRL_CMD_ID_DESTROY_RINGS) return RDNA3_E_IO;
        regs[o / 4] = stall_control ? v : 0x80000000u;
        return 0;
    }
    if (o / 4 == MP0(RDNA3_MP0_SMN_C2PMSG_67)) {
        /* wptr is in dwords: the new frame ends at v */
        uint8_t* ring = at(regs[MP0(RDNA3_MP0_SMN_C2PMSG_69)]);
        uint32_t end = v ? v * 4 : RDNA3_PSP_RING_SIZE;
        const uint8_t* f = ring + end - 64;
        uint8_t* cmd = at(le(f));
        assert(le(cmd) == 0 && ncmd < 64);
        types[ncmd] = le(cmd + 8) == RDNA3_GFX_CMD_ID_LOAD_IP_FW ? le(cmd + 28 + 12) : 1000 + le(cmd + 8);
        wptrs[ncmd++] = v;
        memcpy(cmd + 864, &fail_status, 4);
        if (le(cmd + 8) == RDNA3_GFX_CMD_ID_LOAD_TOC) { uint32_t t = 0x680000u; memcpy(cmd + 880, &t, 4); }
        if (!stall_fence) memcpy(at(le(f + 12)), f + 20, 4);
    }
    regs[o / 4] = v;
    return 0;
}
static int da(void* x, uint64_t size, void** o, uint64_t* iova)
{
    (void)x; assert(nbuf < 256);
    bufs[nbuf] = calloc(1, size); iovas[nbuf] = 0x100000u * (uint64_t)(nbuf + 1);
    *o = bufs[nbuf]; *iova = iovas[nbuf]; nbuf++; live++;
    return 0;
}
static void df(void* x, void* o) { (void)x; for (int i = 0; i < nbuf; i++) if (bufs[i] == o) bufs[i] = NULL; free(o); live--; }
static void* cpu(void* x, void* o) { (void)x; return o; }
static void delay(void* x, uint32_t ms) { (void)x; (void)ms; }
static int cr16(void* c, uint16_t o, uint16_t* v) { (void)c; (void)o; *v = 0; return 0; }
static int cw16(void* c, uint16_t o, uint16_t v) { (void)c; (void)o; (void)v; return 0; }
static int cr32(void* c, uint16_t o, uint32_t* v) { (void)c; (void)o; *v = 0; return 0; }
static int cw32(void* c, uint16_t o, uint32_t v) { (void)c; (void)o; (void)v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* x, uint64_t* s, uint8_t* t) { (void)c; if (x) *x = i; if (s) *s = 1 << 20; if (t) *t = 0; return 0; }

static void put(uint8_t* p, uint32_t off, uint32_t v) { memcpy(p + off, &v, 4); }
static rdna3_psp_image_t mk(uint8_t* p, uint32_t len, uint32_t major)
{
    memset(p, 0, len); put(p, 0, len); put(p, 8, major);
    return (rdna3_psp_image_t){ p, len };
}

/* Every image, amdgpu order, AUTOLOAD_RLC right after RLC_G, VCN last. */
static void test_load_all(rdna3_core_t* c)
{
    static uint8_t sos[256], smu[128], sdma[256], pfp[512], me[512], mec[512], mes[256], kiq[256],
                   imu[128], rlc[1024], vcn[128];
    rdna3_psp_fw_set_t set;
    memset(&set, 0, sizeof(set));
    set.sos = mk(sos, 256, 2);                       /* v2.0, one TOC descriptor */
    put(sos, 24, 128); put(sos, 32, 1); put(sos, 36, 4); put(sos, 44, 0); put(sos, 48, 64);
    set.smu = mk(smu, 128, 1); put(smu, 20, 64); put(smu, 24, 64);
    set.vcn = mk(vcn, 128, 1); put(vcn, 20, 64); put(vcn, 24, 64);
    set.sdma = mk(sdma, 256, 2); put(sdma, 24, 128); put(sdma, 36, 32); put(sdma, 48, 160); put(sdma, 52, 32);
    uint8_t* rs[3] = { pfp, me, mec };
    rdna3_psp_image_t* ri[3] = { &set.pfp, &set.me, &set.mec };
    const uint32_t rhdr[] = { 352, 256, 2, 0xb, 1, 96, 256, 0, 1, 64, 256, 32, 320, 0x3000, 0 };
    for (int i = 0; i < 3; i++) { memcpy(rs[i], rhdr, sizeof(rhdr)); *ri[i] = (rdna3_psp_image_t){ rs[i], 352 }; }
    set.mes = mk(mes, 256, 1); set.mes_kiq = mk(kiq, 256, 1);
    for (int i = 0; i < 2; i++) { uint8_t* m = i ? kiq : mes; put(m, 36, 32); put(m, 40, 128); put(m, 48, 32); put(m, 52, 160); }
    const uint32_t ihdr[] = { 72, 48, 1, 0, 7, 24, 48, 0, 16, 0, 8, 0 };
    memset(imu, 0, sizeof(imu)); memcpy(imu, ihdr, sizeof(ihdr)); set.imu = (rdna3_psp_image_t){ imu, 72 };
    set.rlc = mk(rlc, 1024, 0x00030002u);            /* v2.3 */
    put(rlc, 20, 32); put(rlc, 24, 256);             /* RLC_G */
    put(rlc, 116, 16); put(rlc, 120, 320); put(rlc, 132, 16); put(rlc, 136, 336); put(rlc, 148, 16); put(rlc, 152, 352);
    put(rlc, 156, 16); put(rlc, 160, 368); put(rlc, 164, 16); put(rlc, 168, 384);
    put(rlc, 180, 16); put(rlc, 184, 400); put(rlc, 196, 16); put(rlc, 200, 416);

    c->ip_info.numIPs = 2; c->ip[1].hwID = RDNA3_HWID_GC; c->ip[1].numBase = 2;
    c->ip[1].base[0] = 0x1000u; c->ip[1].base[1] = 0x2000u;
    regs[0x2000u + 0x4e82u] = 0x80000000u;

    static rdna3_psp_ring_t r;
    uint32_t type = 9;
    assert(rdna3_psp_load_all(c, &r, &set, &type) == RDNA3_E_NOTREADY && type == 0);
    ncmd = 0; fail_status = 0; regs[MP0(RDNA3_MP0_SMN_C2PMSG_67)] = 0;
    assert(rdna3_psp_ring_init(c, &r) == RDNA3_OK);
    /* A bad image is found before anything is sent. */
    set.rlc.len--;
    assert(rdna3_psp_load_all(c, &r, &set, &type) == RDNA3_E_DATA && ncmd == 0);
    set.rlc.len++;
    assert(rdna3_psp_load_all(c, &r, &set, &type) == RDNA3_OK);
    put(mes, 56, 0x3000); put(kiq, 56, 0x5000);
    rdna3_psp_boot_info_t bi;
    assert(rdna3_psp_boot_info(&set, &bi) == RDNA3_OK);
    assert(bi.mes_start == 0x3000 && bi.mes_kiq_start == 0x5000 && bi.pfp.start_addr == 0x3000);
    assert(r.tmr_size == 0x700000u);
    const uint32_t want[] = { 1032, 1005, 18, 71, 72, 87, 90, 91, 88, 92, 93, 89, 94, 95, 96, 97,
                              33, 34, 81, 82, 68, 69, 22, 20, 21, 26, 48, 25, 7, 8, 1033, 13 };
    assert(ncmd == (int)(sizeof(want) / 4));
    for (int i = 0; i < ncmd; i++) assert(types[i] == want[i]);
    assert(rdna3_psp_ring_destroy(c, &r) == RDNA3_OK);

    assert(rdna3_psp_ring_init(c, &r) == RDNA3_OK);
    fail_status = 7; ncmd = 0;
    assert(rdna3_psp_load_all(c, &r, &set, &type) == RDNA3_E_REJECT && ncmd == 1);
    assert(rdna3_psp_ring_destroy(c, &r) == RDNA3_OK);
}

/* Regression: the TMR is larger than the 1 MB firmware staging limit. */
static void test_tmr_offset(void)
{
    static rdna3_core_t v;
    uint64_t off = 0;
    v.vram_aperture_valid = 1; v.vram_visible = 256u << 20;
    assert(rdna3_psp_select_tmr_offset(&v, RDNA3_PSP_TMR_SIZE, &off) == RDNA3_OK);
    assert(off == (156ull << 20));
    v.vram_reserved_count = 1; v.vram_reserved[0].offset = off; v.vram_reserved[0].size = 1u << 20;
    assert(rdna3_psp_select_tmr_offset(&v, RDNA3_PSP_TMR_SIZE, &off) == RDNA3_OK && off == (152ull << 20));
    v.vram_visible = 128u << 20;
    assert(rdna3_psp_select_tmr_offset(&v, RDNA3_PSP_TMR_SIZE, &off) == RDNA3_E_NOSPC);
}

int main(void)
{
    static rdna3_core_t c;
    rdna3_hal_t h;
    memset(&h, 0, sizeof(h));
    h.cfg_read16 = cr16; h.cfg_write16 = cw16; h.cfg_read32 = cr32; h.cfg_write32 = cw32;
    h.bar_info = bar; h.mmio_read32 = rd; h.mmio_write32 = wr;
    h.dma_alloc = da; h.dma_free = df; h.dma_cpu = cpu; h.delay_ms = delay;
    assert(rdna3_core_init(&c, &h) == RDNA3_OK);
    c.mmio_bar = 0; c.mmio_size = sizeof(regs); c.ip_valid = 1; c.ip_info.numIPs = 1;
    c.ip[0].hwID = RDNA3_HWID_MP0; c.ip[0].numBase = 1; c.ip[0].major = 13; c.ip[0].base[0] = 0x16000u;
    regs[MP0(RDNA3_MP0_SMN_C2PMSG_64)] = 0x80000000u;

    assert(offsetof(rdna3_psp_gfx_cmd_t, cmd_id) == 8 && offsetof(rdna3_psp_gfx_cmd_t, cmd) == 28);

    /* 256-byte header, 64 bytes of code, 32 bytes of data */
    uint32_t slot; uint64_t iova;
    assert(rdna3_dma_alloc(&c, 4096, &slot, &iova) == RDNA3_OK && slot == 0);
    uint8_t* img = bufs[0];
    uint32_t hdr[] = { 352, 256, 0x00000002u, 0x0000000bu, 1, 96, 256, 0, 1, 64, 256, 32, 320, 0x3000, 0 };
    memcpy(img, hdr, sizeof(hdr));
    rdna3_fw_rs64_t fw;
    assert(rdna3_fw_parse_rs64(img, 352, &fw) == RDNA3_OK);

    static rdna3_psp_ring_t r;
    assert(rdna3_psp_load_rs64(&c, &r, RDNA3_FW_PFP, slot, 352) == RDNA3_E_NOTREADY);
    assert(rdna3_psp_ring_init(&c, &r) == RDNA3_OK);
    assert(rdna3_psp_tmr_init(&c, &r) == RDNA3_OK);
    assert(rdna3_psp_load_rs64(&c, &r, RDNA3_FW_MEC, slot, 352) == RDNA3_OK);
    assert(ncmd == 6 && types[0] == 1000 + RDNA3_GFX_CMD_ID_SETUP_TMR && types[1] == 89);
    for (int i = 0; i < 4; i++) assert(types[2 + i] == 94u + (uint32_t)i);
    for (int i = 0; i < 6; i++) assert(wptrs[i] == 16u * (uint32_t)(i + 1));

    /* IMU: v1.0 header, 16 bytes IRAM, 8 bytes DRAM */
    uint32_t ihdr[] = { 72, 48, 1, 0, 7, 24, 48, 0, 16, 0, 8, 0 };
    memcpy(img, ihdr, sizeof(ihdr));
    assert(rdna3_psp_load_imu(&c, &r, slot, 72) == RDNA3_OK);
    assert(ncmd == 8 && types[6] == 68 && types[7] == 69);
    memcpy(img, hdr, sizeof(hdr));

    /* DMUB: v1.0 header, inst_const of 0x400 bytes right after it */
    uint32_t dhdr[] = { 40 + 0x400, 40, 1, 0, 0, 0x400, 40, 0, 0x400, 0 };
    memcpy(img, dhdr, sizeof(dhdr));
    assert(rdna3_psp_load_dmub(&c, &r, img, 40 + 0x400) == RDNA3_OK);
    assert(ncmd == 9 && types[8] == RDNA3_GFX_FW_TYPE_DMUB);
    assert(rdna3_psp_load_dmub(&c, &r, img, 40 + 0x3ff) == RDNA3_E_DATA);
    fail_status = 0xF;
    assert(rdna3_psp_load_dmub(&c, &r, img, 40 + 0x400) == RDNA3_E_REJECT);
    assert(ncmd == 10);
    memcpy(img, hdr, sizeof(hdr));
    assert(rdna3_psp_load_rs64(&c, &r, RDNA3_FW_PFP, slot, 352) == RDNA3_E_REJECT);
    assert(ncmd == 11);

    assert(rdna3_psp_ring_destroy(&c, &r) == RDNA3_OK);
    assert(live == 1); /* only the caller's firmware slot */
    fail_status = 0;
    stall_control = 1;
    assert(rdna3_psp_ring_init(&c, &r) == RDNA3_E_TIMEDOUT);
    assert(live == 4 && r.pending_control && !r.initialized);
    assert(rdna3_psp_ring_init(&c, &r) == RDNA3_E_BUSY);
    regs[MP0(RDNA3_MP0_SMN_C2PMSG_64)] = 0x80000000u; /* late CREATE */
    assert(rdna3_psp_ring_destroy(&c, &r) == RDNA3_E_TIMEDOUT);
    assert(live == 4 && r.needs_stop && r.pending_control);
    regs[MP0(RDNA3_MP0_SMN_C2PMSG_64)] = 0x80000000u; /* late DESTROY */
    assert(rdna3_psp_ring_destroy(&c, &r) == RDNA3_OK && live == 1);
    stall_control = 0;
    assert(rdna3_psp_ring_destroy(&c, &r) == RDNA3_OK && live == 1);
    assert(rdna3_psp_ring_init(&c, &r) == RDNA3_OK);
    rdna3_psp_gfx_cmd_t cmd = {0};
    regs[MP0(RDNA3_MP0_SMN_C2PMSG_67)] = 0xffffffffu;
    assert(rdna3_psp_cmd_submit(&c, &r, &cmd) == RDNA3_E_NODEV);
    regs[MP0(RDNA3_MP0_SMN_C2PMSG_67)] = 1;
    assert(rdna3_psp_cmd_submit(&c, &r, &cmd) == RDNA3_E_DATA);
    regs[MP0(RDNA3_MP0_SMN_C2PMSG_67)] = 0;
    stall_fence = 1;
    assert(rdna3_psp_tmr_init(&c, &r) == RDNA3_E_TIMEDOUT);
    assert(live == 5 && r.tmr_mc && !r.initialized);
    assert(rdna3_psp_cmd_submit(&c, &r, &cmd) == RDNA3_E_NOTREADY);
    fail_stop = 1;
    assert(rdna3_psp_ring_destroy(&c, &r) != RDNA3_OK && live == 5);
    fail_stop = stall_fence = 0;
    assert(rdna3_psp_ring_destroy(&c, &r) == RDNA3_OK && live == 1);
    test_load_all(&c);
    test_tmr_offset();
    puts("psp_ring: OK");
    return 0;
}
