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

    rc = psp_wait_bootloader(c, base);
    if (rc == RDNA3_E_TIMEDOUT) {
        /* One retry: bootloader can be slow after cold boot / IFWI init. */
        psp_delay(c, 100);
        rc = psp_wait_bootloader(c, base);
    }
    if (rc) {
        psp_capture(c, base, 0, 0);
        return rc;
    }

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
    if (v81 == 0xFFFFFFFFu) { psp_capture(c, base, fw_mc_addr, fw_size); return RDNA3_E_NODEV; }

    if ((rc = psp_wait_sos_change(c, base, v81))) {
        /* One recovery attempt: re-read status; if SOS came up late, treat as success. */
        uint32_t cur = 0;
        if (!rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_81), &cur) && cur && cur != 0xFFFFFFFFu) {
            psp_capture(c, base, fw_mc_addr, fw_size);
            return RDNA3_OK;
        }
        psp_capture(c, base, fw_mc_addr, fw_size);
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

int rdna3_psp_select_vram_offset(const rdna3_core_t* c, uint32_t size,
                                 uint64_t* out_offset)
{
    if (!c || !out_offset) return RDNA3_E_INVAL;
    if (size == 0 || size > RDNA3_FW_MAX_SIZE) return RDNA3_E_INVAL;
    if (!c->vram_aperture_valid || !c->vram_visible) return RDNA3_E_NOENT;

    uint64_t span = ((uint64_t)size + 3u) & ~3ull;
    uint64_t off = RDNA3_VRAM_RESERVED_PREFIX;
    /* Try a handful of 1MB-aligned slots above the reserved prefix. */
    for (uint32_t tries = 0; tries < 64; tries++, off += RDNA3_PSP_FW_ALIGN) {
        if (off + span > c->vram_visible) return RDNA3_E_NOSPC;
        if (off + span > 0x100000000ull) return RDNA3_E_NOSPC;
        uint64_t mc = c->vram_fb_start + off;
        if (mc < c->vram_fb_start) return RDNA3_E_NOSPC;
        if (mc & (RDNA3_PSP_FW_ALIGN - 1u)) continue;

        int conflict = 0;
        if (c->vram_layout) {
            rdna3_vram_region_t reg;
            int rc = rdna3_vram_layout_check_visible(c->vram_layout, off, span, &reg);
            if (rc == RDNA3_OK) { *out_offset = off; return RDNA3_OK; }
            /* Overlap -> try next slot; other errors are fatal. */
            if (rc != RDNA3_E_NOSPC) return rc;
            conflict = 1;
            (void)reg;
        } else {
            for (uint32_t i = 0; i < c->vram_reserved_count && i < 4u; i++) {
                uint64_t rstart = c->vram_reserved[i].offset;
                uint64_t rsize = c->vram_reserved[i].size;
                if (!rsize || rstart > UINT64_MAX - rsize) continue;
                if (off < rstart + rsize && rstart < off + span) { conflict = 1; break; }
            }
        }
        if (!conflict) { *out_offset = off; return RDNA3_OK; }
    }
    return RDNA3_E_NOSPC;
}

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
        if (vram_offset && c->vram_aperture_valid)
            return rdna3_psp_load_vram(c, slot, blob_size, vram_offset);
        return rdna3_psp_load_slot(c, slot, blob_size);
    }

    /* Non-SOS packages: validated here. Actual loading is performed by the
     * owning engine (GFX RS64/RLC, MES, SDMA ucode) or by PSP ring commands
     * (SMU/VCN/ASD/TMR context) which are not implemented in this bring-up driver. */
    return RDNA3_E_UNSUPP;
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



/* ---------------- PSP GFX ring / TMR (v13, non-SRIOV) ---------------- */

#define PSP_RING_FRAME_SIZE 64u

static uint32_t psp_ring_read_wptr(rdna3_core_t* c, uint32_t base)
{
    uint32_t v = 0;
    (void)rdna3_reg_read(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_67), &v);
    return v;
}

static void psp_ring_write_wptr(rdna3_core_t* c, uint32_t base, uint32_t value)
{
    (void)rdna3_reg_write(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_67), value);
}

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

