#include "rdna3_mes_internal.h"

int rdna3_mes_init_log_buffer(rdna3_core_t* c, rdna3_mes_t* mes, uint32_t size)
{
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->mapper.map || !mes->mapper.unmap) return RDNA3_E_NOTREADY;
    if (size < 4096u) size = RDNA3_MES_LOG_DEFAULT_SIZE;
    if (size > RDNA3_DMA_MAX_SIZE) return RDNA3_E_INVAL;
    if (mes->log_slot < RDNA3_MAX_DMA) {
        (void)rdna3_dma_unpin(c, mes->log_slot);
        if (mes->log_gpu)
            mes->mapper.unmap(mes->mapper.ctx, mes->log_gpu, (mes->log_size + 4095u) / 4096u);
        rdna3_dma_free(c, mes->log_slot);
    }
    mes->log_slot = 0xFFFFFFFFu;
    mes->log_iova = 0;
    mes->log_gpu = 0;
    mes->log_size = 0;
    mes->log_enabled = 0;
    mes_log_reset_cursors(mes);

    uint32_t slot = 0;
    uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, size, &slot, &iova);
    if (rc) return rc;
    void* opaque = NULL;
    rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) { rdna3_dma_free(c, slot); return rc; }
    uint8_t* cpu = c->hal.dma_cpu ? (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque) : NULL;
    if (!cpu) { rdna3_dma_free(c, slot); return RDNA3_E_UNSUPP; }
    memset(cpu, 0, size);
    if (rdna3_dma_pin(c, slot)) { rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }

    /* Map the log buffer into GART so MES sees a GPU address. */
    uint64_t gart_base = 0;
    uint32_t gart_pages = 0;
    rc = mes_map_image(mes, iova, size, &gart_base, &gart_pages);
    if (rc) {
        (void)rdna3_dma_unpin(c, slot);
        rdna3_dma_free(c, slot);
        return rc;
    }

    mes->log_slot = slot;
    mes->log_iova = iova;
    mes->log_gpu = gart_base; /* GART address for MES firmware */
    mes->log_size = size;
    return RDNA3_OK;
}

int rdna3_mes_read_log(const rdna3_core_t* c, const rdna3_mes_t* mes,
                       void* dst, uint32_t dst_size, uint32_t* out_size)
{
    if (out_size) *out_size = 0;
    if (!c || !mes || (!dst && dst_size)) return RDNA3_E_INVAL;
    if (mes->log_slot >= RDNA3_MAX_DMA || !mes->log_iova || !mes->log_size)
        return RDNA3_E_NOTREADY;
    void* opaque = NULL;
    int rc = rdna3_dma_get((rdna3_core_t*)c, mes->log_slot, &opaque);
    if (rc) return rc;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    uint8_t* cpu = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) return RDNA3_E_UNSUPP;
    uint32_t n = mes->log_size < dst_size ? mes->log_size : dst_size;
    if (dst && n) memcpy(dst, cpu, n);
    if (out_size) *out_size = n;
    return RDNA3_OK;
}

/* MES log buffer layout (defensive, MES v11 compatible):
 *   header (32B): u32 first_free_entry_index, u32 wraparound_count,
 *                 u64 reserved0, u64 reserved1, u64 reserved2
 *   entries (32B each): u32 gpu_id/seq, u32 op, u64 timestamp, u64 context, u64 reserved
 * Firmware may use slightly different field names; we parse conservatively. */
typedef struct {
    uint32_t first_free_entry_index;
    uint32_t wraparound_count;
    uint64_t rsv[3];
} rdna3_mes_log_header_t;

typedef struct {
    uint32_t seqnum;
    uint32_t operation;
    uint64_t timestamp;
    uint64_t context;
    uint32_t result;
    uint32_t reserved;
} rdna3_mes_log_entry_raw_t;

static void mes_log_evt_push(rdna3_mes_t* mes, const rdna3_mes_log_event_t* ev)
{
    if (!mes || !ev) return;
    if (mes->log_evt_count >= RDNA3_MES_LOG_EVENT_CAP) {
        /* Drop oldest event to keep newest; overflow is reported by counters/tests. */
        mes->log_evt_head = (mes->log_evt_head + 1u) % RDNA3_MES_LOG_EVENT_CAP;
        mes->log_evt_count--;
    }
    mes->log_evt[mes->log_evt_tail] = *ev;
    mes->log_evt_tail = (mes->log_evt_tail + 1u) % RDNA3_MES_LOG_EVENT_CAP;
    mes->log_evt_count++;
}

static uint32_t mes_log_evt_pop(rdna3_mes_t* mes, rdna3_mes_log_event_t* out, uint32_t max_events)
{
    uint32_t n = 0;
    if (!mes || !out) return 0;
    while (n < max_events && mes->log_evt_count > 0) {
        out[n++] = mes->log_evt[mes->log_evt_head];
        mes->log_evt_head = (mes->log_evt_head + 1u) % RDNA3_MES_LOG_EVENT_CAP;
        mes->log_evt_count--;
    }
    return n;
}

