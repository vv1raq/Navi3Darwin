#include "rdna3_gfx_internal.h"

int rdna3_gfx_ring_init(rdna3_gfx_ring_t* r, rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!r || !c || !gfx) return RDNA3_E_INVAL;
    uint32_t wptr = (r->core == c && r->gfx == gfx && gfx->gfx_enabled) ? r->wptr : 0;
    memset(r, 0, sizeof(*r));
    r->core = c;
    r->gfx = gfx;
    r->wptr = wptr;

    uint8_t bar = 0;
    int rc = rdna3_ring_find_doorbell_bar(c, &bar);
    if (rc == RDNA3_OK) {
        r->doorbell_bar = bar;
        r->doorbell_bar_valid = 1;
    }
    /* No doorbell BAR is not fatal here; emit() will fail if a doorbell is needed. */
    return RDNA3_OK;
}

void rdna3_gfx_ring_fini(rdna3_gfx_ring_t* r)
{
    if (!r) return;
    memset(r, 0, sizeof(*r));
}

int rdna3_gfx_ring_active(rdna3_core_t* c, rdna3_gfx_t* gfx)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (!gfx->gfx_enabled || gfx->stage != RDNA3_GFX_STAGE_READY) return RDNA3_E_NOTREADY;
    if (gfx->ring_slot >= RDNA3_MAX_DMA || gfx->ring_size < 16u) return RDNA3_E_NOTREADY;
    if (!gfx->gc_num_base) return RDNA3_E_NOTREADY;

    uint32_t active = 0;
    int rc = gfx_read_reg(c, gc_reg0(gfx, GC_CP_RB_ACTIVE), &active);
    if (rc) return rc;
    if (active == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    if (!(active & 1u)) return RDNA3_E_NOTREADY;
    return RDNA3_OK;
}

int rdna3_gfx_ring_emit(void* ctx, const uint32_t* dw, uint32_t ndw)
{
    rdna3_gfx_ring_t* r = (rdna3_gfx_ring_t*)ctx;
    if (!r || !r->core || !r->gfx || (!dw && ndw)) return RDNA3_E_INVAL;
    if (ndw == 0) return RDNA3_OK;
    /* Basic packet-size sanity: non-zero, fits ring, dword-addressed. */

    rdna3_gfx_t* gfx = r->gfx;
    rdna3_core_t* c = r->core;
    if (!gfx->gfx_enabled) return RDNA3_E_NOTREADY;
    if (gfx->ring_slot >= RDNA3_MAX_DMA || gfx->ring_size < 16u) return RDNA3_E_NOTREADY;
    if ((gfx->ring_size & 3u) != 0) return RDNA3_E_INVAL;
    if (gfx->stage != RDNA3_GFX_STAGE_READY) return RDNA3_E_NOTREADY;
    if (!gfx->doorbell_index) return RDNA3_E_NOTREADY;

    /* Guarantee: only emit when CP is really active. */
    {
        int arc = rdna3_gfx_ring_active(c, gfx);
        if (arc) return arc == RDNA3_E_INVAL ? RDNA3_E_NOTREADY : arc;
    }

    const uint32_t ring_dw = gfx->ring_size / 4u;
    if (ndw > ring_dw - 2u) return RDNA3_E_NOSPC; /* must leave room; rptr==wptr means empty */

    uint8_t* ring_cpu = NULL;
    uint8_t* wb_cpu = NULL;
    int rc = gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu);
    if (rc) return rc;

    /* rptr is a 32-bit dword counter written by the CP (free-running). */
    uint32_t rptr = *(volatile uint32_t*)(wb_cpu + RDNA3_GFX_WB_RPTR_OFF);
    uint32_t wptr = r->wptr;
    uint32_t used = wptr - rptr; /* unsigned wrap */
    if (used > ring_dw) return RDNA3_E_IO; /* corrupted/stale counters */
    uint32_t free_dw = ring_dw - used - 1u;
    if (ndw > free_dw) return RDNA3_E_NOSPC;

    uint32_t start = wptr % ring_dw;
    uint32_t first = ring_dw - start;
    if (first > ndw) first = ndw;
    memcpy(ring_cpu + (size_t)start * 4u, dw, (size_t)first * 4u);
    if (ndw > first)
        memcpy(ring_cpu, dw + first, (size_t)(ndw - first) * 4u);

    uint32_t new_wptr = wptr + ndw;
    /* Publish wptr to WB before ringing the doorbell (matches amdgpu). */
    __sync_synchronize();
    volatile uint64_t* wb_wptr = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_WPTR_OFF);
    *wb_wptr = (uint64_t)new_wptr;
    __sync_synchronize();

    if (!r->doorbell_bar_valid) return RDNA3_E_UNSUPP;
    rc = rdna3_bar_write64(c, r->doorbell_bar, gfx->doorbell_index * 4u, (uint64_t)new_wptr);
    if (rc) return rc;

    r->wptr = new_wptr;
    return RDNA3_OK;
}
int rdna3_gfx_ring_wait_idle(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_ring_t* ring, uint32_t timeout_ms)
{
    if (!c || !gfx || !ring) return RDNA3_E_INVAL;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;
    uint8_t *ring_cpu = NULL, *wb_cpu = NULL;
    int rc = gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu);
    if (rc) return rc;
    for (uint32_t i = 0; i <= timeout_ms; i++) {
        uint32_t rptr = *(volatile uint32_t*)(wb_cpu + RDNA3_GFX_WB_RPTR_OFF);
        if (rptr == ring->wptr) return RDNA3_OK;
        c->hal.delay_ms(c->hal.ctx, 1);
    }
    gfx->last_error = RDNA3_E_TIMEDOUT;
    gfx->fail_stage = RDNA3_GFX_STAGE_READY;
    gfx_snapshot(c, gfx);
    return RDNA3_E_TIMEDOUT;
}

