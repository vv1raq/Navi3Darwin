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
    assert(rdna3_vram_init(&v, 1ull << 20, 1ull << 20) == RDNA3_OK);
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

int main(void)
{
    test_basic_align_and_free();
    test_fragmentation();
    test_oom_and_size_checks();
    test_reserved_ranges();
    puts("vram: OK");
    return 0;
}
