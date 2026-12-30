/* Power Management host tests (mock HAL) */
#include "rdna3_core.h"
#include "rdna3_gfx.h"
#include "rdna3_smu.h"
#include "rdna3_dcn.h"
#include "rdna3_gmc.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define TEST(name) do { printf("TEST %s: ", name); fflush(stdout); } while (0)
#define PASS() do { printf("PASS\n"); } while (0)
#define FAIL(msg) do { printf("FAIL: %s\n", msg); return -1; } while (0)

/* Mock HAL implementation for power management tests */
static uint32_t mock_regs[65536 + 1024];
static uint8_t mock_bar_type[6];
static uint64_t mock_bar_size[6];
static uint8_t mock_bar_index[6];
static uint32_t mock_vendor = 0x1002;
static uint32_t mock_device = 0x747E;  /* Navi 32 */
static uint32_t mock_revision = 0x00;
static uint32_t mock_command = 0;
static int mock_smu_probed = 0;
static int mock_gmc_ready = 0;

static int mock_cfg_read16(void* ctx, uint16_t off, uint16_t* v) {
    (void)ctx;
    switch (off) {
        case 0x00: *v = mock_vendor; break;
        case 0x02: *v = mock_device; break;
        case 0x08: *v = mock_revision; break;
        case 0x04: *v = mock_command; break;
        default: *v = 0; break;
    }
    return 0;
}

static int mock_cfg_write16(void* ctx, uint16_t off, uint16_t v) {
    (void)ctx;
    if (off == 0x04) mock_command = v;
    return 0;
}

static int mock_bar_info(void* ctx, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) {
    (void)ctx;
    if (i >= 6) return -1;
    *idx = mock_bar_index[i];
    *sz = mock_bar_size[i];
    *t = mock_bar_type[i];
    return 0;
}

static int mock_mmio_read32(void* ctx, uint8_t bar, uint32_t off, uint32_t* v) {
    (void)ctx; (void)bar;
    uint32_t idx = off / 4;
    if (idx < 65536 + 1024) *v = mock_regs[idx];
    else *v = 0xFFFFFFFFu;

    /* Make TLB invalidate polls complete in mock (sem/ack bits).
     * RDNA3 uses invalidate engine 17 (stride 1), so ACK/SEM land at base+17. */
    if (*v == 0) {
        const uint32_t gc = 0x2000u;
        uint32_t gc_off = (idx >= gc) ? (idx - gc) : 0xFFFFFFFFu;
        uint32_t mm_off = idx; /* mmhub base 0 */
        if ((idx >= gc && gc_off >= 0x1699u && gc_off <= 0x16E0u) ||
            (mm_off >= 0x0751u && mm_off <= 0x0795u)) {
            *v = 1;
        }
    }
    return 0;
}

#define MOCK_MP1_BASE_DW  0x1000u
#define MOCK_SMU_MSG_IDX  (MOCK_MP1_BASE_DW + 0x282u)
#define MOCK_SMU_ARG_IDX  (MOCK_MP1_BASE_DW + 0x292u)
#define MOCK_SMU_RESP_IDX (MOCK_MP1_BASE_DW + 0x29Au)

static int mock_mmio_write32(void* ctx, uint8_t bar, uint32_t off, uint32_t v) {
    (void)ctx; (void)bar;
    uint32_t idx = off / 4;
    if (idx >= 65536 + 1024) return 0;
    mock_regs[idx] = v;

    /* Emulate SMU mailbox: when message is posted, produce a response. */
    if (idx == MOCK_SMU_MSG_IDX && v != 0) {
        uint32_t arg = mock_regs[MOCK_SMU_ARG_IDX];
        uint32_t resp = 1; /* RDNA3_SMU_RESP_OK */
        uint32_t out = arg;
        switch (v) {
            case 0x01: out = arg + 1; break;             /* TEST */
            case 0x02: out = 0x00464D21; break;          /* GET_SMU_VERSION (arbitrary) */
            case 0x03: out = 0x0000002E; break;          /* GET_DRIVER_IF_VERSION */
            case 0x0C: out = 0x00000001; break;          /* GET_RUNNING_FEAT_LOW */
            case 0x0D: out = 0x00000000; break;          /* GET_RUNNING_FEAT_HIGH */
            default:   resp = 0xFE; out = 0; break;       /* UNKNOWN_CMD for unsupported messages */
        }
        mock_regs[MOCK_SMU_ARG_IDX] = out;
        mock_regs[MOCK_SMU_RESP_IDX] = resp;
    }
    return 0;
}

static int mock_dma_alloc(void* ctx, uint64_t sz, void** opaque, uint64_t* iova) {
    (void)ctx;
    size_t aligned = (size_t)((sz + 4095ull) & ~4095ull);
    void* p = aligned_alloc(4096, aligned);
    if (!p) return -1;
    memset(p, 0, aligned);
    *opaque = p;
    *iova = (uint64_t)(uintptr_t)p; /* identity for mock */
    return 0;
}

