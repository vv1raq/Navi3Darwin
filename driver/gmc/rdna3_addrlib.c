#include "rdna3_addrlib.h"
#include <string.h>

uint64_t rdna3_addrlib_align_up_u64(uint64_t v, uint64_t a) {
    if (a == 0) return v;
    return (v + (a - 1)) & ~(a - 1);
}

uint32_t rdna3_addrlib_format_bpp(rdna3_surface_format_t fmt, uint32_t* block_w, uint32_t* block_h, uint32_t* block_bytes) {
    uint32_t bw=1,bh=1,bb=0,bpp=0;
    switch (fmt) {
        case RDNA3_FMT_BGRA8_UNORM:   bw=1; bh=1; bb=4; bpp=32; break;
        case RDNA3_FMT_RGBA16_FLOAT:  bw=1; bh=1; bb=8; bpp=64; break;
        case RDNA3_FMT_DEPTH32_FLOAT: bw=1; bh=1; bb=4; bpp=32; break;
        case RDNA3_FMT_BC1: bw=4; bh=4; bb=8;  bpp=4;  break;
        case RDNA3_FMT_BC3: bw=4; bh=4; bb=16; bpp=8;  break;
        case RDNA3_FMT_BC5: bw=4; bh=4; bb=16; bpp=8;  break;
        case RDNA3_FMT_BC7: bw=4; bh=4; bb=16; bpp=8;  break;
        default: return 0;
    }
    if (block_w) *block_w = bw;
    if (block_h) *block_h = bh;
    if (block_bytes) *block_bytes = bb;
    return bpp;
}

static uint64_t level_size(uint32_t w, uint32_t h, uint32_t bw, uint32_t bh, uint32_t bb,
                           uint64_t pitch_align, uint64_t slice_align, uint64_t* out_pitch) {
    uint64_t bw_count = ((uint64_t)w + bw - 1) / bw;
    uint64_t bh_count = ((uint64_t)h + bh - 1) / bh;
    uint64_t pitch = rdna3_addrlib_align_up_u64((uint64_t)bw_count * bb, pitch_align);
    /* Reserve the full final tile row, even for narrow mip tails. */
    if (slice_align == 65536) bh_count = rdna3_addrlib_align_up_u64(bh_count, 256);
    if (bh_count > UINT64_MAX / pitch) return 0;
    uint64_t sz = pitch * bh_count;
    if (out_pitch) *out_pitch = pitch;
    return sz;
}

int rdna3_addrlib_compute(const rdna3_surface_desc_t* desc, rdna3_surface_layout_t* out) {
    if (!desc || !out || desc->levels > 32 || desc->width == 0 || desc->height == 0 || desc->depth == 0) return -1;
    memset(out, 0, sizeof(*out));
    uint32_t bw=1,bh=1,bb=0,bpp=0;
    bpp = rdna3_addrlib_format_bpp(desc->format, &bw, &bh, &bb);
    if (bpp == 0) return -2;
    out->bpp = bpp; out->block_w=bw; out->block_h=bh; out->block_bytes=bb;

    uint64_t pitch_align = 256;
    uint64_t slice_align = (desc->swizzle == RDNA3_SW_LINEAR) ? 256 : 65536;

    uint64_t total = 0;
    uint32_t levels = desc->levels ? desc->levels : 1;
    for (uint32_t mip = 0; mip < levels; mip++) {
        uint32_t w = desc->width >> mip; if (w == 0) w = 1;
        uint32_t h = desc->height >> mip; if (h == 0) h = 1;
        uint64_t pitch = 0;
        uint64_t sz = level_size(w, h, bw, bh, bb, pitch_align, slice_align, &pitch);
        if (!sz || sz > (UINT64_MAX - total) / desc->depth) return -3;
        if (mip == 0) { out->pitch_bytes = pitch; out->slice_bytes = sz; }
        total += sz * desc->depth;
    }

    if (desc->dcc) {
        uint64_t dcc_align = 4096;
        if (total > UINT64_MAX - (dcc_align - 1)) return -3;
        uint64_t surface_bytes = rdna3_addrlib_align_up_u64(total, dcc_align);
        uint64_t tiles = total / 256;
        uint64_t dcc_size = rdna3_addrlib_align_up_u64(tiles, dcc_align);
        if (dcc_size > UINT64_MAX - surface_bytes) return -3;
        out->dcc_offset = surface_bytes;
        out->dcc_size = dcc_size;
        total = surface_bytes + dcc_size;
    } else {
        total = rdna3_addrlib_align_up_u64(total, 256);
    }

    out->size = total;
    return 0;
}

uint64_t rdna3_addrlib_addr(const rdna3_surface_layout_t* layout, const rdna3_surface_desc_t* desc,
                            uint32_t x, uint32_t y, uint32_t mip) {
    rdna3_surface_layout_t expected;
    if (!layout || rdna3_addrlib_compute(desc, &expected) ||
        mip >= (desc->levels ? desc->levels : 1) || layout->size != expected.size ||
        layout->block_w != expected.block_w || layout->block_h != expected.block_h ||
        layout->block_bytes != expected.block_bytes) return UINT64_MAX;
    uint32_t bw=layout->block_w, bh=layout->block_h, bb=layout->block_bytes;
    if (bw==0||bh==0||bb==0) return UINT64_MAX;
    uint32_t w = desc->width >> mip; if (w == 0) w = 1;
    uint32_t h = desc->height >> mip; if (h == 0) h = 1;
    if (x >= w || y >= h) return UINT64_MAX;

    uint64_t base = 0;
    uint32_t levels = desc->levels ? desc->levels : 1;
    uint64_t pitch_align = 256;
    uint64_t slice_align = (desc->swizzle == RDNA3_SW_LINEAR) ? 256 : 65536;
    for (uint32_t m = 0; m < mip && m < levels; m++) {
        uint32_t mw = desc->width >> m; if (mw == 0) mw = 1;
        uint32_t mh = desc->height >> m; if (mh == 0) mh = 1;
        base += level_size(mw, mh, bw, bh, bb, pitch_align, slice_align, NULL) * desc->depth;
    }

    uint32_t bx = x / bw;
    uint32_t by = y / bh;
    uint64_t pitch = 0;
    uint64_t slice = level_size(w, h, bw, bh, bb, pitch_align, slice_align, &pitch);
    uint64_t linear = base + (uint64_t)by * pitch + (uint64_t)bx * bb;
    if (desc->swizzle == RDNA3_SW_LINEAR) return linear;

    /* Deterministic 64KB swizzle model (testable simplification).
     * 64KB tile = 256 bytes x 256 rows of bytes (256*256=65536). */
    uint64_t x_bytes = (uint64_t)bx * bb;
    uint64_t tile_x = x_bytes / 256;
    uint64_t tile_y = (uint64_t)by / 256;
    uint64_t in_x = x_bytes % 256;
    uint64_t in_y = (uint64_t)by % 256;
    uint64_t tiles_per_row = (pitch + 255) / 256;
    uint64_t tile_index = tile_y * tiles_per_row + tile_x;
    uint64_t tile_base = base + tile_index * 65536ull;
    if (desc->swizzle == RDNA3_SW_64KB_R_X) {
        /* simple deterministic rotated/xor variant */
        in_x = (in_x ^ ((in_y & 0x1Fu) * 8u)) & 0xFFu;
    }
    uint64_t off = in_y * 256 + in_x;
    uint64_t addr = tile_base + off;
    /* Keep within mip slice for this simplified model. */
    if (addr >= base + slice) return linear;
    return addr;
}