int rdna3_gfx_ring_recover(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_ring_t* ring)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    int rc = rdna3_gfx_soft_reset(c, gfx);
    if (ring) ring->wptr = 0;
    return rc;
}

/* ---- minimal PM4 smoke submit (GFX ring) ---- */

#define GFX_PM4_PKT3(op, count) (0xC0000000u | (((uint32_t)(count) & 0x3FFFu) << 16) | (((uint32_t)(op) & 0xFFu) << 8))
#define GFX_PM4_NOP             0x10u
#define GFX_PM4_WRITE_DATA      0x37u
#define GFX_PM4_RELEASE_MEM     0x49u
#define GFX_PM4_WRITE_DATA_DST_MEM 5u
/* RELEASE_MEM: event_type=0x14 (CACHE_FLUSH_AND_INV_TS_EVENT) style used by n48n;
 * int_sel/data_sel bits match the existing n48n fence emission. */
#define GFX_PM4_RELMEM_CNTL     (0x14u | (5u << 8) | (1u << 12) | (1u << 13) | (1u << 21) | (1u << 22) | (3u << 25))
#define GFX_PM4_RELMEM_DATA64   (2u << 29)




int rdna3_gfx_read_fence(rdna3_core_t* c, rdna3_gfx_t* gfx, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !gfx || !fence_out) return RDNA3_E_INVAL;
    uint8_t *ring_cpu = NULL, *wb_cpu = NULL;
    int rc = gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu);
    if (rc) return rc;
    volatile uint64_t* fence = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_FENCE_OFF);
    *fence_out = *fence;
    return RDNA3_OK;
}

int rdna3_gfx_wait_fence(rdna3_core_t* c, rdna3_gfx_t* gfx, uint64_t value, uint32_t timeout_ms)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;
    uint8_t *ring_cpu = NULL, *wb_cpu = NULL;
    int rc = gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu);
    if (rc) return rc;
    volatile uint64_t* fence = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_FENCE_OFF);
    for (uint32_t i = 0; i <= timeout_ms; i++) {
        uint64_t v = *fence;
        if (v >= value && value != 0) return RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    gfx->last_error = RDNA3_E_TIMEDOUT;
    gfx->fail_stage = RDNA3_GFX_STAGE_READY;
    gfx_snapshot(c, gfx);
    return RDNA3_E_TIMEDOUT;
}

#define GFX_PM4_INDIRECT_BUFFER 0x3Fu


