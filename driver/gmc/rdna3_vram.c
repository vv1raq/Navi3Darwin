#include "rdna3_vram.h"
#include "rdna3_core.h"
#include <string.h>

static int is_pow2(uint64_t v) { return v && (v & (v - 1)) == 0; }

static int align_up_u64(uint64_t v, uint64_t a, uint64_t* out)
{
    if (!a) return RDNA3_E_INVAL;
    uint64_t mask = a - 1;
    if (v > UINT64_MAX - mask) return RDNA3_E_INVAL;
    *out = (v + mask) & ~mask;
    return RDNA3_OK;
}

static void del_block(rdna3_vram_t* v, uint32_t i)
{
    if (i + 1 < v->nblocks)
        memmove(&v->block[i], &v->block[i + 1], (v->nblocks - i - 1) * sizeof(v->block[0]));
    v->nblocks--;
}

static int ins_block(rdna3_vram_t* v, uint32_t i, uint64_t off, uint64_t size, uint8_t used, uint8_t reserved)
{
    if (v->nblocks >= RDNA3_VRAM_MAX_BLOCKS) return RDNA3_E_NOSPC;
    if (i < v->nblocks)
        memmove(&v->block[i + 1], &v->block[i], (v->nblocks - i) * sizeof(v->block[0]));
    v->block[i].offset = off;
    v->block[i].size = size;
    v->block[i].used = used;
    v->block[i].reserved = reserved;
    v->nblocks++;
    return RDNA3_OK;
}

static void merge_free(rdna3_vram_t* v, uint32_t i)
{
    if (i >= v->nblocks) return;
    while (i + 1 < v->nblocks) {
        rdna3_vram_block_t* a = &v->block[i];
        rdna3_vram_block_t* b = &v->block[i + 1];
        if (a->used || b->used) break;
        if (a->offset + a->size != b->offset) break;
        if (UINT64_MAX - a->size < b->size) break;
        a->size += b->size;
        del_block(v, i + 1);
    }
    if (i > 0 && i < v->nblocks) {
        rdna3_vram_block_t* a = &v->block[i - 1];
        rdna3_vram_block_t* b = &v->block[i];
        if (!a->used && !b->used && a->offset + a->size == b->offset &&
            UINT64_MAX - a->size >= b->size) {
            a->size += b->size;
            del_block(v, i);
        }
    }
}

int rdna3_vram_init(rdna3_vram_t* v, uint64_t total, uint64_t visible)
{
    if (!v) return RDNA3_E_INVAL;
    memset(v, 0, sizeof(*v));
    if (!total || (total & (RDNA3_VRAM_PAGE - 1))) return RDNA3_E_INVAL;
    if ((visible & (RDNA3_VRAM_PAGE - 1)) || visible > total) return RDNA3_E_INVAL;
    v->total = total;
    v->visible = visible;
    v->nblocks = 1;
    v->block[0].offset = 0;
    v->block[0].size = total;
    v->block[0].used = 0;
    v->block[0].reserved = 0;
    v->ready = 1;
    return RDNA3_OK;
}

void rdna3_vram_fini(rdna3_vram_t* v)
{
    if (v) memset(v, 0, sizeof(*v));
}

