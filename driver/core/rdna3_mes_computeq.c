#include "rdna3_mes_internal.h"

static void mes_computeq_zero(rdna3_mes_computeq_t* q)
{
    if (!q) return;
    memset(q, 0, sizeof(*q));
    q->ring_slot = q->mqd_slot = q->wb_slot = 0xFFFFFFFFu;
}

static int mes_computeq_unmap_gart(rdna3_mes_t* mes, uint64_t gpu, uint32_t bytes)
{
    if (!mes || !mes->mapper.unmap || !gpu || !bytes) return RDNA3_OK;
    uint32_t pages = (bytes + 4095u) / 4096u;
    mes->mapper.unmap(mes->mapper.ctx, gpu, pages);
    return RDNA3_OK;
}

static void mes_fill_compute_mqd(uint32_t* mqd, uint64_t mqd_gpu, uint64_t ring_gpu, uint64_t wb_gpu,
                                 uint64_t eop_gpu, uint32_t doorbell_index, uint32_t ring_size_bytes)
{
    /* Same v11 compute MQD layout used by mes_fill_mqd(); ring size is log2(size/8). */
    uint32_t bufsz = 0;
    while ((8u << bufsz) < ring_size_bytes && bufsz < 31u) bufsz++;
    memset(mqd, 0, RDNA3_MES_MQD_SIZE);
    mqd[0] = 0xC0310800u;
    mqd[11] = 1u;
    mqd[23] = mqd[24] = mqd[26] = mqd[27] = 0xFFFFFFFFu;
    mqd[32] = 7u;
    put64(mqd, 128, mqd_gpu);
    mqd[130] = 1u; /* active */
    mqd[132] = 0x0be05501u;
    put64(mqd, 136, ring_gpu >> 8);
    put64(mqd, 139, wb_gpu + RDNA3_MES_COMPUTE_WB_RPTR_OFF);
    put64(mqd, 141, wb_gpu + RDNA3_MES_COMPUTE_WB_WPTR_OFF);
    mqd[143] = (doorbell_index << 2) | (1u << 30); /* DOORBELL_OFFSET, DOORBELL_EN */
    /* RPTR_BLOCK_SIZE/BUF/BLK/priv/kmd queue; keep format compatible with MES/KIQ MQD. */
    mqd[145] = (0xD8300000u) | ((bufsz & 0x3Fu) << 0) | (((bufsz > 2u ? bufsz - 2u : 0u) & 0x3Fu) << 8) | 0x9u;
    mqd[149] = 0x00300000u;
    mqd[162] = 0x00000100u; /* cp_mqd_control (VMID programmed by MES/HQD setup) */
    put64(mqd, 165, eop_gpu >> 8);
    mqd[167] = 8u;
}

