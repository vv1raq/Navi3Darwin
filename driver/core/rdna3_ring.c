/* Rings (GFX, SDMA, IH) and the doorbell BAR (BAR2).
 * See rdna3_ring.h for the protocol. Plain C, no DriverKit dependencies. */
#include "rdna3_ring.h"
#include "rdna3_coherency.h"
#include <string.h>

static int ring_hw_ok(uint16_t hw_id)
{
    /* GFX is the only engine that may be submitted directly. RDNA 3 compute
     * and SDMA queues are owned and mapped by MES. */
    return hw_id == RDNA3_RING_HW_GC;
}

int rdna3_ring_find_ip(const rdna3_core_t* c)
{
    if (!c || !c->ip_valid) return -1;
    uint32_t n = c->ip_info.numIPs;
    if (n > RDNA3_MAX_IP) n = RDNA3_MAX_IP;
    for (uint32_t i = 0; i < n; i++)
        if (ring_hw_ok(c->ip[i].hwID)) return (int)i;
    return -1;
}

/* The doorbell BAR is usually BAR2 (2 MB) on Navi 3x dGPUs. Prefer the classified BAR
 * role from probe (handles non-standard layouts), then fall back to a size heuristic.
 * Never return the MMIO register BAR or VRAM aperture as a doorbell BAR. */
int rdna3_ring_find_doorbell_bar(const rdna3_core_t* c, uint8_t* bar_index)
{
    if (!c || !bar_index) return RDNA3_E_INVAL;

    if (c->doorbell_bar != 0xFF) {
        /* Validate the classified doorbell BAR is still plausible. */
        if (c->doorbell_bar == c->mmio_bar || c->doorbell_bar == c->vram_bar)
            return RDNA3_E_UNSUPP;
        if (c->doorbell_bar_size == 0) return RDNA3_E_UNSUPP;
        *bar_index = c->doorbell_bar;
        return RDNA3_OK;
    }

    /* Fallback heuristic (e.g. before classify, or unusual HAL): prefer canonical 2MB. */
    for (uint8_t i = 0; i < RDNA3_MAX_BARS; i++) {
        uint64_t sz = c->info.barSize[i];
        uint8_t idx = c->info.barIndex[i];
        if (sz != RDNA3_DOORBELL_BAR_SIZE) continue;
        if (idx == c->mmio_bar || idx == c->vram_bar) continue;
        *bar_index = idx;
        return RDNA3_OK;
    }
    /* Secondary fallback: small memory BAR not MMIO/VRAM (non-standard layout). */
    for (uint8_t i = 0; i < RDNA3_MAX_BARS; i++) {
        uint64_t sz = c->info.barSize[i];
        uint8_t idx = c->info.barIndex[i];
        if (sz != (512ull << 10) && sz != (1ull << 20)) continue;
        if (idx == c->mmio_bar || idx == c->vram_bar) continue;
        *bar_index = idx;
        return RDNA3_OK;
    }
    return RDNA3_E_UNSUPP;
}

/* Get *r for index; RDNA3_E_NOENT if there is no such ring. */
static int ring_lookup(rdna3_core_t* c, uint32_t index, RDNA3Ring** out)
{
    if (!c || !out || index >= c->nrings || !c->rings[index].used) return RDNA3_E_NOENT;
    *out = &c->rings[index];
    return RDNA3_OK;
}

/* CPU address of the ring buffer. */
static int ring_cpu_ptr(rdna3_core_t* c, const RDNA3Ring* r, uint8_t** out)
{
    if (!c || !r || !r->used || r->slot == 0xFFFFFFFFu) return RDNA3_E_NOENT;
    void* op = NULL;
    if (rdna3_dma_get(c, r->slot, &op) != RDNA3_OK) return RDNA3_E_NOENT;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    void* cpu = c->hal.dma_cpu(c->hal.ctx, op);
    if (!cpu) return RDNA3_E_UNSUPP;
    *out = (uint8_t*)cpu;
    return RDNA3_OK;
}

static void ring_retire_one(rdna3_core_t* c, uint32_t ring_index, RDNA3Ring* r, uint32_t seq)
{
    uint32_t pos;
    uint16_t dma_slot;
    if (!c || !r || !r->used || r->nslots == 0) return;
    pos = seq % r->nslots;
    if (pos >= RDNA3_RING_MAX_TRACKED) return;
    if (!c->ring_submit_live[ring_index][pos]) return;
    dma_slot = c->ring_submit_dma[ring_index][pos];
    c->ring_submit_live[ring_index][pos] = 0;
    c->ring_submit_dma[ring_index][pos] = 0xFFFFu;
    if (dma_slot < RDNA3_MAX_DMA && c->ring_dma_refs[ring_index][dma_slot] > 0) {
        c->ring_dma_refs[ring_index][dma_slot]--;
        (void)rdna3_dma_unpin(c, dma_slot);
    }
}

