/* Hardware Retry CAM tests (mock HAL) */
#include "rdna3_core.h"
#include "rdna3_ih.h"
#include "rdna3_gmc.h"
#include <stdio.h>
#include <string.h>

#define TEST(name) do { printf("TEST %s: ", name); fflush(stdout); } while (0)
#define PASS() do { printf("PASS\n"); } while (0)
#define FAIL(msg) do { printf("FAIL: %s\n", msg); return -1; } while (0)

/* Mock HAL implementation */
static uint32_t mock_regs[65536];
static uint8_t mock_bar_type[6];
static uint64_t mock_bar_size[6];
static uint8_t mock_bar_index[6];
static uint32_t mock_vendor = 0x1002;
static uint32_t mock_device = 0x747E;
static uint32_t mock_revision = 0x00;
static uint32_t mock_command = 0;

static int mock_cfg_read16(void* ctx __attribute__((unused)), uint16_t off, uint16_t* v) {
    switch (off) {
        case 0x00: *v = mock_vendor; break;
        case 0x02: *v = mock_device; break;
        case 0x08: *v = mock_revision; break;
        case 0x04: *v = mock_command; break;
        default: *v = 0; break;
    }
    return 0;
}

static int mock_cfg_write16(void* ctx __attribute__((unused)), uint16_t off, uint16_t v) {
    if (off == 0x04) mock_command = v;
    return 0;
}

static int mock_bar_info(void* ctx __attribute__((unused)), uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) {
    if (i >= 6) return -1;
    *idx = mock_bar_index[i];
    *sz = mock_bar_size[i];
    *t = mock_bar_type[i];
    return 0;
}

static int mock_mmio_read32(void* ctx __attribute__((unused)), uint8_t bar __attribute__((unused)), uint32_t off, uint32_t* v) {
    uint32_t idx = off / 4;
    if (idx < 65536) *v = mock_regs[idx];
    else *v = 0xFFFFFFFFu;
    return 0;
}

static int mock_mmio_write32(void* ctx __attribute__((unused)), uint8_t bar __attribute__((unused)), uint32_t off, uint32_t v) {
    uint32_t idx = off / 4;
    if (idx < 65536) mock_regs[idx] = v;
    return 0;
}

static int mock_dma_alloc(void* ctx __attribute__((unused)), uint64_t sz, void** opaque, uint64_t* iova) {
    static uint64_t next_iova = 0x100000000ull;
    *opaque = (void*)(uintptr_t)next_iova;
    *iova = next_iova;
    next_iova += (sz + 4095) & ~4095ull;
    return 0;
}

static void mock_dma_free(void* ctx __attribute__((unused)), void* opaque) { (void)opaque; }

static void mock_delay_ms(void* ctx __attribute__((unused)), uint32_t ms __attribute__((unused))) { }

static void* mock_dma_cpu(void* ctx __attribute__((unused)), void* opaque) { return opaque; }

/* Setup mock hardware with IH and hubs */
static void __attribute__((unused)) setup_mock_ih(rdna3_core_t* c __attribute__((unused)))
{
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

    /* IP Discovery: GFXHUB (hw_id=34), MMHUB (hw_id=35) */
    /* Set up IP discovery table at 0x10000 */
    mock_regs[0x10000/4 + 0] = 0x28211407;  /* signature */
    mock_regs[0x10000/4 + 1] = 0x00030000;  /* version 3.0 */
    mock_regs[0x10000/4 + 2] = 0x00000100;  /* size */
    mock_regs[0x10000/4 + 3] = 0x00000000;  /* checksum */

    /* Table list at offset 0xC (12) - points to IP discovery table at 0x10020 */
    mock_regs[0x1000C/4 + 0] = 0x2000;  /* offset */
    mock_regs[0x1000C/4 + 1] = 0x0000;  /* checksum */
    mock_regs[0x1000C/4 + 2] = 0x0080;  /* size hint */
    mock_regs[0x1000C/4 + 3] = 0x0000;  /* padding */

    /* IP Discovery table at 0x10020 */
    /* Signature */
    mock_regs[0x10020/4 + 0] = 0x53445049;  /* "IPDS" */
    /* Version */
    mock_regs[0x10024/4 + 0] = 0x00040000;  /* version 4.0 */
    /* Size */
    mock_regs[0x10026/4 + 0] = 0x00000200;  /* size in dwords */
    /* Num dies */
    mock_regs[0x1002C/4 + 0] = 0x00010000;  /* 1 die */

    /* Die 0 info at offset 0xE (14) from table start = 0x10034 */
    mock_regs[0x10034/4 + 0] = 0x0000;  /* die_id */
    mock_regs[0x10036/4 + 0] = 0x0002;  /* num_ips = 2 */

    /* IP 0: GFXHUB (hw_id=34) at offset 0x10 (16) from die info = 0x10044 */
    mock_regs[0x10044/4 + 0] = 0x0022;  /* hw_id = 34 (GFXHUB) */
    mock_regs[0x10044/4 + 1] = 0x0000;  /* instance = 0 */
    mock_regs[0x10044/4 + 2] = 0x0001;  /* numBase = 1 */
    mock_regs[0x10044/4 + 3] = 0x0003;  /* major=3, minor=0, rev=0, extra=0 */
    mock_regs[0x10048/4 + 0] = 0x40000/4;  /* base[0] = 0x40000 (dwords) */

    /* IP 1: MMHUB (hw_id=35) at offset 0x18 (24) from die info = 0x1004C */
    mock_regs[0x1004C/4 + 0] = 0x0023;  /* hw_id = 35 (MMHUB) */
    mock_regs[0x1004C/4 + 1] = 0x0000;  /* instance = 0 */
    mock_regs[0x1004C/4 + 2] = 0x0001;  /* numBase = 1 */
    mock_regs[0x1004C/4 + 3] = 0x0003;  /* major=3, minor=0, rev=0, extra=0 */
    mock_regs[0x10050/4 + 0] = 0x50000/4;  /* base[0] = 0x50000 (dwords) */

    /* Initialize CAM registers to 0 */

    /* Initialize CAM registers to 0 */
    /* GFXHUB base at 0x40000, so CAM registers at 0x40000 + CAM_offset */
    /* MMHUB base at 0x50000 */
}

