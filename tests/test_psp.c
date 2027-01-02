#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "rdna3_core.h"
#include "rdna3_discovery.h"
#include "rdna3_psp.h"
#include "rdna3_fw.h"
#include "rdna3_vram.h"

/* Synthetic MP0 base: any value from discovery must work, nothing is hard-coded. */
#define MP0_BASE   0x100u
#define MP0_REG(x) ((MP0_BASE + (x)) * 4u)
#define MOCK_NREGS 4096
#define DMA_SIZE   (2u * 1024 * 1024)
#define VRAM_BAR   1u
#define VRAM_SIZE  (32u * 1024 * 1024)

typedef struct {
    uint32_t regs[MOCK_NREGS];
    uint32_t writes;
    uint32_t status_at_start;   /* C2PMSG_81 before the command */
    uint32_t status_after;      /* C2PMSG_81 from the second read after the command */
    uint32_t bootloader;        /* C2PMSG_35 */
    uint32_t version;           /* C2PMSG_58 */
    uint32_t reads81;
    uint32_t delays;
    uint32_t delay_ms;
    int      cmd_seen;
    int      all_ones;
    uint32_t fail_read;
    uint32_t lose_sos_at;
} mock_t;

static uint8_t  g_dma[DMA_SIZE];
static int      g_dma_used;
static uint32_t g_vram[VRAM_SIZE / 4];

/* ---------- mock HAL ---------- */

static int mock_read32(void* ctx, uint8_t bar, uint32_t off, uint32_t* v)
{
    mock_t* m = ctx;

    if (bar == VRAM_BAR) {
        if (off / 4 >= VRAM_SIZE / 4) { *v = 0xFFFFFFFFu; return 0; }
        *v = g_vram[off / 4];
        return 0;
    }

    if (m->all_ones) { *v = 0xFFFFFFFFu; return 0; }
    if (m->fail_read && off == m->fail_read) return -1;
    if (off / 4 >= MOCK_NREGS) { *v = 0xFFFFFFFFu; return 0; }

    if (off == MP0_REG(RDNA3_MP0_SMN_C2PMSG_81)) {
        m->reads81++;
        if (m->lose_sos_at == m->reads81) { *v = 0; return 0; }
        *v = (m->cmd_seen && m->reads81 >= 2) ? m->status_after : m->status_at_start;
        return 0;
    }
    if (off == MP0_REG(RDNA3_MP0_SMN_C2PMSG_35)) { *v = m->bootloader; return 0; }
    if (off == MP0_REG(RDNA3_MP0_SMN_C2PMSG_58)) { *v = m->version; return 0; }

    *v = m->regs[off / 4];
    return 0;
}

static int mock_write32(void* ctx, uint8_t bar, uint32_t off, uint32_t v)
{
    mock_t* m = ctx;

    if (bar == VRAM_BAR) {
        if (off / 4 < VRAM_SIZE / 4) g_vram[off / 4] = v;
        return 0;
    }

    if (off / 4 >= MOCK_NREGS) return 0;
    m->regs[off / 4] = v;

    if (off == MP0_REG(RDNA3_MP0_SMN_C2PMSG_36)) {
        m->writes++;
    } else if (off == MP0_REG(RDNA3_MP0_SMN_C2PMSG_35)) {
        m->writes++;
        if (v == RDNA3_PSP_BL__LOAD_SOSDRV) {
            m->cmd_seen = 1;
            m->reads81 = 0;            /* the reference read happens after the delay */
        }
    }
    return 0;
}

static int  st_cfg_read16(void* c, uint16_t o, uint16_t* v) { (void)c;(void)o; *v = 0; return 0; }
static int  st_cfg_write16(void* c, uint16_t o, uint16_t v) { (void)c;(void)o;(void)v; return 0; }
static int  st_bar_info(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t)
{ (void)c;(void)i; *idx = 0; *sz = RDNA3_MMIO_MIN_SIZE; *t = 0; return 0; }

static int m_dma_alloc(void* ctx, uint64_t size, void** o, uint64_t* iova)
{
    (void)ctx;
    if (g_dma_used || size > DMA_SIZE) return RDNA3_E_NOSPC;
    g_dma_used = 1;
    *o = g_dma;
    *iova = 0x1F0000ull;               /* deliberately not 1 MB aligned */
    return 0;
}

static void m_dma_free(void* ctx, void* o) { (void)ctx; (void)o; g_dma_used = 0; }
static void* m_dma_cpu(void* ctx, void* o) { (void)ctx; return o; }

static void m_delay(void* ctx, uint32_t ms)
{
    mock_t* m = ctx;
    m->delays++;
    m->delay_ms += ms;
}

