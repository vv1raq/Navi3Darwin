#include "rdna3_psp.h"
#include "rdna3_discovery.h"
#include "rdna3_fw.h"
#include "rdna3_vram.h"
#include <string.h>

#define MP0_MAJOR 13u

static uint32_t psp_reg(uint32_t base, uint32_t off)
{
    return (base + off) * 4u;              /* dwords -> byte offset */
}

static int psp_resolve(const rdna3_core_t* c, uint32_t* base)
{
    const RDNA3IPEntry* mp0;
    int rc = rdna3_ip_find(c, RDNA3_HWID_MP0, 0, &mp0);
    if (rc) return rc;
    if (mp0->major != MP0_MAJOR) return RDNA3_E_UNSUPP;
    if (mp0->numBase == 0) return RDNA3_E_DATA;
    *base = mp0->base[0];
    return RDNA3_OK;
}

static void psp_delay(rdna3_core_t* c, uint32_t ms)
{
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, ms);
}

/* Read C2PMSG_81/C2PMSG_35/C2PMSG_58 into c->psp_info. `fw_addr`/`fw_size`
 * describe a load performed by this driver, or are zero for a plain probe. */
static int psp_capture(rdna3_core_t* c, uint32_t base, uint64_t fw_addr, uint32_t fw_size)
{
    RDNA3PSPInfo info;
    c->psp_valid = 0;
    memset(&c->psp_info, 0, sizeof(c->psp_info));

    memset(&info, 0, sizeof(info));
    info.mp0Base = base;
    info.fwMcAddr = fw_addr;
    info.fwSize = fw_size;
    info.flags = kRDNA3PSPFlagValid;

    int rc = rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_81), &info.status);
    if (rc) return rc;
    if (info.status == 0xffffffffu) return RDNA3_E_NODEV;
    if (info.status) {
        rc = rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_58), &info.sosVersion);
        if (rc) return rc;
        if (info.sosVersion == 0xffffffffu) return RDNA3_E_NODEV;
        info.flags |= kRDNA3PSPFlagSosAlive;
    }
    rc = rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_35), &info.bootloader);
    if (rc) return rc;
    if (info.bootloader == 0xffffffffu) return RDNA3_E_NODEV;
    if (fw_addr && info.status) info.flags |= kRDNA3PSPFlagFwLoaded;

    c->psp_info = info;
    c->psp_valid = 1;
    return RDNA3_OK;
}

int rdna3_psp_probe(rdna3_core_t* c)
{
    uint32_t base = 0;
    int rc;

    if (!c) return RDNA3_E_INVAL;
    const uint64_t addr = c->sos_pending_addr;
    const uint32_t size = c->sos_pending_size;
    c->psp_valid = 0;
    memset(&c->psp_info, 0, sizeof(c->psp_info));
    if ((rc = psp_resolve(c, &base))) return rc;

    rc = psp_capture(c, base, addr, size);
    if (!rc && addr && (c->psp_info.flags & kRDNA3PSPFlagSosAlive)) {
        if (c->sos_pending) rc = rdna3_dma_unpin(c, c->sos_pending - 1u);
        if (!rc) {
            c->sos_pending = c->sos_pending_size = 0;
            c->sos_pending_addr = 0;
        }
    }
    return rc;
}

/* psp_v13_0_wait_for_bootloader(): C2PMSG_35 must have bit 31 set. The low
 * bits are an error code; amdgpu only looks at the mask. */
