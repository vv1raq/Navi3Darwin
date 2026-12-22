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
static uint8_t* bufs[64];
static uint64_t iovas[64];
static int live, nbuf, ncmd;
static uint32_t types[16], wptrs[16], fail_status;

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
    if (o / 4 == MP0(RDNA3_MP0_SMN_C2PMSG_64)) { regs[o / 4] = 0x80000000u; return 0; }
    if (o / 4 == MP0(RDNA3_MP0_SMN_C2PMSG_67)) {
        /* wptr is in dwords: the new frame ends at v */
        uint8_t* ring = at(regs[MP0(RDNA3_MP0_SMN_C2PMSG_69)]);
        uint32_t end = v ? v * 4 : RDNA3_PSP_RING_SIZE;
        const uint8_t* f = ring + end - 64;
        uint8_t* cmd = at(le(f));
        assert(le(cmd) == 0 && ncmd < 16);
        types[ncmd] = le(cmd + 8) == RDNA3_GFX_CMD_ID_LOAD_IP_FW ? le(cmd + 28 + 12) : 1000 + le(cmd + 8);
        wptrs[ncmd++] = v;
        memcpy(cmd + 864, &fail_status, 4);
        memcpy(at(le(f + 12)), f + 20, 4);
    }
    regs[o / 4] = v;
    return 0;
}
static int da(void* x, uint64_t size, void** o, uint64_t* iova)
{
    (void)x; assert(nbuf < 64);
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
    puts("psp_ring: OK");
    return 0;
}