static void init_core(rdna3_core_t* c, mock_t* m)
{
    rdna3_hal_t h;
    memset(&h, 0, sizeof(h));
    h.ctx          = m;
    h.cfg_read16   = st_cfg_read16;
    h.cfg_write16  = st_cfg_write16;
    h.bar_info     = st_bar_info;
    h.mmio_read32  = mock_read32;
    h.mmio_write32 = mock_write32;
    h.dma_alloc    = m_dma_alloc;
    h.dma_free     = m_dma_free;
    h.dma_cpu      = m_dma_cpu;
    h.delay_ms     = m_delay;
    assert(rdna3_core_init(c, &h) == RDNA3_OK);

    /* Bypass probe: MMIO window plus a one-entry IP discovery table with MP0. */
    c->mmio_bar  = 0;
    c->mmio_size = RDNA3_MMIO_MIN_SIZE;
    c->ip_valid  = 1;
    c->ip_info.numIPs = 1;
    memset(&c->ip[0], 0, sizeof(c->ip[0]));
    c->ip[0].hwID = RDNA3_HWID_MP0;
    c->ip[0].instance = 0;
    c->ip[0].numBase = 1;
    c->ip[0].major = 13;
    c->ip[0].base[0] = MP0_BASE;

    /* BAR0 (mock index 1) as the VRAM aperture; VRAM starts at MC 1 GB. */
    c->info.barIndex[0] = VRAM_BAR;
    c->info.barSize[0] = VRAM_SIZE;
    c->vram_aperture_valid = 1;
    c->vram_fb_start = 0x40000000ull;
    c->vram_visible = VRAM_SIZE;

    g_dma_used = 0;
}

/* ---------- firmware image helpers ---------- */

static void put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void put16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

/* v2.0 image: one SYS descriptor and one SOS descriptor. Returns the file size. */
static uint32_t build_sos(uint8_t* img, uint32_t len, uint32_t ucode_offset,
                          uint32_t sos_size)
{
    memset(img, 0, len);
    put32(img + 0, len);
    put32(img + 4, 36);
    put16(img + 8, 2);
    put16(img + 10, 0);
    put16(img + 12, 13);
    put16(img + 14, 0);
    put32(img + 16, 0x310036);
    put32(img + 20, len - ucode_offset);
    put32(img + 24, ucode_offset);
    put32(img + 28, 0);
    put32(img + 32, 2);

    put32(img + 36, 2);                 /* sys driver */
    put32(img + 40, 0x100);
    put32(img + 44, 0);
    put32(img + 48, 0);

    put32(img + 52, 1);                 /* SOS */
    put32(img + 56, 0x310036);
    put32(img + 60, 0);
    put32(img + 64, sos_size);

    for (uint32_t i = 0; i < sos_size; i++)
        img[ucode_offset + i] = (uint8_t)(0x30 + i);

    put32(img + 28, rdna3_fw_crc32(0, img + 32, len - 32));
    return len;
}

/* ---------- tests ---------- */

static void test_already_alive(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    m.status_at_start = 0xDEADBEEFu;
    m.version = 0x310036;

    assert(rdna3_psp_load_sos(&c, 0x40000000ull, 0x1000) == RDNA3_OK);
    assert(m.writes == 0);              /* nothing may be programmed */
    assert(c.psp_valid);
    assert(c.psp_info.flags & kRDNA3PSPFlagSosAlive);
    assert(!(c.psp_info.flags & kRDNA3PSPFlagFwLoaded));
    assert(c.psp_info.sosVersion == 0x310036);
}

static void test_success(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    m.bootloader = 0x80000000u;
    m.status_at_start = 0;
    m.status_after = 0x1;
    m.version = 0x310036;

    assert(rdna3_psp_load_sos(&c, 0x40000000ull, 0x4000) == RDNA3_OK);

    /* C2PMSG_36 carries addr >> 20; the command is PSP_BL__LOAD_SOSDRV. */
    assert(m.regs[MP0_REG(RDNA3_MP0_SMN_C2PMSG_36) / 4] == 0x400);
    assert(m.regs[MP0_REG(RDNA3_MP0_SMN_C2PMSG_35) / 4] == RDNA3_PSP_BL__LOAD_SOSDRV);
    assert(m.writes == 2);
    assert(m.delays >= 1 && m.delay_ms >= RDNA3_PSP_BOOT_DELAY_MS);
    assert(c.psp_info.flags & kRDNA3PSPFlagSosAlive);
    assert(c.psp_info.flags & kRDNA3PSPFlagFwLoaded);
    assert(c.psp_info.fwMcAddr == 0x40000000ull);
    assert(c.psp_info.fwSize == 0x4000);
}

static void test_bootloader_error_bits_still_ready(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    /* Bit 31 set: ready. amdgpu ignores the low bits. */
    m.bootloader = 0x80000005u;
    m.status_after = 1;

    assert(rdna3_psp_load_sos(&c, 0x100000ull, 0x1000) == RDNA3_OK);
}

