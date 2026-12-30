#include "rdna3_n48n_internal.h"
#include "rdna3_vcn.h"

uint32_t ctx_op(rdna3_n48n_t* s, const struct n48n_ctx* in, struct n48n_ctx* out)
{
    memset(out, 0, sizeof(*out));
    if (in->op == N48N_CTX_OP_ALLOC) {
        for (uint32_t i = 0; i < N48N_MAX_CTX; i++) {
            if (s->ctx_used & (1ull << i)) continue;
            s->ctx_used |= 1ull << i;
            out->op = i + 1;                 /* dword0 of the reply */
            return RDNA3_KR_SUCCESS;
        }
        return RDNA3_KR_NO_RESOURCES;
    }
    if (!in->ctx_id || in->ctx_id > N48N_MAX_CTX || !(s->ctx_used & (1ull << (in->ctx_id - 1))))
        return RDNA3_KR_NOT_FOUND;
    if (in->op == N48N_CTX_OP_FREE) {
        s->ctx_used &= ~(1ull << (in->ctx_id - 1));
        return RDNA3_KR_SUCCESS;
    }
    if (in->op == N48N_CTX_OP_QUERY_STATE2) {
        if (s->lost) out->op = (uint32_t)N48N_CTX_QUERY2_RESET;
        return RDNA3_KR_SUCCESS;
    }
    return RDNA3_KR_UNSUPPORTED;
}

/* ---- submission ---- */

static uint32_t* release_mem(uint32_t* p, uint64_t addr, uint64_t value)
{
    *p++ = PKT3(IT_RELEASE_MEM, 6);
    *p++ = RELMEM_CNTL;
    *p++ = RELMEM_DATA64;
    *p++ = (uint32_t)addr;
    *p++ = (uint32_t)(addr >> 32);
    *p++ = (uint32_t)value;
    *p++ = (uint32_t)(value >> 32);
    *p++ = 0;
    return p;
}

/* CP_WRITE_DATA: write a value to a GPU memory address (fallback for VCN/RT fences).
 * Packet: header | dw1(control) | addr_lo | addr_hi | data[0..data_dwords-1] */
static uint32_t* write_data(uint32_t* p, uint64_t addr, uint64_t value, uint32_t data_dwords)
{
    /* PKT3_WRITE_DATA opcode 0x37, body = control + addr_lo + addr_hi + data */
    *p++ = PKT3(0x37u, 2u + data_dwords);
    *p++ = (5u << 8) | (1u << 20);      /* DST_MEM | engine sel */
    *p++ = (uint32_t)addr;
    *p++ = (uint32_t)(addr >> 32);
    for (uint32_t i = 0; i < data_dwords; i++)
        *p++ = (uint32_t)(value >> (i * 32));
    return p;
}

static const rdna3_n48n_ring_t* find_queue(const rdna3_n48n_t* s, uint32_t ip_type, uint32_t inst, uint32_t ring_id)
{
    for (uint32_t i = 0; i < s->num_queues; i++) {
        const rdna3_n48n_queue_t* q = &s->queues[i];
        if (q->q.emit && q->ip_type == ip_type && q->ip_instance == inst && q->ring == ring_id)
            return &q->q;
    }
    if (s->ring.emit && ip_type == N48N_HW_IP_GFX && inst == 0 && ring_id == 0)
        return &s->ring;
    return 0;
}

static int ip_type_supported(uint32_t ip_type)
{
    return ip_type == N48N_HW_IP_GFX || ip_type == N48N_HW_IP_COMPUTE ||
           ip_type == N48N_HW_IP_SDMA || ip_type == N48N_HW_IP_VCN_DEC ||
           ip_type == N48N_HW_IP_VCN_ENC || ip_type == N48N_HW_IP_VCN_JPEG;
}

static int ip_uses_gfx_pm4(uint32_t ip_type)
{
    return ip_type == N48N_HW_IP_GFX || ip_type == N48N_HW_IP_COMPUTE;
}

static uint32_t* sdma_nop(uint32_t* p, uint32_t count)
{
    while (count--) *p++ = 0u; /* SDMA_OP_NOP */
    return p;
}

static uint32_t* sdma_pad8(uint32_t* p, uint32_t* start)
{
    uint32_t used = (uint32_t)(p - start);
    uint32_t pad = (8u - (used & 7u)) & 7u;
    return sdma_nop(p, pad);
}

/* SDMA v6.0 INDIRECT_BUFFER (op=4): 6 DW, must start/end on 8-DW boundary.
 * vmid in header bits 16..19; ib_size is DWORD count. */