static int psp_wait_bootloader(rdna3_core_t* c, uint32_t base)
{
    uint32_t reg = psp_reg(base, RDNA3_MP0_SMN_C2PMSG_35);

    for (uint32_t i = 0; i < RDNA3_PSP_POLL_MS; i++) {
        uint32_t v = 0;
        int rc = rdna3_reg_read(c, reg, &v);
        if (rc) return rc;
        if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV;
        if (v & 0x80000000u) return RDNA3_OK;
        psp_delay(c, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

/* psp_wait_for(..., C2PMSG_81, old, 0, PSP_WAITREG_CHANGED). */
static int psp_wait_sos_change(rdna3_core_t* c, uint32_t base, uint32_t old)
{
    uint32_t reg = psp_reg(base, RDNA3_MP0_SMN_C2PMSG_81);

    for (uint32_t i = 0; i < RDNA3_PSP_SOS_POLL_MS; i++) {
        uint32_t v = 0;
        int rc = rdna3_reg_read(c, reg, &v);
        if (rc) return rc;
        if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV;
        if (v && v != old) return RDNA3_OK;
        psp_delay(c, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

static int psp_boot_sos(rdna3_core_t* c, uint64_t fw_mc_addr, uint32_t fw_size,
                        uint32_t slot_plus_one)
{
    uint32_t base = 0, v81 = 0;
    int rc;

    if (!c) return RDNA3_E_INVAL;
    if (c->sos_pending_addr) {
        if (c->sos_pending || c->sos_pending_addr != fw_mc_addr ||
            c->sos_pending_size != fw_size) return RDNA3_E_BUSY;
        rc = rdna3_psp_probe(c);
        if (rc) return rc;
        return c->sos_pending_addr ? RDNA3_E_BUSY : RDNA3_OK;
    }
    if (fw_size == 0 || fw_size > RDNA3_FW_MAX_SIZE) return RDNA3_E_INVAL;
    if (fw_mc_addr == 0 || (fw_mc_addr & (RDNA3_PSP_FW_ALIGN - 1u))) return RDNA3_E_INVAL;
    if ((fw_mc_addr >> 20) > 0xFFFFFFFFull) return RDNA3_E_INVAL;
    c->psp_valid = 0;
    memset(&c->psp_info, 0, sizeof(c->psp_info));

    if ((rc = psp_resolve(c, &base))) return rc;

    /* Secure OS already booted (by the VBIOS or an earlier load). */
    if ((rc = rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_81), &v81))) return rc;
    if (v81 == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    if (v81) {
        rc = psp_capture(c, base, 0, 0);
        if (rc) return rc;
        return c->psp_info.status ? RDNA3_OK : RDNA3_E_NOTREADY;
    }

    rc = psp_wait_bootloader(c, base);
    if (rc == RDNA3_E_TIMEDOUT) {
        /* One retry: bootloader can be slow after cold boot / IFWI init. */
        psp_delay(c, 100);
        rc = psp_wait_bootloader(c, base);
    }
    if (rc) {
        if (rc == RDNA3_E_TIMEDOUT) (void)psp_capture(c, base, 0, 0);
        return rc;
    }

    /* The PSP reconstructs the address as C2PMSG_36 << 20, so it is 1 MB
     * aligned and only the high part is programmed. */
    if ((rc = rdna3_reg_write(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_36),
                              (uint32_t)(fw_mc_addr >> 20)))) return rc;
    c->sos_pending = slot_plus_one;
    c->sos_pending_addr = fw_mc_addr;
    c->sos_pending_size = fw_size;
    if ((rc = rdna3_reg_write(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_35),
                              RDNA3_PSP_BL__LOAD_SOSDRV))) return rc;

    /* Hardware handshake needs a delay before the sign-of-life register is
     * polled (mdelay(20) in psp_v13_0.c). */
    psp_delay(c, RDNA3_PSP_BOOT_DELAY_MS);

    /* Take the reference value after the command, then wait for a change --
     * exactly what psp_wait_for(..., RREG32(C2PMSG_81), 0, CHANGED) does. */
    if ((rc = rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_81), &v81))) return rc;
    if (v81 == 0xFFFFFFFFu) return RDNA3_E_NODEV;

    rc = psp_wait_sos_change(c, base, v81);
    if (rc && rc != RDNA3_E_TIMEDOUT) return rc;
    /* A late SOS is acceptable only after a complete, valid snapshot. */
    int capture = psp_capture(c, base, fw_mc_addr, fw_size);
    if (capture) return capture;
    if (!c->psp_info.status) return rc ? rc : RDNA3_E_NOTREADY;
    c->sos_pending = 0;
    c->sos_pending_addr = c->sos_pending_size = 0;
    return RDNA3_OK;
}

int rdna3_psp_load_sos(rdna3_core_t* c, uint64_t fw_mc_addr, uint32_t fw_size)
{
    return psp_boot_sos(c, fw_mc_addr, fw_size, 0);
}

int rdna3_psp_load_slot(rdna3_core_t* c, uint32_t slot, uint32_t blob_size)
{
    void* opaque = NULL;
    int rc;

    if (!c || slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (!c->dma[slot].used || c->dma[slot].size == 0) return RDNA3_E_NOENT;
    if (blob_size == 0 || blob_size > c->dma[slot].size) return RDNA3_E_INVAL;
    if (c->sos_pending_addr) {
        /* The first attempt already compacted the image in place. Poll the
         * outstanding command instead of parsing or uploading the slot again. */
        if (c->sos_pending != slot + 1u) return RDNA3_E_BUSY;
        rc = rdna3_psp_probe(c);
        if (rc) return rc;
        return c->sos_pending ? RDNA3_E_BUSY : RDNA3_OK;
    }
    if (c->dma[slot].pins) return RDNA3_E_BUSY;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    if ((rc = rdna3_dma_get(c, slot, &opaque))) return rc;
    uint8_t* base = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!base) return RDNA3_E_NOMEM;

    rdna3_fw_info_t fw;
    if ((rc = rdna3_fw_parse_sos(base, blob_size, &fw))) return rc;

    uint64_t iova = c->dma[slot].iova;
    uint64_t aligned = (iova + RDNA3_PSP_FW_ALIGN - 1u) & ~(uint64_t)(RDNA3_PSP_FW_ALIGN - 1u);
    uint64_t off = aligned - iova;
    if (off + RDNA3_FW_MAX_SIZE > c->dma[slot].size) return RDNA3_E_NOSPC;

    /* The PSP wants the SOS payload at the start of the 1 MB window, not the
     * whole .bin file (amdgpu psp_copy_fw() copies only sos.start_addr/size). */
    if ((rc = rdna3_dma_pin(c, slot))) return rc;
    memmove(base + off, base + fw.sos_offset, fw.sos_size);
    memset(base + off + fw.sos_size, 0, RDNA3_FW_MAX_SIZE - fw.sos_size);

    rc = psp_boot_sos(c, aligned, fw.sos_size, slot + 1u);
    if (!c->sos_pending) (void)rdna3_dma_unpin(c, slot);
    return rc;
}

/* Collect up to RDNA3_VRAM_MAX_REGIONS reserved regions from the layout that
 * overlap the visible BAR0 window. Returns count written to out array. */
static uint32_t psp_collect_visible_reserved(const rdna3_core_t* c,
                                             rdna3_vram_region_t* out,
                                             uint32_t max_regions)
{
    uint32_t n = 0;
    if (!c || !c->vram_layout) return 0;
    const rdna3_vram_layout_t* l = c->vram_layout;
    for (uint32_t i = 0; i < l->count && n < max_regions; i++) {
        const rdna3_vram_region_t* r = &l->region[i];
        if (r->kind == (uint8_t)RDNA3_VRAM_REGION_GART) continue;
        if (!r->size) continue;
        /* Only consider regions that intersect [0, visible_size). */
        if (r->offset >= l->visible_size) continue;
        uint64_t r_end = r->offset + r->size;
        if (r_end > l->visible_size) r_end = l->visible_size;
        if (r_end <= r->offset) continue;
        out[n++] = *r;
    }
    return n;
}

/* Sort regions by offset (insertion sort, small N). */
static void psp_sort_regions(rdna3_vram_region_t* r, uint32_t n)
{
    for (uint32_t i = 1; i < n; i++) {
        rdna3_vram_region_t key = r[i];
        int j = (int)i - 1;
        while (j >= 0 && r[j].offset > key.offset) {
            r[j + 1] = r[j];
            j--;
        }
        r[j + 1] = key;
    }
}

/* Find the best 1MB-aligned gap between reserved regions that fits `span`.
 * Scans gaps from low to high and returns the first one that works. */
static int psp_find_gap(const rdna3_core_t* c, uint64_t span, uint64_t align,
                        uint64_t* out_offset)
{
    rdna3_vram_region_t regions[RDNA3_VRAM_MAX_REGIONS];
    uint32_t n = psp_collect_visible_reserved(c, regions, RDNA3_VRAM_MAX_REGIONS);
    psp_sort_regions(regions, n);

    uint64_t cursor = RDNA3_VRAM_RESERVED_PREFIX;
    if (cursor < align) cursor = align;
    cursor = (cursor + align - 1) & ~(align - 1);

    for (uint32_t i = 0; i <= n; i++) {
        uint64_t gap_end = (i < n) ? regions[i].offset : c->vram_visible;
        if (gap_end > c->vram_visible) gap_end = c->vram_visible;

        /* Align cursor up to align boundary. */
        uint64_t aligned = (cursor + align - 1) & ~(align - 1);
        if (aligned + span <= gap_end) {
            if (aligned + span > 0x100000000ull) {
                /* Beyond 32-bit BAR offset space. */
            } else {
                uint64_t mc = c->vram_fb_start + aligned;
                if (mc >= c->vram_fb_start && !(mc & (align - 1))) {
                    *out_offset = aligned;
                    return RDNA3_OK;
                }
            }
        }
        if (i < n) {
            cursor = regions[i].offset + regions[i].size;
        }
    }
    return RDNA3_E_NOSPC;
}

static int psp_vram_window_ok(const rdna3_core_t* c, uint64_t off, uint64_t span, uint64_t align)
{
    if (!c || !c->vram_aperture_valid || !c->vram_visible) return RDNA3_E_NOENT;
    if (!span || off > UINT64_MAX - span) return RDNA3_E_INVAL;
    if (off < RDNA3_VRAM_RESERVED_PREFIX) return RDNA3_E_INVAL;
    if (off + span > c->vram_visible) return RDNA3_E_NOSPC;
    /* MMIO BAR writes use 32-bit byte offsets. */
    if (off + span > 0x100000000ull) return RDNA3_E_NOSPC;
    if (align && (off & (align - 1u))) return RDNA3_E_INVAL;
    {
        uint64_t mc = c->vram_fb_start + off;
        if (mc < c->vram_fb_start) return RDNA3_E_INVAL;
        if (align && (mc & (align - 1u))) return RDNA3_E_INVAL;
    }
    if (c->vram_layout) {
        rdna3_vram_region_t conflict;
        int rc = rdna3_vram_layout_check_visible(c->vram_layout, off, span, &conflict);
        if (rc == RDNA3_OK) return RDNA3_OK;
        return (rc == RDNA3_E_NOSPC) ? RDNA3_E_NOSPC : rc;
    }
    for (uint32_t i = 0; i < c->vram_reserved_count && i < 4u; i++) {
        uint64_t rstart = c->vram_reserved[i].offset;
        uint64_t rsize = c->vram_reserved[i].size;
        if (!rsize || rstart > UINT64_MAX - rsize) continue;
        if (off < rstart + rsize && rstart < off + span) return RDNA3_E_NOSPC;
    }
    return RDNA3_OK;
}

int rdna3_psp_select_vram_offset(const rdna3_core_t* c, uint32_t size,
                                 uint64_t* out_offset)
{
    if (!c || !out_offset) return RDNA3_E_INVAL;
    *out_offset = 0;
    if (size == 0 || size > RDNA3_FW_MAX_SIZE) return RDNA3_E_INVAL;
    if (!c->vram_aperture_valid || !c->vram_visible) return RDNA3_E_NOENT;

    uint64_t span = ((uint64_t)size + 3u) & ~3ull;

    /* Prefer gap-based search when layout is available. */
    if (c->vram_layout) {
        int rc = psp_find_gap(c, span, RDNA3_PSP_FW_ALIGN, out_offset);
        if (rc == RDNA3_OK) return RDNA3_OK;
        if (rc != RDNA3_E_NOSPC) return rc;
        /* Fall through to linear scan if gap search found nothing. */
    }

    /* Linear scan fallback (original behavior). */
    for (uint64_t off = RDNA3_VRAM_RESERVED_PREFIX; ; off += RDNA3_PSP_FW_ALIGN) {
        if (off > 0x100000000ull - span || off >= c->vram_visible) break;
        int rc = psp_vram_window_ok(c, off, span, RDNA3_PSP_FW_ALIGN);
        if (rc == RDNA3_OK) { *out_offset = off; return RDNA3_OK; }
        if (rc != RDNA3_E_NOSPC) return rc;
        if (off > UINT64_MAX - RDNA3_PSP_FW_ALIGN) break;
    }
    return RDNA3_E_NOSPC;
}

int rdna3_psp_select_tmr_offset(const rdna3_core_t* c, uint32_t size, uint64_t* out_offset)
{
    const uint64_t floor = 64ull << 20, margin = 96ull << 20, step = RDNA3_PSP_TMR_ALIGN;
    if (!c || !out_offset || !size) return RDNA3_E_INVAL;
    *out_offset = 0;
    if (!c->vram_aperture_valid || !c->vram_visible) return RDNA3_E_NOENT;
    /* MMIO writes through the BAR take 32-bit offsets. */
    uint64_t top = c->vram_visible > 0x100000000ull ? 0x100000000ull : c->vram_visible;
    uint64_t span = ((uint64_t)size + (step - 1u)) & ~(step - 1u);
    if (span < size) return RDNA3_E_INVAL;
    if (top < margin + floor + span) return RDNA3_E_NOSPC;
    for (uint64_t off = (top - margin - span) & ~(step - 1u);; off -= step) {
        uint64_t mc = c->vram_fb_start + off;
        if (mc < c->vram_fb_start) return RDNA3_E_INVAL;
        if (off + span > top) { if (off < floor + step) break; continue; }
        /* Prefer 1MB-aligned MC for TMR; some PSP firmwares require it. */
        if (mc & (step - 1u)) {
            if (off < floor + step) break;
            continue;
        }
        int rc = psp_vram_window_ok(c, off, span, 0);
        if (rc == RDNA3_OK) { *out_offset = off; return RDNA3_OK; }
        if (rc != RDNA3_E_NOSPC) return rc;
        if (off < floor + step) break;
    }
    return RDNA3_E_NOSPC;
}

int rdna3_psp_load_fw_vram(rdna3_core_t* c, rdna3_psp_ring_t* r, rdna3_fw_kind_t kind, uint32_t slot, uint32_t blob_size, uint64_t vram_offset);

int rdna3_psp_load_firmware(rdna3_core_t* c, rdna3_fw_kind_t kind,
                            uint32_t slot, uint32_t blob_size,
                            uint64_t vram_offset)
{
    void* opaque = NULL;
    int rc;
    if (!c || slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (!c->dma[slot].used || c->dma[slot].size == 0) return RDNA3_E_NOENT;
    if (blob_size == 0 || blob_size > c->dma[slot].size) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    if ((rc = rdna3_dma_get(c, slot, &opaque))) return rc;
    uint8_t* base = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!base) return RDNA3_E_NOMEM;

    rdna3_fw_info_t info;
    rc = rdna3_fw_validate(kind, base, blob_size, &info);
    if (rc) return rc;

    if (kind == RDNA3_FW_SOS) {
        /* Prefer VRAM staging when aperture is available; fallback to system DMA slot. */
        if (c->vram_aperture_valid && c->vram_visible && c->hal.mmio_write32) {
            rc = rdna3_psp_load_vram(c, slot, blob_size, vram_offset);
            if (rc == RDNA3_OK) return RDNA3_OK;
            /* Fallback to system-memory path when VRAM staging is impossible. */
            if (rc != RDNA3_E_NOSPC && rc != RDNA3_E_INVAL && rc != RDNA3_E_NOENT)
                return rc;
        }
        return rdna3_psp_load_slot(c, slot, blob_size);
    }

    /* Non-SOS: perform actual PSP LOAD_IP_FW via a transient KM ring.
     * Caller-managed long-lived rings should use rdna3_psp_load_fw_vram(). */
    {
        rdna3_psp_ring_t ring;
        memset(&ring, 0, sizeof(ring));
        rc = rdna3_psp_ring_init(c, &ring);
        if (!rc) rc = rdna3_psp_load_fw_vram(c, &ring, kind, slot, blob_size, vram_offset);
        (void)rdna3_psp_ring_destroy(c, &ring);
        return rc;
    }
}

/* One dword of little-endian firmware data, zero padded past `size`. */
static uint32_t fw_word(const uint8_t* p, uint64_t off, uint32_t size)
{
    uint32_t w = 0;
    for (uint32_t k = 0; k < 4 && off + k < size; k++)
        w |= (uint32_t)p[off + k] << (8 * k);
    return w;
}

/* Copy the SOS payload into VRAM through the BAR0 window, one dword at a time. */
static int vram_write(rdna3_core_t* c, uint64_t vram_offset, const uint8_t* src, uint32_t size)
{
    uint8_t bar = c->info.barIndex[0];

    for (uint32_t i = 0; i < size; i += 4) {
        int rc = c->hal.mmio_write32(c->hal.ctx, bar,
                                     (uint32_t)(vram_offset + i), fw_word(src, i, size));
        if (rc) return RDNA3_E_IO;
    }
    return RDNA3_OK;
}

/* Read the first and last dword back. The read also flushes the posted writes
 * before the PSP is told to boot. */
static int vram_verify(rdna3_core_t* c, uint64_t vram_offset, const uint8_t* src, uint32_t size)
{
    uint8_t bar = c->info.barIndex[0];
    uint64_t offs[2] = { 0, size > 4 ? (uint64_t)((size - 1u) & ~3u) : 0 };
    uint32_t n = size > 4 ? 2u : 1u;

    for (uint32_t j = 0; j < n; j++) {
        uint32_t v = 0;
        int rc = c->hal.mmio_read32(c->hal.ctx, bar,
                                    (uint32_t)(vram_offset + offs[j]), &v);
        if (rc) return RDNA3_E_IO;
        if (v != fw_word(src, offs[j], size)) return RDNA3_E_IO;
    }
    return RDNA3_OK;
}

int rdna3_psp_load_vram(rdna3_core_t* c, uint32_t slot, uint32_t blob_size,
                        uint64_t vram_offset)
{
    void* opaque = NULL;
    int rc;

    if (!c || slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (c->sos_pending_addr) {
        if (c->sos_pending || vram_offset > UINT64_MAX - c->vram_fb_start ||
            c->vram_fb_start + vram_offset != c->sos_pending_addr) return RDNA3_E_BUSY;
        return rdna3_psp_load_sos(c, c->sos_pending_addr, c->sos_pending_size);
    }
    if (!c->dma[slot].used || c->dma[slot].size == 0) return RDNA3_E_NOENT;
    if (blob_size == 0 || blob_size > c->dma[slot].size) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu || !c->hal.mmio_write32) return RDNA3_E_UNSUPP;
    if (!c->vram_aperture_valid || !c->vram_visible) return RDNA3_E_NOENT;

    if ((rc = rdna3_dma_get(c, slot, &opaque))) return rc;
    uint8_t* base = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!base) return RDNA3_E_NOMEM;

    rdna3_fw_info_t fw;
    if ((rc = rdna3_fw_parse_sos(base, blob_size, &fw))) return rc;

    /* The BAR0 window is a 32-bit offset space, and the PSP wants a 1 MB
     * aligned MC address (C2PMSG_36 stores addr >> 20). Round the transfer up
     * to a dword because the copy writes whole dwords, zero padded at the end. */
    uint64_t span = ((uint64_t)fw.sos_size + 3u) & ~3ull;
    if (vram_offset == 0) {
        rc = rdna3_psp_select_vram_offset(c, (uint32_t)span, &vram_offset);
        if (rc) return rc;
    }

    rc = psp_vram_window_ok(c, vram_offset, span, RDNA3_PSP_FW_ALIGN);
    if (rc) return rc;

    /* Record PSP staging in the layout so subsequent checks see it as reserved. */
    if (c->vram_layout) {
        rc = rdna3_vram_layout_add(c->vram_layout, vram_offset, span,
                                   RDNA3_VRAM_REGION_PSP_STAGING, 0);
        if (rc) return rc;
    }

    uint64_t mc = c->vram_fb_start + vram_offset;
    const uint8_t* src = base + fw.sos_offset;
    if ((rc = vram_write(c, vram_offset, src, fw.sos_size))) return rc;
    if ((rc = vram_verify(c, vram_offset, src, fw.sos_size))) return rc;

    return rdna3_psp_load_sos(c, mc, fw.sos_size);
}

