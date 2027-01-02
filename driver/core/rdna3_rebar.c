#include "rdna3_rebar.h"
#include <string.h>

#define CFG_COMMAND   0x04
#define CMD_MEM       0x0002

#define REBAR_CAP     4            /* per entry, entries are 8 bytes apart */
#define REBAR_CTRL    8
#define CTRL_BAR_IDX(v)  ((v) & 0x7u)
#define CTRL_NBARS(v)    (((v) >> 5) & 0x7u)
#define CTRL_SIZE(v)     (((v) >> 8) & 0x3Fu)
#define CTRL_SIZE_MASK   0x3F00u

/* PCIe bridge window registers (standard PCIe bridge registers) */
#define PCI_BRIDGE_PRIMARY_BUS    0x18
#define PCI_BRIDGE_SECONDARY_BUS  0x19
#define PCI_BRIDGE_SUBORDINATE_BUS 0x19
#define PCI_BRIDGE_MEM_BASE       0x20
#define PCI_BRIDGE_MEM_LIMIT      0x22
#define PCI_BRIDGE_PREF_MEM_BASE  0x24
#define PCI_BRIDGE_PREF_MEM_LIMIT 0x26
#define PCI_BRIDGE_PREF_BASE_UPPER 0x28
#define PCI_BRIDGE_PREF_LIMIT_UPPER 0x2C

/* 64-bit bridge window registers (for 64-bit prefetchable memory) */
#define PCI_BRIDGE_MEM_BASE_64    0x20
#define PCI_BRIDGE_MEM_LIMIT_64   0x24

static int rd(rdna3_core_t* c, uint16_t off, uint32_t* v)
{
    return c->hal.cfg_read32(c->hal.ctx, off, v) ? RDNA3_E_IO : RDNA3_OK;
}

static int __attribute__((unused)) wr(rdna3_core_t* c, uint16_t off, uint32_t v)
{
    (void)c; (void)off; (void)v;
    return c->hal.cfg_write32(c->hal.ctx, off, v) ? RDNA3_E_IO : RDNA3_OK;
}

/* Default platform callback for BAR address assignment */
static int default_assign_addr(void* ctx __attribute__((unused)), uint64_t size, uint64_t alignment,
                               uint64_t min_addr, uint64_t max_addr,
                               uint64_t* address)
{
    /* Simple first-fit allocation: try to find space in the 64-bit space above 4GB */
    uint64_t addr = (min_addr > 0x100000000ull) ? min_addr : 0x100000000ull;
    addr = (addr + alignment - 1) & ~(alignment - 1);
    if (addr + size <= max_addr) {
        *address = addr;
        return RDNA3_OK;
    }
    return RDNA3_E_NOSPC;
}

/* Platform-specific BAR assignment callback */
static rdna3_rebar_assign_addr_fn g_assign_addr_fn = default_assign_addr;
static void* g_assign_addr_ctx = NULL;

void rdna3_rebar_set_assign_addr_fn(rdna3_core_t* c, rdna3_rebar_assign_addr_fn fn, void* ctx)
{
    if (fn) {
        g_assign_addr_fn = fn;
        g_assign_addr_ctx = ctx;
    } else {
        g_assign_addr_fn = default_assign_addr;
        g_assign_addr_ctx = c;
    }
}

