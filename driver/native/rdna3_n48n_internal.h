#ifndef RDNA3_N48N_INTERNAL_H
#define RDNA3_N48N_INTERNAL_H

#include "rdna3_n48n.h"
#include <string.h>

#define PAGE      RDNA3_GPU_PAGE_SIZE
#define VA_MASK   0x0000FFFFFFFFFFFFull
#define GC_HWID   11
/* gc_11_0_0_offset.h: regGB_ADDR_CONFIG, base index 0 */
#define REG_GB_ADDR_CONFIG 0x13deu

/* PM4, as gfx_v11_0_ring_emit_ib_gfx() / _emit_fence() write it */
#define PKT3(op, count)       (0xC0000000u | ((uint32_t)(count) << 16) | ((uint32_t)(op) << 8))
#define IT_INDIRECT_BUFFER    0x3Fu
#define IT_RELEASE_MEM        0x49u
#define RELMEM_CNTL           (0x14u | (5u << 8) | (1u << 12) | (1u << 13) | (1u << 21) | \
                               (1u << 22) | (3u << 25))
#define RELMEM_DATA64         (2u << 29)


static inline int va_canon(uint64_t va)
{
    uint64_t top = va >> 47;
    return top == 0 || top == 0x1FFFFull;
}

static inline uint32_t kr_of(int rc)
{
    switch (rc) {
    case RDNA3_OK:         return RDNA3_KR_SUCCESS;
    case RDNA3_E_INVAL:    return RDNA3_KR_BAD_ARGUMENT;
    case RDNA3_E_NOMEM:    return RDNA3_KR_NO_MEMORY;
    case RDNA3_E_NOSPC:    return RDNA3_KR_NO_RESOURCES;
    case RDNA3_E_NOENT:    return RDNA3_KR_NOT_FOUND;
    case RDNA3_E_TIMEDOUT: return RDNA3_KR_TIMEOUT;
    default:               return RDNA3_KR_NOT_READY;
    }
}

static inline void n48n_lock(rdna3_n48n_t* s)
{
    if (s->mtx.lock) s->mtx.lock(s->mtx.ctx);
}

static inline void n48n_unlock(rdna3_n48n_t* s)
{
    if (s->mtx.unlock) s->mtx.unlock(s->mtx.ctx);
}

static inline uint64_t retired(const rdna3_n48n_t* s)
{
    return __atomic_load_n(&s->fence.cpu[0], __ATOMIC_ACQUIRE);
}

/* Poll until `seq` retires or ms milliseconds pass. Returns non-zero if still busy. */

static inline int wait_seq(const rdna3_n48n_t* s, uint64_t seq, uint64_t timeout_ns)
{
    /* Poll/timeout wait on the internal ring fence. Returns 1 if still busy.
     * timeout_ns == 0 => poll. s->lost acts as cancellation (do not spin forever). */
    if (retired(s) >= seq) return 0;
    if (s->lost) return 1;
    if (timeout_ns == 0 || !s->core->hal.delay_ms) return retired(s) < seq;

    uint64_t ms = timeout_ns / 1000000ull;
    if (ms == 0) ms = 1; /* sub-ms timeout: round up to one sleep tick */
    while (retired(s) < seq) {
        if (s->lost) return 1;
        if (ms == 0) return retired(s) < seq;
        s->core->hal.delay_ms(s->core->hal.ctx, 1);
        ms--;
    }
    return 0;
}

static inline rdna3_n48n_bo_t* bo_of(rdna3_n48n_t* s, uint64_t h)
{
    return h && h < N48N_MAX_BOS && (s->bo[h].opaque || s->bo[h].is_vram || s->bo[h].is_import) ? &s->bo[h] : 0;
}

static inline uint32_t unmap_one(rdna3_n48n_t* s, rdna3_n48n_map_t* m)
{
    int rc = rdna3_vm_unmap(s->core, s->gmc, s->vmid, m->va, m->size);
    if (rc) {                                /* stale TLB entries may remain */
        s->lost = 1;
        return kr_of(rc);
    }
    memset(m, 0, sizeof(*m));
    return RDNA3_KR_SUCCESS;
}

/* cross-file */
uint32_t bo_create(rdna3_n48n_t* s, const struct n48n_gem_create_in* in, uint64_t* out);
uint32_t bo_free(rdna3_n48n_t* s, uint64_t h);
uint32_t bo_import_host(rdna3_n48n_t* s, const uint64_t* sin, uint64_t* out);
uint32_t gem_va(rdna3_n48n_t* s, const struct n48n_gem_va* v);
uint32_t ctx_op(rdna3_n48n_t* s, const struct n48n_ctx* in, struct n48n_ctx* out);
uint32_t submit(rdna3_n48n_t* s, const void* in, size_t size, uint64_t* seq_out);

uint32_t scan_acquire(rdna3_n48n_t* s, uint64_t* out);
uint32_t scan_register(rdna3_n48n_t* s, const struct n48n_scan_reg* r, uint64_t* out);
uint32_t scan_present(rdna3_n48n_t* s, uint64_t slot, uint64_t flags, uint64_t* out);
void     scan_fill_query(const rdna3_n48n_t* s, struct n48n_scan_query* q);
void     scan_fill_status(const rdna3_n48n_t* s, struct n48n_scan_status* st);
uint32_t scan_release(rdna3_n48n_t* s, uint64_t* out);
uint32_t scanx_acquire(rdna3_n48n_t* s, uint64_t* out);
uint32_t scanx_register(rdna3_n48n_t* s, const struct n48n_scan_reg* r, uint64_t* out);
uint32_t scanx_present(rdna3_n48n_t* s, uint64_t slot_tagged, uint64_t flags, uint64_t* out);
void     scanx_fill_status(const rdna3_n48n_t* s, struct n48n_scan_status* st);
uint32_t scanx_release(rdna3_n48n_t* s, uint64_t* out);

#endif