void rdna3_psp_dump_status(rdna3_core_t* c)
{
    uint32_t base = 0;

    if (!c) return;
    if (psp_resolve(c, &base)) { c->psp_valid = 0; return; }
    psp_capture(c, base, c->psp_info.fwMcAddr, c->psp_info.fwSize);
}



/* ---------------- PSP GFX ring / TMR (v13, non-SRIOV) ---------------- */

#define PSP_RING_FRAME_SIZE 64u

static int psp_ring_wait_flag(rdna3_core_t* c, uint32_t base, uint32_t reg,
                              uint32_t mask, uint32_t expect, uint32_t poll_ms)
{
    for (uint32_t i = 0; i < poll_ms; i++) {
        uint32_t v = 0;
        int rc = rdna3_reg_read(c, psp_reg(base, reg), &v);
        if (rc) return rc;
        if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV;
        if ((v & mask) == expect) return RDNA3_OK;
        psp_delay(c, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

static void psp_store32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t psp_load32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int psp_ring_get_cpu(rdna3_core_t* c, uint32_t slot, uint8_t** out)
{
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) return rc;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    *out = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    return *out ? RDNA3_OK : RDNA3_E_NOMEM;
}

#define PSP_HAS_RING  1u
#define PSP_HAS_CMD   2u
#define PSP_HAS_FENCE 4u
#define PSP_HAS_TMR   8u
enum { PSP_IDLE, PSP_CREATING, PSP_DESTROYING };

/* DMA buffer plus its GPU address. */
static int psp_buf_alloc(rdna3_core_t* c, const rdna3_gfx_mapper_t* m,
                         uint32_t size, uint32_t* slot, uint64_t* gpu)
{
    uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, size, slot, &iova);
    if (rc) return rc;
    if (iova & 0xFFFu) { rdna3_dma_free(c, *slot); return RDNA3_E_NOSPC; }
    *gpu = iova;
    if (m->map && (rc = m->map(m->ctx, iova, (size + 0xFFFu) >> 12, gpu))) {
        rdna3_dma_free(c, *slot);
        return rc;
    }
    return RDNA3_OK;
}

static void psp_buf_free(rdna3_core_t* c, const rdna3_gfx_mapper_t* m,
                         uint32_t size, uint32_t slot, uint64_t gpu)
{
    if (m->map && m->unmap) m->unmap(m->ctx, gpu, (size + 0xFFFu) >> 12);
    (void)rdna3_dma_free(c, slot);
}

static void psp_remove_vram_region(rdna3_vram_layout_t* l, uint64_t offset, uint64_t size,
                                   rdna3_vram_region_kind_t kind)
{
    if (!l || !size) return;
    for (uint32_t i = 0; i < l->count; ) {
        if (l->region[i].kind == (uint8_t)kind &&
            l->region[i].offset == offset && l->region[i].size == size) {
            if (i + 1 < l->count)
                memmove(&l->region[i], &l->region[i + 1], (l->count - i - 1) * sizeof(l->region[0]));
            l->count--;
            continue;
        }
        i++;
    }
}

int rdna3_psp_ring_init(rdna3_core_t* c, rdna3_psp_ring_t* r)
{
    uint32_t base = 0;
    int rc;
    if (!c || !r) return RDNA3_E_INVAL;
    if (r->initialized || r->alloc_mask || r->needs_stop) return RDNA3_E_BUSY;
    rdna3_gfx_mapper_t mapper = r->mapper;
    memset(r, 0, sizeof(*r));
    r->mapper = mapper;
    if (!c->hal.dma_alloc || !c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    if ((rc = psp_resolve(c, &base))) return rc;

    rc = psp_ring_wait_flag(c, base, RDNA3_MP0_SMN_C2PMSG_64,
                            RDNA3_PSP_GFX_FLAG_RESP, RDNA3_PSP_GFX_FLAG_RESP,
                            RDNA3_PSP_POLL_MS);
    if (rc) return rc;

    if ((rc = psp_buf_alloc(c, &r->mapper, RDNA3_PSP_RING_SIZE, &r->ring_slot, &r->ring_mc))) return rc;
    r->alloc_mask |= PSP_HAS_RING;
    r->ring_size = RDNA3_PSP_RING_SIZE;
    if ((rc = psp_buf_alloc(c, &r->mapper, RDNA3_PSP_CMD_BUF_SIZE, &r->cmd_slot, &r->cmd_mc))) goto fail;
    r->alloc_mask |= PSP_HAS_CMD;
    if ((rc = psp_buf_alloc(c, &r->mapper, RDNA3_PSP_FENCE_BUF_SIZE, &r->fence_slot, &r->fence_mc))) goto fail;
    r->alloc_mask |= PSP_HAS_FENCE;

    uint8_t* p = NULL;
    if ((rc = psp_ring_get_cpu(c, r->ring_slot, &p))) goto fail;
    memset(p, 0, RDNA3_PSP_RING_SIZE);
    if ((rc = psp_ring_get_cpu(c, r->cmd_slot, &p))) goto fail;
    memset(p, 0, RDNA3_PSP_CMD_BUF_SIZE);
    if ((rc = psp_ring_get_cpu(c, r->fence_slot, &p))) goto fail;
    memset(p, 0, RDNA3_PSP_FENCE_BUF_SIZE);

    if ((rc = rdna3_reg_write(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_69), (uint32_t)r->ring_mc))) goto fail;
    if ((rc = rdna3_reg_write(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_70), (uint32_t)(r->ring_mc >> 32)))) goto fail;
    if ((rc = rdna3_reg_write(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_71), r->ring_size))) goto fail;
    if ((rc = rdna3_reg_write(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_64), RDNA3_PSP_RING_TYPE_KM << 16))) goto fail;
    r->pending_control = PSP_CREATING;
    r->needs_stop = 1;
    psp_delay(c, 20);
    rc = psp_ring_wait_flag(c, base, RDNA3_MP0_SMN_C2PMSG_64, RDNA3_PSP_GFX_RESP_MASK, RDNA3_PSP_GFX_FLAG_RESP, RDNA3_PSP_POLL_MS);
    if (rc) goto fail;

    r->pending_control = PSP_IDLE;
    r->initialized = 1;
    return RDNA3_OK;