int rdna3_mes_computeq_init(rdna3_core_t* c, rdna3_mes_t* mes,
                            const rdna3_gfx_mapper_t* mapper,
                            uint32_t pipe, uint32_t queue, uint32_t vmid, uint64_t owner,
                            uint32_t doorbell_offset, uint32_t ring_dw,
                            rdna3_mes_computeq_t* q)
{
    if (!c || !mes || !mapper || !mapper->map || !mapper->unmap || !q) return RDNA3_E_INVAL;
    if ((doorbell_offset & 3u) != 0) return RDNA3_E_INVAL;
    if (pipe >= RDNA3_MES_MAX_PIPES || queue >= RDNA3_MES_MAX_HW_QUEUES) return RDNA3_E_INVAL;
    if (vmid < RDNA3_VMID_FIRST || vmid >= RDNA3_VMID_FIRST + RDNA3_VMID_COUNT) return RDNA3_E_INVAL;
    if (ring_dw == 0) ring_dw = RDNA3_MES_COMPUTE_RING_DEFAULT_DW;
    if (ring_dw < 256u) ring_dw = 256u;
    /* power-of-two dwords for MQD sizing convenience */
    {
        uint32_t p = 1u;
        while (p < ring_dw && p) p <<= 1u;
        ring_dw = p;
    }
    uint32_t ring_size = ring_dw * 4u;
    if (ring_size > RDNA3_DMA_MAX_SIZE) return RDNA3_E_INVAL;

    mes_computeq_zero(q);
    q->pipe = pipe;
    q->queue = queue;
    q->vmid = vmid;
    q->owner = owner;
    q->doorbell_offset = doorbell_offset;
    q->ring_size = ring_size;

    void *op_ring = NULL, *op_mqd = NULL, *op_wb = NULL;
    int rc = rdna3_dma_alloc(c, ring_size, &q->ring_slot, &q->ring_iova);
    if (rc) goto fail;
    rc = rdna3_dma_alloc(c, RDNA3_MES_MQD_SIZE, &q->mqd_slot, &q->mqd_iova);
    if (rc) goto fail;
    rc = rdna3_dma_alloc(c, RDNA3_MES_COMPUTE_WB_SIZE, &q->wb_slot, &q->wb_iova);
    if (rc) goto fail;
    rc = rdna3_dma_get(c, q->ring_slot, &op_ring);
    if (!rc) rc = rdna3_dma_get(c, q->mqd_slot, &op_mqd);
    if (!rc) rc = rdna3_dma_get(c, q->wb_slot, &op_wb);
    if (rc) goto fail;
    if (!c->hal.dma_cpu) { rc = RDNA3_E_UNSUPP; goto fail; }
    memset(c->hal.dma_cpu(c->hal.ctx, op_ring), 0, ring_size);
    memset(c->hal.dma_cpu(c->hal.ctx, op_mqd), 0, RDNA3_MES_MQD_SIZE);
    memset(c->hal.dma_cpu(c->hal.ctx, op_wb), 0, RDNA3_MES_COMPUTE_WB_SIZE);

    if ((rc = rdna3_dma_pin(c, q->ring_slot))) goto fail;
    if ((rc = rdna3_dma_pin(c, q->mqd_slot))) goto fail;
    if ((rc = rdna3_dma_pin(c, q->wb_slot))) goto fail;

    uint64_t ring_base = 0, mqd_base = 0, wb_base = 0;
    uint32_t ring_pages = (ring_size + 4095u) / 4096u;
    uint32_t mqd_pages = (RDNA3_MES_MQD_SIZE + 4095u) / 4096u;
    uint32_t wb_pages = (RDNA3_MES_COMPUTE_WB_SIZE + 4095u) / 4096u;
    /* Ensure MES has a mapper for later add_queue/unmap helpers. */
    if (!mes->mapper.map) mes->mapper = *mapper;
    rc = mapper->map(mapper->ctx, q->ring_iova & ~0xFFFull, ring_pages, &ring_base);
    if (rc) goto fail;
    q->ring_gpu = ring_base + (q->ring_iova & 0xFFFu);
    rc = mapper->map(mapper->ctx, q->mqd_iova & ~0xFFFull, mqd_pages, &mqd_base);
    if (rc) goto fail_unmap_ring;
    q->mqd_gpu = mqd_base + (q->mqd_iova & 0xFFFu);
    rc = mapper->map(mapper->ctx, q->wb_iova & ~0xFFFull, wb_pages, &wb_base);
    if (rc) goto fail_unmap_mqd;
    q->wb_gpu = wb_base + (q->wb_iova & 0xFFFu);
    q->rptr_gpu = q->wb_gpu + RDNA3_MES_COMPUTE_WB_RPTR_OFF;
    q->wptr_gpu = q->wb_gpu + RDNA3_MES_COMPUTE_WB_WPTR_OFF;

    mes_fill_compute_mqd((uint32_t*)c->hal.dma_cpu(c->hal.ctx, op_mqd),
                         q->mqd_gpu, q->ring_gpu, q->wb_gpu,
                         q->wb_gpu + RDNA3_MES_COMPUTE_EOP_OFF,
                         doorbell_offset >> 2, ring_size);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    q->initialized = 1;
    q->wptr = 0;
    return RDNA3_OK;

fail_unmap_mqd:
    mes_computeq_unmap_gart(mes, q->mqd_gpu, RDNA3_MES_MQD_SIZE);
    q->mqd_gpu = 0;
fail_unmap_ring:
    mes_computeq_unmap_gart(mes, q->ring_gpu, ring_size);
    q->ring_gpu = 0;
fail:
    if (q->wb_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, q->wb_slot); rdna3_dma_free(c, q->wb_slot); }
    if (q->mqd_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, q->mqd_slot); rdna3_dma_free(c, q->mqd_slot); }
    if (q->ring_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, q->ring_slot); rdna3_dma_free(c, q->ring_slot); }
    mes_computeq_zero(q);
    return rc ? rc : RDNA3_E_IO;
}

