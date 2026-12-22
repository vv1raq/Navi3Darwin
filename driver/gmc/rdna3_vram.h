/* Minimal physical VRAM allocator for RDNA3.
 * Manages VRAM offsets (0..size) with page granularity. Reserved ranges
 * (firmware/VBIOS, framebuffer/scanout, scratch, ring buffers) are carved
 * out at init and cannot be allocated.
 *
 * Also provides the single source of truth for VRAM reserved-region
 * accounting (rdna3_vram_layout_t): aperture/size, PSP staging, GART/system
 * reserved ranges, active DCN scanout surfaces, and scratch page. */
#ifndef RDNA3_VRAM_H
#define RDNA3_VRAM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_VRAM_PAGE        4096ull
#define RDNA3_VRAM_RESERVED_PREFIX (1ull << 20) /* VBIOS/FB handoff guard region */
#define RDNA3_VRAM_MAX_BLOCKS  2048u
#define RDNA3_VRAM_MAX_REGIONS 64u

typedef enum {
    RDNA3_VRAM_DOMAIN_ANY = 0,      /* any VRAM */
    RDNA3_VRAM_DOMAIN_VISIBLE = 1,  /* BAR0-visible VRAM only (CPU/scanout) */
} rdna3_vram_domain_t;

typedef enum {
    RDNA3_VRAM_POLICY_BEST_FIT = 0, /* smallest waste (default, less fragmentation) */
    RDNA3_VRAM_POLICY_BOTTOM_UP = 1,/* lowest address first */
    RDNA3_VRAM_POLICY_TOP_DOWN = 2, /* highest address first (within domain limit) */
} rdna3_vram_policy_t;

typedef struct {
    uint64_t total;
    uint64_t visible;
    uint64_t used_bytes;
    uint64_t free_bytes;
    uint64_t largest_free;
    uint32_t alloc_count;
    uint32_t reserved_count;
    uint32_t free_fragments;
    uint32_t block_count;
} rdna3_vram_stats_t;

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
    uint32_t alloc_count; /* number of active (non-reserved) allocations */
    uint8_t  ready;
    rdna3_vram_block_t block[RDNA3_VRAM_MAX_BLOCKS];
} rdna3_vram_t;

/* Named VRAM/system region kinds for the reservation layout. */
typedef enum {
    RDNA3_VRAM_REGION_FIRMWARE = 1, /* VBIOS / firmware handoff prefix */
    RDNA3_VRAM_REGION_SCRATCH,      /* GMC system-aperture scratch/default page */
    RDNA3_VRAM_REGION_SCANOUT,      /* active DCN scanout surface (id = pipe) */
    RDNA3_VRAM_REGION_PSP_STAGING,  /* PSP SOS firmware staging window */
    RDNA3_VRAM_REGION_GART,         /* GART / system-reserved GPU VA aperture */
    RDNA3_VRAM_REGION_USER_RESERVED /* caller-supplied reserved VRAM range */
} rdna3_vram_region_kind_t;

typedef struct {
    uint64_t offset; /* VRAM offset, or GPU VA for GART */
    uint64_t size;
    uint8_t  kind;   /* rdna3_vram_region_kind_t */
    uint8_t  id;     /* pipe/slot/index, 0 if N/A */
} rdna3_vram_region_t;

/* Single source of truth for VRAM aperture and reserved regions. */
typedef struct rdna3_vram_layout {
    uint64_t vram_size;      /* total VRAM bytes */
    uint64_t visible_size;   /* BAR0-visible bytes */
    uint64_t fb_offset;      /* MC address of VRAM offset 0 */
    uint64_t gart_start;     /* GPU VA, inclusive */
    uint64_t gart_end;       /* GPU VA, inclusive; 0/0 when not configured */
    uint32_t count;
    rdna3_vram_region_t region[RDNA3_VRAM_MAX_REGIONS];
} rdna3_vram_layout_t;