static void test_bootloader_timeout(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    m.bootloader = 0;                   /* bit 31 never appears */
    assert(rdna3_psp_load_sos(&c, 0x100000ull, 0x1000) == RDNA3_E_TIMEDOUT);
    assert(m.writes == 0);
}

static void test_sos_timeout(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    m.bootloader = 0x80000000u;
    m.status_after = 0;                 /* sign-of-life never changes */
    assert(rdna3_psp_load_sos(&c, 0x100000ull, 0x1000) == RDNA3_E_TIMEDOUT);
    assert(m.writes == 2);
}

static void test_device_gone(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    m.all_ones = 1;
    assert(rdna3_psp_probe(&c) == RDNA3_E_NODEV && !c.psp_valid);
    assert(rdna3_psp_load_sos(&c, 0x100000ull, 0x1000) == RDNA3_E_NODEV);
    assert(m.writes == 0);
}

static void test_incomplete_psp_snapshot(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    m.status_at_start = 1;
    m.bootloader = 0x80000000u;
    const uint32_t regs[] = { MP0_REG(RDNA3_MP0_SMN_C2PMSG_81),
        MP0_REG(RDNA3_MP0_SMN_C2PMSG_58), MP0_REG(RDNA3_MP0_SMN_C2PMSG_35) };
    for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]); ++i) {
        m.fail_read = 0;
        assert(!rdna3_psp_probe(&c) && c.psp_valid);
        m.fail_read = regs[i];
        assert(rdna3_psp_probe(&c) == RDNA3_E_IO);
        assert(!c.psp_valid && !c.psp_info.flags);
    }
    m.fail_read = 0;
    m.version = 0xffffffffu;
    assert(rdna3_psp_probe(&c) == RDNA3_E_NODEV && !c.psp_valid);
    m.version = 1;
    m.bootloader = 0xffffffffu;
    assert(rdna3_psp_probe(&c) == RDNA3_E_NODEV && !c.psp_valid);
    m.bootloader = 0x80000000u;
    m.lose_sos_at = m.reads81 + 2;
    assert(rdna3_psp_load_sos(&c, 0x100000ull, 0x1000) == RDNA3_E_NOTREADY);
    assert(!(c.psp_info.flags & kRDNA3PSPFlagSosAlive) && !m.writes);
}

static void test_arguments(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    assert(rdna3_psp_load_sos(NULL, 0x100000ull, 0x1000) == RDNA3_E_INVAL);
    assert(rdna3_psp_load_sos(&c, 0x100000ull, 0) == RDNA3_E_INVAL);
    assert(rdna3_psp_load_sos(&c, 0x100000ull, RDNA3_FW_MAX_SIZE + 1) == RDNA3_E_INVAL);
    assert(rdna3_psp_load_sos(&c, 0, 0x1000) == RDNA3_E_INVAL);
    assert(rdna3_psp_load_sos(&c, 0x100001ull, 0x1000) == RDNA3_E_INVAL);
    assert(m.writes == 0);
}

static void test_probe_no_discovery(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    c.ip_valid = 0;

    assert(rdna3_psp_probe(&c) == RDNA3_E_NOENT);
    assert(!c.psp_valid);
}

static void test_probe_not_alive(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    m.status_at_start = 0;
    m.bootloader = 0x80000000u;
    assert(rdna3_psp_probe(&c) == RDNA3_OK);
    assert(c.psp_valid);
    assert(!(c.psp_info.flags & kRDNA3PSPFlagSosAlive));
    assert(c.psp_info.mp0Base == MP0_BASE);
    assert(c.psp_info.bootloader == 0x80000000u);
    assert(m.writes == 0);
}

static void test_probe_wrong_mp0_version(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    c.ip[0].major = 12;

    assert(rdna3_psp_probe(&c) == RDNA3_E_UNSUPP);
    assert(!c.psp_valid);
}

static void test_slot_load(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    m.bootloader = 0x80000000u;
    m.status_after = 1;

    uint32_t slot = 0;
    uint64_t iova = 0;
    assert(rdna3_dma_alloc(&c, DMA_SIZE, &slot, &iova) == RDNA3_OK);
    assert(iova == 0x1F0000ull);

    const uint32_t len = 4096, sos_size = 128;
    build_sos(g_dma, len, 256, sos_size);

    assert(rdna3_psp_load_slot(&c, slot, len) == RDNA3_OK);
    assert(m.writes == 2);
    /* 0x1F0000 rounds up to 0x200000 -> 0x200000 >> 20 == 2 */
    assert(m.regs[MP0_REG(RDNA3_MP0_SMN_C2PMSG_36) / 4] == 2);
    assert(c.psp_info.fwMcAddr == 0x200000ull);
    assert(c.psp_info.fwSize == sos_size);

    /* payload was compacted to the aligned window, rest of the 1 MB is zeroed */
    uint8_t* dst = g_dma + (0x200000u - 0x1F0000u);
    for (uint32_t i = 0; i < sos_size; i++) assert(dst[i] == (uint8_t)(0x30 + i));
    for (uint32_t i = sos_size; i < 4096; i++) assert(dst[i] == 0);
}