fail:
    (void)rdna3_psp_ring_destroy(c, r);
    return rc;
}

int rdna3_psp_ring_destroy(rdna3_core_t* c, rdna3_psp_ring_t* r)
{
    uint32_t base = 0;
    if (!c || !r) return RDNA3_E_INVAL;
    if (r->initialized || r->needs_stop) {
        r->initialized = 0;
        r->needs_stop = 1;
        int rc = psp_resolve(c, &base);
        if (rc) return rc;
        // A late CREATE response must never be treated as a DESTROY ack.
        if (r->pending_control == PSP_CREATING) {
            rc = psp_ring_wait_flag(c, base, RDNA3_MP0_SMN_C2PMSG_64,
                                    RDNA3_PSP_GFX_FLAG_RESP, RDNA3_PSP_GFX_FLAG_RESP, RDNA3_PSP_POLL_MS);
            if (rc) return rc;
            r->pending_control = PSP_IDLE;
        }
        if (r->pending_control != PSP_DESTROYING) {
            rc = rdna3_reg_write(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_64), RDNA3_GFX_CTRL_CMD_ID_DESTROY_RINGS);
            if (rc) return rc;
            r->pending_control = PSP_DESTROYING;
            psp_delay(c, 20);
        }
        rc = psp_ring_wait_flag(c, base, RDNA3_MP0_SMN_C2PMSG_64, RDNA3_PSP_GFX_RESP_MASK, RDNA3_PSP_GFX_FLAG_RESP, RDNA3_PSP_POLL_MS);
        if (rc) return rc;
        r->pending_control = PSP_IDLE;
        r->needs_stop = 0;
    }
    if (r->alloc_mask & PSP_HAS_TMR) {
        psp_buf_free(c, &r->mapper, r->tmr_size, r->tmr_slot, r->tmr_mc);
    } else if (r->tmr_mc && c->vram_layout && r->tmr_voff) {
        /* VRAM TMR path: no DMA slot, but layout region was reserved. */
        psp_remove_vram_region(c->vram_layout, r->tmr_voff, r->tmr_size, RDNA3_VRAM_REGION_PSP_STAGING);
    }
    if (r->alloc_mask & PSP_HAS_RING)  psp_buf_free(c, &r->mapper, RDNA3_PSP_RING_SIZE, r->ring_slot, r->ring_mc);
    if (r->alloc_mask & PSP_HAS_CMD)   psp_buf_free(c, &r->mapper, RDNA3_PSP_CMD_BUF_SIZE, r->cmd_slot, r->cmd_mc);
    if (r->alloc_mask & PSP_HAS_FENCE) psp_buf_free(c, &r->mapper, RDNA3_PSP_FENCE_BUF_SIZE, r->fence_slot, r->fence_mc);
    r->alloc_mask = 0;
    r->tmr_mc = 0;
    r->tmr_voff = 0;
    r->use_vram = 0;
    r->initialized = 0;
    return RDNA3_OK;
}

