#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "rdna3_rebar.h"

static uint32_t cfg[1024];
static uint16_t cmd_reg = 0x0006;
static int reassign_fail, reassigns, refuse_disable, ignore_size;

static int r32(void* c, uint16_t o, uint32_t* v) { (void)c; *v = cfg[o / 4]; return 0; }
static int w32(void* c, uint16_t o, uint32_t v)  { (void)c; assert(!(cmd_reg & 2)); if (!ignore_size) cfg[o / 4] = v; return 0; }
static int r16(void* c, uint16_t o, uint16_t* v) { (void)c; assert(o == 4); *v = cmd_reg; return 0; }
static int w16(void* c, uint16_t o, uint16_t v)  { (void)c; assert(o == 4); if (!refuse_disable) cmd_reg = v; return 0; }
static int reassign(void* c, uint8_t bar, uint64_t size)
{
    (void)c; (void)size; assert(bar == 0);
    reassigns++;
    return (reassign_fail && reassigns == 1) ? RDNA3_E_NOSPC : 0;
}

int main(void)
{
    rdna3_core_t c;
    rdna3_rebar_t r;
    uint8_t code;
    memset(&c, 0, sizeof(c));
    c.hal.cfg_read16 = r16; c.hal.cfg_write16 = w16;
    assert(rdna3_rebar_query(&c, &r) == RDNA3_E_UNSUPP);
    c.hal.cfg_read32 = r32; c.hal.cfg_write32 = w32;
    assert(rdna3_rebar_query(&c, &r) == RDNA3_E_NOENT);       /* empty extended space */

    cfg[0x100 / 4] = 0x0001u | (1u << 16) | (0x200u << 20);    /* AER -> 0x200 */
    cfg[0x200 / 4] = 0x0015u | (1u << 16);
    cfg[0x204 / 4] = ((1u << 8) | (1u << 14) | (1u << 15)) << 4;   /* 256 MB, 16 GB, 32 GB */
    cfg[0x208 / 4] = (1u << 5) | (8u << 8);                    /* one BAR, BAR0, 256 MB */
    assert(rdna3_rebar_query(&c, &r) == RDNA3_OK);
    assert(r.cap_off == 0x200 && r.current_code == 8);
    assert(rdna3_rebar_best_code(&r, 16ull << 30, &code) == RDNA3_OK && code == 14);
    assert(rdna3_rebar_best_code(&r, 24ull << 30, &code) == RDNA3_OK && code == 15);
    assert(rdna3_rebar_best_code(&r, 64ull << 30, &code) == RDNA3_OK && code == 15);

    /* No way to move the BAR: nothing may be written. */
    assert(rdna3_rebar_resize(&c, 14) == RDNA3_E_UNSUPP);
    assert(cfg[0x208 / 4] == ((1u << 5) | (8u << 8)) && cmd_reg == 6);

    /* Safety: missing cfg_write32 also blocks resize (no partial programming). */
    {
        rdna3_core_t c2 = c;
        c2.hal.cfg_write32 = 0;
        c2.hal.bar_reassign = reassign;
        assert(rdna3_rebar_resize(&c2, 14) == RDNA3_E_UNSUPP);
    }

    c.hal.bar_reassign = reassign;
    cmd_reg = 0xffff;
    assert(rdna3_rebar_resize(&c, 14) == RDNA3_E_NODEV && !reassigns);
    cmd_reg = 6;
    refuse_disable = 1;
    assert(rdna3_rebar_resize(&c, 14) == RDNA3_E_IO && !reassigns && cmd_reg == 6);
    refuse_disable = 0;
    ignore_size = 1;
    assert(rdna3_rebar_resize(&c, 14) == RDNA3_E_IO && cmd_reg == 6);
    assert(((cfg[0x208 / 4] >> 8) & 0x3F) == 8);
    ignore_size = reassigns = 0;
    assert(rdna3_rebar_resize(&c, 10) == RDNA3_E_INVAL);
    reassign_fail = 1;
    assert(rdna3_rebar_resize(&c, 14) == RDNA3_E_NOSPC);       /* rolled back */
    assert(((cfg[0x208 / 4] >> 8) & 0x3F) == 8 && cmd_reg == 6 && reassigns == 2);
    reassign_fail = 0;
    assert(rdna3_rebar_resize(&c, 14) == RDNA3_OK);
    assert(((cfg[0x208 / 4] >> 8) & 0x3F) == 14 && cmd_reg == 6);
    assert(c.info.barSize[0] == 16ull << 30);

    /* A capability list that points to itself must terminate. */
    cfg[0x100 / 4] = 0x0001u | (0x100u << 20);
    assert(rdna3_rebar_query(&c, &r) == RDNA3_E_NOENT);

    puts("rebar: OK");
    return 0;
}