static void test_slot_boot_timeout(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    uint32_t slot;
    uint64_t iova;
    assert(!rdna3_dma_alloc(&c, DMA_SIZE, &slot, &iova));
    build_sos(g_dma, 4096, 256, 128);
    assert(!rdna3_dma_pin(&c, slot));
    assert(rdna3_psp_load_slot(&c, slot, 4096) == RDNA3_E_BUSY);
    assert(!rdna3_dma_unpin(&c, slot));
    assert(rdna3_psp_load_slot(&c, slot, 4096) == RDNA3_E_TIMEDOUT);
    assert(!m.cmd_seen && !c.sos_pending && !c.dma[slot].pins);
    m.bootloader = 0x80000000u;
    assert(rdna3_psp_load_slot(&c, slot, 4096) == RDNA3_E_TIMEDOUT);
    assert(m.cmd_seen && c.sos_pending == slot + 1 && c.dma[slot].pins == 1);
    assert(rdna3_dma_free(&c, slot) == RDNA3_E_REJECT);
    assert(rdna3_psp_load_slot(&c, slot, 4096) == RDNA3_E_BUSY);
    assert(!rdna3_psp_probe(&c) && c.sos_pending);
    const uint32_t writes = m.writes;
    m.status_after = 1;
    assert(!rdna3_psp_load_slot(&c, slot, 4096) && !c.sos_pending);
    assert(m.writes == writes && !c.dma[slot].pins);
    assert(c.psp_info.fwSize == 128 && (c.psp_info.flags & kRDNA3PSPFlagFwLoaded));
    m.status_after = 0;
    build_sos(g_dma, 4096, 256, 128);
    assert(rdna3_psp_load_slot(&c, slot, 4096) == RDNA3_E_TIMEDOUT);
    rdna3_core_shutdown(&c);
    assert(g_dma_used && c.dma[slot].pins == 1);
}

static void test_slot_errors(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    uint32_t slot = 0;
    uint64_t iova = 0;
    assert(rdna3_dma_alloc(&c, DMA_SIZE, &slot, &iova) == RDNA3_OK);

    const uint32_t len = 4096;
    build_sos(g_dma, len, 256, 128);
    g_dma[100] ^= 0xFF;                 /* break the CRC */

    assert(rdna3_psp_load_slot(&c, slot, len) == RDNA3_E_DATA);
    assert(rdna3_psp_load_slot(&c, slot, 32) == RDNA3_E_DATA);       /* truncated */
    assert(rdna3_psp_load_slot(&c, slot, DMA_SIZE + 1) == RDNA3_E_INVAL);
    assert(rdna3_psp_load_slot(&c, 99, len) == RDNA3_E_INVAL);
    assert(rdna3_psp_load_slot(&c, slot + 1, len) == RDNA3_E_NOENT);
    assert(m.writes == 0);
}

static void test_slot_needs_cpu_mapping(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    c.hal.dma_cpu = NULL;

    uint32_t slot = 0;
    uint64_t iova = 0;
    assert(rdna3_dma_alloc(&c, DMA_SIZE, &slot, &iova) == RDNA3_OK);

    assert(rdna3_psp_load_slot(&c, slot, 4096) == RDNA3_E_UNSUPP);
}

/* Preferred path: the payload is copied into VRAM through BAR0 and the PSP is
 * given fb_start + vram_offset (not the system IOVA). */
static void test_vram_load(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    memset(g_vram, 0, sizeof(g_vram));

    m.bootloader = 0x80000000u;
    m.status_after = 1;

    uint32_t slot = 0;
    uint64_t iova = 0;
    assert(rdna3_dma_alloc(&c, DMA_SIZE, &slot, &iova) == RDNA3_OK);

    const uint32_t len = 4096, sos_size = 128;
    build_sos(g_dma, len, 256, sos_size);

    const uint64_t off = 0x200000ull;
    assert(rdna3_psp_load_vram(&c, slot, len, off) == RDNA3_OK);

    /* fb_start 0x40000000 + 0x200000 -> 0x40200000 -> >> 20 == 0x402 */
    assert(m.writes == 2);
    assert(m.regs[MP0_REG(RDNA3_MP0_SMN_C2PMSG_36) / 4] == 0x402);
    assert(c.psp_info.fwMcAddr == 0x40200000ull);
    assert(c.psp_info.fwSize == sos_size);
    assert(c.psp_info.flags & kRDNA3PSPFlagFwLoaded);

    /* The SOS payload (bytes 0x30, 0x31, ...) landed at the VRAM offset. */
    assert(g_vram[off / 4] == 0x33323130u);
    assert(g_vram[off / 4 + sos_size / 4 - 1] == 0xAFAEADACu);
    assert(g_vram[0] == 0);             /* nothing written before the window */
}

