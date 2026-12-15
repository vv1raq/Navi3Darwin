#include "rdna3_mes.h"
#include "rdna3_discovery.h"
#include "rdna3_fw.h"

#include <string.h>

#define MES_API_TYPE_SCHEDULER 1u
#define MES_SCH_API_ADD_QUEUE  0u
#define MES_SCH_API_REMOVE_QUEUE 1u
#define MES_API_FRAME_SIZE_IN_DWORDS 64u

int rdna3_mes_probe(rdna3_core_t* c, rdna3_mes_t* mes)
{
    const RDNA3IPEntry* gc = NULL;
    if (!c || !mes) return RDNA3_E_INVAL;
    memset(mes, 0, sizeof(*mes));
    mes->mes_fw_slot = 0xFFFFFFFFu;
    mes->mes_ring_slot = 0xFFFFFFFFu;

    int rc = rdna3_ip_find(c, RDNA3_HWID_GC, 0, &gc);
    if (rc) return rc;
    if (!gc->numBase) return RDNA3_E_DATA;
    if (gc->major != 11) return RDNA3_E_UNSUPP;
    return RDNA3_OK;
}

int rdna3_mes_load_fw(rdna3_core_t* c, rdna3_mes_t* mes,
                      uint32_t dma_slot, uint32_t blob_size)
{
    if (!c || !mes || dma_slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (!c->dma[dma_slot].used) return RDNA3_E_NOENT;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, dma_slot, &opaque);
    if (rc) return rc;
    uint8_t* data = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!data || blob_size > c->dma[dma_slot].size) return RDNA3_E_INVAL;

    rdna3_fw_info_t fw;
    rc = rdna3_fw_parse_ucode(data, blob_size, &fw);
    if (rc) return rc;

    mes->mes_fw_slot = dma_slot;
    uint64_t iova = c->dma[dma_slot].iova;
    if (fw.ucode_offset > c->dma[dma_slot].size)
        return RDNA3_E_DATA;
    mes->mes_fw_iova = iova + fw.ucode_offset;
    mes->ready = 1;
    return RDNA3_OK;
}

int rdna3_mes_init_ring(rdna3_core_t* c, rdna3_mes_t* mes,
                        uint32_t ring_size)
{
    if (!c || !mes || ring_size == 0 || ring_size > RDNA3_DMA_MAX_SIZE)
        return RDNA3_E_INVAL;
    if (!mes->ready) return RDNA3_E_UNSUPP;
    uint32_t slot = 0;
    uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, ring_size, &slot, &iova);
    if (rc) return rc;
    mes->mes_ring_slot = slot;
    mes->mes_ring_iova = iova;
    mes->mes_ring_size = ring_size;
    return RDNA3_OK;
}

int rdna3_mes_build_add_queue(rdna3_mes_t* mes,
                              const rdna3_mes_queue_t* queue,
                              uint32_t packet[RDNA3_MES_API_FRAME_DWORDS])
{
    if (!mes || !queue || !packet) return RDNA3_E_INVAL;
    if (!mes->ready) return RDNA3_E_UNSUPP;
    if (queue->queue_type > RDNA3_MES_QUEUE_SDMA) return RDNA3_E_INVAL;

    memset(packet, 0, RDNA3_MES_API_FRAME_DWORDS * sizeof(*packet));
    packet[0] = MES_API_TYPE_SCHEDULER;
    packet[1] = MES_SCH_API_ADD_QUEUE;
    packet[2] = MES_API_FRAME_SIZE_IN_DWORDS;
    packet[3] = queue->pipe_id;
    packet[4] = queue->queue_id;
    packet[5] = queue->doorbell_index;
    packet[6] = (uint32_t)queue->mqd_iova;
    packet[7] = (uint32_t)(queue->mqd_iova >> 32);
    packet[8] = (uint32_t)queue->wptr_iova;
    packet[9] = (uint32_t)(queue->wptr_iova >> 32);
    packet[10] = (uint32_t)queue->page_table_iova;
    packet[11] = (uint32_t)(queue->page_table_iova >> 32);
    packet[12] = queue->vmid;
    packet[13] = (uint32_t)queue->queue_type;
    packet[14] = 1u; /* map_legacy_kq */
    return RDNA3_OK;
}

int rdna3_mes_add_queue(rdna3_core_t* c, rdna3_mes_t* mes,
                        const rdna3_mes_queue_t* queue)
{
    if (!c || !mes || !queue) return RDNA3_E_INVAL;
    if (!mes->mes_ring_iova || mes->mes_ring_slot >= RDNA3_MAX_DMA)
        return RDNA3_E_NOENT;
    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    int rc = rdna3_mes_build_add_queue(mes, queue, packet);
    if (rc) return rc;

    /* No MES firmware/ring submission and completion path is wired yet. */
    (void)packet;
    return RDNA3_E_UNSUPP;
}

int rdna3_mes_remove_queue(rdna3_core_t* c, rdna3_mes_t* mes,
                           rdna3_mes_queue_type_t queue_type,
                           uint32_t pipe_id, uint32_t queue_id)
{
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->mes_ring_iova || mes->mes_ring_slot >= RDNA3_MAX_DMA)
        return RDNA3_E_NOENT;
    if (queue_type > RDNA3_MES_QUEUE_SDMA) return RDNA3_E_INVAL;
    (void)pipe_id;
    (void)queue_id;
    return RDNA3_E_UNSUPP;
}

void rdna3_mes_stop(rdna3_core_t* c, rdna3_mes_t* mes)
{
    if (!c || !mes) return;
    if (mes->mes_ring_slot < RDNA3_MAX_DMA)
        rdna3_dma_free(c, mes->mes_ring_slot);
    mes->mes_ring_slot = 0xFFFFFFFFu;
    mes->mes_ring_iova = 0;
    mes->mes_ring_size = 0;
    mes->gfx_mapped = 0;
    mes->compute_mapped = 0;
    mes->sdma_mapped = 0;
}
