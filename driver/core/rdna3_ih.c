#include "rdna3_ih.h"
#include "rdna3_discovery.h"

#include <string.h>

static uint32_t rd32(const uint8_t* p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

int rdna3_ih_decode(const uint8_t* data, uint32_t size, RDNA3IHEntry* out)
{
    if (!data || !out) return RDNA3_E_INVAL;
    if (size < RDNA3_IH_ENTRY_SIZE) return RDNA3_E_DATA;

    uint32_t dword[RDNA3_IH_ENTRY_DWORDS];
    for (uint32_t i = 0; i < RDNA3_IH_ENTRY_DWORDS; i++)
        dword[i] = rd32(data + i * 4u);

    memset(out, 0, sizeof(*out));
    out->client_id = (uint8_t)(dword[0] & 0xFFu);
    out->source_id = (uint8_t)((dword[0] >> 8) & 0xFFu);
    out->ring_id = (uint8_t)((dword[0] >> 16) & 0xFFu);
    out->vmid = (uint8_t)((dword[0] >> 24) & 0x0Fu);
    out->vmid_type = (uint8_t)((dword[0] >> 31) & 1u);
    out->timestamp = (uint64_t)dword[1] | ((uint64_t)(dword[2] & 0xFFFFu) << 32);
    out->timestamp_type = (uint8_t)(dword[2] >> 31);
    out->pasid = (uint16_t)(dword[3] & 0xFFFFu);
    out->node_id = (uint8_t)((dword[3] >> 16) & 0xFFu);
    for (uint32_t i = 0; i < 4; i++)
        out->context[i] = dword[4 + i];
    return RDNA3_OK;
}

/* OSSSYS IH registers from osssys_6_0_0_offset.h. */
#define IH_RB_CNTL             0x0080u
#define IH_RB_BASE             0x0081u
#define IH_RB_BASE_HI          0x0082u
#define IH_RB_RPTR             0x0083u
#define IH_RB_WPTR             0x0084u
#define IH_RB_WPTR_ADDR_HI     0x0085u
#define IH_RB_WPTR_ADDR_LO     0x0086u
#define IH_DOORBELL_RPTR       0x0087u

static uint32_t ih_reg(rdna3_ih_ring_t* ih, uint32_t off)
{
    return (ih->osssys_base + off) * 4u;
}

int rdna3_ih_init(rdna3_core_t* c, rdna3_ih_ring_t* ih,
                  uint32_t ring_size, uint32_t doorbell_index)
{
    const RDNA3IPEntry* oss = NULL;
    if (!c || !ih) return RDNA3_E_INVAL;
    memset(ih, 0, sizeof(*ih));
    ih->ring_slot = 0xFFFFFFFFu;
    ih->rptr_slot = 0xFFFFFFFFu;
    ih->wptr_slot = 0xFFFFFFFFu;
    ih->doorbell_index = doorbell_index;

    int rc = rdna3_ip_find(c, RDNA3_HWID_OSSSYS, 0, &oss);
    if (rc) return rc;
    if (!oss->numBase) return RDNA3_E_DATA;
    ih->osssys_base = oss->base[0];
    if (ring_size < RDNA3_IH_ENTRY_SIZE ||
        ring_size > RDNA3_DMA_MAX_SIZE)
        return RDNA3_E_INVAL;

    rc = rdna3_dma_alloc(c, ring_size, &ih->ring_slot, &ih->ring_iova);
    if (rc) return rc;
    rc = rdna3_dma_alloc(c, 8, &ih->rptr_slot, &ih->rptr_iova);
    if (rc) { rdna3_dma_free(c, ih->ring_slot); ih->ring_slot = 0xFFFFFFFFu; return rc; }
    ih->wptr_slot = ih->rptr_slot;
    ih->wptr_iova = ih->rptr_iova;

    /* Contiguous ring: WPTR and RPTR writebacks occupy the final 8 bytes.
     * Linux reserves separate WB slots, but this layout is explicit and testable. */
    if (!c->hal.dma_cpu) {
        rdna3_dma_free(c, ih->rptr_slot);
        rdna3_dma_free(c, ih->ring_slot);
        return RDNA3_E_UNSUPP;
    }

    ih->ring_size = ring_size;
    if (rdna3_reg_write(c, ih_reg(ih, IH_RB_CNTL), 0))
        return RDNA3_E_IO;
    if (rdna3_reg_write(c, ih_reg(ih, IH_RB_BASE),
                        (uint32_t)(ih->ring_iova >> 8)))
        return RDNA3_E_IO;
    if (rdna3_reg_write(c, ih_reg(ih, IH_RB_BASE_HI),
                        (uint32_t)(ih->ring_iova >> 40) & 0xFFu))
        return RDNA3_E_IO;
    if (rdna3_reg_write(c, ih_reg(ih, IH_RB_RPTR), 0) ||
        rdna3_reg_write(c, ih_reg(ih, IH_RB_WPTR), 0))
        return RDNA3_E_IO;
    if (rdna3_reg_write(c, ih_reg(ih, IH_RB_WPTR_ADDR_LO),
                        (uint32_t)ih->wptr_iova) ||
        rdna3_reg_write(c, ih_reg(ih, IH_RB_WPTR_ADDR_HI),
                        (uint32_t)(ih->wptr_iova >> 32) & 0xFFFFu))
        return RDNA3_E_IO;
    if (rdna3_reg_write(c, ih_reg(ih, IH_DOORBELL_RPTR),
                        doorbell_index ? ((doorbell_index << 2) | 1u) : 0))
        return RDNA3_E_IO;

    uint32_t rb_bufsz = 0;
    for (uint32_t n = ring_size / 4u; n > 1; n >>= 1)
        rb_bufsz++;
    uint32_t cntl = (rb_bufsz & 0x3Fu);
    cntl |= (1u << 8);  /* WPTR_OVERFLOW_ENABLE */
    cntl |= (1u << 11); /* WPTR_WRITEBACK_ENABLE */
    cntl |= (1u << 12); /* MC_SNOOP */
    cntl |= (1u << 24); /* RB_ENABLE */
    cntl |= (1u << 31); /* ENABLE_INTR */
    if (rdna3_reg_write(c, ih_reg(ih, IH_RB_CNTL), cntl))
        return RDNA3_E_IO;

    ih->enabled = 1;
    return RDNA3_OK;
}

int rdna3_ih_process(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih || !ih->enabled) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    void* ring_op = NULL, *wb_op = NULL;
    if (rdna3_dma_get(c, ih->ring_slot, &ring_op) ||
        rdna3_dma_get(c, ih->wptr_slot, &wb_op))
        return RDNA3_E_NOENT;
    uint32_t* wptr = c->hal.dma_cpu(c->hal.ctx, wb_op);
    uint8_t* ring = c->hal.dma_cpu(c->hal.ctx, ring_op);
    if (!wptr || !ring) return RDNA3_E_NOMEM;

    uint32_t rptr = 0;
    if (rdna3_reg_read(c, ih_reg(ih, IH_RB_RPTR), &rptr))
        return RDNA3_E_IO;
    uint32_t mask = ih->ring_size - 1u;
    uint32_t wp = wptr[0] & mask;
    uint32_t count = 0;
    while (rptr != wp && count++ < 256u) {
        RDNA3IHEntry entry;
        if (rdna3_ih_decode(ring + (rptr & mask),
                            ih->ring_size - (rptr & mask), &entry) != RDNA3_OK)
            break;
        rptr = (rptr + RDNA3_IH_ENTRY_SIZE) & mask;
    }
    if (rdna3_reg_write(c, ih_reg(ih, IH_RB_RPTR), rptr))
        return RDNA3_E_IO;
    return RDNA3_OK;
}

void rdna3_ih_stop(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih) return;
    if (ih->enabled)
        rdna3_reg_write(c, ih_reg(ih, IH_RB_CNTL), 0);
    if (ih->ring_slot < RDNA3_MAX_DMA)
        rdna3_dma_free(c, ih->ring_slot);
    if (ih->rptr_slot < RDNA3_MAX_DMA)
        rdna3_dma_free(c, ih->rptr_slot);
    ih->ring_slot = 0xFFFFFFFFu;
    ih->rptr_slot = 0xFFFFFFFFu;
    ih->wptr_slot = 0xFFFFFFFFu;
    ih->enabled = 0;
}
