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

int rdna3_core_init(rdna3_core_t* c, const rdna3_hal_t* h)
{
    if (!c || !h || !h->cfg_read16 || !h->cfg_write16 || !h->bar_info ||
        !h->mmio_read32 || !h->mmio_write32 || !h->dma_alloc || !h->dma_free)
        return RDNA3_E_INVAL;
    memset(c, 0, sizeof(*c));
    c->hal = *h;
    c->mmio_bar = 0xFF;
    return RDNA3_OK;
}

int rdna3_core_probe(rdna3_core_t* c)
{
    const rdna3_hal_t* h = &c->hal;
    uint16_t vid = 0, did = 0, rev = 0, cmd = 0;

    if (h->cfg_read16(h->ctx, CFG_VENDOR, &vid) || h->cfg_read16(h->ctx, CFG_DEVICE, &did) ||
        h->cfg_read16(h->ctx, CFG_REVISION, &rev))
        return RDNA3_E_IO;
    if (!rdna3_is_supported(vid, did)) return RDNA3_E_NODEV;
    c->info.vendorID = vid; c->info.deviceID = did; c->info.revision = (uint8_t)rev;

    if (h->cfg_read16(h->ctx, CFG_COMMAND, &cmd)) return RDNA3_E_IO;
    cmd |= (CMD_MEM | CMD_MASTER);
    if (h->cfg_write16(h->ctx, CFG_COMMAND, cmd)) return RDNA3_E_IO;

    int found = 0;
    for (uint8_t i = 0; i < RDNA3_MAX_BARS; i++) {
        uint8_t idx = 0, type = 0; uint64_t size = 0;
        if (h->bar_info(h->ctx, i, &idx, &size, &type)) continue;
        c->info.barIndex[i] = idx; c->info.barSize[i] = size; c->info.barType[i] = type;
        if (!found && size >= RDNA3_MMIO_MIN_SIZE && size <= RDNA3_MMIO_MAX_SIZE) {
            c->mmio_bar = idx; c->mmio_size = size; found = 1;
        }
    }
    if (!found) return RDNA3_E_NOENT;
    c->info.mmioBarIndex = c->mmio_bar;
    return RDNA3_OK;
}

void rdna3_core_shutdown(rdna3_core_t* c)
{
    if (!c) return;
    rdna3_ring_destroy_all(c);
    for (uint32_t i = 0; i < RDNA3_MAX_DMA; i++) {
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
