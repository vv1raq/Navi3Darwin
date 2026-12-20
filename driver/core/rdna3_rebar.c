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

static int rd(rdna3_core_t* c, uint16_t off, uint32_t* v)
{
    return c->hal.cfg_read32(c->hal.ctx, off, v) ? RDNA3_E_IO : RDNA3_OK;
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
    if (code == r.current_code) return RDNA3_OK;

    uint16_t cmd;
    if (c->hal.cfg_read16(c->hal.ctx, CFG_COMMAND, &cmd)) return RDNA3_E_IO;
    if (c->hal.cfg_write16(c->hal.ctx, CFG_COMMAND, (uint16_t)(cmd & ~CMD_MEM))) return RDNA3_E_IO;

    uint16_t ctrl_off = (uint16_t)(r.cap_off + r.entry * 8 + REBAR_CTRL);
    rc = set_size(c, ctrl_off, code);
    if (!rc) rc = c->hal.bar_reassign(c->hal.ctx, 0, 1ull << (20 + code));
    if (rc) {
        /* Put the old size back and let the host place the BAR again. Best-effort:
         * the original resize failed, so the device is in a degraded state. */
        if (!set_size(c, ctrl_off, r.current_code))
            (void)c->hal.bar_reassign(c->hal.ctx, 0, 1ull << (20 + r.current_code));
    }
    if (c->hal.cfg_write16(c->hal.ctx, CFG_COMMAND, cmd) && !rc) rc = RDNA3_E_IO;

    if (!rc) {
        /* Confirm the size actually took effect before trusting it. */
        uint32_t ctrl = 0;
        if (rd(c, ctrl_off, &ctrl) == RDNA3_OK && CTRL_SIZE(ctrl) != code)
            rc = RDNA3_E_IO;
    }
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