static void ring_retire_upto(rdna3_core_t* c, uint32_t ring_index, RDNA3Ring* r, uint32_t target_rptr)
{
    while (c->ring_retired_seq[ring_index] != target_rptr) {
        ring_retire_one(c, ring_index, r, c->ring_retired_seq[ring_index]);
        c->ring_retired_seq[ring_index]++;
    }
}

int rdna3_ring_create(rdna3_core_t* c, int32_t ip_index, uint32_t nslots, uint32_t* index_out)
{
    if (!c || !index_out || nslots == 0 || nslots > 0xFFFFu) return RDNA3_E_INVAL;
    if (nslots > RDNA3_RING_MAX_TRACKED) return RDNA3_E_INVAL; /* submission retirement tracks per ring-slot position */
    int ip = (ip_index >= 0) ? ip_index : rdna3_ring_find_ip(c);
    if (ip < 0 || (uint32_t)ip >= RDNA3_MAX_IP || (uint32_t)ip >= c->ip_info.numIPs) return RDNA3_E_NOENT;
    if (!ring_hw_ok(c->ip[ip].hwID)) {
        uint16_t hw_id = c->ip[ip].hwID;
        if (hw_id == RDNA3_RING_HW_SDMA0 || hw_id == RDNA3_RING_HW_SDMA1)
            return RDNA3_E_UNSUPP;
        return RDNA3_E_NOENT;
    }

    uint8_t doorbell_bar = 0;
    if (rdna3_ring_find_doorbell_bar(c, &doorbell_bar) != RDNA3_OK) return RDNA3_E_UNSUPP;

    uint64_t size = (uint64_t)nslots * RDNA3_RING_SLOT_SIZE;
    uint32_t slot = 0; uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, size, &slot, &iova);
    if (rc) return rc;
    if (c->nrings >= RDNA3_MAX_RINGS) {
        rdna3_dma_free(c, slot);
        return RDNA3_E_NOSPC;
    }

    uint32_t index = c->nrings++;
    RDNA3Ring* r = &c->rings[index];
    memset(r, 0, sizeof(*r));
    r->index = index;
    r->used = 1;
    r->slot = slot;
    r->irq_source = 0xFFFFFFFFu;
    r->irq_index = 0xFFFFFFFFu;
    r->ip_index = (uint32_t)ip;
    r->base = c->ip[ip].numBase ? c->ip[ip].base[0] : 0;
    r->nslots = nslots;
    r->size = (uint32_t)size;
    r->doorbell = doorbell_bar;
    r->flags = kRDNA3RingFlagDoorbell;
    r->iova = iova;
    memset(c->ring_dma_refs[index], 0, sizeof(c->ring_dma_refs[index]));
    memset(c->ring_submit_dma[index], 0xFF, sizeof(c->ring_submit_dma[index]));
    memset(c->ring_submit_live[index], 0, sizeof(c->ring_submit_live[index]));
    c->ring_retired_seq[index] = 0;
    if (rdna3_dma_pin(c, slot) != RDNA3_OK) { memset(r, 0, sizeof(*r)); c->nrings--; rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }

    if (index_out) *index_out = index;
    return RDNA3_OK;
}

int rdna3_ring_create_all(rdna3_core_t* c, uint32_t nslots)
{
    if (!c || nslots == 0 || nslots > 0xFFFFu) return RDNA3_E_INVAL;
    for (uint32_t i = 0; i < c->ip_info.numIPs && i < RDNA3_MAX_IP && c->nrings < RDNA3_MAX_RINGS; i++) {
        if (!ring_hw_ok(c->ip[i].hwID)) continue;
        uint32_t index = 0;
        if (rdna3_ring_create(c, (int32_t)i, nslots, &index) != RDNA3_OK) continue;
    }
    return RDNA3_OK;
}

int rdna3_ring_get(rdna3_core_t* c, uint32_t index, RDNA3Ring* out)
{
    if (!c || !out) return RDNA3_E_INVAL;
    RDNA3Ring* r = NULL;
    int rc = ring_lookup(c, index, &r);
    if (rc) return rc;
    *out = *r;
    return RDNA3_OK;
}