int rdna3_mes_computeq_unmap(rdna3_core_t* c, rdna3_mes_t* mes, rdna3_mes_computeq_t* q)
{
    if (!c || !mes || !q) return RDNA3_E_INVAL;
    if (!q->mapped) return RDNA3_OK;
    int rc = rdna3_mes_queue_unmap(c, mes, RDNA3_MES_QUEUE_COMPUTE, q->pipe, q->queue, q->owner);
    if (rc) {
        /* Legacy fallback for kernel-owned queues. */
        rc = rdna3_mes_remove_queue(c, mes, RDNA3_MES_QUEUE_COMPUTE, q->pipe, q->queue);
    }
    if (rc) return rc;
    /* Destroy created slot left by unmap (best-effort). */
    (void)rdna3_mes_queue_destroy(c, mes, RDNA3_MES_QUEUE_COMPUTE, q->pipe, q->queue, q->owner);
    q->mapped = 0;
    return RDNA3_OK;
}

int rdna3_mes_computeq_fini(rdna3_core_t* c, rdna3_mes_t* mes, rdna3_mes_computeq_t* q)
{
    if (!c || !q) return RDNA3_E_INVAL;
    if (q->mapped) {
        int rc = rdna3_mes_computeq_unmap(c, mes, q);
        if (rc) return rc;
    }
    if (mes && mes->mapper.unmap) {
        if (q->wb_gpu) mes_computeq_unmap_gart(mes, q->wb_gpu, RDNA3_MES_COMPUTE_WB_SIZE);
        if (q->mqd_gpu) mes_computeq_unmap_gart(mes, q->mqd_gpu, RDNA3_MES_MQD_SIZE);
        if (q->ring_gpu) mes_computeq_unmap_gart(mes, q->ring_gpu, q->ring_size);
    }
    if (q->wb_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, q->wb_slot); rdna3_dma_free(c, q->wb_slot); }
    if (q->mqd_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, q->mqd_slot); rdna3_dma_free(c, q->mqd_slot); }
    if (q->ring_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, q->ring_slot); rdna3_dma_free(c, q->ring_slot); }
    mes_computeq_zero(q);
    return RDNA3_OK;
}

int rdna3_mes_computeq_map(rdna3_core_t* c, rdna3_mes_t* mes,
                           const rdna3_gmc_t* gmc, rdna3_mes_computeq_t* q)
{
    if (!c || !mes || !gmc || !q) return RDNA3_E_INVAL;
    if (!q->initialized) return RDNA3_E_NOTREADY;
    if (q->mapped) return RDNA3_E_REJECT;
    if (!mes->running || !mes->hw_resources_set) return RDNA3_E_NOTREADY;

    rdna3_mes_queue_t mq = {0};
    mq.queue_type = RDNA3_MES_QUEUE_COMPUTE;
    mq.pipe_id = q->pipe;
    mq.queue_id = q->queue;
    mq.doorbell_index = q->doorbell_offset;
    mq.mqd_iova = q->mqd_iova;
    mq.wptr_iova = q->wptr_gpu ? q->wb_iova + RDNA3_MES_COMPUTE_WB_WPTR_OFF : 0;
    mq.page_table_iova = gmc->vm[q->vmid - RDNA3_VMID_FIRST].tables[0].iova;
    mq.vmid = q->vmid;
    mq.pasid = (uint32_t)q->owner;

    /* Create+map with owner when not already reserved. */
    int idx = mes_find_slot_any(mes, RDNA3_MES_QUEUE_COMPUTE, q->pipe, q->queue);
    if (idx < 0) {
        int rc = rdna3_mes_queue_create(mes, RDNA3_MES_QUEUE_COMPUTE, q->pipe, q->queue, q->vmid, q->owner);
        if (rc && rc != RDNA3_E_REJECT) return rc;
        /* if already exists, fall through to map which will validate owner/state */
    }
    int rc = rdna3_mes_queue_map(c, mes, gmc, &mq, q->owner);
    if (rc) return rc;
    q->mapped = 1;
    return RDNA3_OK;
}