static uint32_t* sdma_indirect(uint32_t* p, uint64_t va, uint32_t ib_bytes, uint32_t vmid)
{
    *p++ = (4u << 0) | ((vmid & 0xFu) << 16); /* SDMA_OP_INDIRECT | VMID */
    *p++ = (uint32_t)va & 0xFFFFFFE0u;        /* 32-byte aligned */
    *p++ = (uint32_t)(va >> 32);
    *p++ = (ib_bytes / 4u) & 0x000FFFFFu;      /* ib_size in DWORDs */
    *p++ = 0; /* csa lo */
    *p++ = 0; /* csa hi */
    return p;
}

/* SDMA FENCE (op=5): 4 DW, mtype UC. 64-bit value uses two fence packets. */
static uint32_t* sdma_fence64(uint32_t* p, uint64_t addr, uint64_t value)
{
    /* low 32 */
    *p++ = (5u << 0) | (3u << 16); /* SDMA_OP_FENCE | MTYPE_UC */
    *p++ = (uint32_t)addr;
    *p++ = (uint32_t)(addr >> 32);
    *p++ = (uint32_t)value;
    /* high 32 at addr+4 */
    *p++ = (5u << 0) | (3u << 16);
    *p++ = (uint32_t)(addr + 4u);
    *p++ = (uint32_t)((addr + 4u) >> 32);
    *p++ = (uint32_t)(value >> 32);
    return p;
}

int rdna3_n48n_set_queue(rdna3_n48n_t* s, uint32_t ip_type, uint32_t ip_instance, uint32_t ring_id,
                         const rdna3_n48n_ring_t* q)
{
    if (!s || !q || !q->emit || !ip_type_supported(ip_type))
        return RDNA3_E_INVAL;
    n48n_lock(s);
    if (!s->vmid) { n48n_unlock(s); return RDNA3_E_INVAL; }
    for (uint32_t i = 0; i < s->num_queues; i++) {
        rdna3_n48n_queue_t* e = &s->queues[i];
        if (e->ip_type == ip_type && e->ip_instance == ip_instance && e->ring == ring_id) {
            e->q = *q;
            n48n_unlock(s);
            return RDNA3_OK;
        }
    }
    if (s->num_queues >= RDNA3_N48N_MAX_QUEUES) { n48n_unlock(s); return RDNA3_E_NOSPC; }
    rdna3_n48n_queue_t* e = &s->queues[s->num_queues++];
    e->ip_type = ip_type;
    e->ip_instance = ip_instance;
    e->ring = ring_id;
    e->q = *q;
    n48n_unlock(s);
    return RDNA3_OK;
}

static int range_mapped(const rdna3_n48n_t* s, uint64_t va, uint64_t bytes)
{
    const rdna3_vm_t* vm = &s->gmc->vm[s->vmid - RDNA3_VMID_FIRST];
    uint64_t pte;
    if (bytes == 0) return 1;
    if (va >= RDNA3_VA_LIMIT || bytes > RDNA3_VA_LIMIT - va) return 0;
    uint64_t end = va + bytes;
    for (uint64_t p = va & ~((uint64_t)PAGE - 1); p < end; p += (uint64_t)PAGE) {
        if (rdna3_vm_pt_lookup(vm, p, &pte)) return 0;
        if (p > UINT64_MAX - (uint64_t)PAGE) return 0;
    }
    return 1;
}