int rdna3_psp_ring_init(rdna3_core_t* c, rdna3_psp_ring_t* r)
{
    uint32_t base = 0;
    int rc;
    if (!c || !r) return RDNA3_E_INVAL;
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
    psp_delay(c, 20);
    rc = psp_ring_wait_flag(c, base, RDNA3_MP0_SMN_C2PMSG_64, RDNA3_PSP_GFX_RESP_MASK, RDNA3_PSP_GFX_FLAG_RESP, RDNA3_PSP_POLL_MS);
    if (rc) goto fail;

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
    if (r->initialized && !psp_resolve(c, &base)) {
        (void)rdna3_reg_write(c, psp_reg(base, RDNA3_MP0_SMN_C2PMSG_64), RDNA3_GFX_CTRL_CMD_ID_DESTROY_RINGS);
        psp_delay(c, 20);
        (void)psp_ring_wait_flag(c, base, RDNA3_MP0_SMN_C2PMSG_64, RDNA3_PSP_GFX_RESP_MASK, RDNA3_PSP_GFX_FLAG_RESP, RDNA3_PSP_POLL_MS);
    }
    if (r->alloc_mask & PSP_HAS_TMR)   psp_buf_free(c, &r->mapper, RDNA3_PSP_TMR_SIZE, r->tmr_slot, r->tmr_mc);
    if (r->alloc_mask & PSP_HAS_RING)  psp_buf_free(c, &r->mapper, RDNA3_PSP_RING_SIZE, r->ring_slot, r->ring_mc);
    if (r->alloc_mask & PSP_HAS_CMD)   psp_buf_free(c, &r->mapper, RDNA3_PSP_CMD_BUF_SIZE, r->cmd_slot, r->cmd_mc);
    if (r->alloc_mask & PSP_HAS_FENCE) psp_buf_free(c, &r->mapper, RDNA3_PSP_FENCE_BUF_SIZE, r->fence_slot, r->fence_mc);
    r->alloc_mask = 0;
    r->tmr_mc = 0;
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

    memset(cmdbuf, 0, RDNA3_PSP_CMD_BUF_SIZE);
    memcpy(cmdbuf, cmd, sizeof(*cmd));
    /* fence value */
    r->fence_value++;
    if (r->fence_value == 0) r->fence_value = 1;
    psp_store32(fence, 0);

    /* C2PMSG_67 counts dwords, not bytes. */
    uint32_t wptr = psp_ring_read_wptr(c, base) % (r->ring_size / 4u);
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
    psp_ring_write_wptr(c, base, new_wptr);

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
    return RDNA3_E_TIMEDOUT;
}