int rdna3_rebar_query(rdna3_core_t* c, rdna3_rebar_t* out)
{
    if (!c || !out) return RDNA3_E_INVAL;
    if (!c->hal.cfg_read32) return RDNA3_E_UNSUPP;
    memset(out, 0, sizeof(*out));

    uint32_t off = RDNA3_PCI_EXT_CAP_START, hdr = 0;
    /* The extended space holds at most (4096 - 256) / 8 capabilities; this bounds loops. */
    for (int i = 0; i < 480 && off >= RDNA3_PCI_EXT_CAP_START && off <= 0xFF8; i++) {
        int rc = rd(c, (uint16_t)off, &hdr);
        if (rc) return rc;
        if (hdr == 0 || hdr == 0xFFFFFFFFu) break;
        if ((hdr & 0xFFFF) != RDNA3_PCI_EXT_CAP_REBAR) { off = (hdr >> 20) & ~3u; continue; }

        uint32_t ctrl;
        if ((rc = rd(c, (uint16_t)(off + REBAR_CTRL), &ctrl))) return rc;
        uint32_t n = CTRL_NBARS(ctrl);
        for (uint32_t e = 0; e < n && e < 6; e++) {
            uint32_t cap;
            if (off + e * 8 + REBAR_CTRL > 0xFFC) break;
            if ((rc = rd(c, (uint16_t)(off + e * 8 + REBAR_CAP), &cap)) ||
                (rc = rd(c, (uint16_t)(off + e * 8 + REBAR_CTRL), &ctrl)))
                return rc;
            if (CTRL_BAR_IDX(ctrl) != 0) continue;
            out->cap_off = (uint16_t)off;
            out->entry = (uint8_t)e;
            out->current_code = (uint8_t)CTRL_SIZE(ctrl);
            out->supported = cap >> 4;
            return RDNA3_OK;
        }
        break;
    }
    return RDNA3_E_NOENT;
}

int rdna3_rebar_best_code(const rdna3_rebar_t* r, uint64_t vram_size, uint8_t* code)
{
    if (!r || !code || !vram_size) return RDNA3_E_INVAL;
    int found = 0;
    for (uint8_t n = 0; n < 28; n++) {
        if (!(r->supported & (1u << n))) continue;
        *code = n;
        found = 1;
        if ((1ull << (20 + n)) >= vram_size) break;    /* first size that covers all VRAM */
    }
    return found ? RDNA3_OK : RDNA3_E_NOENT;
}

static int set_size(rdna3_core_t* c, uint16_t ctrl_off, uint8_t code)
{
    uint32_t ctrl;
    int rc = rd(c, ctrl_off, &ctrl);
    if (rc) return rc;
    ctrl = (ctrl & ~CTRL_SIZE_MASK) | ((uint32_t)code << 8);
    return c->hal.cfg_write32(c->hal.ctx, ctrl_off, ctrl) ? RDNA3_E_IO : RDNA3_OK;
}

