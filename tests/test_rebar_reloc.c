/* ReBAR Relocation tests (mock HAL) */
#include "rdna3_core.h"
#include "rdna3_rebar.h"
#include <stdio.h>
#include <string.h>

#define TEST(name) do { printf("TEST %s: ", name); fflush(stdout); } while (0)
#define PASS() do { printf("PASS\n"); } while (0)
#define FAIL(msg) do { printf("FAIL: %s\n", msg); return -1; } while (0)

/* Mock HAL implementation */
static uint32_t cfg[1024];
static uint16_t cmd_reg = 0x0006;
static int reassign_fail, reassigns;
static int assign_addr_calls;
static uint64_t last_assigned_addr;

static int r32(void* c, uint16_t o, uint32_t* v) { (void)c; *v = cfg[o / 4]; return 0; }
static int w32(void* c, uint16_t o, uint32_t v) { (void)c; cfg[o / 4] = v; return 0; }
static int r16(void* c, uint16_t o, uint16_t* v) { (void)c; assert(o == 4); *v = cmd_reg; return 0; }
static int w16(void* c, uint16_t o, uint16_t v) { (void)c; assert(o == 4); cmd_reg = v; return 0; }
static int reassign(void* c, uint8_t bar, uint64_t size) {
    (void)c; (void)size; assert(bar == 0);
    reassigns++;
    if (reassign_fail && reassigns == 1) return RDNA3_E_NOSPC;
    return 0;
}
static int assign_addr(void* ctx, uint64_t size, uint64_t alignment,
                       uint64_t min_addr, uint64_t max_addr, uint64_t* address) {
    assign_addr_calls++;
    *address = 0x100000000ull;  /* 4 GB */
    last_assigned_addr = *address;
    return RDNA3_OK;
}