static void test_late_vram_boot(void)
{
    rdna3_core_t c; mock_t m = {0};
    init_core(&c, &m);
    m.bootloader = 0x80000000u;
    uint32_t slot;
    uint64_t addr;
    assert(!rdna3_dma_alloc(&c, DMA_SIZE, &slot, &addr));
    build_sos(g_dma, 4096, 256, 128);
    assert(rdna3_psp_load_vram(&c, slot, 4096, 0x200000) == RDNA3_E_TIMEDOUT);
    assert(c.sos_pending_addr && !c.sos_pending && m.writes == 2);
    assert(rdna3_psp_load_slot(&c, slot, 4096) == RDNA3_E_BUSY);
    assert(rdna3_psp_load_vram(&c, slot, 4096, 0x300000) == RDNA3_E_BUSY);
    assert(rdna3_psp_load_vram(&c, slot, 4096, 0x200000) == RDNA3_E_BUSY);
    m.status_after = 1;
    assert(!rdna3_psp_load_vram(&c, slot, 4096, 0x200000));
    assert(!c.sos_pending_addr && m.writes == 2 && c.psp_info.fwSize == 128);
    rdna3_core_shutdown(&c);
}

static void test_vram_errors(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    memset(g_vram, 0, sizeof(g_vram));

    uint32_t slot = 0;
    uint64_t iova = 0;
    assert(rdna3_dma_alloc(&c, DMA_SIZE, &slot, &iova) == RDNA3_OK);

    const uint32_t len = 4096, sos_size = 128;
    build_sos(g_dma, len, 256, sos_size);

    /* The MC address must be 1 MB aligned: 0x80000 is not. */
    assert(rdna3_psp_load_vram(&c, slot, len, 0x80000) == RDNA3_E_INVAL);
    /* An active VBIOS/GOP scanout interval is excluded even when it is in the aperture. */
    c.vram_reserved_count = 1;
    c.vram_reserved[0].offset = 0x200000;
    c.vram_reserved[0].size = 0x100000;
    assert(rdna3_psp_load_vram(&c, slot, len, 0x200000) == RDNA3_E_NOSPC); /* conflict: scanout reserved */
    c.vram_reserved_count = 0;
    /* Must fit in the BAR0-visible window. */
    assert(rdna3_psp_load_vram(&c, slot, len, VRAM_SIZE) == RDNA3_E_NOSPC);
    assert(rdna3_psp_load_vram(&c, slot, len, VRAM_SIZE - 64) == RDNA3_E_NOSPC);
    /* Bad slot / size. */
    assert(rdna3_psp_load_vram(&c, 99, len, 0x200000) == RDNA3_E_INVAL);
    assert(rdna3_psp_load_vram(&c, slot, DMA_SIZE + 1, 0x200000) == RDNA3_E_INVAL);
    /* No aperture probe. */
    c.vram_aperture_valid = 0;
    assert(rdna3_psp_load_vram(&c, slot, len, 0x200000) == RDNA3_E_NOENT);
    c.vram_aperture_valid = 1;
    /* Corrupt CRC: nothing may reach the PSP. */
    g_dma[100] ^= 0xFF;
    assert(rdna3_psp_load_vram(&c, slot, len, 0x200000) == RDNA3_E_DATA);
    assert(m.writes == 0);
}

static void test_vram_needs_cpu_mapping(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    c.hal.dma_cpu = NULL;

    uint32_t slot = 0;
    uint64_t iova = 0;
    assert(rdna3_dma_alloc(&c, DMA_SIZE, &slot, &iova) == RDNA3_OK);
    assert(rdna3_psp_load_vram(&c, slot, 4096, 0x200000) == RDNA3_E_UNSUPP);
}

