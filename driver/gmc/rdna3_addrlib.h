#ifndef RDNA3_ADDRLIB_H
#define RDNA3_ADDRLIB_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RDNA3_FMT_BGRA8_UNORM = 0,
    RDNA3_FMT_RGBA16_FLOAT = 1,
    RDNA3_FMT_DEPTH32_FLOAT = 2,
    RDNA3_FMT_BC1 = 3,
    RDNA3_FMT_BC3 = 4,
    RDNA3_FMT_BC5 = 5,
    RDNA3_FMT_BC7 = 6
} rdna3_surface_format_t;

typedef enum {
    RDNA3_SW_LINEAR = 0,
    RDNA3_SW_64KB_S_X = 1,
    RDNA3_SW_64KB_R_X = 2
} rdna3_swizzle_mode_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t levels;
    rdna3_surface_format_t format;
    rdna3_swizzle_mode_t swizzle;
    uint8_t dcc; /* 1 = reserve DCC metadata plane */
} rdna3_surface_desc_t;

typedef struct {
    uint64_t size;            /* total bytes including DCC */
    uint64_t pitch_bytes;     /* row pitch for level 0 */
    uint64_t slice_bytes;     /* level 0 slice bytes */
    uint64_t dcc_offset;      /* 0 if no DCC */
    uint64_t dcc_size;        /* 0 if no DCC */
    uint32_t bpp;             /* bits per pixel (or block bits) */
    uint32_t block_w;
    uint32_t block_h;
    uint32_t block_bytes;
} rdna3_surface_layout_t;

uint32_t rdna3_addrlib_format_bpp(rdna3_surface_format_t fmt, uint32_t* block_w, uint32_t* block_h, uint32_t* block_bytes);
uint64_t rdna3_addrlib_align_up_u64(uint64_t v, uint64_t a);
int rdna3_addrlib_compute(const rdna3_surface_desc_t* desc, rdna3_surface_layout_t* out);
uint64_t rdna3_addrlib_addr(const rdna3_surface_layout_t* layout, const rdna3_surface_desc_t* desc,
                            uint32_t x, uint32_t y, uint32_t mip);

#ifdef __cplusplus
}
#endif
#endif