uint64_t rdna3_ring_slot_addr(const RDNA3Ring* r, uint32_t slot)
{
    if (!r || !r->used || slot >= r->nslots) return 0;
    return r->iova + (uint64_t)slot * RDNA3_RING_SLOT_SIZE;
}

/* Write {idx, param} at wptr, advance wptr and publish it through the doorbell. */
static int ring_push(rdna3_core_t* c, RDNA3Ring* r, uint32_t idx, uint32_t param)
{
    if (r->wptr - r->rptr >= r->nslots) return RDNA3_E_NOSPC;   /* ring full */

    uint8_t* mem = NULL;
    int rc = ring_cpu_ptr(c, r, &mem);
    if (rc) return rc;

    uint64_t off = (uint64_t)(r->wptr % r->nslots) * RDNA3_RING_SLOT_SIZE;
    memcpy(&mem[off], &idx, sizeof(idx));
    uint32_t p = param;
    memcpy(&mem[off + 4], &p, sizeof(p));

    /* Ring slot is in DMA system memory (CPU_OWNED -> GPU_OWNED for this slot).
     * Ensure slot payload is visible before advancing/publishing wptr doorbell. */
    rdna3_dma_sync_for_device();

    r->wptr++;    /* wptr/rptr are free-running counters; the slot index is wptr % nslots */
    /* publish through the doorbell: write the new wptr to the ring's
     * doorbell register on the doorbell BAR */
    if (c->hal.mmio_write32 && c->hal.mmio_write32(c->hal.ctx, r->doorbell, RDNA3_DOORBELL_REG_OFF, r->wptr))
        return RDNA3_E_IO;
    return RDNA3_OK;
}

int rdna3_ring_enqueue(rdna3_core_t* c, uint32_t index, uint32_t slot, uint32_t param)
{
    if (!c || index >= c->nrings) return RDNA3_E_INVAL;
    RDNA3Ring* r = NULL;
    if (ring_lookup(c, index, &r) != RDNA3_OK) return RDNA3_E_NOENT;
    if (slot >= r->nslots) return RDNA3_E_INVAL;
    return ring_push(c, r, slot, param);
}

int rdna3_ring_submit(rdna3_core_t* c, uint32_t index, uint32_t dma_slot, uint32_t dword_count)
{
    if (!c || index >= c->nrings || dword_count == 0) return RDNA3_E_INVAL;
    RDNA3Ring* r = NULL;
    if (ring_lookup(c, index, &r) != RDNA3_OK) return RDNA3_E_NOENT;
    if (r->vmid == 0) return RDNA3_E_NOTREADY;
    if (dma_slot >= RDNA3_MAX_DMA || !c->dma[dma_slot].used) return RDNA3_E_INVAL;
    if ((uint64_t)dword_count * 4u > c->dma[dma_slot].size) return RDNA3_E_INVAL;
    /* the slot is user-supplied: it must not be a ring's own buffer */
    for (uint32_t i = 0; i < RDNA3_MAX_RINGS; i++)
        if (c->rings[i].used && c->rings[i].slot == dma_slot) return RDNA3_E_INVAL;
    if (c->ring_dma_refs[index][dma_slot] == UINT16_MAX) return RDNA3_E_NOSPC;

    uint32_t pos = r->wptr % r->nslots;
    uint32_t seq = r->wptr;
    if (pos >= RDNA3_RING_MAX_TRACKED) return RDNA3_E_NOSPC;
    if (c->ring_submit_live[index][pos]) return RDNA3_E_IO; /* stale in-flight tracking would corrupt retirement */

    int rc = rdna3_dma_pin(c, dma_slot);
    if (rc) return rc;
    rc = ring_push(c, r, dma_slot, dword_count);
    if (rc) {
        /* If push advanced wptr, the entry is committed in ring memory; keep the ref
         * so FreeDMA cannot race the consumer. If not, the push did not publish it. */
        if (r->wptr == seq) { (void)rdna3_dma_unpin(c, dma_slot); return rc; }
        c->ring_dma_refs[index][dma_slot]++;
        c->ring_submit_dma[index][pos] = (uint16_t)dma_slot;
        c->ring_submit_live[index][pos] = 1;
        return rc;
    }
    c->ring_dma_refs[index][dma_slot]++;
    c->ring_submit_dma[index][pos] = (uint16_t)dma_slot;
    c->ring_submit_live[index][pos] = 1;
    return RDNA3_OK;
}

int rdna3_ring_head(rdna3_core_t* c, uint32_t index, uint32_t* wptr)
{
    if (!c || !wptr) return RDNA3_E_INVAL;
    RDNA3Ring* r = NULL;
    int rc = ring_lookup(c, index, &r);
    if (rc) return rc;
    *wptr = r->wptr;
    return RDNA3_OK;
}