int rdna3_psp_tmr_init(rdna3_core_t* c, rdna3_psp_ring_t* r)
{
    if (!c || !r) return RDNA3_E_INVAL;
    if (!r->initialized) return RDNA3_E_NOTREADY;
    if (r->tmr_mc) return RDNA3_OK;

    int rc;
    uint64_t tmr_pa = 0;
    /* Prefer VRAM for TMR (PSP reads via MC/FB aperture before full GMC setup). */
    if (c->vram_aperture_valid && c->vram_visible && c->hal.mmio_write32) {
        uint64_t voff = 0;
        rc = rdna3_psp_select_vram_offset(c, RDNA3_PSP_TMR_SIZE, &voff);
        if (rc) return rc;
        uint64_t mc = c->vram_fb_start + voff;
        if (mc < c->vram_fb_start || (mc & (RDNA3_PSP_TMR_ALIGN - 1u)))
            return RDNA3_E_INVAL;
        if (c->vram_layout) {
            rc = rdna3_vram_layout_add(c->vram_layout, voff, RDNA3_PSP_TMR_SIZE,
                                       RDNA3_VRAM_REGION_PSP_STAGING, 0);
            if (rc) return rc;
        }
        /* Zero TMR region in VRAM. */
        for (uint32_t off = 0; off < RDNA3_PSP_TMR_SIZE; off += 4) {
            rc = c->hal.mmio_write32(c->hal.ctx, c->info.barIndex[0], (uint32_t)(voff + off), 0);
            if (rc) return RDNA3_E_IO;
        }
        r->tmr_mc = mc;
        r->tmr_voff = voff;
        tmr_pa = voff;
    } else {
        uint32_t slot = 0; uint64_t gpu = 0;
        rc = psp_buf_alloc(c, &r->mapper, RDNA3_PSP_TMR_SIZE, &slot, &gpu);
        if (rc) return rc;
        /* TMR must be 1MB aligned (PSP requirement). */
        void* opaque = NULL;
        uint8_t* p = NULL;
        if ((gpu & (RDNA3_PSP_TMR_ALIGN - 1u)) || rdna3_dma_get(c, slot, &opaque) ||
            psp_ring_get_cpu(c, slot, &p)) {
            psp_buf_free(c, &r->mapper, RDNA3_PSP_TMR_SIZE, slot, gpu);
            return RDNA3_E_NOSPC;
        }
        memset(p, 0, RDNA3_PSP_TMR_SIZE);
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
    cmd.cmd.setup_tmr.buf_size = RDNA3_PSP_TMR_SIZE;
    cmd.cmd.setup_tmr.tmr_flags = 2u; /* virt_phy_addr: both addresses are passed */
    cmd.cmd.setup_tmr.system_phy_addr_lo = (uint32_t)tmr_pa;
    cmd.cmd.setup_tmr.system_phy_addr_hi = (uint32_t)(tmr_pa >> 32);

    rc = rdna3_psp_cmd_submit(c, r, &cmd);
    if (rc) {
        if (r->alloc_mask & PSP_HAS_TMR)
            psp_buf_free(c, &r->mapper, RDNA3_PSP_TMR_SIZE, r->tmr_slot, r->tmr_mc);
        r->alloc_mask &= (uint8_t)~PSP_HAS_TMR;
        r->tmr_mc = 0;
        r->tmr_voff = 0;
        return rc;
    }
    return RDNA3_OK;
}

static uint32_t psp_fw_type_for(rdna3_fw_kind_t kind, uint32_t instance)
{
    (void)instance;
    switch (kind) {
        case RDNA3_FW_SDMA: return RDNA3_GFX_FW_TYPE_SDMA0; /* instance handled by caller */
        case RDNA3_FW_SMU:  return RDNA3_GFX_FW_TYPE_SMU;
        case RDNA3_FW_VCN:  return RDNA3_GFX_FW_TYPE_VCN;
        case RDNA3_FW_RLC:  return RDNA3_GFX_FW_TYPE_RLC_G;
        case RDNA3_FW_PFP:  return RDNA3_GFX_FW_TYPE_CP_PFP;
        case RDNA3_FW_ME:   return RDNA3_GFX_FW_TYPE_CP_ME;
        case RDNA3_FW_MEC:  return RDNA3_GFX_FW_TYPE_CP_MEC;
        default: return 0xFFFFFFFFu;
    }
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
    uint32_t h[10];
    memcpy(h, fw, sizeof(h));
    const uint32_t size = h[0], major = h[2] & 0xFFFFu, off = h[6], inst = h[8];
    if (size != fw_len || major != 1u || off < 40u || off > fw_len ||
        inst > fw_len - off || inst <= 0x200u) /* PSP header + footer */
        return RDNA3_E_DATA;
    return psp_load_segment(c, r, fw + off, inst, RDNA3_GFX_FW_TYPE_DMUB);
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

int rdna3_psp_load_fw_vram(rdna3_core_t* c, rdna3_psp_ring_t* r,
                           rdna3_fw_kind_t kind, uint32_t slot, uint32_t blob_size,
                           uint64_t vram_offset)
{
    if (!c || !r) return RDNA3_E_INVAL;
    if (kind == RDNA3_FW_SOS) return rdna3_psp_load_vram(c, slot, blob_size, vram_offset);

    if (!r->initialized) {
        int rc = rdna3_psp_ring_init(c, r);
        if (rc) return rc;
    }
    int rc = rdna3_psp_tmr_init(c, r);
    if (rc) return rc;

    /* Stage firmware to VRAM (1MB aligned) and issue LOAD_IP_FW. */
    if (slot >= RDNA3_MAX_DMA || !c->dma[slot].used) return RDNA3_E_INVAL;
    if (blob_size == 0 || blob_size > c->dma[slot].size) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu || !c->hal.mmio_write32) return RDNA3_E_UNSUPP;
    if (!c->vram_aperture_valid || !c->vram_visible) return RDNA3_E_NOENT;

    void* opaque = NULL;
    rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) return rc;
    uint8_t* basebuf = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!basebuf) return RDNA3_E_NOMEM;

    rdna3_fw_info_t info;
    rc = rdna3_fw_validate(kind, basebuf, blob_size, &info);
    if (rc) return rc;

    /* Copy whole blob to VRAM (aligned). */
    uint64_t span = ((uint64_t)blob_size + 3u) & ~3ull;
    if (vram_offset == 0) {
        rc = rdna3_psp_select_vram_offset(c, (uint32_t)span, &vram_offset);
        if (rc) return rc;
    }
    if (vram_offset < RDNA3_VRAM_RESERVED_PREFIX) return RDNA3_E_INVAL;
    if (vram_offset + span > c->vram_visible) return RDNA3_E_NOSPC;
    uint64_t mc = c->vram_fb_start + vram_offset;
    if (mc & (RDNA3_PSP_FW_ALIGN - 1u)) return RDNA3_E_INVAL;

    for (uint32_t i = 0; i < blob_size; i += 4) {
        uint32_t w = (uint32_t)basebuf[i] | ((uint32_t)basebuf[i+1] << 8) |
                     ((uint32_t)basebuf[i+2] << 16) | ((uint32_t)basebuf[i+3] << 24);
        rc = c->hal.mmio_write32(c->hal.ctx, c->info.barIndex[0], (uint32_t)(vram_offset + i), w);
        if (rc) return RDNA3_E_IO;
    }

    uint32_t fw_type = psp_fw_type_for(kind, 0);
    if (fw_type == 0xFFFFFFFFu) return RDNA3_E_UNSUPP;
    return rdna3_psp_load_ip_fw(c, r, mc, blob_size, fw_type);
}
