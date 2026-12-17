/* Minimal physical VRAM allocator for RDNA3.
 * Manages VRAM offsets (0..size) with page granularity. Reserved ranges
 * (firmware/VBIOS, framebuffer/scanout, scratch, ring buffers) are carved
 * out at init and cannot be allocated. */
#ifndef RDNA3_VRAM_H
#define RDNA3_VRAM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_VRAM_PAGE        4096ull
#define RDNA3_VRAM_MAX_BLOCKS  128u

typedef struct {
    uint64_t offset;
    uint64_t size;
    uint8_t  used;      /* 1 = allocated or reserved */
    uint8_t  reserved;  /* 1 = reserved, cannot be freed by rdna3_vram_free */
} rdna3_vram_block_t;

typedef struct {
    uint64_t total;
    uint64_t visible;   /* bytes CPU-visible through BAR0 */
    uint64_t used_bytes;
    uint32_t nblocks;
    uint8_t  ready;
    rdna3_vram_block_t block[RDNA3_VRAM_MAX_BLOCKS];
} rdna3_vram_t;

int  rdna3_vram_init(rdna3_vram_t* v, uint64_t total, uint64_t visible);
/* Reserve [offset, offset+size). Must be called before allocations. */
int  rdna3_vram_reserve(rdna3_vram_t* v, uint64_t offset, uint64_t size);
/* Allocate `size` bytes aligned to `align` (power of two, >= page). Returns offset. */
int  rdna3_vram_alloc(rdna3_vram_t* v, uint64_t size, uint64_t align, uint64_t* offset);
/* Free a previous allocation. Reserved ranges cannot be freed. */
int  rdna3_vram_free(rdna3_vram_t* v, uint64_t offset, uint64_t size);
void rdna3_vram_fini(rdna3_vram_t* v);

static inline uint64_t rdna3_vram_free_bytes(const rdna3_vram_t* v)
{
    return v && v->ready && v->used_bytes <= v->total ? v->total - v->used_bytes : 0;
}

#ifdef __cplusplus
}
#endif
#endif