uint32_t submit(rdna3_n48n_t* s, const void* in, size_t size, uint64_t* seq_out)
{
    struct n48n_cs_in h;
    if (size < sizeof(h)) return RDNA3_KR_BAD_ARGUMENT;
    memcpy(&h, in, sizeof(h));
    if (h.abi != N48N_ABI_VERSION || !h.num_ibs || h.num_ibs > N48N_MAX_IBS ||
        size != sizeof(h) + (size_t)h.num_ibs * sizeof(struct n48n_cs_ib) ||
        (h.flags & ~N48N_CS_HAS_FENCE) || h.reserved)
        return RDNA3_KR_BAD_ARGUMENT;
    if (!h.ctx_id || h.ctx_id > N48N_MAX_CTX || !(s->ctx_used & (1ull << (h.ctx_id - 1))))
        return RDNA3_KR_NOT_FOUND;
    if (s->lost) return RDNA3_KR_ABORTED;

    /* Validate IBs and ensure every referenced queue exists. Mixed queues are supported:
     * IBs are emitted in order, segmented by (ip_type, ip_instance, ring). */
    const uint32_t accepted = N48N_IB_FLAG_PREAMBLE | N48N_IB_FLAG_PREEMPT |
                              N48N_IB_FLAG_TC_WB_NOT_INVALIDATE;
    for (uint32_t i = 0; i < h.num_ibs; i++) {
        struct n48n_cs_ib ib;
        memcpy(&ib, (const uint8_t*)in + sizeof(h) + i * sizeof(ib), sizeof(ib));
        const uint64_t va = ib.va_start & VA_MASK;
        if ((ib.flags & ~accepted) || !ip_type_supported(ib.ip_type))
            return RDNA3_KR_UNSUPPORTED;
        if (!va_canon(ib.va_start) || (va & 3) || !ib.ib_bytes || (ib.ib_bytes & 3) ||
            ib.ib_bytes / 4 > RDNA3_N48N_IB_MAX_DW || !range_mapped(s, va, ib.ib_bytes))
            return RDNA3_KR_BAD_ARGUMENT;
        if (!find_queue(s, ib.ip_type, ib.ip_instance, ib.ring)) {
            /* Queue type is known but not registered in this driver instance. */
            return RDNA3_KR_NOT_READY;
        }
        /* VCN support: if VCN driver is initialized, allow submission.
         * Otherwise refuse with a clear error. */
        if (ib.ip_type == N48N_HW_IP_VCN_DEC || ib.ip_type == N48N_HW_IP_VCN_ENC || ib.ip_type == N48N_HW_IP_VCN_JPEG) {
            if (!s->vcn || !s->vcn->rings_created)
                return RDNA3_KR_NOT_READY;  /* VCN driver not initialized */
        }
    }

    rdna3_n48n_bo_t* fence_bo = 0;
    if (h.flags & N48N_CS_HAS_FENCE) {
        fence_bo = bo_of(s, h.fence_handle);
        if (!fence_bo) return RDNA3_KR_NOT_FOUND;
        if ((h.fence_offset & 7) || fence_bo->size > RDNA3_N48N_FENCE_BO_MAX ||
            h.fence_offset > fence_bo->size - 8)
            return RDNA3_KR_BAD_ARGUMENT;
        if (fence_bo->is_vram) {
            /* RELEASE_MEM uses a GART/system address; VRAM fence BOs are not supported. */
            return RDNA3_KR_BAD_ARGUMENT;
        }
        if (!fence_bo->gart) {                      /* RELEASE_MEM runs in VMID 0 */
            uint64_t pages[RDNA3_N48N_FENCE_BO_MAX / PAGE];
            const uint32_t n = (uint32_t)(fence_bo->size / PAGE);
            if (n == 0 || n > RDNA3_N48N_FENCE_BO_MAX / PAGE) return RDNA3_KR_BAD_ARGUMENT;
            if (fence_bo->is_import) {
                if (n > fence_bo->import_npages || !fence_bo->import_tbl.cpu) return RDNA3_KR_BAD_ARGUMENT;
                for (uint32_t i = 0; i < n; i++) pages[i] = fence_bo->import_tbl.cpu[i];
            } else {
                for (uint32_t i = 0; i < n; i++) pages[i] = fence_bo->iova + i * PAGE;
            }
            int rc = rdna3_gart_map(s->core, s->gmc, pages, n, &fence_bo->gart);
            if (rc) { fence_bo->gart = 0; return kr_of(rc); }
        }
    }

    const uint64_t seq = s->seq + 1;
    uint32_t emitted_segments = 0;

    /* Emit in-order segments. A segment is a maximal run of IBs targeting the same queue. */
    for (uint32_t i = 0; i < h.num_ibs; ) {
        struct n48n_cs_ib ib0;
        memcpy(&ib0, (const uint8_t*)in + sizeof(h) + i * sizeof(ib0), sizeof(ib0));
        const rdna3_n48n_ring_t* q = find_queue(s, ib0.ip_type, ib0.ip_instance, ib0.ring);
        if (!q || !q->emit) return RDNA3_KR_NOT_READY;

        uint32_t pm4[RDNA3_N48N_PM4_MAX], *p = pm4;
        const int gfx_pm4 = ip_uses_gfx_pm4(ib0.ip_type);
        const int is_sdma = (ib0.ip_type == N48N_HW_IP_SDMA);
        const int is_vcn = (ib0.ip_type >= N48N_HW_IP_VCN_DEC && ib0.ip_type <= N48N_HW_IP_VCN_JPEG);
        const int is_rt = (ib0.ip_type >= N48N_HW_IP_RT && ib0.ip_type <= N48N_HW_IP_TILE);
        uint32_t j = i;
        for (; j < h.num_ibs; j++) {
            struct n48n_cs_ib ib;
            memcpy(&ib, (const uint8_t*)in + sizeof(h) + j * sizeof(ib), sizeof(ib));
            if (ib.ip_type != ib0.ip_type || ib.ip_instance != ib0.ip_instance || ib.ring != ib0.ring)
                break;
            const uint64_t va = ib.va_start & VA_MASK;
            if (gfx_pm4) {
                *p++ = PKT3(IT_INDIRECT_BUFFER, 2);
                *p++ = (uint32_t)va;
                *p++ = (uint32_t)(va >> 32);
                *p++ = ib.ib_bytes / 4 | (s->vmid << 24);
            } else if (is_sdma) {
                /* SDMA IBs must start on 8-DW boundary. */
                p = sdma_pad8(p, pm4);
                p = sdma_indirect(p, va, ib.ib_bytes, s->vmid);
            } else if (is_vcn) {
                /* VCN: emit INDIRECT_BUFFER with VCN ring's VMID (0 for now).
                 * VCN rings use the same IB packet format but target VCN engines. */
                *p++ = PKT3(IT_INDIRECT_BUFFER, 2);
                *p++ = (uint32_t)va;
                *p++ = (uint32_t)(va >> 32);
                *p++ = ib.ib_bytes / 4 | (0u << 24);  /* VCN uses VMID 0 or session-specific */
            } else if (is_rt) {
                /* RT/Mesh/Tile: emit INDIRECT_BUFFER with VMID 0.
                 * RT engine uses its own command format but IB submission is similar. */
                *p++ = PKT3(IT_INDIRECT_BUFFER, 2);
                *p++ = (uint32_t)va;
                *p++ = (uint32_t)(va >> 32);
                *p++ = ib.ib_bytes / 4 | (0u << 24);  /* RT uses VMID 0 */
            } else {
                return RDNA3_KR_UNSUPPORTED;
            }
            if ((uint32_t)(p - pm4) > RDNA3_N48N_PM4_MAX - 32u) return RDNA3_KR_BAD_ARGUMENT;
        }

        /* Attach fences to the last emitted segment so prior same-queue work is ordered.
         * For mixed queues, callers requiring cross-queue ordering must use explicit sync;
         * portable core documents this limitation. */
        const int last_seg = (j == h.num_ibs);
        if (last_seg) {
            if (h.flags & N48N_CS_HAS_FENCE) {
                if (gfx_pm4) p = release_mem(p, fence_bo->gart + h.fence_offset, seq);
                else if (is_sdma) { p = sdma_pad8(p, pm4); p = sdma_fence64(p, fence_bo->gart + h.fence_offset, seq); }
                else if (is_vcn || is_rt) {
                    /* VCN/RT fence: write fence via write-data as fallback.
                     * Real implementation would use engine-specific EOP packets. */
                    p = write_data(p, fence_bo->gart + h.fence_offset, seq, 1);
                }
            }
            if (gfx_pm4) p = release_mem(p, s->fence_gart, seq);
            else if (is_sdma) { p = sdma_pad8(p, pm4); p = sdma_fence64(p, s->fence_gart, seq); }
            else if (is_vcn || is_rt) {
                /* VCN/RT internal fence */
                p = write_data(p, s->fence_gart, seq, 1);
            }
        }
        if (is_sdma) p = sdma_pad8(p, pm4);

        if ((uint32_t)(p - pm4) > RDNA3_N48N_PM4_MAX) return RDNA3_KR_BAD_ARGUMENT;
        if (p == pm4) return RDNA3_KR_BAD_ARGUMENT;

        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        int erc = q->emit(q->ctx, pm4, (uint32_t)(p - pm4));
        if (erc) {
            if (erc == RDNA3_E_NOTREADY) return RDNA3_KR_NOT_READY;
            return RDNA3_KR_NO_RESOURCES;
        }
        emitted_segments++;
        i = j;
    }

    if (!emitted_segments) return RDNA3_KR_BAD_ARGUMENT;
    s->seq = seq;
    *seq_out = seq;
    return RDNA3_KR_SUCCESS;
}

/* ---- dispatch ---- */

/* ---- scanout / WSI (software-tracked state machine) ---- */