static void test_vram_load_layout_source_of_truth(void)
{
    rdna3_core_t c; mock_t m;
    rdna3_vram_layout_t layout;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    memset(g_vram, 0, sizeof(g_vram));

    /* Single source of truth layout: scanout + scratch + firmware. */
    rdna3_vram_layout_init(&layout, VRAM_SIZE, VRAM_SIZE, c.vram_fb_start, 0, 0);
    assert(rdna3_vram_layout_add(&layout, 0, 1ull << 20, RDNA3_VRAM_REGION_FIRMWARE, 0) == RDNA3_OK);
    assert(rdna3_vram_layout_add(&layout, 0x300000ull, 0x1000, RDNA3_VRAM_REGION_SCRATCH, 0) == RDNA3_OK);
    assert(rdna3_vram_layout_add(&layout, 0x200000ull, 0x100000ull, RDNA3_VRAM_REGION_SCANOUT, 0) == RDNA3_OK);
    c.vram_layout = &layout;

    uint32_t slot = 0;
    uint64_t iova = 0;
    assert(rdna3_dma_alloc(&c, DMA_SIZE, &slot, &iova) == RDNA3_OK);
    const uint32_t len = 4096, sos_size = 128;
    build_sos(g_dma, len, 256, sos_size);

    /* Conflict with active scanout. */
    assert(rdna3_psp_load_vram(&c, slot, len, 0x200000) == RDNA3_E_NOSPC);
    /* Conflict with scratch. */
    assert(rdna3_psp_load_vram(&c, slot, len, 0x300000) == RDNA3_E_NOSPC);
    /* Misaligned offset is rejected before/independently (clear error). */
    assert(rdna3_psp_load_vram(&c, slot, len, 0x180000) == RDNA3_E_INVAL);
    assert(m.writes == 0);

    /* Safe slot succeeds and is recorded as PSP staging in layout. */
    m.bootloader = 0x80000000u;
    m.status_after = 1;
    assert(rdna3_psp_load_vram(&c, slot, len, 0x100000) == RDNA3_OK);
    {
        rdna3_vram_region_t conflict;
        /* The staging range is now reserved in the layout. */
        assert(rdna3_vram_layout_check(&layout, 0x100000, 0x1000, &conflict) == RDNA3_E_NOSPC);
        assert(conflict.kind == RDNA3_VRAM_REGION_PSP_STAGING);
        /* A second load into the same staging range is blocked by layout. */
    }
    /* Second attempt into same staging area is blocked (conflict, no write). */
    {
        rdna3_core_t c2; mock_t m2;
        memset(&m2, 0, sizeof(m2));
        init_core(&c2, &m2);
        m2.bootloader = 0x80000000u;
        m2.status_after = 1;
        c2.vram_layout = &layout; /* same layout now contains PSP staging */
        uint32_t slot2 = 0; uint64_t iova2 = 0;
        assert(rdna3_dma_alloc(&c2, DMA_SIZE, &slot2, &iova2) == RDNA3_OK);
        build_sos(g_dma, len, 256, sos_size);
        assert(rdna3_psp_load_vram(&c2, slot2, len, 0x100000) == RDNA3_E_NOSPC);
        assert(m2.writes == 0);
    }
}

static void test_dump_status(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    m.status_at_start = 1;
    m.version = 0x310036;
    m.bootloader = 0x80000000u;

    rdna3_psp_dump_status(&c);
    assert(m.writes == 0);
    assert(c.psp_info.flags & kRDNA3PSPFlagSosAlive);
    assert(c.psp_info.sosVersion == 0x310036);
}

/* ---------- select_vram_offset tests ---------- */

static void test_select_vram_offset_basic(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    uint64_t off = 0;
    /* 16 KB payload, needs 1MB aligned slot. */
    assert(rdna3_psp_select_vram_offset(&c, 0x4000, &off) == RDNA3_OK);
    assert(off >= RDNA3_VRAM_RESERVED_PREFIX);
    assert((off & (RDNA3_PSP_FW_ALIGN - 1)) == 0);
    assert(off < c.vram_visible);
}

static void test_select_vram_offset_with_layout_firmware(void)
{
    rdna3_core_t c; mock_t m;
    rdna3_vram_layout_t layout;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    rdna3_vram_layout_init(&layout, VRAM_SIZE, VRAM_SIZE, c.vram_fb_start, 0, 0);

    /* VBIOS/firmware occupies first 2 MB. */
    assert(rdna3_vram_layout_add(&layout, 0, 2ull << 20, RDNA3_VRAM_REGION_FIRMWARE, 0) == RDNA3_OK);
    c.vram_layout = &layout;

    uint64_t off = 0;
    assert(rdna3_psp_select_vram_offset(&c, 0x4000, &off) == RDNA3_OK);
    assert(off >= (2ull << 20)); /* Must be after firmware */
    assert((off & (RDNA3_PSP_FW_ALIGN - 1)) == 0);
}

static void test_select_vram_offset_with_layout_scanout(void)
{
    rdna3_core_t c; mock_t m;
    rdna3_vram_layout_t layout;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    rdna3_vram_layout_init(&layout, VRAM_SIZE, VRAM_SIZE, c.vram_fb_start, 0, 0);

    /* Scanout at 4-8 MB. */
    assert(rdna3_vram_layout_add(&layout, 4ull << 20, 4ull << 20, RDNA3_VRAM_REGION_SCANOUT, 0) == RDNA3_OK);
    c.vram_layout = &layout;

    uint64_t off = 0;
    assert(rdna3_psp_select_vram_offset(&c, 0x4000, &off) == RDNA3_OK);
    /* Should pick something before scanout or after, but not overlapping. */
    assert((off + 0x4000 <= 4ull << 20) || (off >= 8ull << 20));
    assert((off & (RDNA3_PSP_FW_ALIGN - 1)) == 0);
}