int rdna3_vram_reserve(rdna3_vram_t* v, uint64_t offset, uint64_t size)
{
    if (!v || !v->ready || !size) return RDNA3_E_INVAL;
    if ((offset | size) & (RDNA3_VRAM_PAGE - 1)) return RDNA3_E_INVAL;
    if (offset >= v->total || size > v->total - offset) return RDNA3_E_INVAL;
    uint64_t end = offset + size;

    for (uint32_t i = 0; i < v->nblocks; i++) {
        rdna3_vram_block_t* b = &v->block[i];
        uint64_t b_end = b->offset + b->size;
        if (end <= b->offset) break;
        if (offset >= b_end) continue;
        if (b->used) {
            /* Already reserved: allow idempotent exact/covered match. */
            if (b->reserved && offset >= b->offset && end <= b_end) return RDNA3_OK;
            /* Allow pinning an existing exact allocation as reserved (e.g. scratch page
             * selected via allocator). */
            if (!b->reserved && offset == b->offset && end == b_end) {
                b->reserved = 1;
                return RDNA3_OK;
            }
            return RDNA3_E_NOSPC;
        }
        /* Split free block around [offset,end). May need up to 2 inserts. */
        uint32_t need = 0;
        if (offset > b->offset) need++;
        if (end < b_end) need++;
        if (v->nblocks + need > RDNA3_VRAM_MAX_BLOCKS) return RDNA3_E_NOSPC;

        if (offset > b->offset) {
            uint64_t left = offset - b->offset;
            uint64_t right = b_end - offset;
            b->size = left;
            int rc = ins_block(v, i + 1, offset, right, 0, 0);
            if (rc) return rc;
            i++; /* now at [offset,b_end) */
            b = &v->block[i];
            b_end = b->offset + b->size;
        }
        if (end < b_end) {
            uint64_t right = b_end - end;
            b->size = end - b->offset;
            int rc = ins_block(v, i + 1, end, right, 0, 0);
            if (rc) return rc;
        }
        b->used = 1;
        b->reserved = 1;
        if (UINT64_MAX - v->used_bytes < b->size) return RDNA3_E_INVAL;
        v->used_bytes += b->size;
        return RDNA3_OK;
    }
    return RDNA3_E_NOSPC;
}

int rdna3_vram_alloc(rdna3_vram_t* v, uint64_t size, uint64_t align, uint64_t* offset)
{
    return rdna3_vram_alloc_ex(v, size, align, RDNA3_VRAM_DOMAIN_ANY, RDNA3_VRAM_POLICY_BEST_FIT, offset);
}

int rdna3_vram_alloc_range(rdna3_vram_t* v, uint64_t size, uint64_t align, uint64_t limit, uint64_t* offset)
{
    /* Legacy: limit is an explicit upper bound (e.g. visible VRAM window). */
    if (!v || !v->ready || !offset) return RDNA3_E_INVAL;
    if (limit == 0 || limit >= v->total)
        return rdna3_vram_alloc_ex(v, size, align, RDNA3_VRAM_DOMAIN_ANY, RDNA3_VRAM_POLICY_BEST_FIT, offset);

    uint64_t saved = v->visible;
    v->visible = limit;
    int rc = rdna3_vram_alloc_ex(v, size, align, RDNA3_VRAM_DOMAIN_VISIBLE, RDNA3_VRAM_POLICY_BEST_FIT, offset);
    v->visible = saved;
    return rc;
}