int rdna3_psp_cmd_submit(rdna3_core_t* c, rdna3_psp_ring_t* r, const rdna3_psp_gfx_cmd_t* cmd)
{
    if (!c || !r || !cmd) return RDNA3_E_INVAL;
    if (!r->initialized) return RDNA3_E_NOTREADY;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    uint32_t base = 0;
    int rc = psp_resolve(c, &base);
    if (rc) return rc;

    uint8_t *ring = NULL, *cmdbuf = NULL, *fence = NULL;
    if ((rc = psp_ring_get_cpu(c, r->ring_slot, &ring))) return rc;
    if ((rc = psp_ring_get_cpu(c, r->cmd_slot, &cmdbuf))) return rc;
    if ((rc = psp_ring_get_cpu(c, r->fence_slot, &fence))) return rc;

    uint32_t wptr = 0;
    rc = rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_67), &wptr);
    if (rc) return rc;
    if (wptr == 0xffffffffu) return RDNA3_E_NODEV;
    if (r->ring_size != RDNA3_PSP_RING_SIZE || wptr >= r->ring_size / 4u ||
        wptr % (PSP_RING_FRAME_SIZE / 4u)) return RDNA3_E_DATA;
    memset(cmdbuf, 0, RDNA3_PSP_CMD_BUF_SIZE);
    memcpy(cmdbuf, cmd, sizeof(*cmd));
    /* fence value */
    r->fence_value++;
    if (r->fence_value == 0) r->fence_value = 1;
    psp_store32(fence, 0);

    /* C2PMSG_67 counts dwords, not bytes. */
    uint32_t frame_off = (wptr / (PSP_RING_FRAME_SIZE / 4u)) * PSP_RING_FRAME_SIZE;
    uint8_t* frame = ring + frame_off;
    memset(frame, 0, PSP_RING_FRAME_SIZE);
    psp_store32(frame + 0,  (uint32_t)r->cmd_mc);
    psp_store32(frame + 4,  (uint32_t)(r->cmd_mc >> 32));
    psp_store32(frame + 8,  RDNA3_PSP_CMD_BUF_SIZE);
    psp_store32(frame + 12, (uint32_t)r->fence_mc);
    psp_store32(frame + 16, (uint32_t)(r->fence_mc >> 32));
    psp_store32(frame + 20, r->fence_value);

    /* Ensure memory writes are visible before ringing doorbell. */
    __sync_synchronize();

    uint32_t new_wptr = (wptr + PSP_RING_FRAME_SIZE / 4u) % (r->ring_size / 4u);
    rc = rdna3_reg_write(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_67), new_wptr);
    if (rc) return rc;

    /* Wait for fence. */
    for (uint32_t i = 0; i < 20000; i++) {
        __sync_synchronize();
        uint32_t v = psp_load32(fence);
        if (v == r->fence_value) {
            /* GPCOM response lives in the command buffer (psp_gfx_cmd_resp.resp at +864). */
            uint32_t status = psp_load32(cmdbuf + 864);
            if (status != 0) {
                c->psp_info.status = status;
                c->psp_valid = 1;
                return RDNA3_E_REJECT;
            }
            return RDNA3_OK;
        }
        psp_delay(c, 1);
    }
    r->initialized = 0; // command and fence may still be in use
    r->needs_stop = 1;
    return RDNA3_E_TIMEDOUT;
}

int rdna3_psp_tmr_init(rdna3_core_t* c, rdna3_psp_ring_t* r)
{
    if (!c || !r) return RDNA3_E_INVAL;
    if (!r->initialized) return RDNA3_E_NOTREADY;
    if (r->tmr_mc) return RDNA3_OK;
    if (!r->tmr_size) r->tmr_size = RDNA3_PSP_TMR_SIZE;

    int rc;
    uint64_t tmr_pa = 0;
    /* Prefer VRAM for TMR (PSP reads via MC/FB aperture before full GMC setup). */
    if (c->vram_aperture_valid && c->vram_visible && c->hal.mmio_write32) {
        uint64_t voff = 0;
        rc = rdna3_psp_select_tmr_offset(c, r->tmr_size, &voff);
        if (rc) return rc;
        uint64_t mc = c->vram_fb_start + voff;
        if (mc < c->vram_fb_start || (mc & (RDNA3_PSP_TMR_ALIGN - 1u)))
            return RDNA3_E_INVAL;
        if (c->vram_layout) {
            rc = rdna3_vram_layout_add(c->vram_layout, voff, r->tmr_size,
                                       RDNA3_VRAM_REGION_PSP_STAGING, 0);
            if (rc) return rc;
        }
        /* Zero TMR region in VRAM. */
        for (uint32_t off = 0; off < r->tmr_size; off += 4) {
            rc = c->hal.mmio_write32(c->hal.ctx, c->info.barIndex[0], (uint32_t)(voff + off), 0);
            if (rc) {
                if (c->vram_layout)
                    psp_remove_vram_region(c->vram_layout, voff, r->tmr_size, RDNA3_VRAM_REGION_PSP_STAGING);
                return RDNA3_E_IO;
            }
        }
        r->tmr_mc = mc;
        r->tmr_voff = voff;
        r->use_vram = 1;
        tmr_pa = voff;
    } else {
        uint32_t slot = 0; uint64_t gpu = 0;
        rc = psp_buf_alloc(c, &r->mapper, r->tmr_size, &slot, &gpu);
        if (rc) return rc;
        /* TMR must be 1MB aligned (PSP requirement). */
        void* opaque = NULL;
        uint8_t* p = NULL;
        if ((gpu & (RDNA3_PSP_TMR_ALIGN - 1u)) || rdna3_dma_get(c, slot, &opaque) ||
            psp_ring_get_cpu(c, slot, &p)) {
            psp_buf_free(c, &r->mapper, r->tmr_size, slot, gpu);
            return RDNA3_E_NOSPC;
        }
        memset(p, 0, r->tmr_size);
        r->tmr_slot = slot;
        r->tmr_mc = gpu;
        r->alloc_mask |= PSP_HAS_TMR;
        tmr_pa = c->dma[slot].iova;
    }

    rdna3_psp_gfx_cmd_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.cmd_id = RDNA3_GFX_CMD_ID_SETUP_TMR;
    cmd.cmd.setup_tmr.buf_phy_addr_lo = (uint32_t)r->tmr_mc;
    cmd.cmd.setup_tmr.buf_phy_addr_hi = (uint32_t)(r->tmr_mc >> 32);
    cmd.cmd.setup_tmr.buf_size = r->tmr_size;
    cmd.cmd.setup_tmr.tmr_flags = 2u; /* virt_phy_addr: both addresses are passed */
    cmd.cmd.setup_tmr.system_phy_addr_lo = (uint32_t)tmr_pa;
    cmd.cmd.setup_tmr.system_phy_addr_hi = (uint32_t)(tmr_pa >> 32);

    rc = rdna3_psp_cmd_submit(c, r, &cmd);
    if (rc == RDNA3_E_TIMEDOUT) return rc; // retain TMR until acknowledged teardown
    if (rc) {
        if (r->alloc_mask & PSP_HAS_TMR)
            psp_buf_free(c, &r->mapper, r->tmr_size, r->tmr_slot, r->tmr_mc);
        else if (c->vram_layout && r->tmr_voff)
            psp_remove_vram_region(c->vram_layout, r->tmr_voff, r->tmr_size, RDNA3_VRAM_REGION_PSP_STAGING);
        r->alloc_mask &= (uint8_t)~PSP_HAS_TMR;
        r->tmr_mc = 0;
        r->tmr_voff = 0;
        r->use_vram = 0;
        return rc;
    }
    return RDNA3_OK;
}