static int mes_computeq_ring_cpu(rdna3_core_t* c, rdna3_mes_computeq_t* q, uint32_t** ring_out, uint8_t** wb_out)
{
    void *op_ring = NULL, *op_wb = NULL;
    int rc = rdna3_dma_get(c, q->ring_slot, &op_ring);
    if (!rc) rc = rdna3_dma_get(c, q->wb_slot, &op_wb);
    if (rc) return rc;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    *ring_out = (uint32_t*)c->hal.dma_cpu(c->hal.ctx, op_ring);
    *wb_out = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, op_wb);
    if (!*ring_out || !*wb_out) return RDNA3_E_UNSUPP;
    return RDNA3_OK;
}

int rdna3_mes_computeq_emit(rdna3_core_t* c, rdna3_mes_computeq_t* q,
                            const uint32_t* dw, uint32_t ndw)
{
    if (!c || !q || (!dw && ndw)) return RDNA3_E_INVAL;
    if (!q->initialized) return RDNA3_E_NOTREADY;
    if (ndw == 0) return RDNA3_OK;
    uint32_t *ring = NULL; uint8_t *wb = NULL;
    int rc = mes_computeq_ring_cpu(c, q, &ring, &wb);
    if (rc) return rc;
    uint32_t ring_dw = q->ring_size / 4u;
    if (ndw > ring_dw) return RDNA3_E_INVAL;

    /* Linear space check against reported rptr (best-effort). */
    uint64_t rptr = __atomic_load_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_RPTR_OFF), __ATOMIC_ACQUIRE);
    if ((uint32_t)rptr == q->wptr && q->wptr != 0) {
        /* Ring fully consumed: reset to start to avoid artificial exhaustion. */
        q->wptr = 0;
        __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_WPTR_OFF), 0, __ATOMIC_RELEASE);
        __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_RPTR_OFF), 0, __ATOMIC_RELEASE);
        rptr = 0;
    }
    if (q->wptr < (uint32_t)rptr) rptr = q->wptr;
    uint32_t used = q->wptr - (uint32_t)rptr;
    if (used + ndw > ring_dw) {
        /* If CP never reports rptr but ring is logically idle (fence completed by caller),
         * allow wrap/reset when no outstanding work is tracked by software. */
        if ((uint32_t)rptr == 0 && ndw <= ring_dw) {
            q->wptr = 0;
            __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_WPTR_OFF), 0, __ATOMIC_RELEASE);
        } else {
            return RDNA3_E_NOSPC;
        }
    }

    uint32_t start = q->wptr % ring_dw;
    for (uint32_t i = 0; i < ndw; i++)
        ring[(start + i) % ring_dw] = dw[i];
    q->wptr += ndw;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_WPTR_OFF), (uint64_t)q->wptr, __ATOMIC_RELEASE);

    uint8_t bar = 0;
    rc = rdna3_ring_find_doorbell_bar(c, &bar);
    if (rc) return rc;
        return rdna3_bar_write64(c, bar, q->doorbell_offset, (uint64_t)q->wptr);
}

int rdna3_mes_computeq_emit_adapter(void* ctx, const uint32_t* dw, uint32_t ndw)
{
    rdna3_mes_computeq_emit_ctx_t* e = (rdna3_mes_computeq_emit_ctx_t*)ctx;
    if (!e || !e->core || !e->q) return RDNA3_E_INVAL;
    return rdna3_mes_computeq_emit(e->core, e->q, dw, ndw);
}