void mes_log_reset_cursors(rdna3_mes_t* mes)
{
    if (!mes) return;
    mes->log_seqnum = 0;
    mes->log_rptr = 0;
    mes->log_wraparound_seen = 0;
    mes->log_evt_head = 0;
    mes->log_evt_tail = 0;
    mes->log_evt_count = 0;
    memset(mes->log_evt, 0, sizeof(mes->log_evt));
}

int rdna3_mes_log_drain(rdna3_core_t* c, rdna3_mes_t* mes,
                        rdna3_mes_log_event_t* out, uint32_t max_events,
                        uint32_t* out_count)
{
    uint32_t copied = 0;
    if (out_count) *out_count = 0;
    if (!c || !mes) return RDNA3_E_INVAL;
    if (max_events && !out) return RDNA3_E_INVAL;
    if (mes->log_slot >= RDNA3_MAX_DMA || !mes->log_iova || !mes->log_size)
        return RDNA3_E_NOTREADY;
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, mes->log_slot, &opaque);
    if (rc) return rc;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    const uint8_t* cpu = (const uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) return RDNA3_E_UNSUPP;
    if (mes->log_size < sizeof(rdna3_mes_log_header_t) + sizeof(rdna3_mes_log_entry_raw_t))
        return RDNA3_E_DATA;

    const rdna3_mes_log_header_t* hdr = (const rdna3_mes_log_header_t*)cpu;
    uint32_t entry_bytes = sizeof(rdna3_mes_log_entry_raw_t);
    uint32_t avail_bytes = mes->log_size - (uint32_t)sizeof(*hdr);
    uint32_t capacity = avail_bytes / entry_bytes;
    if (!capacity) {
        if (out_count) *out_count = mes_log_evt_pop(mes, out, max_events);
        return RDNA3_OK;
    }

    uint32_t write_idx = hdr->first_free_entry_index;
    /* Some firmware reports byte offset; handle both. */
    if (write_idx >= capacity && (write_idx % entry_bytes) == 0) {
        uint32_t as_entry = (write_idx - (uint32_t)sizeof(*hdr)) / entry_bytes;
        if (as_entry < capacity) write_idx = as_entry;
    }
    if (write_idx > capacity) write_idx %= capacity;

    /* Wraparound detected: do a full-ring scan once to avoid missing events. */
    if (hdr->wraparound_count != mes->log_wraparound_seen) {
        mes->log_wraparound_seen = hdr->wraparound_count;
        mes->log_rptr = write_idx % capacity;
        for (uint32_t i = 0; i < capacity; i++) {
            uint32_t idx = (write_idx + i) % capacity; /* oldest-to-newest heuristic */
            const rdna3_mes_log_entry_raw_t* e =
                (const rdna3_mes_log_entry_raw_t*)(cpu + sizeof(*hdr) + (size_t)idx * entry_bytes);
            int nonzero = e->seqnum || e->operation || e->timestamp || e->context || e->result;
            if (!nonzero) continue;
            rdna3_mes_log_event_t ev = { e->seqnum, e->operation, e->result, e->timestamp, e->context };
            mes_log_evt_push(mes, &ev);
        }
        mes->log_seqnum = hdr->first_free_entry_index;
        copied = mes_log_evt_pop(mes, out, max_events);
        if (out_count) *out_count = copied;
        return RDNA3_OK;
    }

    uint32_t rptr = mes->log_rptr % capacity;
    /* Drain at most one full ring worth to avoid infinite loops on corrupt data. */
    for (uint32_t n = 0; n < capacity; n++) {
        if (rptr == (write_idx % capacity)) break;
        const rdna3_mes_log_entry_raw_t* e =
            (const rdna3_mes_log_entry_raw_t*)(cpu + sizeof(*hdr) + (size_t)rptr * entry_bytes);
        int nonzero = e->seqnum || e->operation || e->timestamp || e->context || e->result;
        if (nonzero) {
            rdna3_mes_log_event_t ev;
            ev.seqnum = e->seqnum;
            ev.operation = e->operation;
            ev.result = e->result;
            ev.timestamp = e->timestamp;
            ev.context = e->context;
            mes_log_evt_push(mes, &ev);
        }
        rptr = (rptr + 1u) % capacity;
        mes->log_rptr = rptr;
    }
    mes->log_seqnum = hdr->first_free_entry_index;

    copied = mes_log_evt_pop(mes, out, max_events);
    if (out_count) *out_count = copied;
    return RDNA3_OK;
}

int rdna3_mes_irq_handle(rdna3_core_t* c, rdna3_mes_t* mes)
{
    /* Async/interrupt-driven hook: best-effort drain to advance software cursor and
     * queue parsed events. Non-blocking; no output buffer required. */
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->log_enabled || mes->log_slot >= RDNA3_MAX_DMA)
        return RDNA3_E_NOTREADY;
    return rdna3_mes_log_drain(c, mes, NULL, 0, NULL);
}