static void test_select_vram_offset_with_layout_scratch(void)
{
    rdna3_core_t c; mock_t m;
    rdna3_vram_layout_t layout;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    rdna3_vram_layout_init(&layout, VRAM_SIZE, VRAM_SIZE, c.vram_fb_start, 0, 0);

    /* Scratch page at 12 MB. */
    assert(rdna3_vram_layout_add(&layout, 12ull << 20, 4096, RDNA3_VRAM_REGION_SCRATCH, 0) == RDNA3_OK);
    c.vram_layout = &layout;

    uint64_t off = 0;
    assert(rdna3_psp_select_vram_offset(&c, 0x4000, &off) == RDNA3_OK);
    assert((off + 0x4000 <= 12ull << 20) || (off >= (12ull << 20) + 4096));
    assert((off & (RDNA3_PSP_FW_ALIGN - 1)) == 0);
}

static void test_select_vram_offset_with_layout_user_reserved(void)
{
    rdna3_core_t c; mock_t m;
    rdna3_vram_layout_t layout;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    rdna3_vram_layout_init(&layout, VRAM_SIZE, VRAM_SIZE, c.vram_fb_start, 0, 0);

    /* User reserved at 16-20 MB. */
    assert(rdna3_vram_layout_add(&layout, 16ull << 20, 4ull << 20, RDNA3_VRAM_REGION_USER_RESERVED, 0) == RDNA3_OK);
    c.vram_layout = &layout;

    uint64_t off = 0;
    assert(rdna3_psp_select_vram_offset(&c, 0x4000, &off) == RDNA3_OK);
    assert((off + 0x4000 <= 16ull << 20) || (off >= 20ull << 20));
    assert((off & (RDNA3_PSP_FW_ALIGN - 1)) == 0);
}

static void test_select_vram_offset_multiple_gaps(void)
{
    rdna3_core_t c; mock_t m;
    rdna3_vram_layout_t layout;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    rdna3_vram_layout_init(&layout, VRAM_SIZE, VRAM_SIZE, c.vram_fb_start, 0, 0);

    /* Create multiple reserved regions: firmware, scanout, scratch */
    assert(rdna3_vram_layout_add(&layout, 0, 2ull << 20, RDNA3_VRAM_REGION_FIRMWARE, 0) == RDNA3_OK);
    assert(rdna3_vram_layout_add(&layout, 4ull << 20, 4ull << 20, RDNA3_VRAM_REGION_SCANOUT, 1) == RDNA3_OK);
    assert(rdna3_vram_layout_add(&layout, 12ull << 20, 4096, RDNA3_VRAM_REGION_SCRATCH, 0) == RDNA3_OK);
    c.vram_layout = &layout;

    uint64_t off = 0;
    assert(rdna3_psp_select_vram_offset(&c, 0x4000, &off) == RDNA3_OK);
    /* Should pick the first available gap: 2-4 MB */
    assert(off >= 2ull << 20 && off < 4ull << 20);
    assert((off & (RDNA3_PSP_FW_ALIGN - 1)) == 0);
}

static void test_select_vram_offset_exact_fit(void)
{
    rdna3_core_t c; mock_t m;
    rdna3_vram_layout_t layout;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    rdna3_vram_layout_init(&layout, VRAM_SIZE, VRAM_SIZE, c.vram_fb_start, 0, 0);

    /* Reserve everything except a perfect 1MB gap at 8-9 MB. */
    assert(rdna3_vram_layout_add(&layout, 0, 8ull << 20, RDNA3_VRAM_REGION_FIRMWARE, 0) == RDNA3_OK);
    assert(rdna3_vram_layout_add(&layout, 9ull << 20, VRAM_SIZE - (9ull << 20), RDNA3_VRAM_REGION_USER_RESERVED, 0) == RDNA3_OK);
    c.vram_layout = &layout;

    uint64_t off = 0;
    assert(rdna3_psp_select_vram_offset(&c, 0x100000, &off) == RDNA3_OK);
    assert(off == 8ull << 20);
}

