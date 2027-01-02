#include <assert.h>
#include <stdio.h>
#include "rdna3_addrlib.h"

static void test_formats_and_alignments(void) {
    uint32_t bw,bh,bb;
    assert(rdna3_addrlib_format_bpp(RDNA3_FMT_BGRA8_UNORM,&bw,&bh,&bb)==32 && bw==1 && bh==1 && bb==4);
    assert(rdna3_addrlib_format_bpp(RDNA3_FMT_RGBA16_FLOAT,&bw,&bh,&bb)==64 && bb==8);
    assert(rdna3_addrlib_format_bpp(RDNA3_FMT_DEPTH32_FLOAT,&bw,&bh,&bb)==32 && bb==4);
    assert(rdna3_addrlib_format_bpp(RDNA3_FMT_BC1,&bw,&bh,&bb)==4 && bw==4 && bh==4 && bb==8);
    assert(rdna3_addrlib_format_bpp(RDNA3_FMT_BC7,&bw,&bh,&bb)==8 && bw==4 && bh==4 && bb==16);
    printf("addrlib: formats OK\n");
}

static void test_linear_layout(void) {
    rdna3_surface_desc_t d = {0};
    rdna3_surface_layout_t l = {0};
    d.width=1920; d.height=1080; d.depth=1; d.levels=1; d.format=RDNA3_FMT_BGRA8_UNORM; d.swizzle=RDNA3_SW_LINEAR;
    assert(rdna3_addrlib_compute(&d, &l) == 0);
    assert(l.pitch_bytes >= 1920*4);
    assert((l.pitch_bytes % 256) == 0);
    assert(l.size >= l.pitch_bytes * 1080);
    uint64_t a00 = rdna3_addrlib_addr(&l,&d,0,0,0);
    uint64_t a10 = rdna3_addrlib_addr(&l,&d,1,0,0);
    uint64_t a01 = rdna3_addrlib_addr(&l,&d,0,1,0);
    assert(a00 == 0);
    assert(a10 == 4);
    assert(a01 == l.pitch_bytes);
    printf("addrlib: linear OK\n");
}

static void test_swizzle_64kb_and_mips(void) {
    rdna3_surface_desc_t d = {0};
    rdna3_surface_layout_t l = {0};
    d.width=512; d.height=512; d.depth=1; d.levels=4; d.format=RDNA3_FMT_RGBA16_FLOAT; d.swizzle=RDNA3_SW_64KB_S_X;
    assert(rdna3_addrlib_compute(&d, &l) == 0);
    assert((l.pitch_bytes % 256) == 0);
    assert((l.slice_bytes % 65536) == 0);
    assert(l.size >= l.slice_bytes);

    uint64_t a0 = rdna3_addrlib_addr(&l,&d,0,0,0);
    uint64_t a1 = rdna3_addrlib_addr(&l,&d,16,0,0); /* different 256B column */
    assert(a0 != UINT64_MAX && a1 != UINT64_MAX);
    assert(a0 != a1);

    /* mip 1 starts after mip0 slice */
    uint64_t m1 = rdna3_addrlib_addr(&l,&d,0,0,1);
    assert(m1 >= l.slice_bytes);
    printf("addrlib: swizzle+mips OK\n");
}

static void test_dcc_offsets_bc(void) {
    rdna3_surface_desc_t d = {0};
    rdna3_surface_layout_t l = {0};
    d.width=1024; d.height=1024; d.depth=1; d.levels=1; d.format=RDNA3_FMT_BC7; d.swizzle=RDNA3_SW_64KB_R_X; d.dcc=1;
    assert(rdna3_addrlib_compute(&d, &l) == 0);
    assert(l.block_w==4 && l.block_h==4 && l.block_bytes==16);
    assert(l.dcc_offset != 0);
    assert(l.dcc_size != 0);
    assert((l.dcc_offset % 4096) == 0);
    assert((l.dcc_size % 4096) == 0);
    assert(l.size == l.dcc_offset + l.dcc_size);
    uint64_t a = rdna3_addrlib_addr(&l,&d,128,64,0);
    assert(a < l.dcc_offset);
    printf("addrlib: dcc+bc7 OK\n");
}

int main(void) {
    rdna3_surface_desc_t d = {0};
    rdna3_surface_layout_t l = {0};
    d.width = 65; d.height = 2; d.depth = 1;
    d.format = RDNA3_FMT_BGRA8_UNORM;
    d.swizzle = RDNA3_SW_64KB_R_X;
    assert(!rdna3_addrlib_compute(&d, &l));
    assert(l.slice_bytes == 131072);
    assert(rdna3_addrlib_addr(&l, &d, 64, 0, 0) == 65536);
    assert(rdna3_addrlib_addr(&l, &d, 64, 0, 32) == UINT64_MAX);
    d.levels = 33;
    assert(rdna3_addrlib_compute(&d, &l) != 0);
    d.levels = 1;
    d.width = d.height = UINT32_MAX;
    assert(rdna3_addrlib_compute(&d, &l) != 0);
    test_formats_and_alignments();
    test_linear_layout();
    test_swizzle_64kb_and_mips();
    test_dcc_offsets_bc();
    printf("addrlib: OK\n");
    return 0;
}