static int vram_pick_candidate(const rdna3_vram_t* v, uint64_t asize, uint64_t align, uint64_t limit,
                               rdna3_vram_policy_t policy, uint32_t* out_i, uint64_t* out_aoff)
{
    int best = -1;
    uint64_t best_aoff = 0;
    uint64_t best_key = (policy == RDNA3_VRAM_POLICY_TOP_DOWN) ? 0 : UINT64_MAX;
    uint32_t best_splits = 3;

    for (uint32_t i = 0; i < v->nblocks; i++) {
        const rdna3_vram_block_t* b = &v->block[i];
        if (b->used) continue;
        if (b->offset >= limit) continue;

        uint64_t b_start = b->offset;
        uint64_t b_end = b->offset + b->size;
        if (b_end > limit) b_end = limit;
        if (b_end <= b_start) continue;

        uint64_t aoff = 0;
        int rc = align_up_u64(b_start, align, &aoff);
        if (rc) continue;
        if (aoff < b_start || aoff >= b_end) continue;
        uint64_t tail = b_end - aoff;
        if (tail < asize) continue;

        /* For top-down, place as high as possible within this free window. */
        if (policy == RDNA3_VRAM_POLICY_TOP_DOWN) {
            uint64_t top = (b_end - asize) & ~(align - 1);
            if (top < b_start || top < aoff) continue;
            aoff = top;
            tail = b_end - aoff;
            if (tail < asize) continue;
        }

        uint32_t splits = 0;
        if (aoff > b_start) splits++;
        if (asize < (b_end - aoff)) splits++;
        uint32_t splits_with_limit = splits + ((b->offset + b->size > limit) ? 1u : 0u);
        if (v->nblocks + splits_with_limit > RDNA3_VRAM_MAX_BLOCKS) continue;

        uint64_t waste = (b_end - aoff) - asize;
        int take = 0;
        if (best < 0) take = 1;
        else if (policy == RDNA3_VRAM_POLICY_BOTTOM_UP) {
            take = (aoff < best_aoff) || (aoff == best_aoff && waste < best_key);
        } else if (policy == RDNA3_VRAM_POLICY_TOP_DOWN) {
            take = (aoff > best_aoff) || (aoff == best_aoff && waste < best_key);
        } else { /* BEST_FIT */
            take = (waste < best_key) ||
                   (waste == best_key && splits_with_limit < best_splits) ||
                   (waste == best_key && splits_with_limit == best_splits && aoff < best_aoff);
        }
        if (take) {
            best = (int)i;
            best_aoff = aoff;
            best_key = (policy == RDNA3_VRAM_POLICY_BOTTOM_UP) ? waste : ((policy == RDNA3_VRAM_POLICY_TOP_DOWN) ? waste : waste);
            best_splits = splits_with_limit;
        }
    }

    if (best < 0) return RDNA3_E_NOSPC;
    *out_i = (uint32_t)best;
    *out_aoff = best_aoff;
    return RDNA3_OK;
}

int rdna3_vram_alloc_ex(rdna3_vram_t* v, uint64_t size, uint64_t align,
                        rdna3_vram_domain_t domain, rdna3_vram_policy_t policy,
                        uint64_t* offset)
{
    if (!v || !v->ready || !offset) return RDNA3_E_INVAL;
    if (!size) return RDNA3_E_INVAL;
    if (!align) align = RDNA3_VRAM_PAGE;
    if (!is_pow2(align) || align < RDNA3_VRAM_PAGE) return RDNA3_E_INVAL;
    if (policy != RDNA3_VRAM_POLICY_BEST_FIT && policy != RDNA3_VRAM_POLICY_BOTTOM_UP &&
        policy != RDNA3_VRAM_POLICY_TOP_DOWN)
        return RDNA3_E_INVAL;

    uint64_t limit = v->total;
    if (domain == RDNA3_VRAM_DOMAIN_VISIBLE) {
        if (!v->visible) return RDNA3_E_NOSPC;
        limit = v->visible;
    } else if (domain != RDNA3_VRAM_DOMAIN_ANY) {
        return RDNA3_E_INVAL;
    }
    if (limit > v->total) limit = v->total;

    uint64_t asize;
    int rc = align_up_u64(size, RDNA3_VRAM_PAGE, &asize);
    if (rc) return rc;
    if (!asize || asize > limit) return RDNA3_E_NOSPC;

    uint32_t i = 0;
    uint64_t best_aoff = 0;
    rc = vram_pick_candidate(v, asize, align, limit, policy, &i, &best_aoff);
    if (rc) return rc;

    rdna3_vram_block_t* b = &v->block[i];

    /* Split off the portion above limit if present (kept as free). */
    if (b->offset < limit && b->offset + b->size > limit) {
        uint64_t keep = limit - b->offset;
        uint64_t right = b->size - keep;
        b->size = keep;
        rc = ins_block(v, i + 1, limit, right, 0, 0);
        if (rc) return rc;
        b = &v->block[i];
    }

    /* Split: [b->offset,aoff) free, [aoff,aoff+asize) used, [aoff+asize,b_end) free */
    if (best_aoff > b->offset) {
        uint64_t left = best_aoff - b->offset;
        uint64_t right = b->size - left;
        b->size = left;
        rc = ins_block(v, i + 1, best_aoff, right, 0, 0);
        if (rc) return rc;
        i++;
        b = &v->block[i];
    }
    if (asize < b->size) {
        uint64_t right = b->size - asize;
        b->size = asize;
        rc = ins_block(v, i + 1, b->offset + asize, right, 0, 0);
        if (rc) return rc;
    }
    b->used = 1;
    b->reserved = 0;
    if (UINT64_MAX - v->used_bytes < b->size) return RDNA3_E_INVAL;
    v->used_bytes += b->size;
    v->alloc_count++;
    *offset = b->offset;
    return RDNA3_OK;
}

