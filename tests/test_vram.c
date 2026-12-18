#include <assert.h>
#include <stdio.h>
#include "rdna3_vram.h"
#include "rdna3_core.h"

static void test_basic_align_and_free(void)
{
    rdna3_vram_t v;
    uint64_t a = 0, b = 0, c = 0;
    assert(rdna3_vram_init(&v, 256ull << 20, 128ull << 20) == RDNA3_OK);
    assert(rdna3_vram_alloc(&v, 4096, 4096, &a) == RDNA3_OK);
    assert((a % 4096) == 0);
    assert(rdna3_vram_alloc(&v, 8192, 1ull << 20, &b) == RDNA3_OK);
    assert((b % (1ull << 20)) == 0);
    assert(b >= a + 4096);
    assert(rdna3_vram_alloc(&v, 4096, 4096, &c) == RDNA3_OK);
    assert(c != a && c != b);
    assert(rdna3_vram_free(&v, a, 4096) == RDNA3_OK);
    assert(rdna3_vram_free(&v, b, 8192) == RDNA3_OK);
    assert(rdna3_vram_free(&v, c, 4096) == RDNA3_OK);
    assert(v.used_bytes == 0);
    rdna3_vram_fini(&v);
}

static void test_fragmentation(void)
{
    rdna3_vram_t v;
    uint64_t a=0,b=0,c=0,d=0;
    /* Pool is exactly four 64KB blocks so that no free tail hides the fragmentation. */
    assert(rdna3_vram_init(&v, 256ull << 10, 256ull << 10) == RDNA3_OK);
    /* four 64KB blocks */
    assert(rdna3_vram_alloc(&v, 64ull << 10, 64ull << 10, &a) == RDNA3_OK);
    assert(rdna3_vram_alloc(&v, 64ull << 10, 64ull << 10, &b) == RDNA3_OK);
    assert(rdna3_vram_alloc(&v, 64ull << 10, 64ull << 10, &c) == RDNA3_OK);
    assert(rdna3_vram_alloc(&v, 64ull << 10, 64ull << 10, &d) == RDNA3_OK);
    /* free alternating to create fragmentation */
    assert(rdna3_vram_free(&v, a, 64ull << 10) == RDNA3_OK);
    assert(rdna3_vram_free(&v, c, 64ull << 10) == RDNA3_OK);
    /* big contiguous alloc should fail (fragmented) */
    uint64_t big = 0;
    assert(rdna3_vram_alloc(&v, 128ull << 10, 4096, &big) == RDNA3_E_NOSPC);
    /* two small allocs fit in holes */
    uint64_t x=0,y=0;
    assert(rdna3_vram_alloc(&v, 64ull << 10, 64ull << 10, &x) == RDNA3_OK);
    assert(rdna3_vram_alloc(&v, 64ull << 10, 64ull << 10, &y) == RDNA3_OK);
    assert((x == a && y == c) || (x == c && y == a));
    /* free all and ensure coalescing allows big alloc */
    assert(rdna3_vram_free(&v, b, 64ull << 10) == RDNA3_OK);
    assert(rdna3_vram_free(&v, d, 64ull << 10) == RDNA3_OK);
    assert(rdna3_vram_free(&v, x, 64ull << 10) == RDNA3_OK);
    assert(rdna3_vram_free(&v, y, 64ull << 10) == RDNA3_OK);
    assert(rdna3_vram_alloc(&v, 256ull << 10, 4096, &big) == RDNA3_OK);
    assert(rdna3_vram_free(&v, big, 256ull << 10) == RDNA3_OK);
    rdna3_vram_fini(&v);
}