/* Minimal GMC for tests */
static void __attribute__((unused)) setup_mock_gmc(rdna3_core_t* c __attribute__((unused)), rdna3_gmc_t* gmc)
{
    gmc->ready = 1;
    gmc->info.vramSize = 256ull << 20;
    gmc->info.visibleVramSize = 256ull << 20;
    gmc->info.fbStart = 0;
    gmc->info.fbEnd = (256ull << 20) - 1;
    gmc->info.gartStart = 0xFFFF00000000ull;
    gmc->info.gartEnd = 0xFFFFFFFFFFFFull;
    gmc->gart_pages = 512;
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
    setup_mock_ih(&core);
    rc = rdna3_core_probe(&core);
    if (rc) FAIL("core_probe failed");

    /* Test 1: Hardware CAM Init for GFXHUB */
    TEST("HW CAM init GFXHUB");
    rc = rdna3_ih_hw_cam_init(&core, 0);  /* GFXHUB */
    if (rc) FAIL("hw_cam_init GFXHUB failed");
    PASS();

    /* Test 2: Hardware CAM Init for MMHUB */
    TEST("HW CAM init MMHUB");
    rc = rdna3_ih_hw_cam_init(&core, 1);  /* MMHUB */
    if (rc) FAIL("hw_cam_init MMHUB failed");
    PASS();

    /* Test 3: HW CAM Add Entry */
    TEST("HW CAM add entry");
    rdna3_ih_hw_cam_entry_t entry = {0};
    entry.addr = 0x12345678000ull;
    entry.vmid = 1;
    entry.pasid = 0x1234;
    entry.node_id = 0x5678;
    entry.client_id = 0x12;
    entry.source_id = 0x34;
    entry.status = 0x80000001;  /* fault status */
    entry.valid = 1;
    entry.acked = 1;
    entry.replayed = 0;
    entry.hub = 0;  /* GFXHUB */
    
    uint32_t cam_index = 0;
    rc = rdna3_ih_hw_cam_add(&core, 0, &entry, &cam_index);
    if (rc) FAIL("hw_cam_add failed");
    if (cam_index >= RDNA3_IH_HW_CAM_MAX_ENTRIES) FAIL("invalid cam index");
    PASS();

    /* Test 4: HW CAM Replay */
    TEST("HW CAM replay");
    rc = rdna3_ih_hw_cam_replay(&core, 0, cam_index);
    if (rc) FAIL("hw_cam_replay failed");
    PASS();

    /* Test 5: HW CAM Read Entry */
    TEST("HW CAM read entry");
    rdna3_ih_hw_cam_entry_t read_entry = {0};
    rc = rdna3_ih_hw_cam_read_entry(&core, 0, cam_index, &read_entry);
    if (rc) FAIL("hw_cam_read_entry failed");
    if (read_entry.addr != 0x12345678000ull) FAIL("addr mismatch");
    if (read_entry.vmid != 1) FAIL("vmid mismatch");
    if (read_entry.pasid != 0x1234) FAIL("pasid mismatch");
    if (!read_entry.valid) FAIL("entry not valid");
    PASS();

    /* Test 6: HW CAM Status */
    TEST("HW CAM status");
    uint32_t pending1 = 0, valid1 = 0;
    rc = rdna3_ih_hw_cam_get_status(&core, 0, &pending1, &valid1);
    if (rc) FAIL("hw_cam_get_status failed");
    if (valid1 == 0) FAIL("no valid entries");
    PASS();

    /* Test 7: HW CAM Clear Entry */
    TEST("HW CAM clear entry");
    rc = rdna3_ih_hw_cam_clear(&core, 0, cam_index);
    if (rc) FAIL("hw_cam_clear failed");
    PASS();

    /* Test 8: HW CAM Clear All */
    TEST("HW CAM clear all");
    rc = rdna3_ih_hw_cam_add(&core, 0, &entry, &cam_index);
    if (rc) FAIL("add failed");
    uint32_t cleared = rdna3_ih_hw_cam_clear_all(&core, 0);
    if (cleared == 0) FAIL("no entries cleared");
    PASS();

    /* Test 8: HW CAM Enable/Disable */
    TEST("HW CAM enable/disable");
    rc = rdna3_ih_hw_cam_enable(&core, 0, 0);
    if (rc) FAIL("disable failed");
    rc = rdna3_ih_hw_cam_enable(&core, 0, 1);
    if (rc) FAIL("enable failed");
    PASS();

    /* Test 9: HW CAM Flush */
    TEST("HW CAM flush");
    rc = rdna3_ih_hw_cam_flush(&core, 0);
    if (rc) FAIL("flush failed");
    PASS();

    /* Test 9b: HW CAM for MMHUB */
    TEST("HW CAM MMHUB operations");
    rc = rdna3_ih_hw_cam_init(&core, 1);
    if (rc) FAIL("mmhub init failed");
    
    rdna3_ih_hw_cam_entry_t entry2 = {0};
    entry2.addr = 0xAABBCCDDEEFFull;
    entry2.vmid = 2;
    entry2.pasid = 0xABCD;
    entry2.node_id = 0x9999;
    entry2.client_id = 0x56;
    entry2.source_id = 0x78;
    entry2.status = 0x80000002;
    entry2.valid = 1;
    entry2.acked = 1;
    entry2.replayed = 0;
    entry2.hub = 1;
    
    uint32_t cam_index2 = 0;
    rc = rdna3_ih_hw_cam_add(&core, 1, &entry2, &cam_index2);
    if (rc) FAIL("mmhub add failed");
    
    rc = rdna3_ih_hw_cam_replay(&core, 1, cam_index2);
    if (rc) FAIL("mmhub replay failed");
    
    rc = rdna3_ih_hw_cam_clear(&core, 1, cam_index2);
    if (rc) FAIL("mmhub clear failed");
    PASS();

    /* Test 10: Migrate SW to HW CAM */
    TEST("Migrate SW to HW CAM");
    rdna3_ih_ring_t ih = {0};
    ih.retry_cam_head = 0;
    
    /* Add some SW CAM entries */
    rdna3_ih_retry_cam_t sw_entry = {0};
    sw_entry.valid = 1;
    sw_entry.acked = 1;
    sw_entry.replayed = 0;
    sw_entry.hub = 0;
    sw_entry.vmid = 3;
    sw_entry.pasid = 0x5555;
    sw_entry.node_id = 0x77;
    sw_entry.client_id = 0x88;
    sw_entry.source_id = 0x99;
    sw_entry.addr = 0x112233445500ull;
    sw_entry.status = 0x80000003;
    sw_entry.timestamp = 12345;
    sw_entry.acked = 1;
    sw_entry.replayed = 0;
    sw_entry.valid = 1;
    
    ih.retry_cam[ih.retry_cam_head % RDNA3_IH_RETRY_CAM_MAX] = sw_entry;
    ih.retry_cam_head++;
    
    sw_entry.addr = 0x112233445600ull;
    sw_entry.vmid = 4;
    sw_entry.pasid = 0x6666;
    ih.retry_cam[ih.retry_cam_head % RDNA3_IH_RETRY_CAM_MAX] = sw_entry;
    ih.retry_cam_head++;
    
    rc = rdna3_ih_migrate_sw_to_hw_cam(&core, &ih, 0);
    if (rc == 0) FAIL("migration returned 0");
    PASS();

    /* Test 11: HW CAM Get Status */
    TEST("HW CAM get status");
    uint32_t pending2 = 0, valid2 = 0;
    rc = rdna3_ih_hw_cam_get_status(&core, 0, &pending2, &valid2);
    if (rc) FAIL("get_status failed");
    PASS();

    /* Test 12: HW CAM Read Invalid Index */
    TEST("HW CAM read invalid index");
    rdna3_ih_hw_cam_entry_t invalid_entry = {0};
    rc = rdna3_ih_hw_cam_read_entry(&core, 0, 0xFFFFFFFF, &invalid_entry);
    if (rc != RDNA3_E_NOENT) FAIL("expected E_NOENT for invalid index");
    PASS();

    /* Test 13: HW CAM Clear Invalid Index */
    TEST("HW CAM clear invalid index");
    rc = rdna3_ih_hw_cam_clear(&core, 0, 0xFFFFFFFF);
    if (rc != RDNA3_E_INVAL) FAIL("expected E_INVAL for invalid index");
    PASS();

    /* Test 14: Migrate with empty SW CAM */
    TEST("Migrate empty SW CAM");
    rdna3_ih_ring_t ih2 = {0};
    ih2.retry_cam_head = 0;
    rc = rdna3_ih_migrate_sw_to_hw_cam(&core, &ih2, 0);
    if (rc != 0) FAIL("migration of empty CAM should return 0");
    PASS();

    printf("\n=== ALL HW CAM TESTS PASSED ===\n");
    return 0;
}