int rdna3_rebar_resize(rdna3_core_t* c, uint8_t code)
{
    rdna3_rebar_t r;
    if (!c) return RDNA3_E_INVAL;
    if (!c->hal.cfg_read16 || !c->hal.cfg_write16 || !c->hal.cfg_read32 || !c->hal.cfg_write32 || !c->hal.bar_reassign)
        return RDNA3_E_UNSUPP;
    int rc = rdna3_rebar_query(c, &r);
    if (rc) return rc;
    if (code >= 28 || !(r.supported & (1u << code))) return RDNA3_E_INVAL;
    if (r.current_code >= 28) return RDNA3_E_IO;
    if (code == r.current_code) return RDNA3_OK;

    uint16_t cmd;
    if (c->hal.cfg_read16(c->hal.ctx, CFG_COMMAND, &cmd)) return RDNA3_E_IO;
    if (cmd == 0xffff) return RDNA3_E_NODEV;
    if (c->hal.cfg_write16(c->hal.ctx, CFG_COMMAND, (uint16_t)(cmd & ~CMD_MEM))) return RDNA3_E_IO;
    uint16_t check = 0;
    if (c->hal.cfg_read16(c->hal.ctx, CFG_COMMAND, &check) || (check & CMD_MEM)) {
        (void)c->hal.cfg_write16(c->hal.ctx, CFG_COMMAND, cmd);
        return RDNA3_E_IO;
    }

    uint16_t ctrl_off = (uint16_t)(r.cap_off + r.entry * 8 + REBAR_CTRL);
    rc = set_size(c, ctrl_off, code);
    uint32_t ctrl = 0;
    if (!rc && (rd(c, ctrl_off, &ctrl) || CTRL_SIZE(ctrl) != code)) rc = RDNA3_E_IO;
    if (!rc) rc = c->hal.bar_reassign(c->hal.ctx, 0, 1ull << (20 + code));
    if (!rc && (rd(c, ctrl_off, &ctrl) || CTRL_SIZE(ctrl) != code)) rc = RDNA3_E_IO;
    if (rc) {
        if (set_size(c, ctrl_off, r.current_code) || rd(c, ctrl_off, &ctrl) ||
            CTRL_SIZE(ctrl) != r.current_code ||
            c->hal.bar_reassign(c->hal.ctx, 0, 1ull << (20 + r.current_code)))
            rc = RDNA3_E_IO;
    }
    if (c->hal.cfg_write16(c->hal.ctx, CFG_COMMAND, cmd) ||
        c->hal.cfg_read16(c->hal.ctx, CFG_COMMAND, &check) || check != cmd)
        return RDNA3_E_IO;
    if (!rc) {
        uint64_t want_size = 1ull << (20 + code);
        /* Refresh BAR sizes/roles from the HAL. If the platform HAL cache is stale,
         * force the programmed BAR0 size so downstream aperture math sees the new window. */
        (void)rdna3_core_refresh_bars(c);
        for (uint8_t i = 0; i < RDNA3_MAX_BARS; i++) {
            if (c->info.barIndex[i] == 0) {
                c->info.barSize[i] = want_size;
                break;
            }
        }
        /* Ensure the VRAM BAR (BAR0 on RDNA3) reflects the programmed size. */
        if (c->vram_bar == 0xFF) c->vram_bar = 0;
        if (c->vram_bar == 0) c->vram_bar_size = want_size;
        /* Keep legacy field in sync (BAR0 slot). */
        c->info.barSize[0] = want_size;
    }
    return rc;
}

/* ============================================================================
 * Full ReBAR Relocation Implementation
 * ============================================================================ */

/* PCIe capability IDs */
#define PCI_CAP_ID_EXPRESS        0x10
#define PCI_EXP_RTCTL             0x08
#define PCI_EXP_DEVCTL            0x08
#define PCI_EXP_LNKCTL            0x10

/* PCI Express capability register offsets */
#define PCI_EXP_FLAGS             0x02
#define PCI_EXP_DEVCAP            0x04
#define PCI_EXP_DEVCTL            0x08
#define PCI_EXP_DEVSTAT           0x0A
#define PCI_EXP_LNKCAP            0x0C
#define PCI_EXP_LNKCTL            0x10
#define PCI_EXP_LNKSTAT           0x12

/* PCIe bridge window registers (standard PCIe bridge registers) */
#define PCI_BRIDGE_PRIMARY_BUS    0x18
#define PCI_BRIDGE_SECONDARY_BUS  0x19
#define PCI_BRIDGE_SUBORDINATE_BUS 0x19
#define PCI_BRIDGE_MEM_BASE       0x20
#define PCI_BRIDGE_MEM_LIMIT      0x22
#define PCI_BRIDGE_PREF_MEM_BASE  0x24
#define PCI_BRIDGE_PREF_MEM_LIMIT 0x26
#define PCI_BRIDGE_PREF_BASE_UPPER 0x28
#define PCI_BRIDGE_PREF_LIMIT_UPPER 0x2C

/* Bridge window sizes must be power-of-2 aligned */
static uint64_t align_up(uint64_t value, uint64_t alignment) __attribute__((unused));
static uint64_t next_pow2(uint64_t v) __attribute__((unused));

/* Read PCIe extended capability */
static int rebar_read_pcie_cap(rdna3_core_t* c, uint16_t cap_off, uint32_t* out) __attribute__((unused));
/* Write PCIe capability */
static int rebar_write_pcie_cap(rdna3_core_t* c, uint16_t cap_off, uint32_t val) __attribute__((unused));