int rdna3_psp_load_ip_fw(rdna3_core_t* c, rdna3_psp_ring_t* r,
                         uint64_t fw_mc, uint32_t fw_size, uint32_t fw_type)
{
    if (!c || !r) return RDNA3_E_INVAL;
    if (!r->initialized) return RDNA3_E_NOTREADY;
    if (fw_type == 0xFFFFFFFFu) return RDNA3_E_UNSUPP;

    rdna3_psp_gfx_cmd_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.cmd_id = RDNA3_GFX_CMD_ID_LOAD_IP_FW;
    cmd.cmd.load_ip_fw.fw_phy_addr_lo = (uint32_t)fw_mc;
    cmd.cmd.load_ip_fw.fw_phy_addr_hi = (uint32_t)(fw_mc >> 32);
    cmd.cmd.load_ip_fw.fw_size = fw_size;
    cmd.cmd.load_ip_fw.fw_type = fw_type;
    return rdna3_psp_cmd_submit(c, r, &cmd);
}

static int psp_load_segment(rdna3_core_t* c, rdna3_psp_ring_t* r,
                            const uint8_t* src, uint32_t size, uint32_t fw_type)
{
    uint32_t slot = 0; uint64_t gpu = 0;
    int rc = psp_buf_alloc(c, &r->mapper, size, &slot, &gpu);
    if (rc) return rc;
    uint8_t* dst = NULL;
    rc = psp_ring_get_cpu(c, slot, &dst);
    if (!rc) {
        memcpy(dst, src, size);
        __sync_synchronize();
        rc = rdna3_psp_load_ip_fw(c, r, gpu, size, fw_type);
    }
    /* After a timeout the PSP may still read the buffer: keep it allocated. */
    if (rc != RDNA3_E_TIMEDOUT) psp_buf_free(c, &r->mapper, size, slot, gpu);
    return rc;
}

int rdna3_psp_load_dmub(rdna3_core_t* c, rdna3_psp_ring_t* r, const uint8_t* fw, uint32_t fw_len)
{
    if (!c || !r || !fw || fw_len < 40u) return RDNA3_E_INVAL;
    if (!r->initialized || !r->tmr_mc) return RDNA3_E_NOTREADY;

    /* dmcub_firmware_header_v1_0, little-endian. */
    rdna3_fw_dmub_t dfw;
    int rc = rdna3_fw_parse_dmub(fw, fw_len, &dfw);
    if (rc) return rc;
    return psp_load_segment(c, r, fw + dfw.ucode_offset, dfw.inst_const_bytes,
                            RDNA3_GFX_FW_TYPE_DMUB);
}

int rdna3_psp_load_rs64(rdna3_core_t* c, rdna3_psp_ring_t* r, rdna3_fw_kind_t kind,
                        uint32_t slot, uint32_t blob_size)
{
    if (!c || !r) return RDNA3_E_INVAL;
    if (!r->initialized || !r->tmr_mc) return RDNA3_E_NOTREADY;

    uint32_t code_type, stack_type, stacks;
    switch (kind) {
        case RDNA3_FW_PFP: code_type = RDNA3_GFX_FW_TYPE_RS64_PFP; stack_type = RDNA3_GFX_FW_TYPE_RS64_PFP_P0_STACK; stacks = 2; break;
        case RDNA3_FW_ME:  code_type = RDNA3_GFX_FW_TYPE_RS64_ME;  stack_type = RDNA3_GFX_FW_TYPE_RS64_ME_P0_STACK;  stacks = 2; break;
        case RDNA3_FW_MEC: code_type = RDNA3_GFX_FW_TYPE_RS64_MEC; stack_type = RDNA3_GFX_FW_TYPE_RS64_MEC_P0_STACK; stacks = 4; break;
        default: return RDNA3_E_UNSUPP;
    }

    if (slot >= RDNA3_MAX_DMA || !c->dma[slot].used) return RDNA3_E_INVAL;
    if (blob_size == 0 || blob_size > c->dma[slot].size) return RDNA3_E_INVAL;
    uint8_t* blob = NULL;
    int rc = psp_ring_get_cpu(c, slot, &blob);
    if (rc) return rc;

    rdna3_fw_rs64_t fw;
    if ((rc = rdna3_fw_parse_rs64(blob, blob_size, &fw))) return rc;

    rc = psp_load_segment(c, r, blob + fw.ucode_offset, fw.ucode_size, code_type);
    for (uint32_t pipe = 0; !rc && pipe < stacks; pipe++)
        rc = psp_load_segment(c, r, blob + fw.data_offset, fw.data_size, stack_type + pipe);
    return rc;
}

int rdna3_psp_load_imu(rdna3_core_t* c, rdna3_psp_ring_t* r,
                       uint32_t slot, uint32_t blob_size)
{
    if (!c || !r) return RDNA3_E_INVAL;
    if (!r->initialized || !r->tmr_mc) return RDNA3_E_NOTREADY;
    if (slot >= RDNA3_MAX_DMA || !c->dma[slot].used) return RDNA3_E_INVAL;
    if (blob_size == 0 || blob_size > c->dma[slot].size) return RDNA3_E_INVAL;
    uint8_t* blob = NULL;
    int rc = psp_ring_get_cpu(c, slot, &blob);
    if (rc) return rc;

    rdna3_fw_imu_t fw;
    if ((rc = rdna3_fw_parse_imu(blob, blob_size, &fw))) return rc;
    rc = psp_load_segment(c, r, blob + fw.iram_offset, fw.iram_size, RDNA3_GFX_FW_TYPE_IMU_I);
    if (!rc) rc = psp_load_segment(c, r, blob + fw.dram_offset, fw.dram_size, RDNA3_GFX_FW_TYPE_IMU_D);
    return rc;
}

/* ---------------- Full firmware load ---------------- */

#define PSP_MAX_SEGMENTS 48u
typedef struct { const uint8_t* data; uint32_t size, type; } psp_seg_t;
typedef struct { psp_seg_t s[PSP_MAX_SEGMENTS]; uint32_t n; } psp_plan_t;

static uint32_t fw32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int plan_add(psp_plan_t* p, const rdna3_psp_image_t* img, uint32_t off, uint32_t size, uint32_t type)
{
    if (!size || off < 32u || off > img->len || size > img->len - off) return RDNA3_E_DATA;
    if (p->n == PSP_MAX_SEGMENTS) return RDNA3_E_NOSPC;
    p->s[p->n++] = (psp_seg_t){ img->data + off, size, type };
    return RDNA3_OK;
}

/* Common header check; `min` is the fixed header size of the expected version. */
static int plan_header(const rdna3_psp_image_t* img, uint32_t min, uint32_t major)
{
    if (!img->data || img->len < min || fw32(img->data) != img->len) return RDNA3_E_DATA;
    if (major && (fw32(img->data + 8) & 0xFFFFu) != major) return RDNA3_E_UNSUPP;
    return RDNA3_OK;
}

/* SMU and VCN: the whole ucode array is one PSP image. */
static int plan_whole(psp_plan_t* p, const rdna3_psp_image_t* img, uint32_t type)
{
    int rc = plan_header(img, 32u, 0);
    return rc ? rc : plan_add(p, img, fw32(img->data + 24), fw32(img->data + 20), type);
}

