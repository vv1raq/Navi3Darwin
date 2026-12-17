#include "rdna3_psp.h"
#include "rdna3_discovery.h"
#include "rdna3_fw.h"
#include "rdna3_vram.h"
#include <string.h>

#define MP0_MAJOR 13u
#define RDNA3_VRAM_RESERVED_PREFIX (1ull << 20) /* VBIOS/FB handoff guard region */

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
static void psp_capture(rdna3_core_t* c, uint32_t base, uint64_t fw_addr, uint32_t fw_size)
{
    RDNA3PSPInfo info;
    uint32_t v = 0;

    memset(&info, 0, sizeof(info));
    info.mp0Base = base;
    info.fwMcAddr = fw_addr;
    info.fwSize = fw_size;
    info.flags = kRDNA3PSPFlagValid;

    if (!rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_81), &v)) {
        info.status = v;
        if (v) {
            info.flags |= kRDNA3PSPFlagSosAlive;
            if (rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_58), &v))
                info.sosVersion = 0;
            else
                info.sosVersion = v;
        }
    }
    (void)rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_35), &info.bootloader);
    if (fw_addr) info.flags |= kRDNA3PSPFlagFwLoaded;

    c->psp_info = info;
    c->psp_valid = 1;
}

int rdna3_psp_probe(rdna3_core_t* c)
{
    uint32_t base = 0;
    int rc;

    if (!c) return RDNA3_E_INVAL;
    c->psp_valid = 0;
    memset(&c->psp_info, 0, sizeof(c->psp_info));
    if ((rc = psp_resolve(c, &base))) return rc;

    psp_capture(c, base, 0, 0);
    return RDNA3_OK;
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
        if (v != old) return RDNA3_OK;
        psp_delay(c, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

int rdna3_psp_load_sos(rdna3_core_t* c, uint64_t fw_mc_addr, uint32_t fw_size)
{
    uint32_t base = 0, v81 = 0;
    int rc;

    if (!c) return RDNA3_E_INVAL;
    if (fw_size == 0 || fw_size > RDNA3_FW_MAX_SIZE) return RDNA3_E_INVAL;
    if (fw_mc_addr == 0 || (fw_mc_addr & (RDNA3_PSP_FW_ALIGN - 1u))) return RDNA3_E_INVAL;
    if ((fw_mc_addr >> 20) > 0xFFFFFFFFull) return RDNA3_E_INVAL;

    if ((rc = psp_resolve(c, &base))) return rc;

    /* Secure OS already booted (by the VBIOS or an earlier load). */
    if ((rc = rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_81), &v81))) return rc;
    if (v81 == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    if (v81) {
        psp_capture(c, base, 0, 0);
        return RDNA3_OK;
    }

    if ((rc = psp_wait_bootloader(c, base))) return rc;

    /* The PSP reconstructs the address as C2PMSG_36 << 20, so it is 1 MB
     * aligned and only the high part is programmed. */
    if ((rc = rdna3_reg_write(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_36),
                              (uint32_t)(fw_mc_addr >> 20)))) return rc;
    if ((rc = rdna3_reg_write(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_35),
                              RDNA3_PSP_BL__LOAD_SOSDRV))) return rc;

    /* Hardware handshake needs a delay before the sign-of-life register is
     * polled (mdelay(20) in psp_v13_0.c). */
    psp_delay(c, RDNA3_PSP_BOOT_DELAY_MS);

    /* Take the reference value after the command, then wait for a change --
     * exactly what psp_wait_for(..., RREG32(C2PMSG_81), 0, CHANGED) does. */
    if ((rc = rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_81), &v81))) return rc;
    if (v81 == 0xFFFFFFFFu) return RDNA3_E_NODEV;

    if ((rc = psp_wait_sos_change(c, base, v81))) {
        psp_capture(c, base, 0, 0);
        return rc;
    }

    psp_capture(c, base, fw_mc_addr, fw_size);
    return RDNA3_OK;
}

int rdna3_psp_load_slot(rdna3_core_t* c, uint32_t slot, uint32_t blob_size)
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

    rdna3_fw_info_t fw;
    if ((rc = rdna3_fw_parse_sos(base, blob_size, &fw))) return rc;

    uint64_t iova = c->dma[slot].iova;
    uint64_t aligned = (iova + RDNA3_PSP_FW_ALIGN - 1u) & ~(uint64_t)(RDNA3_PSP_FW_ALIGN - 1u);
    uint64_t off = aligned - iova;
    if (off + RDNA3_FW_MAX_SIZE > c->dma[slot].size) return RDNA3_E_NOSPC;

    /* The PSP wants the SOS payload at the start of the 1 MB window, not the
     * whole .bin file (amdgpu psp_copy_fw() copies only sos.start_addr/size). */
    memmove(base + off, base + fw.sos_offset, fw.sos_size);
    memset(base + off + fw.sos_size, 0, RDNA3_FW_MAX_SIZE - fw.sos_size);

    return rdna3_psp_load_sos(c, aligned, fw.sos_size);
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
    if (vram_offset < RDNA3_VRAM_RESERVED_PREFIX) return RDNA3_E_INVAL;

    /* Single source of truth: consult the VRAM reservation layout when present. */
    if (c->vram_layout) {
        rdna3_vram_region_t conflict;
        rc = rdna3_vram_layout_check_visible(c->vram_layout, vram_offset, span, &conflict);
        if (rc) return rc; /* clear conflict/bounds error; do not write VRAM */
    } else {
        /* Fallback for callers without GMC layout (legacy/manual mode). */
        for (uint32_t i = 0; i < c->vram_reserved_count && i < 4u; i++) {
            uint64_t rstart = c->vram_reserved[i].offset;
            uint64_t rsize = c->vram_reserved[i].size;
            if (!rsize || rstart > UINT64_MAX - rsize) continue;
            if (vram_offset < rstart + rsize && rstart < vram_offset + span)
                return RDNA3_E_NOSPC;
        }
        if (vram_offset >= c->vram_visible) return RDNA3_E_NOSPC;
        if (span > c->vram_visible - vram_offset) return RDNA3_E_NOSPC;
    }
    if (vram_offset + span > 0x100000000ull) return RDNA3_E_NOSPC;

    uint64_t mc = c->vram_fb_start + vram_offset;
    if (mc < c->vram_fb_start) return RDNA3_E_INVAL;      /* overflow */
    if (mc & (RDNA3_PSP_FW_ALIGN - 1u)) return RDNA3_E_INVAL;

    /* Record PSP staging in the layout so subsequent checks see it as reserved. */
    if (c->vram_layout) {
        rc = rdna3_vram_layout_add(c->vram_layout, vram_offset, span,
                                   RDNA3_VRAM_REGION_PSP_STAGING, 0);
        if (rc) return rc;
    }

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