int main(void) {
    rdna3_core_t c;
    rdna3_rebar_t r;
    uint8_t code;
    rdna3_rebar_relocation_config_t cfg = {0};
    rdna3_rebar_relocation_result_t res = {0};
    
    memset(&c, 0, sizeof(c));
    c.hal.cfg_read16 = r16; c.hal.cfg_write16 = w16;
    c.hal.cfg_read32 = r32; c.hal.cfg_write32 = w32;
    c.hal.cfg_read16 = r16; c.hal.cfg_write16 = w16;
    c.hal.bar_reassign = reassign;
    rdna3_rebar_set_assign_addr_fn(&c, assign_addr, &c);

    /* Test 1: ReBAR query with relocation */
    TEST("ReBAR query relocation");
    cfg[0x100 / 4] = 0x0001u | (1u << 16) | (0x200u << 20);
    cfg[0x200 / 4] = 0x0015u | (1u << 16);
    cfg[0x204 / 4] = ((1u << 8) | (1u << 14) | (1u << 15)) << 4;
    cfg[0x208 / 4] = (1u << 5) | (8u << 8);
    assert(rdna3_rebar_query_relocation(&c, &r) == RDNA3_OK);
    assert(r.current_code == 8);
    PASS();

    /* Test 2: ReBAR relocate with platform callback */
    TEST("ReBAR relocate with platform callback");
    memset(&cfg, 0, sizeof(cfg));
    cfg[0x100 / 4] = 0x0001u | (1u << 16) | (0x200u << 20);
    cfg[0x200 / 4] = 0x0015u | (1u << 16);
    cfg[0x204 / 4] = ((1u << 8) | (1u << 14) | (1u << 15)) << 4;
    cfg[0x208 / 4] = (1u << 5) | (8u << 8);
    cmd_reg = 0x0006;
    reassigns = 0;
    assign_addr_calls = 0;
    
    cfg.enable_bridge_windows = 1;
    cfg.enable_root_complex = 1;
    cfg.require_platform_firmware = 1;
    
    int rc = rdna3_rebar_relocate(&c, 14, &cfg, &res);
    if (rc) FAIL("rebar_relocate failed");
    if (!res.relocation_performed) FAIL("relocation not performed");
    if (res.new_bar0_size != (16ull << 30)) FAIL("wrong new size");
    PASS();

    /* Test 3: ReBAR relocate without platform callback (legacy) */
    TEST("ReBAR relocate legacy");
    memset(&cfg, 0, sizeof(cfg));
    cfg[0x100 / 4] = 0x0001u | (1u << 16) | (0x200u << 20);
    cfg[0x200 / 4] = 0x0015u | (1u << 16);
    cfg[0x204 / 4] = ((1u << 8) | (1u << 14) | (1u << 15)) << 4;
    cfg[0x208 / 4] = (1u << 5) | (8u << 8);
    cmd_reg = 0x0006;
    reassigns = 0;
    
    cfg.require_platform_firmware = 0;
    
    rc = rdna3_rebar_relocate(&c, 14, &cfg, &res);
    if (rc) FAIL("rebar_relocate legacy failed");
    if (!res.relocation_performed) FAIL("relocation not performed");
    PASS();

    /* Test 4: ReBAR relocate with bridge windows */
    TEST("ReBAR relocate with bridge windows");
    memset(&cfg, 0, sizeof(cfg));
    cfg[0x100 / 4] = 0x0001u | (1u << 16) | (0x200u << 20);
    cfg[0x200 / 4] = 0x0015u | (1u << 16);
    cfg[0x204 / 4] = ((1u << 8) | (1u << 14) | (1u << 15)) << 4;
    cfg[0x208 / 4] = (1u << 5) | (8u << 8);
    cmd_reg = 0x0006;
    reassigns = 0;
    assign_addr_calls = 0;
    
    cfg.enable_bridge_windows = 1;
    cfg.enable_root_complex = 1;
    cfg.enable_switch_ports = 1;
    
    rc = rdna3_rebar_relocate(&c, 15, &cfg, &res);
    if (rc) FAIL("rebar_relocate with bridges failed");
    if (!res.relocation_performed) FAIL("relocation not performed");
    if (res.new_bar0_size != (32ull << 30)) FAIL("wrong new size");
    PASS();

    /* Test 5: ReBAR relocate failure rollback */
    TEST("ReBAR relocate failure rollback");
    reassign_fail = 1;
    reassigns = 0;
    rc = rdna3_rebar_relocate(&c, 14, &cfg, &res);
    if (rc != RDNA3_E_NOSPC) FAIL("expected E_NOSPC on failure");
    if (res.relocation_performed) FAIL("should not have performed relocation");
    PASS();

    reassign_fail = 0;
    
    /* Test 6: Invalid code */
    TEST("ReBAR relocate invalid code");
    rc = rdna3_rebar_relocate(&c, 28, &cfg, &res);
    if (rc != RDNA3_E_INVAL) FAIL("expected E_INVAL");
    PASS();

    /* Test 7: Same code (no-op) */
    TEST("ReBAR relocate same code");
    rc = rdna3_rebar_relocate(&c, 8, &cfg, &res);
    if (rc) FAIL("rebar_relocate same code failed");
    if (res.relocation_performed) FAIL("should be no-op");
    PASS();

    /* Test 8: Unsupported size */
    TEST("ReBAR relocate unsupported size");
    cfg[0x204 / 4] = ((1u << 8)) << 4;  /* Only 256 MB supported */
    rc = rdna3_rebar_relocate(&c, 14, &cfg, &res);
    if (rc != RDNA3_E_INVAL) FAIL("expected E_INVAL for unsupported size");
    PASS();

    /* Test 9: Query relocation */
    TEST("ReBAR query relocation");
    rc = rdna3_rebar_query_relocation(&c, &r);
    if (rc) FAIL("query_relocation failed");
    PASS();

    /* Test 10: Custom assign address callback */
    TEST("ReBAR custom assign address");
    static int custom_assign_called = 0;
    static int custom_assign(int (*fn)(void*,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t*),
                            void* ctx, uint64_t sz, uint64_t al, uint64_t min, uint64_t max, uint64_t* addr) {
        custom_assign_called++;
        *addr = 0x200000000ull;  /* 8 GB */
        return 0;
    }
    
    rdna3_rebar_set_assign_addr_fn(&c, (rdna3_rebar_assign_addr_fn)custom_assign, &c);
    rc = rdna3_rebar_relocate(&c, 14, &cfg, &res);
    if (rc) FAIL("rebar_relocate with custom callback failed");
    if (!custom_assign_called) FAIL("custom assign callback not called");
    if (res.new_bar0_address != 0x200000000ull) FAIL("wrong assigned address");
    PASS();

    printf("\n=== ALL REBAR RELOCATION TESTS PASSED ===\n");
    return 0;
}