int rdna3_vram_free(rdna3_vram_t* v, uint64_t offset, uint64_t size)
{
    if (!v || !v->ready || !size) return RDNA3_E_INVAL;
    if ((offset | size) & (RDNA3_VRAM_PAGE - 1)) return RDNA3_E_INVAL;
    uint64_t asize;
    int rc = align_up_u64(size, RDNA3_VRAM_PAGE, &asize);
    if (rc) return rc;
    if (offset >= v->total || asize > v->total - offset) return RDNA3_E_INVAL;

    for (uint32_t i = 0; i < v->nblocks; i++) {
        rdna3_vram_block_t* b = &v->block[i];
        if (b->offset == offset && b->size == asize) {
            if (!b->used) return RDNA3_E_NOENT; /* nothing allocated here (double free) */
            if (b->reserved) return RDNA3_E_INVAL;
            b->used = 0;
            b->reserved = 0;
            if (v->used_bytes >= asize) v->used_bytes -= asize;
            else v->used_bytes = 0;
            if (v->alloc_count) v->alloc_count--;
            merge_free(v, i);
            return RDNA3_OK;
        }
    }
    return RDNA3_E_NOENT;
}

uint32_t rdna3_vram_defragment(rdna3_vram_t* v)
{
    uint32_t merged = 0;
    if (!v || !v->ready) return 0;
    for (uint32_t i = 0; i + 1 < v->nblocks; ) {
        rdna3_vram_block_t* a = &v->block[i];
        rdna3_vram_block_t* b = &v->block[i + 1];
        if (!a->used && !b->used && a->offset + a->size == b->offset &&
            UINT64_MAX - a->size >= b->size) {
            a->size += b->size;
            del_block(v, i + 1);
            merged++;
            continue; /* re-check same i against new neighbor */
        }
        i++;
    }
    return merged;
}

void rdna3_vram_get_stats(const rdna3_vram_t* v, rdna3_vram_stats_t* out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!v || !v->ready) return;
    out->total = v->total;
    out->visible = v->visible;
    out->used_bytes = v->used_bytes;
    out->free_bytes = (v->used_bytes <= v->total) ? (v->total - v->used_bytes) : 0;
    out->alloc_count = v->alloc_count;
    out->block_count = v->nblocks;
    for (uint32_t i = 0; i < v->nblocks; i++) {
        const rdna3_vram_block_t* b = &v->block[i];
        if (!b->used) {
            out->free_fragments++;
            if (b->size > out->largest_free) out->largest_free = b->size;
        } else if (b->reserved) {
            out->reserved_count++;
        }
    }
}

/* ---- layout / reservation accounting ---- */


const char* rdna3_vram_region_kind_name(rdna3_vram_region_kind_t kind)
{
    switch (kind) {
    case RDNA3_VRAM_REGION_FIRMWARE:     return "firmware";
    case RDNA3_VRAM_REGION_SCRATCH:      return "scratch";
    case RDNA3_VRAM_REGION_SCANOUT:      return "scanout";
    case RDNA3_VRAM_REGION_PSP_STAGING:  return "psp_staging";
    case RDNA3_VRAM_REGION_GART:         return "gart";
    case RDNA3_VRAM_REGION_USER_RESERVED:return "reserved";
    default:                             return "unknown";
    }
}

void rdna3_vram_layout_init(rdna3_vram_layout_t* l, uint64_t vram_size, uint64_t visible_size,
                            uint64_t fb_offset, uint64_t gart_start, uint64_t gart_end)
{
    if (!l) return;
    memset(l, 0, sizeof(*l));
    l->vram_size = vram_size;
    l->visible_size = visible_size;
    l->fb_offset = fb_offset;
    l->gart_start = gart_start;
    l->gart_end = gart_end;
}

