#include "rdna3_core.h"
#include "rdna3_ring.h"
#include <string.h>

#define CFG_VENDOR   0x00
#define CFG_DEVICE   0x02
#define CFG_COMMAND  0x04
#define CFG_REVISION 0x08
#define CMD_MEM      0x0002
#define CMD_MASTER   0x0004

/* Navi 31 / 32 / 33: verify these IDs against your card. */
static const uint16_t kDevices[] = { 0x744C, 0x747E, 0x7480, 0x7483 };

int rdna3_is_supported(uint16_t vendor, uint16_t device)
{
    if (vendor != AMD_VENDOR_ID) return 0;
    for (unsigned i = 0; i < sizeof(kDevices) / sizeof(kDevices[0]); i++)
        if (kDevices[i] == device) return 1;
    return 0;
}

static int bar_is_mem(uint8_t type)
{
    /* 0 = memory space. Be permissive for unknown HALs but callers still prefer type==0. */
    return type == 0;
}

static int bar_is_free(const uint8_t used[RDNA3_MAX_BARS], uint8_t i)
{
    return i < RDNA3_MAX_BARS && !used[i];
}

static void bar_mark_used(uint8_t used[RDNA3_MAX_BARS], uint8_t i)
{
    if (i < RDNA3_MAX_BARS) used[i] = 1;
}

int rdna3_core_init(rdna3_core_t* c, const rdna3_hal_t* h)
{
    if (!c || !h || !h->cfg_read16 || !h->cfg_write16 || !h->bar_info ||
        !h->mmio_read32 || !h->mmio_write32 || !h->dma_alloc || !h->dma_free)
        return RDNA3_E_INVAL;
    memset(c, 0, sizeof(*c));
    c->hal = *h;
    c->mmio_bar = 0xFF;
    c->vram_bar = 0xFF;
    c->doorbell_bar = 0xFF;
    return RDNA3_OK;
}

/* Classify MMIO/VRAM/doorbell BAR roles from c->info.bar*.
 * This is defensive: real RDNA3 dGPUs use BAR0=VRAM, BAR2=doorbell(2MB), BAR5=MMIO regs.
 * Non-standard layouts are handled by preferring role-specific constraints over position. */
static int rdna3_core_classify_bars(rdna3_core_t* c)
{
    uint8_t used[RDNA3_MAX_BARS] = {0};
    int vram_i = -1;
    int mmio_i = -1;
    int db_i = -1;

    c->mmio_bar = 0xFF; c->mmio_size = 0;
    c->vram_bar = 0xFF; c->vram_bar_size = 0;
    c->doorbell_bar = 0xFF; c->doorbell_bar_size = 0;

    /* VRAM aperture: largest memory BAR (>= 16 MB). Tie-break: lower BAR index (BAR0). */
    for (uint8_t i = 0; i < RDNA3_MAX_BARS; i++) {
        uint64_t sz = c->info.barSize[i];
        if (!sz || !bar_is_mem(c->info.barType[i])) continue;
        if (sz < (16ull << 20)) continue;
        if (vram_i < 0 || sz > c->info.barSize[vram_i] ||
            (sz == c->info.barSize[vram_i] && c->info.barIndex[i] < c->info.barIndex[vram_i]))
            vram_i = i;
    }
    if (vram_i >= 0) {
        c->vram_bar = c->info.barIndex[vram_i];
        c->vram_bar_size = c->info.barSize[vram_i];
        bar_mark_used(used, (uint8_t)vram_i);
    }

    /* MMIO registers: memory BAR in [128KB, 1MB], not VRAM. Prefer 256KB/512KB sizes and
     * higher BAR index (RDNA3 uses BAR5) to avoid accidentally picking a small doorbell. */
    for (uint8_t i = 0; i < RDNA3_MAX_BARS; i++) {
        uint64_t sz = c->info.barSize[i];
        if (!sz || !bar_is_free(used, i) || !bar_is_mem(c->info.barType[i])) continue;
        if (sz < RDNA3_MMIO_MIN_SIZE || sz > RDNA3_MMIO_MAX_SIZE) continue;
        if (mmio_i < 0) { mmio_i = i; continue; }
        uint64_t best = c->info.barSize[mmio_i];
        int cur_pref = (sz == (256ull << 10) || sz == (512ull << 10)) ? 2 : 1;
        int best_pref = (best == (256ull << 10) || best == (512ull << 10)) ? 2 : 1;
        if (cur_pref > best_pref ||
            (cur_pref == best_pref && c->info.barIndex[i] > c->info.barIndex[mmio_i]))
            mmio_i = i;
    }
    if (mmio_i >= 0) {
        c->mmio_bar = c->info.barIndex[mmio_i];
        c->mmio_size = c->info.barSize[mmio_i];
        c->info.mmioBarIndex = c->mmio_bar;
        bar_mark_used(used, (uint8_t)mmio_i);
    }

    /* Doorbell BAR: memory BAR not used by VRAM/MMIO. Prefer exact 2MB (Navi 3x dGPU),
     * then 512KB/1MB as fallback for non-standard layouts. Never pick the VRAM BAR. */
    for (uint8_t i = 0; i < RDNA3_MAX_BARS; i++) {
        uint64_t sz = c->info.barSize[i];
        if (!sz || !bar_is_free(used, i) || !bar_is_mem(c->info.barType[i])) continue;
        /* doorbells are small BARs; ignore large apertures */
        if (sz > (16ull << 20)) continue;
        int cur_pref = 0;
        if (sz == RDNA3_DOORBELL_BAR_SIZE) cur_pref = 3;      /* 2MB, canonical */
        else if (sz == (512ull << 10)) cur_pref = 2;
        else if (sz == (1ull << 20)) cur_pref = 1;
        else continue;
        if (db_i < 0) { db_i = i; continue; }
        uint64_t best = c->info.barSize[db_i];
        int best_pref = (best == RDNA3_DOORBELL_BAR_SIZE) ? 3 : (best == (512ull << 10) ? 2 : 1);
        if (cur_pref > best_pref ||
            (cur_pref == best_pref && c->info.barIndex[i] < c->info.barIndex[db_i]))
            db_i = i;
    }
    if (db_i >= 0) {
        c->doorbell_bar = c->info.barIndex[db_i];
        c->doorbell_bar_size = c->info.barSize[db_i];
    }

    /* Final sanity checks: roles must not alias. */
    if (c->mmio_bar != 0xFF && c->mmio_bar == c->doorbell_bar) {
        c->doorbell_bar = 0xFF; c->doorbell_bar_size = 0;
    }
    if (c->mmio_bar != 0xFF && c->mmio_bar == c->vram_bar) {
        /* pathological layout: refuse to treat VRAM aperture as MMIO regs */
        c->mmio_bar = 0xFF; c->mmio_size = 0;
    }
    if (c->doorbell_bar != 0xFF && c->doorbell_bar == c->vram_bar) {
        c->doorbell_bar = 0xFF; c->doorbell_bar_size = 0;
    }

    if (c->mmio_bar == 0xFF) return RDNA3_E_NOENT;
    return RDNA3_OK;
}