int rdna3_ring_dequeue(rdna3_core_t* c, uint32_t index, uint32_t* slot, uint32_t* param, uint32_t timeout_ms)
{
    if (!c || !slot || !param || index >= c->nrings) return RDNA3_E_INVAL;
    RDNA3Ring* r = NULL;
    if (ring_lookup(c, index, &r) != RDNA3_OK) return RDNA3_E_NOENT;

    if (r->rptr == r->wptr) {
        if (timeout_ms == 0) return RDNA3_E_NOENT;
        if (!c->hal.delay_ms) return RDNA3_E_NOENT;
        uint32_t waited = 0;
        while (r->rptr == r->wptr) {
            c->hal.delay_ms(c->hal.ctx, 1);
            waited++;
            if (waited > timeout_ms) {
                r->flags |= kRDNA3RingFlagHung;
                return RDNA3_E_TIMEDOUT;
            }
        }
    }

    uint8_t* mem = NULL;
    int rc = ring_cpu_ptr(c, r, &mem);
    if (rc) return rc;

    uint64_t off = (uint64_t)(r->rptr % r->nslots) * RDNA3_RING_SLOT_SIZE;
    memcpy(slot, &mem[off], sizeof(*slot));
    memcpy(param, &mem[off + 4], sizeof(*param));
    r->rptr++;    /* rptr is free-running too; the slot index is rptr % nslots */
    ring_retire_upto(c, index, r, r->rptr);
    return RDNA3_OK;
}

void rdna3_ring_advance(rdna3_core_t* c, uint32_t index, uint32_t n)
{
    RDNA3Ring* r = NULL;
    if (ring_lookup(c, index, &r) != RDNA3_OK) return;
    if (n > r->wptr - r->rptr) n = r->wptr - r->rptr;   /* rptr may not pass wptr */
    r->rptr += n;
    ring_retire_upto(c, index, r, r->rptr);
}

int rdna3_ring_retire(rdna3_core_t* c, uint32_t index)
{
    RDNA3Ring* r = NULL;
    if (!c) return RDNA3_E_INVAL;
    int rc = ring_lookup(c, index, &r);
    if (rc) return rc;
    ring_retire_upto(c, index, r, r->rptr);
    return RDNA3_OK;
}

int rdna3_ring_fence(rdna3_core_t* c, uint32_t index)
{
    RDNA3Ring* r = NULL;
    if (ring_lookup(c, index, &r) != RDNA3_OK) return RDNA3_E_NOENT;
    if (!c->hal.mmio_write32) return RDNA3_E_UNSUPP;
    if (c->hal.mmio_write32(c->hal.ctx, r->doorbell, RDNA3_DOORBELL_FENCE_OFF, 0xFFFFFFFFu))
        return RDNA3_E_IO;
    r->flags |= kRDNA3RingFlagFenced;
    return RDNA3_OK;
}

int rdna3_ring_bind_vmid(rdna3_core_t* c, uint32_t index, uint32_t vmid)
{
    RDNA3Ring* r = NULL;
    /* vmid comes from user space: 0 unbinds, 1..15 are the user VMIDs (GPUVM has 16). */
    if (vmid > 15u) return RDNA3_E_INVAL;
    if (ring_lookup(c, index, &r) != RDNA3_OK) return RDNA3_E_NOENT;
    r->vmid = vmid;
    return RDNA3_OK;
}

int rdna3_ring_irq_attach(rdna3_core_t* c, uint32_t index)
{
    RDNA3Ring* r = NULL;
    if (ring_lookup(c, index, &r) != RDNA3_OK) return RDNA3_E_NOENT;
    if (!c->hal.irq_create) return RDNA3_E_UNSUPP;
    if (r->irq_source != 0xFFFFFFFFu) return RDNA3_OK;
    uint32_t source = 0;
    if (c->hal.irq_create(c->hal.ctx, &source) != 0) return RDNA3_E_IO;
    r->irq_source = source;
    r->irq_index = r->index;   /* the interrupt index identifies the ring */
    return RDNA3_OK;
}

void rdna3_ring_irq_detach(rdna3_core_t* c, uint32_t index)
{
    RDNA3Ring* r = NULL;
    if (ring_lookup(c, index, &r) != RDNA3_OK) return;
    if (r->irq_source != 0xFFFFFFFFu && c->hal.irq_destroy)
        c->hal.irq_destroy(c->hal.ctx, r->irq_source);
    r->irq_source = 0xFFFFFFFFu;
    r->irq_index = 0xFFFFFFFFu;
    r->flags &= ~kRDNA3RingFlagIrq;
}

