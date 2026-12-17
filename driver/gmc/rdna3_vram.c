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
    while (i + 1 < v->nblocks) {
        rdna3_vram_block_t* a = &v->block[i];
        rdna3_vram_block_t* b = &v->block[i + 1];
        if (a->used || b->used) break;
        if (a->offset + a->size != b->offset) break;
        a->size += b->size;
        del_block(v, i + 1);
    }
    if (i > 0) {
        rdna3_vram_block_t* a = &v->block[i - 1];
        rdna3_vram_block_t* b = &v->block[i];
        if (!a->used && !b->used && a->offset + a->size == b->offset) {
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
            /* Already reserved/allocated; allow idempotent exact reserved match. */
            if (b->reserved && offset >= b->offset && end <= b_end) return RDNA3_OK;
            return RDNA3_E_NOSPC;
        }
        /* Split free block around [offset,end). */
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
        v->used_bytes += b->size;
        return RDNA3_OK;
    }
    return RDNA3_E_NOSPC;
}

int rdna3_vram_alloc(rdna3_vram_t* v, uint64_t size, uint64_t align, uint64_t* offset)
{
    if (!v || !v->ready || !offset) return RDNA3_E_INVAL;
    if (!size) return RDNA3_E_INVAL;
    if (!align) align = RDNA3_VRAM_PAGE;
    if (!is_pow2(align) || align < RDNA3_VRAM_PAGE) return RDNA3_E_INVAL;

    uint64_t asize;
    int rc = align_up_u64(size, RDNA3_VRAM_PAGE, &asize);
    if (rc) return rc;

    for (uint32_t i = 0; i < v->nblocks; i++) {
        rdna3_vram_block_t* b = &v->block[i];
        if (b->used) continue;
        uint64_t aoff;
        rc = align_up_u64(b->offset, align, &aoff);
        if (rc) continue;
        if (aoff < b->offset) continue;
        uint64_t b_end = b->offset + b->size;
        if (aoff >= b_end) continue;
        uint64_t tail = b_end - aoff;
        if (tail < asize) continue;

        /* Split: [b->offset,aoff) free, [aoff,aoff+asize) used, [aoff+asize,b_end) free */
        if (aoff > b->offset) {
            uint64_t left = aoff - b->offset;
            uint64_t right = b_end - aoff;
            b->size = left;
            rc = ins_block(v, i + 1, aoff, right, 0, 0);
            if (rc) return rc;
            i++;
            b = &v->block[i];
            b_end = b->offset + b->size;
        }
        if (asize < b->size) {
            uint64_t right = b->size - asize;
            b->size = asize;
            rc = ins_block(v, i + 1, b->offset + asize, right, 0, 0);
            if (rc) return rc;
        }
        b->used = 1;
        b->reserved = 0;
        v->used_bytes += b->size;
        *offset = b->offset;
        return RDNA3_OK;
    }
    return RDNA3_E_NOSPC;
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
            if (!b->used || b->reserved) return RDNA3_E_INVAL;
            b->used = 0;
            b->reserved = 0;
            v->used_bytes -= asize;
            merge_free(v, i);
            return RDNA3_OK;
        }
    }
    return RDNA3_E_NOENT;
}