void rdna3_vram_layout_remove_kind(rdna3_vram_layout_t* l, rdna3_vram_region_kind_t kind,
                                   uint8_t id, int match_id)
{
    if (!l) return;
    for (uint32_t i = 0; i < l->count; ) {
        if (l->region[i].kind == (uint8_t)kind && (!match_id || l->region[i].id == id)) {
            if (i + 1 < l->count)
                memmove(&l->region[i], &l->region[i + 1], (l->count - i - 1) * sizeof(l->region[0]));
            l->count--;
            continue;
        }
        i++;
    }
}

int rdna3_vram_layout_add(rdna3_vram_layout_t* l, uint64_t offset, uint64_t size,
                          rdna3_vram_region_kind_t kind, uint8_t id)
{
    if (!l || !size) return RDNA3_E_INVAL;
    if (kind != RDNA3_VRAM_REGION_GART) {
        if (offset > UINT64_MAX - size) return RDNA3_E_INVAL;
        /* VRAM-backed regions must be within VRAM. */
        if (l->vram_size && (offset >= l->vram_size || size > l->vram_size - offset))
            return RDNA3_E_INVAL;
    } else {
        if (offset > UINT64_MAX - size) return RDNA3_E_INVAL;
    }

    /* Merge/accept idempotent exact or fully-covered existing region of same kind. */
    for (uint32_t i = 0; i < l->count; i++) {
        rdna3_vram_region_t* r = &l->region[i];
        if (r->kind != (uint8_t)kind) continue;
        uint64_t r_end = r->offset + r->size;
        uint64_t end = offset + size;
        if (offset >= r->offset && end <= r_end) return RDNA3_OK; /* already covered */
    }

    if (l->count >= RDNA3_VRAM_MAX_REGIONS) return RDNA3_E_NOSPC;
    rdna3_vram_region_t* r = &l->region[l->count++];
    r->offset = offset;
    r->size = size;
    r->kind = (uint8_t)kind;
    r->id = id;
    return RDNA3_OK;
}

static int ranges_overlap(uint64_t a_off, uint64_t a_size, uint64_t b_off, uint64_t b_size)
{
    uint64_t a_end = a_off + a_size;
    uint64_t b_end = b_off + b_size;
    return a_off < b_end && b_off < a_end;
}

int rdna3_vram_layout_check(const rdna3_vram_layout_t* l, uint64_t offset, uint64_t size,
                            rdna3_vram_region_t* conflict)
{
    if (conflict) memset(conflict, 0, sizeof(*conflict));
    if (!l || !size) return RDNA3_E_INVAL;
    if (offset > UINT64_MAX - size) return RDNA3_E_INVAL;
    if (l->vram_size && (offset >= l->vram_size || size > l->vram_size - offset))
        return RDNA3_E_INVAL;

    for (uint32_t i = 0; i < l->count; i++) {
        const rdna3_vram_region_t* r = &l->region[i];
        if (r->kind == (uint8_t)RDNA3_VRAM_REGION_GART) continue; /* GPU VA space, not VRAM */
        if (!r->size) continue;
        if (ranges_overlap(offset, size, r->offset, r->size)) {
            if (conflict) *conflict = *r;
            return RDNA3_E_NOSPC;
        }
    }
    return RDNA3_OK;
}

int rdna3_vram_layout_check_visible(const rdna3_vram_layout_t* l, uint64_t offset, uint64_t size,
                                    rdna3_vram_region_t* conflict)
{
    if (conflict) memset(conflict, 0, sizeof(*conflict));
    if (!l || !size) return RDNA3_E_INVAL;
    if (offset > UINT64_MAX - size) return RDNA3_E_INVAL;
    if (!l->visible_size || offset >= l->visible_size || size > l->visible_size - offset)
        return RDNA3_E_INVAL;
    return rdna3_vram_layout_check(l, offset, size, conflict);
}