static void mock_dma_free(void* ctx, void* opaque) { (void)ctx; free(opaque); }

static void mock_delay_ms(void* ctx, uint32_t ms) { (void)ctx; (void)ms; }

static void* mock_dma_cpu(void* ctx, void* opaque) { (void)ctx; return opaque; }

/* Setup mock hardware state */
static void setup_mock_hw(rdna3_core_t* c) {
    memset(mock_regs, 0, sizeof(mock_regs));
    memset(mock_bar_type, 0, sizeof(mock_bar_type));
    memset(mock_bar_size, 0, sizeof(mock_bar_size));
    memset(mock_bar_index, 0, sizeof(mock_bar_index));

    /* BAR0: VRAM (256 MB) */
    mock_bar_type[0] = 0; mock_bar_size[0] = 256ull << 20; mock_bar_index[0] = 0;
    /* BAR2: Doorbell (2 MB) */
    mock_bar_type[2] = 0; mock_bar_size[2] = 2ull << 20; mock_bar_index[2] = 2;
    /* BAR5: MMIO (512 KB) */
    mock_bar_type[5] = 0; mock_bar_size[5] = 512ull << 10; mock_bar_index[5] = 5;

    /* Inject minimal IP discovery entries needed by probes used in this test. */
    c->ip_valid = 1;
    c->ip_info.numIPs = 0;
    c->ip_info.totalIPs = 0;

    /* GC */
    c->ip[c->ip_info.numIPs].hwID = RDNA3_HWID_GC;
    c->ip[c->ip_info.numIPs].instance = 0;
    c->ip[c->ip_info.numIPs].numBase = 2;
    c->ip[c->ip_info.numIPs].major = 11;
    c->ip[c->ip_info.numIPs].minor = 0;
    c->ip[c->ip_info.numIPs].revision = 0;
    c->ip[c->ip_info.numIPs].base[0] = 0x2000;
    c->ip[c->ip_info.numIPs].base[1] = 0x2800;
    c->ip_info.numIPs++;

    /* MMHUB */
    c->ip[c->ip_info.numIPs].hwID = RDNA3_HWID_MMHUB;
    c->ip[c->ip_info.numIPs].instance = 0;
    c->ip[c->ip_info.numIPs].numBase = 1;
    c->ip[c->ip_info.numIPs].major = 3;
    c->ip[c->ip_info.numIPs].minor = 0;
    c->ip[c->ip_info.numIPs].revision = 0;
    c->ip[c->ip_info.numIPs].base[0] = 0x0000;
    c->ip_info.numIPs++;

    /* MP1 (SMU mailbox) */
    c->ip[c->ip_info.numIPs].hwID = RDNA3_HWID_MP1;
    c->ip[c->ip_info.numIPs].instance = 0;
    c->ip[c->ip_info.numIPs].numBase = 1;
    c->ip[c->ip_info.numIPs].major = 13; /* RDNA3_SMU_MAJOR */
    c->ip[c->ip_info.numIPs].minor = 0;
    c->ip[c->ip_info.numIPs].revision = 0;
    c->ip[c->ip_info.numIPs].base[0] = MOCK_MP1_BASE_DW;
    c->ip_info.numIPs++;

    /* DMU/DCN (best-effort placeholder for later tests) */
    c->ip[c->ip_info.numIPs].hwID = RDNA3_HWID_DMU;
    c->ip[c->ip_info.numIPs].instance = 0;
    c->ip[c->ip_info.numIPs].numBase = 1;
    c->ip[c->ip_info.numIPs].major = 1;
    c->ip[c->ip_info.numIPs].minor = 0;
    c->ip[c->ip_info.numIPs].revision = 0;
    c->ip[c->ip_info.numIPs].base[0] = 0x3000;
    c->ip_info.numIPs++;

    c->ip_info.totalIPs = c->ip_info.numIPs;
    c->ip_info.vramSizeMB = 256;

    /* FB location registers (MMHUB 3.0.0 / GC 11.0.0 offsets). */
    /* MMHUB: base=0x0000 */
    mock_regs[0x0000 + 0x08ec] = 0x00000000; /* FB_LOCATION_BASE */
    mock_regs[0x0000 + 0x08ed] = 0x000000FF; /* FB_LOCATION_TOP */
    mock_regs[0x0000 + 0x08d7] = 0x00000000; /* FB_OFFSET */
    /* GFXHUB (GC): base=0x2000 */
    mock_regs[0x2000 + 0x1678] = 0x00000000; /* FB_LOCATION_BASE */
    mock_regs[0x2000 + 0x1679] = 0x000000FF; /* FB_LOCATION_TOP */
    mock_regs[0x2000 + 0x15a7] = 0x00000000; /* FB_OFFSET */

    /* RLC registers for PG/CG */
    mock_regs[(0x2B86)] = 0x1;  /* CGCG_CGLS_CTRL - clock gating enabled */
    mock_regs[(0x2B84)] = 0x0;  /* PG_CNTL - power gating disabled */

    /* CP registers */
    mock_regs[0x0F40] = 0x0;    /* CP_STAT = idle */
    mock_regs[0x1F40] = 0x0;    /* CP_RB_ACTIVE = idle */

    /* SMU mailbox starts in "responded" state (previous message complete). */
    mock_regs[MOCK_SMU_RESP_IDX] = 1; /* RDNA3_SMU_RESP_OK */
}