int rdna3_core_refresh_bars(rdna3_core_t* c)
{
    if (!c || !c->hal.bar_info) return RDNA3_E_INVAL;
    for (uint8_t i = 0; i < RDNA3_MAX_BARS; i++) {
        uint8_t idx = 0, type = 0; uint64_t size = 0;
        if (c->hal.bar_info(c->hal.ctx, i, &idx, &size, &type)) continue;
        c->info.barIndex[i] = idx; c->info.barSize[i] = size; c->info.barType[i] = type;
    }
    return rdna3_core_classify_bars(c);
}

static int probe_pci(rdna3_core_t* c, int enable)
{
    if (!c) return RDNA3_E_INVAL;
    const rdna3_hal_t* h = &c->hal;
    uint16_t vid = 0, did = 0, rev = 0, cmd = 0;

    if (h->cfg_read16(h->ctx, CFG_VENDOR, &vid) || h->cfg_read16(h->ctx, CFG_DEVICE, &did) ||
        h->cfg_read16(h->ctx, CFG_REVISION, &rev))
        return RDNA3_E_IO;
    if (!rdna3_is_supported(vid, did)) return RDNA3_E_NODEV;
    c->info.vendorID = vid; c->info.deviceID = did; c->info.revision = (uint8_t)rev;

    if (enable) {
        if (h->cfg_read16(h->ctx, CFG_COMMAND, &cmd)) return RDNA3_E_IO;
        cmd |= (CMD_MEM | CMD_MASTER);
        if (h->cfg_write16(h->ctx, CFG_COMMAND, cmd)) return RDNA3_E_IO;
    }

    for (uint8_t i = 0; i < RDNA3_MAX_BARS; i++) {
        uint8_t idx = 0, type = 0; uint64_t size = 0;
        if (h->bar_info(h->ctx, i, &idx, &size, &type)) continue;
        c->info.barIndex[i] = idx; c->info.barSize[i] = size; c->info.barType[i] = type;
    }
    return rdna3_core_classify_bars(c);
}

int rdna3_core_probe_passive(rdna3_core_t* c) { return probe_pci(c, 0); }
int rdna3_core_probe(rdna3_core_t* c) { return probe_pci(c, 1); }