int  rdna3_vram_init(rdna3_vram_t* v, uint64_t total, uint64_t visible);
/* Reserve [offset, offset+size). Must be called before allocations. */
int  rdna3_vram_reserve(rdna3_vram_t* v, uint64_t offset, uint64_t size);
/* Allocate `size` bytes aligned to `align` (power of two, >= page). Returns offset. */
int  rdna3_vram_alloc(rdna3_vram_t* v, uint64_t size, uint64_t align, uint64_t* offset);
/* Allocate within [0, limit). limit==0 means no explicit limit (whole VRAM). */
int  rdna3_vram_alloc_range(rdna3_vram_t* v, uint64_t size, uint64_t align, uint64_t limit, uint64_t* offset);
/* Allocate with explicit domain/policy. Domain constrains to visible VRAM when requested.
 * Policy controls placement (best-fit/bottom-up/top-down). */
int  rdna3_vram_alloc_ex(rdna3_vram_t* v, uint64_t size, uint64_t align,
                         rdna3_vram_domain_t domain, rdna3_vram_policy_t policy,
                         uint64_t* offset);
/* Free a previous allocation. Reserved ranges cannot be freed. */
int  rdna3_vram_free(rdna3_vram_t* v, uint64_t offset, uint64_t size);
/* Coalesce adjacent free blocks. Returns number of merged blocks (0 if none). */
uint32_t rdna3_vram_defragment(rdna3_vram_t* v);
/* Snapshot allocator stats/fragmentation counters. */
void rdna3_vram_get_stats(const rdna3_vram_t* v, rdna3_vram_stats_t* out);
void rdna3_vram_fini(rdna3_vram_t* v);

static inline uint64_t rdna3_vram_free_bytes(const rdna3_vram_t* v)
{
    return v && v->ready && v->used_bytes <= v->total ? v->total - v->used_bytes : 0;
}

/* Largest contiguous free span (page-aligned). Useful for fragmentation diagnostics. */
static inline uint64_t rdna3_vram_largest_free(const rdna3_vram_t* v)
{
    uint64_t best = 0;
    if (!v || !v->ready) return 0;
    for (uint32_t i = 0; i < v->nblocks; i++) {
        const rdna3_vram_block_t* b = &v->block[i];
        if (!b->used && b->size > best) best = b->size;
    }
    return best;
}

/* Count free fragments (useful for fragmentation/limit diagnostics). */
static inline uint32_t rdna3_vram_free_fragments(const rdna3_vram_t* v)
{
    uint32_t n = 0;
    if (!v || !v->ready) return 0;
    for (uint32_t i = 0; i < v->nblocks; i++)
        if (!v->block[i].used) n++;
    return n;
}

/* ---- layout / reservation accounting ---- */

void rdna3_vram_layout_init(rdna3_vram_layout_t* l, uint64_t vram_size, uint64_t visible_size,
                            uint64_t fb_offset, uint64_t gart_start, uint64_t gart_end);
/* Record a reserved VRAM region. Offsets/sizes are page-rounded up as needed for
 * VRAM-backed kinds except PSP staging which keeps the exact byte range (the
 * caller may require sub-page alignment constraints). Returns RDNA3_E_NOSPC when
 * the table is full, RDNA3_E_INVAL on bad range. */
int  rdna3_vram_layout_add(rdna3_vram_layout_t* l, uint64_t offset, uint64_t size,
                           rdna3_vram_region_kind_t kind, uint8_t id);
/* Remove all regions of `kind` (and optionally matching id when match_id!=0). */
void rdna3_vram_layout_remove_kind(rdna3_vram_layout_t* l, rdna3_vram_region_kind_t kind,
                                   uint8_t id, int match_id);

/* Check that [offset, offset+size) is inside VRAM and does not overlap any
 * recorded reserved VRAM region. GART regions are not treated as VRAM overlaps.
 * On conflict returns RDNA3_E_NOSPC and fills *conflict if non-NULL.
 * Returns RDNA3_E_INVAL for bad args/overflow/out-of-bounds. */
int  rdna3_vram_layout_check(const rdna3_vram_layout_t* l, uint64_t offset, uint64_t size,
                             rdna3_vram_region_t* conflict);
/* Like layout_check but also requires the range to fit inside the visible BAR0 window. */
int  rdna3_vram_layout_check_visible(const rdna3_vram_layout_t* l, uint64_t offset, uint64_t size,
                                     rdna3_vram_region_t* conflict);

/* Human-readable name for a region kind (never NULL). */
const char* rdna3_vram_region_kind_name(rdna3_vram_region_kind_t kind);

#ifdef __cplusplus
}
#endif
#endif