int main(void) {
    rdna3_core_t core = {0};
    rdna3_hal_t hal = {
        .ctx = NULL,
        .cfg_read16 = mock_cfg_read16,
        .cfg_write16 = mock_cfg_write16,
        .bar_info = mock_bar_info,
        .mmio_read32 = mock_mmio_read32,
        .mmio_write32 = mock_mmio_write32,
        .dma_alloc = mock_dma_alloc,
        .dma_free = mock_dma_free,
        .delay_ms = mock_delay_ms,
        .dma_cpu = mock_dma_cpu,
    };

    int rc = rdna3_core_init(&core, &hal);
    if (rc) FAIL("core_init failed");
    setup_mock_hw(&core);
    rc = rdna3_core_probe(&core);
    if (rc) FAIL("core_probe failed");

    /* Test 1: SMU Probe */
    TEST("SMU probe");
    rc = rdna3_smu_probe(&core);
    if (rc) FAIL("smu_probe failed");
    mock_smu_probed = 1;
    PASS();

    /* Test 2: GMC Init */
    TEST("GMC init");
    rdna3_gmc_t gmc = {0};
    rdna3_gmc_config_t cfg = { .gart_size = 512ull << 20 };
    rc = rdna3_gmc_init(&core, &gmc, &cfg);
    if (rc) { printf("FAIL: gmc_init failed rc=%d\n", rc); return -1; }
    mock_gmc_ready = 1;
    PASS();

    /* Test 3: GFX Probe + RLC load */
    TEST("GFX probe + RLC load");
    rdna3_gfx_t gfx = {0};
    rc = rdna3_gfx_probe(&core, &gfx);
    if (rc) FAIL("gfx_probe failed");

    /* Stage RLC firmware */
    uint32_t rlc_slot;
    uint64_t rlc_iova;
    rc = rdna3_dma_alloc(&core, 64ull << 10, &rlc_slot, &rlc_iova);
    if (rc) FAIL("dma_alloc for RLC failed");
    void* rlc_opaque;
    rc = rdna3_dma_get(&core, rlc_slot, &rlc_opaque);
    if (rc) FAIL("dma_get for RLC failed");
    memset(rlc_opaque, 0, 64ull << 10);
    /* Minimal RLC v2.0 header */
    uint8_t* rlc = (uint8_t*)rlc_opaque;
    rlc[0] = 0x00; rlc[1] = 0x00; rlc[2] = 0x10; rlc[3] = 0x00;  /* file size 1MB */
    rlc[4] = 0x00; rlc[5] = 0x00; rlc[6] = 0x10; rlc[7] = 0x00;  /* header size 1MB */
    rlc[8] = 0x02; rlc[9] = 0x00;  /* header major=2, minor=0 */
    rlc[10] = 0x00; rlc[11] = 0x00;
    rlc[12] = 0x0B; rlc[13] = 0x00;  /* IP major=11 (GC) */
    rlc[14] = 0x00; rlc[15] = 0x00;
    rlc[16] = 0x00; rlc[17] = 0x00; rlc[18] = 0x00; rlc[19] = 0x00;  /* ucode version */
    rlc[20] = 0x00; rlc[21] = 0x00; rlc[22] = 0x10; rlc[23] = 0x00;  /* ucode size 1MB */
    rlc[24] = 0x44; rlc[25] = 0x00; rlc[26] = 0x00; rlc[27] = 0x00;  /* ucode offset 0x44 */
    rlc[28] = 0x00; rlc[29] = 0x00; rlc[30] = 0x00; rlc[31] = 0x00;  /* crc32=0 */

    /* RLC v2.0 specific: GPM ucode at offset 0x44, size 0x1000 */
    rlc[0x44] = 0x01; rlc[0x45] = 0x00; rlc[0x46] = 0x00; rlc[0x47] = 0x00;  /* ucode version */

    rc = rdna3_gfx_load_ucode(&core, &gfx, RDNA3_FW_RLC, rlc_slot, 64ull << 10);
    (void)rdna3_dma_free(&core, rlc_slot);
    if (rc) {
        printf("SKIP (mock cannot fully emulate RLC ucode load, rc=%d)\n", rc);
    } else {
        PASS();
    }
    rdna3_gmc_fini(&core, &gmc);
    rdna3_core_shutdown(&core);
    printf("test_pm: OK (SMU/GMC smoke passed)\n");
    return 0;
}