static int plan_sdma(psp_plan_t* p, const rdna3_psp_image_t* img)
{
    int rc = plan_header(img, 68u, 2u); /* sdma_firmware_header_v2_0 */
    if (rc) return rc;
    const uint8_t* d = img->data;
    rc = plan_add(p, img, fw32(d + 24), fw32(d + 36), RDNA3_GFX_FW_TYPE_SDMA_TH0);
    return rc ? rc : plan_add(p, img, fw32(d + 48), fw32(d + 52), RDNA3_GFX_FW_TYPE_SDMA_TH1);
}

static int plan_rs64(psp_plan_t* p, const rdna3_psp_image_t* img, uint32_t code,
                     uint32_t stack, uint32_t stacks)
{
    rdna3_fw_rs64_t fw;
    int rc = rdna3_fw_parse_rs64(img->data, img->len, &fw);
    if (!rc) rc = plan_add(p, img, fw.ucode_offset, fw.ucode_size, code);
    for (uint32_t i = 0; !rc && i < stacks; i++)
        rc = plan_add(p, img, fw.data_offset, fw.data_size, stack + i);
    return rc;
}

static int plan_mes(psp_plan_t* p, const rdna3_psp_image_t* img, uint32_t code, uint32_t stack)
{
    int rc = plan_header(img, 72u, 1u); /* mes_firmware_header_v1_0 */
    if (rc) return rc;
    const uint8_t* d = img->data;
    rc = plan_add(p, img, fw32(d + 40), fw32(d + 36), code);
    return rc ? rc : plan_add(p, img, fw32(d + 52), fw32(d + 48), stack);
}

static int plan_rlc(psp_plan_t* p, const rdna3_psp_image_t* img)
{
    rdna3_fw_rlc_t f;
    int rc = rdna3_fw_parse_rlc(img->data, img->len, &f);
    if (rc) return rc;
    const struct { rdna3_fw_segment_t s; uint32_t type; } list[] = {
        { f.global_tap_delays, 27 }, { f.se0_tap_delays, 28 }, { f.se1_tap_delays, 29 },
        { f.se2_tap_delays, 65 }, { f.se3_tap_delays, 66 },
        { f.sr_cntl, RDNA3_GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_CNTL },
        { f.sr_gpm, RDNA3_GFX_FW_TYPE_RLC_RESTORE_LIST_GPM_MEM },
        { f.sr_srm, RDNA3_GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_MEM },
        { f.iram, RDNA3_GFX_FW_TYPE_RLC_IRAM }, { f.dram, RDNA3_GFX_FW_TYPE_RLC_DRAM_BOOT },
        { f.rlcp, RDNA3_GFX_FW_TYPE_RLC_P }, { f.rlcv, RDNA3_GFX_FW_TYPE_RLC_V },
        { f.g, RDNA3_GFX_FW_TYPE_RLC_G }, /* last: completes the GFX set */
    };
    for (uint32_t i = 0; !rc && i < sizeof(list) / sizeof(list[0]); i++)
        if (list[i].s.size) rc = plan_add(p, img, list[i].s.offset, list[i].s.size, list[i].type);
    return rc;
}

static int psp_plan_one(psp_plan_t* p, rdna3_fw_kind_t kind, const rdna3_psp_image_t* img)
{
    memset(p, 0, sizeof(*p));
    switch (kind) {
        case RDNA3_FW_SDMA:   return plan_sdma(p, img);
        case RDNA3_FW_SMU:    return plan_whole(p, img, RDNA3_GFX_FW_TYPE_SMU);
        case RDNA3_FW_VCN:    return plan_whole(p, img, RDNA3_GFX_FW_TYPE_VCN);
        case RDNA3_FW_RLC:    return plan_rlc(p, img);
        case RDNA3_FW_PFP:    return plan_rs64(p, img, RDNA3_GFX_FW_TYPE_RS64_PFP, RDNA3_GFX_FW_TYPE_RS64_PFP_P0_STACK, 2);
        case RDNA3_FW_ME:     return plan_rs64(p, img, RDNA3_GFX_FW_TYPE_RS64_ME, RDNA3_GFX_FW_TYPE_RS64_ME_P0_STACK, 2);
        case RDNA3_FW_MEC:    return plan_rs64(p, img, RDNA3_GFX_FW_TYPE_RS64_MEC, RDNA3_GFX_FW_TYPE_RS64_MEC_P0_STACK, 4);
        case RDNA3_FW_MES:    return plan_mes(p, img, RDNA3_GFX_FW_TYPE_CP_MES, RDNA3_GFX_FW_TYPE_MES_STACK);
        case RDNA3_FW_MES_KIQ:return plan_mes(p, img, RDNA3_GFX_FW_TYPE_CP_MES_KIQ, RDNA3_GFX_FW_TYPE_MES_KIQ_STACK);
        case RDNA3_FW_IMU: {
            rdna3_fw_imu_t imu;
            int rc = rdna3_fw_parse_imu(img->data, img->len, &imu);
            if (!rc) rc = plan_add(p, img, imu.iram_offset, imu.iram_size, RDNA3_GFX_FW_TYPE_IMU_I);
            if (!rc) rc = plan_add(p, img, imu.dram_offset, imu.dram_size, RDNA3_GFX_FW_TYPE_IMU_D);
            return rc;
        }
        default: return RDNA3_E_UNSUPP;
    }
}

int rdna3_psp_load_fw_vram(rdna3_core_t* c, rdna3_psp_ring_t* r,
                           rdna3_fw_kind_t kind, uint32_t slot, uint32_t blob_size,
                           uint64_t vram_offset)
{
    if (!c || !r) return RDNA3_E_INVAL;
    if (kind == RDNA3_FW_SOS) return rdna3_psp_load_vram(c, slot, blob_size, vram_offset);

    if (slot >= RDNA3_MAX_DMA || !c->dma[slot].used) return RDNA3_E_INVAL;
    if (blob_size == 0 || blob_size > c->dma[slot].size) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) return rc;
    uint8_t* basebuf = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!basebuf) return RDNA3_E_NOMEM;

    rdna3_fw_info_t info;
    rc = rdna3_fw_validate(kind, basebuf, blob_size, &info);
    if (rc) return rc;

    if (!r->initialized) {
        rc = rdna3_psp_ring_init(c, r);
        if (rc) return rc;
    }
    rc = rdna3_psp_tmr_init(c, r);
    if (rc) return rc;

    /* RS64/IMU have specialized segment loaders. */
    if (kind == RDNA3_FW_PFP || kind == RDNA3_FW_ME || kind == RDNA3_FW_MEC)
        return rdna3_psp_load_rs64(c, r, kind, slot, blob_size);
    if (kind == RDNA3_FW_IMU)
        return rdna3_psp_load_imu(c, r, slot, blob_size);

    /* SDMA/SMU/VCN/RLC/MES: load via PSP LOAD_IP_FW segments from DMA buffers.
     * VRAM BAR0 staging is not required for these (DMA/GART-visible addresses
     * are used). vram_offset is accepted for API compatibility but not used. */
    (void)vram_offset;
    {
        rdna3_psp_image_t img = { basebuf, blob_size };
        psp_plan_t plan;
        rc = psp_plan_one(&plan, kind, &img);
        if (rc) return rc;
        for (uint32_t i = 0; i < plan.n; i++) {
            rc = psp_load_segment(c, r, plan.s[i].data, plan.s[i].size, plan.s[i].type);
            if (rc) return rc;
        }
        return RDNA3_OK;
    }
}