void rdna3_core_shutdown(rdna3_core_t* c)
{
    if (!c) return;
    rdna3_ring_destroy_all(c);
    for (uint32_t i = 0; i < RDNA3_MAX_DMA; i++) {
        /* An unacknowledged bootloader command can still read this slot. */
        if (c->sos_pending == i + 1u) continue;
        if (c->dma[i].used) c->dma[i].pins = 0; /* final device teardown boundary */
        (void)rdna3_dma_free(c, i);
    }
}

int rdna3_bar_write64(rdna3_core_t* c, uint8_t bar, uint32_t off, uint64_t v)
{
    if (!c || (off & 7u)) return RDNA3_E_INVAL;
    if (c->hal.mmio_write64)
        return c->hal.mmio_write64(c->hal.ctx, bar, off, v) ? RDNA3_E_IO : RDNA3_OK;
    if (c->hal.mmio_write32(c->hal.ctx, bar, off + 4, (uint32_t)(v >> 32))) return RDNA3_E_IO;
    if (c->hal.mmio_write32(c->hal.ctx, bar, off, (uint32_t)v)) return RDNA3_E_IO;
    return RDNA3_OK;
}

int rdna3_reg_read(rdna3_core_t* c, uint32_t off, uint32_t* v)
{
    if (!v || c->mmio_bar == 0xFF || (off & 3) || (uint64_t)off + 4 > c->mmio_size) return RDNA3_E_INVAL;
    return c->hal.mmio_read32(c->hal.ctx, c->mmio_bar, off, v) ? RDNA3_E_IO : RDNA3_OK;
}

int rdna3_reg_write(rdna3_core_t* c, uint32_t off, uint32_t v)
{
    if (c->mmio_bar == 0xFF || (off & 3) || (uint64_t)off + 4 > c->mmio_size) return RDNA3_E_INVAL;
    return c->hal.mmio_write32(c->hal.ctx, c->mmio_bar, off, v) ? RDNA3_E_IO : RDNA3_OK;
}

int rdna3_dma_alloc(rdna3_core_t* c, uint64_t size, uint32_t* slot, uint64_t* iova)
{
    if (!slot || !iova || size == 0 || size > RDNA3_DMA_MAX_SIZE) return RDNA3_E_INVAL;
    if (size > UINT64_MAX - 0xFFFu) return RDNA3_E_INVAL;
    size = (size + 0xFFFu) & ~0xFFFull;

    uint64_t device_total = 0;
    for (uint32_t i = 0; i < RDNA3_MAX_DMA; i++) {
        if (c->dma[i].used) {
            if (c->dma[i].size > RDNA3_DMA_DEVICE_LIMIT - device_total) return RDNA3_E_NOSPC;
            device_total += c->dma[i].size;
        }
    }
    if (size > RDNA3_DMA_DEVICE_LIMIT - device_total) return RDNA3_E_NOSPC;

    uint32_t s = 0;
    while (s < RDNA3_MAX_DMA && c->dma[s].used) s++;
    if (s == RDNA3_MAX_DMA) return RDNA3_E_NOSPC;

    void* opaque = 0; uint64_t addr = 0;
    int rc = c->hal.dma_alloc(c->hal.ctx, size, &opaque, &addr);
    if (rc) return rc < 0 ? rc : RDNA3_E_NOMEM;

    c->dma[s].opaque = opaque; c->dma[s].iova = addr; c->dma[s].size = size; c->dma[s].used = 1;
    *slot = s; *iova = addr;
    return RDNA3_OK;
}

int rdna3_dma_free(rdna3_core_t* c, uint32_t slot)
{
    if (slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (!c->dma[slot].used) return RDNA3_E_NOENT;
    if (c->dma[slot].pins) return RDNA3_E_REJECT;
    c->hal.dma_free(c->hal.ctx, c->dma[slot].opaque);
    memset(&c->dma[slot], 0, sizeof(c->dma[slot]));
    return RDNA3_OK;
}

int rdna3_dma_pin(rdna3_core_t* c, uint32_t slot)
{
    if (!c || slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (!c->dma[slot].used) return RDNA3_E_NOENT;
    if (c->dma[slot].pins == UINT16_MAX) return RDNA3_E_NOSPC;
    c->dma[slot].pins++;
    return RDNA3_OK;
}

int rdna3_dma_unpin(rdna3_core_t* c, uint32_t slot)
{
    if (!c || slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (!c->dma[slot].used) return RDNA3_E_NOENT;
    if (!c->dma[slot].pins) return RDNA3_E_INVAL;
    c->dma[slot].pins--;
    return RDNA3_OK;
}

int rdna3_dma_get(rdna3_core_t* c, uint32_t slot, void** opaque)
{
    if (slot >= RDNA3_MAX_DMA || !opaque) return RDNA3_E_INVAL;
    if (!c->dma[slot].used) return RDNA3_E_NOENT;
    *opaque = c->dma[slot].opaque;
    return RDNA3_OK;
}