static void test_oom_and_size_checks(void)
{
    rdna3_vram_t v;
    uint64_t o = 0;
    assert(rdna3_vram_init(&v, 1ull << 20, 1ull << 20) == RDNA3_OK);
    assert(rdna3_vram_alloc(&v, 0, 4096, &o) == RDNA3_E_INVAL);
    assert(rdna3_vram_alloc(&v, 4096, 3, &o) == RDNA3_E_INVAL); /* non power-of-two */
    assert(rdna3_vram_alloc(&v, 4096, 1024, &o) == RDNA3_E_INVAL); /* align < page */
    assert(rdna3_vram_alloc(&v, (2ull << 20), 4096, &o) == RDNA3_E_NOSPC);
    assert(rdna3_vram_alloc(&v, 1ull << 20, 4096, &o) == RDNA3_OK);
    assert(rdna3_vram_alloc(&v, 4096, 4096, &o) == RDNA3_E_NOSPC);
    assert(rdna3_vram_free(&v, 0, 1ull << 20) == RDNA3_OK);
    /* bad free */
    assert(rdna3_vram_free(&v, 0, 1ull << 20) == RDNA3_E_NOENT);
    rdna3_vram_fini(&v);
}

static void test_reserved_ranges(void)
{
    rdna3_vram_t v;
    uint64_t o = 0;
    assert(rdna3_vram_init(&v, 16ull << 20, 8ull << 20) == RDNA3_OK);
    /* reserve firmware/VBIOS prefix and a scanout range */
    assert(rdna3_vram_reserve(&v, 0, 1ull << 20) == RDNA3_OK);
    assert(rdna3_vram_reserve(&v, 4ull << 20, 2ull << 20) == RDNA3_OK); /* scanout */
    /* cannot allocate overlapping reserved area */
    assert(rdna3_vram_alloc(&v, 2ull << 20, 1ull << 20, &o) == RDNA3_OK);
    assert(o >= (1ull << 20)); /* must not be in 0..1MB */
    assert(!(o < (6ull << 20) && o + (2ull << 20) > (4ull << 20))); /* no overlap with scanout */
    /* explicit alloc that would land in reserved start is pushed up by alignment/search */
    uint64_t a = 0;
    assert(rdna3_vram_alloc(&v, 1ull << 20, 1ull << 20, &a) == RDNA3_OK);
    assert(a != 0);
    assert(!(a < (1ull << 20)));
    assert(!(a < (6ull << 20) && a + (1ull << 20) > (4ull << 20)));
    /* reserved cannot be freed */
    assert(rdna3_vram_free(&v, 0, 1ull << 20) == RDNA3_E_INVAL);
    /* reserving overlap with allocated/reserved fails */
    assert(rdna3_vram_reserve(&v, o, 4096) == RDNA3_E_NOSPC);
    rdna3_vram_fini(&v);
}


static void test_layout_boundaries_nested_and_alignment(void)
{
    rdna3_vram_layout_t l;
    rdna3_vram_region_t c;

    rdna3_vram_layout_init(&l, 16ull << 20, 12ull << 20, 0x800000000ull, 0x100000000ull, 0x1001fffffull);
    assert(rdna3_vram_layout_add(&l, 0, 1ull << 20, RDNA3_VRAM_REGION_FIRMWARE, 0) == RDNA3_OK);
    assert(rdna3_vram_layout_add(&l, 4ull << 20, 1ull << 20, RDNA3_VRAM_REGION_SCANOUT, 0) == RDNA3_OK);
    assert(rdna3_vram_layout_add(&l, 8ull << 20, 0x1000, RDNA3_VRAM_REGION_SCRATCH, 0) == RDNA3_OK);

    /* Boundary: touching is allowed (half-open ranges). */
    assert(rdna3_vram_layout_check(&l, 1ull << 20, (3ull << 20), &c) == RDNA3_OK); /* ends at scanout start */
    assert(rdna3_vram_layout_check(&l, 5ull << 20, (3ull << 20), &c) == RDNA3_OK); /* starts at scanout end */

    /* Boundary intersection: one byte/page into reserved region. */
    assert(rdna3_vram_layout_check(&l, (1ull << 20) - 0x1000, 0x2000, &c) == RDNA3_E_NOSPC);
    assert(c.kind == RDNA3_VRAM_REGION_FIRMWARE);
    assert(rdna3_vram_layout_check(&l, (5ull << 20) - 0x1000, 0x2000, &c) == RDNA3_E_NOSPC);
    assert(c.kind == RDNA3_VRAM_REGION_SCANOUT);

    /* Fully nested inside reserved range. */
    assert(rdna3_vram_layout_check(&l, 4ull << 20, 0x1000, &c) == RDNA3_E_NOSPC);
    assert(c.kind == RDNA3_VRAM_REGION_SCANOUT);
    assert(rdna3_vram_layout_check(&l, (4ull << 20) + 0x10000, 0x1000, &c) == RDNA3_E_NOSPC);

    /* Reserved range fully nested inside queried range. */
    assert(rdna3_vram_layout_check(&l, (4ull << 20) - 0x1000, (1ull << 20) + 0x2000, &c) == RDNA3_E_NOSPC);
    assert(c.kind == RDNA3_VRAM_REGION_SCANOUT);

    /* Alignment / bounds: visible window is enforced by check_visible. */
    assert(rdna3_vram_layout_check_visible(&l, 1ull << 20, 0x1000, &c) == RDNA3_OK);
    assert(rdna3_vram_layout_check_visible(&l, 8ull << 20, 0x1000, &c) == RDNA3_E_NOSPC); /* scratch, also visible but reserved */
    assert(rdna3_vram_layout_check_visible(&l, 15ull << 20, 0x200000, &c) == RDNA3_E_INVAL); /* outside visible BAR0 */

    /* GART region is recorded but must not conflict with VRAM offset checks. */
    assert(rdna3_vram_layout_check(&l, 0x200000, 0x1000, &c) == RDNA3_OK);

    /* Out-of-bounds / overflow are invalid. */
    assert(rdna3_vram_layout_check(&l, 16ull << 20, 0x1000, &c) == RDNA3_E_INVAL);
    assert(rdna3_vram_layout_check(&l, UINT64_MAX - 0x10, 0x100, &c) == RDNA3_E_INVAL);
}