int rdna3_gfx_submit_ib(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_ring_t* ring,
                        uint64_t ib_gpu, uint32_t ib_dw,
                        uint32_t timeout_ms, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !gfx || !ring) return RDNA3_E_INVAL;
    if (!ib_gpu || (ib_gpu & 3u) || ib_dw == 0 || ib_dw > 0xFFFFFu) return RDNA3_E_INVAL;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;

    int rc = rdna3_gfx_ring_active(c, gfx);
    if (rc) return rc;

    uint8_t* ring_cpu = NULL;
    uint8_t* wb_cpu = NULL;
    rc = gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu);
    if (rc) return rc;

    volatile uint64_t* fence = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_FENCE_OFF);
    uint64_t seq = *fence + 1u;
    if (seq == 0) seq = 1;
    *fence = 0;
    __sync_synchronize();

    uint64_t wb_gpu = rdna3_gfx_wb_addr(gfx);
    uint64_t fence_addr = wb_gpu + RDNA3_GFX_WB_FENCE_OFF;

    uint32_t pm4[32];
    uint32_t* p = pm4;
    p = pm4_push_nop(p, 1);
    p = pm4_push_indirect_buffer(p, ib_gpu, ib_dw);
    p = pm4_push_release_mem_fence(p, fence_addr, seq);
    while (((uint32_t)(p - pm4) & 7u) != 0)
        p = pm4_push_nop(p, 1);

    rc = rdna3_gfx_ring_emit(ring, pm4, (uint32_t)(p - pm4));
    if (rc) return rc;

    rc = rdna3_gfx_wait_fence(c, gfx, seq, timeout_ms);
    if (rc) return rc;
    if (fence_out) *fence_out = seq;
    return RDNA3_OK;
}


int rdna3_gfx_smoke_submit(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_ring_t* ring,
                           uint32_t timeout_ms, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !gfx || !ring) return RDNA3_E_INVAL;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;

    int rc = rdna3_gfx_ring_active(c, gfx);
    if (rc) return rc;

    uint8_t* ring_cpu = NULL;
    uint8_t* wb_cpu = NULL;
    rc = gfx_ring_cpu(c, gfx, &ring_cpu, &wb_cpu);
    if (rc) return rc;

    volatile uint64_t* fence = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_FENCE_OFF);
    volatile uint64_t* scratch = (volatile uint64_t*)(wb_cpu + RDNA3_GFX_WB_SCRATCH_OFF);
    uint64_t seq = *fence + 1u;
    if (seq == 0) seq = 1;
    const uint64_t scratch_val = 0xCAFEBABE00000000ull | (seq & 0xFFFFFFFFu);

    /* Clear targets before submit so completion is observable. */
    *scratch = 0;
    *fence = 0;
    __sync_synchronize();

    uint64_t wb_gpu = rdna3_gfx_wb_addr(gfx);
    uint64_t fence_addr = wb_gpu + RDNA3_GFX_WB_FENCE_OFF;
    uint64_t scratch_addr = wb_gpu + RDNA3_GFX_WB_SCRATCH_OFF;

    uint32_t pm4[32];
    uint32_t* p = pm4;
    p = pm4_push_nop(p, 1);
    p = pm4_push_write_data_u64(p, scratch_addr, scratch_val);
    p = pm4_push_release_mem_fence(p, fence_addr, seq);
    /* pad to 8-dword alignment (harmless NOPs) */
    while (((uint32_t)(p - pm4) & 7u) != 0)
        p = pm4_push_nop(p, 1);

    rc = rdna3_gfx_ring_emit(ring, pm4, (uint32_t)(p - pm4));
    if (rc) return rc;

    for (uint32_t i = 0; i <= timeout_ms; i++) {
        uint64_t v = *fence;
        uint64_t s = *scratch;
        if (v == seq && s == scratch_val) {
            if (fence_out) *fence_out = v;
            return RDNA3_OK;
        }
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }

    /* Snapshot for diagnostics on timeout. */
    gfx->last_error = RDNA3_E_TIMEDOUT;
    gfx->fail_stage = RDNA3_GFX_STAGE_READY;
    gfx_snapshot(c, gfx);
    return RDNA3_E_TIMEDOUT;
}

/* gfx_v11_0_config_gfx_rs64(): the PSP placed the code and data, the driver only sets the
 * program counters of every pipe and latches them with a pipe reset. */