int rdna3_mes_computeq_read_fence(rdna3_core_t* c, rdna3_mes_computeq_t* q, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !q) return RDNA3_E_INVAL;
    void* op_wb = NULL;
    int rc = rdna3_dma_get(c, q->wb_slot, &op_wb);
    if (rc) return rc;
    uint8_t* wb = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, op_wb);
    if (!wb) return RDNA3_E_UNSUPP;
    if (fence_out) *fence_out = __atomic_load_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_FENCE_OFF), __ATOMIC_ACQUIRE);
    return RDNA3_OK;
}

int rdna3_mes_computeq_wait_fence(rdna3_core_t* c, rdna3_mes_computeq_t* q,
                                  uint64_t value, uint32_t timeout_ms)
{
    if (!c || !q) return RDNA3_E_INVAL;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;
    for (uint32_t i = 0; i <= timeout_ms; i++) {
        uint64_t v = 0;
        int rc = rdna3_mes_computeq_read_fence(c, q, &v);
        if (rc) return rc;
        if (v >= value && value != 0) {
            /* Software retirement hint: mark consumed when fence completed. */
            void* op_wb = NULL;
            if (rdna3_dma_get(c, q->wb_slot, &op_wb) == RDNA3_OK && c->hal.dma_cpu) {
                uint8_t* wb = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, op_wb);
                if (wb) {
                    __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_RPTR_OFF),
                                     (uint64_t)q->wptr, __ATOMIC_RELEASE);
                }
            }
            return RDNA3_OK;
        }
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

int rdna3_mes_computeq_submit_ib(rdna3_core_t* c, rdna3_mes_computeq_t* q,
                                 uint64_t ib_gpu, uint32_t ib_dw,
                                 uint32_t timeout_ms, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !q) return RDNA3_E_INVAL;
    if (!q->initialized || !q->mapped) return RDNA3_E_NOTREADY;
    if ((ib_gpu & 3u) != 0 || ib_dw == 0) return RDNA3_E_INVAL;

    uint32_t *ring = NULL; uint8_t *wb = NULL;
    int rc = mes_computeq_ring_cpu(c, q, &ring, &wb);
    if (rc) return rc;

    volatile uint64_t* fence = (volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_FENCE_OFF);
    uint64_t seq = *fence + 1u;
    if (seq == 0) seq = 1;
    *fence = 0;
    __atomic_thread_fence(__ATOMIC_RELEASE);

    uint32_t pm4[32];
    uint32_t n = 0;
    pm4[n++] = 0xC0001000u; /* NOP packet (PM4 NOP, count-2 encoding minimal) */
    pm4[n++] = 0;
    /* INDIRECT_BUFFER: PM4 header (3<<30) | (opcode 0x3F << 8) | (count-2=2<<16) => 0xC0023F00 */
    pm4[n++] = 0xC0023F00u;
    pm4[n++] = (uint32_t)ib_gpu;
    pm4[n++] = (uint32_t)(ib_gpu >> 32);
    pm4[n++] = (ib_dw & 0xFFFFFu) | ((q->vmid & 0xFu) << 24);
    /* RELEASE_MEM fence: opcode 0x49, count 6 => header 0xC0064900 */
    pm4[n++] = 0xC0064900u;
    pm4[n++] = (0u << 0) | (3u << 2) | (5u << 9); /* event_index + mem_event_type + int/data sel (simple) */
    pm4[n++] = 0; /* sel/dst bits */
    pm4[n++] = (uint32_t)(q->wb_gpu + RDNA3_MES_COMPUTE_WB_FENCE_OFF);
    pm4[n++] = (uint32_t)((q->wb_gpu + RDNA3_MES_COMPUTE_WB_FENCE_OFF) >> 32);
    pm4[n++] = (uint32_t)seq;
    pm4[n++] = (uint32_t)(seq >> 32);
    pm4[n++] = 0; /* int_id */
    while ((n & 7u) != 0) { pm4[n++] = 0x80000000u; /* NOP */ }

    rc = rdna3_mes_computeq_emit(c, q, pm4, n);
    if (rc) return rc;
    rc = rdna3_mes_computeq_wait_fence(c, q, seq, timeout_ms);
    if (rc) return rc;
    if (fence_out) *fence_out = seq;
    return RDNA3_OK;
}