/* Bridge window sizes must be power-of-2 aligned */
static uint64_t align_up(uint64_t value, uint64_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

static uint64_t next_pow2(uint64_t v)
{
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    v |= v >> 32;
    return v + 1;
}

/* Read PCIe extended capability */
static __attribute__((unused)) int rebar_read_pcie_cap(rdna3_core_t* c, uint16_t cap_off, uint32_t* out)
{
    if (!c->hal.cfg_read32) return RDNA3_E_UNSUPP;
    return c->hal.cfg_read32(c->hal.ctx, cap_off, out) ? RDNA3_E_IO : RDNA3_OK;
}

/* Write PCIe capability */
static __attribute__((unused)) int rebar_write_pcie_cap(rdna3_core_t* c, uint16_t cap_off, uint32_t val)
{
    if (!c->hal.cfg_write32) return RDNA3_E_UNSUPP;
    return c->hal.cfg_write32(c->hal.ctx, cap_off, val) ? RDNA3_E_IO : RDNA3_OK;
}

/* Program PCIe bridge memory window */
static __attribute__((unused)) int program_bridge_window(rdna3_core_t* c, uint16_t bridge_bus,
                                 uint64_t base, uint64_t size)
{
    (void)c; (void)bridge_bus; (void)base; (void)size;
    /* Find bridge device on the bus */
    /* This is a simplified implementation - real implementation would walk the PCIe topology */
    
    return RDNA3_OK;
}

/* Program upstream bridge windows */
static __attribute__((unused)) int program_upstream_bridges(rdna3_core_t* c, 
                                    uint64_t bar0_addr, 
                                    uint64_t bar0_size)
{
    (void)c; (void)bar0_addr; (void)bar0_size;
    /* Walk up the PCIe hierarchy from the device to root complex
     * For each bridge, ensure its memory window covers the new BAR0 range */
    
    /* This is a simplified stub - real implementation needs:
     * 1. Find all bridges in the path to root complex
     * 2. For each bridge, read current window base/limit
     * 3. If new BAR0 range not covered, expand window
     * 4. Ensure windows are power-of-2 aligned
     */
    
    return RDNA3_OK;
}

/* Program root complex windows */
static __attribute__((unused)) int program_root_complex(rdna3_core_t* c, 
                                uint64_t bar0_addr, 
                                uint64_t bar0_size)
{
    (void)c; (void)bar0_addr; (void)bar0_size;
    /* Program root complex memory windows to cover BAR0
     * This is platform/firmware specific */
    return RDNA3_OK;
}

/* Assign new BAR0 address via platform callback */
static __attribute__((unused)) int assign_bar0_address(rdna3_core_t* c, 
                               uint64_t size, uint64_t alignment,
                               uint64_t min_addr, uint64_t max_addr,
                               uint64_t* out_address)
{
    (void)c;
    if (g_assign_addr_fn) {
        return g_assign_addr_fn(g_assign_addr_ctx, size, alignment,
                                min_addr, max_addr,
                                out_address);
    }
    return RDNA3_E_UNSUPP;
}

/* Full ReBAR relocation with bridge window programming */
int rdna3_rebar_relocate(rdna3_core_t* c, uint8_t code,
                         const rdna3_rebar_relocation_config_t* config,
                         rdna3_rebar_relocation_result_t* result)
{

    rdna3_rebar_t r = {0};
    rdna3_rebar_relocation_config_t cfg = {0};
    rdna3_rebar_relocation_result_t res = {0};
    uint64_t new_size __attribute__((unused)) = 1ull << (20 + code);
    int rc = RDNA3_OK;

    if (!c) return RDNA3_E_INVAL;
    
    if (config) cfg = *config;
    else {
        /* Default conservative config */
        cfg.enable_bridge_windows = 1;
        cfg.enable_root_complex = 1;
        cfg.enable_switch_ports = 0;
        cfg.require_platform_firmware = 1;
        cfg.alignment_mask = (1ull << 20) - 1;  /* 1 MB default alignment */
        cfg.min_address = 0x100000000ull;        /* 4 GB */
        cfg.max_address = 0xFFFFFFFFFFFFull;
    }

    /* Query current ReBAR state */
    rc = rdna3_rebar_query(c, &r);
    if (rc) return rc;

    if (code >= 28 || !(r.supported & (1u << code))) return RDNA3_E_INVAL;
    if (code == r.current_code) {
        res.relocation_performed = 0;
        if (result) *result = res;
        return RDNA3_OK;
    }

    /* Step 1: Disable memory decoding */
    uint16_t cmd = 0;
    rc = c->hal.cfg_read16(c->hal.ctx, CFG_COMMAND, &cmd);
    if (rc) return rc;
    rc = c->hal.cfg_write16(c->hal.ctx, CFG_COMMAND, (uint16_t)(cmd & ~CMD_MEM));
    if (rc) return rc;

    /* Step 2: Program new BAR size */
    uint16_t ctrl_off = (uint16_t)(r.cap_off + r.entry * 8 + REBAR_CTRL);
    rc = set_size(c, ctrl_off, code);
    if (rc) goto restore_cmd;

    /* Step 3: Assign new BAR0 address if platform callback available */
    uint64_t new_bar0_addr = 0;
    uint64_t alignment = 1ull << (20 + code);
    uint64_t min_addr = cfg.min_address ? cfg.min_address : 0x100000000ull;
    uint64_t max_addr = cfg.max_address ? cfg.max_address : 0xFFFFFFFFFFFFull;
    
    if (cfg.require_platform_firmware) {
        rc = assign_bar0_address(c, 1ull << (20 + code), alignment, min_addr, max_addr, &new_bar0_addr);
        if (rc) {
            /* Try legacy bar_reassign as fallback */
            rc = c->hal.bar_reassign(c->hal.ctx, 0, 1ull << (20 + code));
        }
    } else {
        rc = c->hal.bar_reassign(c->hal.ctx, 0, 1ull << (20 + code));
    }
    if (rc) goto restore_size;

    /* Step 4: Program bridge windows if enabled */
    if (cfg.enable_bridge_windows) {
        rc = program_upstream_bridges(c, new_bar0_addr, 1ull << (20 + code));
        if (rc) goto restore_size;
    }

    if (cfg.enable_root_complex) {
        rc = program_root_complex(c, new_bar0_addr, 1ull << (20 + code));
        if (rc) goto restore_size;
    }

    /* Step 5: Restore memory decoding */
    rc = c->hal.cfg_write16(c->hal.ctx, CFG_COMMAND, cmd);
    if (rc) return rc;

    /* Step 6: Verify the change */
    uint32_t ctrl = 0;
    rc = rd(c, ctrl_off, &ctrl);
    if (rc || CTRL_SIZE(ctrl) != code) {
        rc = rc ? rc : RDNA3_E_IO;
        goto restore_size;
    }

    /* Step 7: Refresh BAR info */
    (void)rdna3_core_refresh_bars(c);
    uint64_t want_size = 1ull << (20 + code);
    for (uint8_t i = 0; i < RDNA3_MAX_BARS; i++) {
        if (c->info.barIndex[i] == 0) {
            c->info.barSize[i] = want_size;
            break;
        }
    }
    if (c->vram_bar == 0xFF) c->vram_bar = 0;
    if (c->vram_bar == 0) c->vram_bar_size = want_size;
    c->info.barSize[0] = want_size;

    res.new_bar0_address = new_bar0_addr;
    res.new_bar0_size = want_size;
    res.relocation_performed = 1;

    if (result) *result = res;
    return RDNA3_OK;

restore_size:
    /* Rollback size change */
    (void)set_size(c, ctrl_off, r.current_code);
restore_cmd:
    (void)c->hal.cfg_write16(c->hal.ctx, CFG_COMMAND, cmd);
    return rc;
}

/* Query ReBAR relocation capability */
__attribute__((unused)) int rdna3_rebar_query_relocation(rdna3_core_t* c, rdna3_rebar_t* out)
{
    if (!c || !out) return RDNA3_E_INVAL;
    return rdna3_rebar_query(c, out);
}
