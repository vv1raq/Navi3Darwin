/* DCN 3.2 boot display (Navi 31/32/33): find the framebuffer the firmware (VBIOS/GOP) is
 * already scanning out, and optionally re-point a pipe at a driver-owned buffer.
 *
 * Scope. This is NOT a modeset driver. Bringing a display up from cold needs the DMUB firmware,
 * DCCG/DIO/HPO link programming, DP AUX/DPCD and PHY training (amdgpu dc/ + dmub); none of that
 * is implemented. What is implemented follows what amdgpu reads back from the hardware
 * (dcn10_optc_read_otg_state, hubp state readback):
 *
 *   rdna3_dcn_probe()        read-only. Per pipe: is the OTG (timing generator) running, what is
 *                            the active timing, and where does the HUBP fetch its primary surface
 *                            (MC address, pitch, pixel format). Needs IP discovery (DMU, hw id 271,
 *                            DCN 3.2.x). Never writes.
 *   rdna3_dcn_set_scanout()  write path, opt-in. Moves the primary surface address of an
 *                            already-running pipe, under SURFACE_UPDATE_LOCK, the way
 *                            hubp1_program_surface_flip_and_addr does. Timing, format, pitch and
 *                            the display link are left alone, so the new buffer must have the
 *                            geometry reported by the probe.
 *
 * Register offsets come from tools/gen_dcn_regs.py (amdgpu dcn_3_2_0/3_2_1 headers); the DCN base
 * is base index 2 of the DMU block from IP discovery, never hard-coded.
 *
 * Unverified on hardware. If the DCN block is clock/power gated, MMIO reads may return all ones
 * (reported as RDNA3_E_NODEV) or, on some boards, stall; the probe cannot tell. */
#ifndef RDNA3_DCN_H
#define RDNA3_DCN_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_discovery.h"
#include "rdna3_dcn_regs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_DCN_MAJOR 3
#define RDNA3_DCN_MINOR 2

/* SURFACE_PIXEL_FORMAT codes (dcn10_hubp.c, hubp1_program_pixel_format). */
enum {
    RDNA3_DCN_FMT_ARGB1555    = 1,
    RDNA3_DCN_FMT_RGB565      = 3,
    RDNA3_DCN_FMT_ARGB8888    = 8,    /* also ABGR8888 (swapped by the crossbar) */
    RDNA3_DCN_FMT_RGBA8888    = 9,
    RDNA3_DCN_FMT_ARGB2101010 = 10,
    RDNA3_DCN_FMT_FP16        = 24,
    RDNA3_DCN_FMT_ARGB16161616 = 26
};

#define RDNA3_DCN_SURFACE_ALIGN 256u      /* primary surface address granularity */

typedef struct {
    uint8_t  pipe;
    uint8_t  otg_enabled;       /* OTG_MASTER_EN and OTG_CURRENT_MASTER_EN_STATE both set */
    uint8_t  hubp_active;       /* otg_enabled, HUBP not blanked and a non-zero surface address */
    uint8_t  bpp;               /* bits per pixel of pixel_format, 0 if unknown */
    uint32_t pixel_format;      /* raw SURFACE_PIXEL_FORMAT */
    uint32_t h_total, v_total;  /* full timing, in pixels/lines */
    uint32_t h_active, v_active;/* blank_start - blank_end, the addressable area */
    uint32_t pitch_pixels;      /* DCSURF_SURFACE_PITCH + 1 */
    uint32_t viewport_w, viewport_h;
    uint64_t surface_mc;        /* MC address the HUBP fetches from */
    uint64_t vram_offset;       /* surface_mc - fb_start; valid if in_vram */
    uint8_t  in_vram;           /* needs the GMC aperture probe (c->vram_aperture_valid) */
    uint8_t  cpu_visible;       /* in_vram and the whole surface lies inside BAR0's window */
} rdna3_dcn_pipe_t;

typedef struct {
    uint8_t  major, minor, revision;
    uint8_t  npipes;            /* pipes read (always RDNA3_DCN_MAX_PIPES here) */
    uint8_t  active_pipes;      /* number of pipes with hubp_active */
    uint32_t base;              /* DCN base index 2, dwords */
    rdna3_dcn_pipe_t pipe[RDNA3_DCN_MAX_PIPES];
} rdna3_dcn_info_t;

/* Read-only probe. Returns RDNA3_OK (even if no pipe is active: check active_pipes),
 * RDNA3_E_INVAL, RDNA3_E_NOENT (no DMU in the IP table), RDNA3_E_UNSUPP (not DCN 3.2),
 * RDNA3_E_DATA (DMU lacks base index 2), RDNA3_E_NODEV (every pipe reads all ones),
 * RDNA3_E_IO (register access failed). */
int rdna3_dcn_probe(rdna3_core_t* c, rdna3_dcn_info_t* out);

/* Bits per pixel for a SURFACE_PIXEL_FORMAT code, 0 if not a plain RGB format. */
uint32_t rdna3_dcn_format_bpp(uint32_t fmt);

/* Point `pipe` at a new primary surface. `mc_addr` must be 256-byte aligned and below 2^48; the
 * pipe must be active (probe first with `info`, which this call refreshes through `out_pipe` if
 * non-NULL). Writes HIGH then LOW under SURFACE_UPDATE_LOCK and releases the lock again even on
 * a failed write. Returns RDNA3_E_NOTREADY if the pipe is not active, RDNA3_E_INVAL for a bad
 * argument, plus the probe error codes. */
int rdna3_dcn_set_scanout(rdna3_core_t* c, uint32_t pipe, uint64_t mc_addr, rdna3_dcn_pipe_t* out_pipe);

#ifdef __cplusplus
}
#endif
#endif