void rdna3_ring_irq_dispatch(rdna3_core_t* c, uint32_t source, uint32_t irq_index)
{
    if (!c) return;
    for (uint32_t i = 0; i < c->nrings; i++) {
        RDNA3Ring* r = &c->rings[i];
        if (!r->used) continue;
        if ((source != 0xFFFFFFFFu && r->irq_source == source) ||
            (source == 0xFFFFFFFFu && irq_index != 0xFFFFFFFFu && r->irq_index == irq_index)) {
            r->flags |= kRDNA3RingFlagIrq;
            return;
        }
    }
}

uint32_t rdna3_ring_flag_hw(rdna3_core_t* c, uint16_t hw_id, uint32_t flags)
{
    uint32_t n = 0;
    if (!c || !c->ip_valid) return 0;
    for (uint32_t i = 0; i < c->nrings; i++) {
        RDNA3Ring* r = &c->rings[i];
        if (!r->used) continue;
        if (r->ip_index >= RDNA3_MAX_IP || r->ip_index >= c->ip_info.numIPs) continue;
        if (c->ip[r->ip_index].hwID != hw_id) continue;
        __atomic_fetch_or(&r->flags, flags, __ATOMIC_RELAXED);
        n++;
    }
    return n;
}

int rdna3_ring_reset(rdna3_core_t* c, uint32_t index)
{
    if (!c) return RDNA3_E_INVAL;
    RDNA3Ring* r = NULL;
    int rc = ring_lookup(c, index, &r);
    if (rc) return rc;
    /* Only safe when no in-flight submits remain. */
    for (uint32_t i = 0; i < r->nslots && i < RDNA3_RING_MAX_TRACKED; i++) {
        if (c->ring_submit_live[index][i]) return RDNA3_E_BUSY;
    }
    r->wptr = 0;
    r->rptr = 0;
    c->ring_retired_seq[index] = 0;
    r->flags &= ~(kRDNA3RingFlagHung | kRDNA3RingFlagFenced);
    return RDNA3_OK;
}

void rdna3_ring_destroy(rdna3_core_t* c, uint32_t index)
{
    if (!c || index >= c->nrings) return;
    RDNA3Ring* r = &c->rings[index];
    if (r->used) {
        if (r->irq_source != 0xFFFFFFFFu && c->hal.irq_destroy)
            c->hal.irq_destroy(c->hal.ctx, r->irq_source);
        /* Retire any consumed-but-not-yet-collected entries, then release remaining
         * in-flight refs as a final teardown safety net. */
        ring_retire_upto(c, index, r, r->rptr);
        for (uint32_t i = 0; i < RDNA3_MAX_DMA; i++) {
            uint16_t refs = c->ring_dma_refs[index][i];
            while (refs--) (void)rdna3_dma_unpin(c, i);
        }
        (void)rdna3_dma_unpin(c, r->slot);
        rdna3_dma_free(c, r->slot);
    }
    uint32_t last = c->nrings - 1;
    c->rings[index] = c->rings[last];
    c->ring_retired_seq[index] = c->ring_retired_seq[last];
    if (index != last) {
        memcpy(c->ring_dma_refs[index], c->ring_dma_refs[last], sizeof(c->ring_dma_refs[index]));
        memcpy(c->ring_submit_dma[index], c->ring_submit_dma[last], sizeof(c->ring_submit_dma[index]));
        memcpy(c->ring_submit_live[index], c->ring_submit_live[last], sizeof(c->ring_submit_live[index]));
    }
    memset(&c->rings[last], 0, sizeof(c->rings[last]));
    memset(c->ring_dma_refs[last], 0, sizeof(c->ring_dma_refs[last]));
    memset(c->ring_submit_dma[last], 0xFF, sizeof(c->ring_submit_dma[last]));
    memset(c->ring_submit_live[last], 0, sizeof(c->ring_submit_live[last]));
    c->ring_retired_seq[last] = 0;
    c->nrings--;
    if (index < c->nrings) {
        c->rings[index].index = index;
        if (c->rings[index].irq_index != 0xFFFFFFFFu)
            c->rings[index].irq_index = index;
    }
}

void rdna3_ring_destroy_all(rdna3_core_t* c)
{
    if (!c) return;
    while (c->nrings > 0)
        rdna3_ring_destroy(c, c->nrings - 1);
}