static void test_layout_active_scanout_and_psp(void)
{
    rdna3_vram_layout_t l;
    rdna3_vram_region_t c;
    uint64_t scanout_off = 2ull << 20;
    uint64_t scanout_size = 1920ull * 1080ull * 4ull;
    uint64_t scanout_size_aligned = (scanout_size + 0xFFF) & ~0xFFFull;

    rdna3_vram_layout_init(&l, 256ull << 20, 256ull << 20, 0, 0, 0);
    assert(rdna3_vram_layout_add(&l, 0, 1ull << 20, RDNA3_VRAM_REGION_FIRMWARE, 0) == RDNA3_OK);
    assert(rdna3_vram_layout_add(&l, scanout_off, scanout_size_aligned, RDNA3_VRAM_REGION_SCANOUT, 2) == RDNA3_OK);

    /* Active scanout surface is protected. */
    assert(rdna3_vram_layout_check(&l, scanout_off, 0x1000, &c) == RDNA3_E_NOSPC && c.kind == RDNA3_VRAM_REGION_SCANOUT && c.id == 2);
    assert(rdna3_vram_layout_check(&l, scanout_off + scanout_size_aligned - 0x1000, 0x1000, &c) == RDNA3_E_NOSPC);
    /* Just after scanout is free. */
    assert(rdna3_vram_layout_check(&l, scanout_off + scanout_size_aligned, 0x1000, &c) == RDNA3_OK);

    /* PSP staging reservation blocks placement and is reported clearly. */
    assert(rdna3_vram_layout_add(&l, 16ull << 20, 1ull << 20, RDNA3_VRAM_REGION_PSP_STAGING, 0) == RDNA3_OK);
    assert(rdna3_vram_layout_check_visible(&l, 16ull << 20, 0x4000, &c) == RDNA3_E_NOSPC);
    assert(c.kind == RDNA3_VRAM_REGION_PSP_STAGING);

    /* Idempotent same-kind covered range is accepted. */
    assert(rdna3_vram_layout_add(&l, 16ull << 20, 0x1000, RDNA3_VRAM_REGION_PSP_STAGING, 0) == RDNA3_OK);
}

int main(void)
{
    test_basic_align_and_free();
    test_fragmentation();
    test_oom_and_size_checks();
    test_reserved_ranges();
    test_layout_boundaries_nested_and_alignment();
    test_layout_active_scanout_and_psp();
    puts("vram: OK");
    return 0;
}