static int plan_build(psp_plan_t* p, const rdna3_psp_fw_set_t* s)
{
    int rc = RDNA3_OK;
    if (s->smu.data) rc = plan_whole(p, &s->smu, RDNA3_GFX_FW_TYPE_SMU);
    if (!rc) rc = plan_sdma(p, &s->sdma);
    if (!rc) rc = plan_rs64(p, &s->pfp, RDNA3_GFX_FW_TYPE_RS64_PFP, RDNA3_GFX_FW_TYPE_RS64_PFP_P0_STACK, 2);
    if (!rc) rc = plan_rs64(p, &s->me, RDNA3_GFX_FW_TYPE_RS64_ME, RDNA3_GFX_FW_TYPE_RS64_ME_P0_STACK, 2);
    if (!rc) rc = plan_rs64(p, &s->mec, RDNA3_GFX_FW_TYPE_RS64_MEC, RDNA3_GFX_FW_TYPE_RS64_MEC_P0_STACK, 4);
    if (!rc) rc = plan_mes(p, &s->mes, RDNA3_GFX_FW_TYPE_CP_MES, RDNA3_GFX_FW_TYPE_MES_STACK);
    if (!rc) rc = plan_mes(p, &s->mes_kiq, RDNA3_GFX_FW_TYPE_CP_MES_KIQ, RDNA3_GFX_FW_TYPE_MES_KIQ_STACK);
    if (!rc) {
        rdna3_fw_imu_t imu;
        rc = rdna3_fw_parse_imu(s->imu.data, s->imu.len, &imu);
        if (!rc) rc = plan_add(p, &s->imu, imu.iram_offset, imu.iram_size, RDNA3_GFX_FW_TYPE_IMU_I);
        if (!rc) rc = plan_add(p, &s->imu, imu.dram_offset, imu.dram_size, RDNA3_GFX_FW_TYPE_IMU_D);
    }
    if (!rc) rc = plan_rlc(p, &s->rlc);
    if (!rc && s->vcn.data) rc = plan_whole(p, &s->vcn, RDNA3_GFX_FW_TYPE_VCN);
    return rc;
}

/* The TOC is descriptor type 4 of a v2.x SOS container. */
static int plan_toc(const rdna3_psp_image_t* sos, const uint8_t** toc, uint32_t* size)
{
    int rc = plan_header(sos, 36u, 2u);
    if (rc) return rc;
    const uint8_t* d = sos->data;
    const uint32_t minor = fw32(d + 8) >> 16, table = minor == 0 ? 36u : 40u;
    const uint32_t count = fw32(d + 32), base = fw32(d + 24);
    if (minor > 1u) return RDNA3_E_UNSUPP;
    if (table > sos->len || count > (sos->len - table) / 16u || base > sos->len) return RDNA3_E_DATA;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* e = d + table + 16u * i;
        if (fw32(e) != 4u) continue;
        uint32_t off = fw32(e + 8), n = fw32(e + 12);
        if (!n || off > sos->len - base || n > sos->len - base - off) return RDNA3_E_DATA;
        *toc = d + base + off;
        *size = n;
        return RDNA3_OK;
    }
    return RDNA3_E_NOENT;
}

/* LOAD_TOC returns the TMR size the PSP needs for all images. */
static int psp_load_toc(rdna3_core_t* c, rdna3_psp_ring_t* r, const uint8_t* toc, uint32_t size)
{
    uint32_t slot = 0; uint64_t gpu = 0;
    int rc = psp_buf_alloc(c, &r->mapper, size, &slot, &gpu);
    if (rc) return rc;
    uint8_t *dst = NULL, *resp = NULL;
    rc = psp_ring_get_cpu(c, slot, &dst);
    if (!rc) {
        memcpy(dst, toc, size);
        rdna3_psp_gfx_cmd_t cmd;
        memset(&cmd, 0, sizeof(cmd));
        cmd.cmd_id = RDNA3_GFX_CMD_ID_LOAD_TOC;
        /* psp_gfx_cmd_load_toc: addr lo, addr hi, size */
        const uint32_t args[3] = { (uint32_t)gpu, (uint32_t)(gpu >> 32), size };
        memcpy(cmd.cmd._pad, args, sizeof(args));
        rc = rdna3_psp_cmd_submit(c, r, &cmd);
    }
    if (!rc && !(rc = psp_ring_get_cpu(c, r->cmd_slot, &resp))) {
        uint32_t tmr = psp_load32(resp + 880);
        if (!tmr || tmr > (64u << 20)) rc = RDNA3_E_DATA;
        else r->tmr_size = (tmr + 0xFFFFFu) & ~0xFFFFFu;
    }
    if (rc != RDNA3_E_TIMEDOUT) psp_buf_free(c, &r->mapper, size, slot, gpu);
    return rc;
}

/* amdgpu gfx_v11_0_wait_for_rlc_autoload_complete(): CP idle and BOOTLOAD_COMPLETE. */
static int psp_wait_bootload(rdna3_core_t* c, const RDNA3IPEntry* gc)
{
    for (uint32_t i = 0; i < 1000u; i++) {
        uint32_t stat = 0, boot = 0;
        if (rdna3_reg_read(c, psp_reg(gc->base[0], 0x0f40u), &stat) ||
            rdna3_reg_read(c, psp_reg(gc->base[1], 0x4e82u), &boot))
            return RDNA3_E_IO;
        if (stat == 0xffffffffu || boot == 0xffffffffu) return RDNA3_E_NODEV;
        if (stat == 0 && (boot & 0x80000000u)) return RDNA3_OK;
        psp_delay(c, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

static int plan_send(rdna3_core_t* c, rdna3_psp_ring_t* r, const psp_plan_t* p,
                     const RDNA3IPEntry* gc, uint32_t* failed_type)
{
    for (uint32_t i = 0; i < p->n; i++) {
        const psp_seg_t* s = &p->s[i];
        int rc = psp_load_segment(c, r, s->data, s->size, s->type);
        if (!rc && s->type == RDNA3_GFX_FW_TYPE_RLC_G) {
            rdna3_psp_gfx_cmd_t cmd;
            memset(&cmd, 0, sizeof(cmd));
            cmd.cmd_id = RDNA3_GFX_CMD_ID_AUTOLOAD_RLC;
            rc = rdna3_psp_cmd_submit(c, r, &cmd);
        }
        if (rc) {
            if (failed_type) *failed_type = s->type;
            return rc;
        }
    }
    return psp_wait_bootload(c, gc);
}

int rdna3_psp_load_all(rdna3_core_t* c, rdna3_psp_ring_t* r, const rdna3_psp_fw_set_t* set,
                       uint32_t* failed_type)
{
    if (failed_type) *failed_type = 0;
    if (!c || !r || !set) return RDNA3_E_INVAL;
    if (!r->initialized || r->tmr_mc) return RDNA3_E_NOTREADY;

    const RDNA3IPEntry* gc = NULL;
    int rc = rdna3_ip_find(c, RDNA3_HWID_GC, 0, &gc);
    if (rc) return rc;
    if (gc->numBase < 2) return RDNA3_E_DATA;

    psp_plan_t plan;
    memset(&plan, 0, sizeof(plan));
    const uint8_t* toc = NULL;
    uint32_t toc_size = 0;
    if ((rc = plan_build(&plan, set))) return rc;
    if ((rc = plan_toc(&set->sos, &toc, &toc_size))) return rc;
    if ((rc = psp_load_toc(c, r, toc, toc_size))) return rc;
    if ((rc = rdna3_psp_tmr_init(c, r))) return rc;
    return plan_send(c, r, &plan, gc, failed_type);
}

int rdna3_psp_boot_info(const rdna3_psp_fw_set_t* set, rdna3_psp_boot_info_t* out)
{
    if (!set || !out) return RDNA3_E_INVAL;
    memset(out, 0, sizeof(*out));
    int rc = rdna3_fw_parse_rs64(set->pfp.data, set->pfp.len, &out->pfp);
    if (!rc) rc = rdna3_fw_parse_rs64(set->me.data, set->me.len, &out->me);
    if (!rc) rc = rdna3_fw_parse_rs64(set->mec.data, set->mec.len, &out->mec);
    if (!rc) rc = plan_header(&set->mes, 72u, 1u);
    if (!rc) rc = plan_header(&set->mes_kiq, 72u, 1u);
    if (rc) return rc;
    out->mes_start = fw32(set->mes.data + 56) | ((uint64_t)fw32(set->mes.data + 60) << 32);
    out->mes_kiq_start = fw32(set->mes_kiq.data + 56) | ((uint64_t)fw32(set->mes_kiq.data + 60) << 32);
    return RDNA3_OK;
}