static void test_select_vram_offset_no_space(void)
{
    rdna3_core_t c; mock_t m;
    rdna3_vram_layout_t layout;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    rdna3_vram_layout_init(&layout, VRAM_SIZE, VRAM_SIZE, c.vram_fb_start, 0, 0);

    /* Reserve all visible VRAM. */
    assert(rdna3_vram_layout_add(&layout, 0, VRAM_SIZE, RDNA3_VRAM_REGION_USER_RESERVED, 0) == RDNA3_OK);
    c.vram_layout = &layout;

    uint64_t off = 0;
    assert(rdna3_psp_select_vram_offset(&c, 0x4000, &off) == RDNA3_E_NOSPC);
}

static void test_select_vram_offset_no_layout_fallback(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    /* No vram_layout set, should use legacy vram_reserved array. */
    c.vram_reserved_count = 1;
    c.vram_reserved[0].offset = 0x200000;
    c.vram_reserved[0].size = 0x100000;

    uint64_t off = 0;
    assert(rdna3_psp_select_vram_offset(&c, 0x4000, &off) == RDNA3_OK);
    assert(off == RDNA3_VRAM_RESERVED_PREFIX || off >= 0x300000);
    assert((off & (RDNA3_PSP_FW_ALIGN - 1)) == 0);
}

static void test_select_vram_offset_invalid_args(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    uint64_t off = 0;
    assert(rdna3_psp_select_vram_offset(NULL, 0x4000, &off) == RDNA3_E_INVAL);
    assert(rdna3_psp_select_vram_offset(&c, 0x4000, NULL) == RDNA3_E_INVAL);
    assert(rdna3_psp_select_vram_offset(&c, 0, &off) == RDNA3_E_INVAL);
    assert(rdna3_psp_select_vram_offset(&c, RDNA3_FW_MAX_SIZE + 1, &off) == RDNA3_E_INVAL);
}

static void test_select_vram_offset_no_aperture(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    c.vram_aperture_valid = 0;

    uint64_t off = 0;
    assert(rdna3_psp_select_vram_offset(&c, 0x4000, &off) == RDNA3_E_NOENT);
}

static void test_select_vram_offset_size_alignment(void)
{
    rdna3_core_t c; mock_t m;
    rdna3_vram_layout_t layout;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    rdna3_vram_layout_init(&layout, VRAM_SIZE, VRAM_SIZE, c.vram_fb_start, 0, 0);
    c.vram_layout = &layout;

    uint64_t off = 0;
    /* Size not multiple of 4 - should round up internally. */
    assert(rdna3_psp_select_vram_offset(&c, 0x4001, &off) == RDNA3_OK);
    assert((off & (RDNA3_PSP_FW_ALIGN - 1)) == 0);
}

static void test_select_vram_offset_gart_ignored(void)
{
    rdna3_core_t c; mock_t m;
    rdna3_vram_layout_t layout;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    rdna3_vram_layout_init(&layout, VRAM_SIZE, VRAM_SIZE, c.vram_fb_start, 0x100000000ull, 0x200000000ull);
    
    /* GART region overlaps VRAM range but should be ignored for VRAM staging. */
    assert(rdna3_vram_layout_add(&layout, 0x100000, 0x100000, RDNA3_VRAM_REGION_GART, 0) == RDNA3_OK);
    c.vram_layout = &layout;

    uint64_t off = 0;
    assert(rdna3_psp_select_vram_offset(&c, 0x4000, &off) == RDNA3_OK);
    /* Should be able to use 0x100000 even though GART is there. */
    assert(off >= RDNA3_VRAM_RESERVED_PREFIX);
    assert((off & (RDNA3_PSP_FW_ALIGN - 1)) == 0);
}

int main(void)
{
    test_already_alive();
    test_success();
    test_bootloader_error_bits_still_ready();
    test_bootloader_timeout();
    test_sos_timeout();
    test_device_gone();
    test_incomplete_psp_snapshot();
    test_arguments();
    test_probe_no_discovery();
    test_probe_not_alive();
    test_probe_wrong_mp0_version();
    test_slot_load();
    test_slot_boot_timeout();
    test_slot_errors();
    test_slot_needs_cpu_mapping();
    test_vram_load();
    test_late_vram_boot();
    test_vram_errors();
    test_vram_needs_cpu_mapping();
    test_vram_load_layout_source_of_truth();
    test_dump_status();

    /* select_vram_offset tests */
    test_select_vram_offset_basic();
    test_select_vram_offset_with_layout_firmware();
    test_select_vram_offset_with_layout_scanout();
    test_select_vram_offset_with_layout_scratch();
    test_select_vram_offset_with_layout_user_reserved();
    test_select_vram_offset_multiple_gaps();
    test_select_vram_offset_exact_fit();
    test_select_vram_offset_no_space();
    test_select_vram_offset_no_layout_fallback();
    test_select_vram_offset_invalid_args();
    test_select_vram_offset_no_aperture();
    test_select_vram_offset_size_alignment();
    test_select_vram_offset_gart_ignored();

    printf("psp: OK\n");
    return 0;
}



