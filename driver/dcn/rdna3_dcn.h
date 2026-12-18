/* DCN 3.2 boot display (Navi 31/32/33): find the framebuffer the firmware (VBIOS/GOP) is
 * already scanning out, and optionally re-point a pipe at a driver-owned buffer.
 *
 * Scope. This is NOT a full amdgpu DC display stack. Bringing a display up from cold needs the
 * DMUB firmware, DCCG/DIO/HPO link programming, DP AUX/DPCD and PHY training (amdgpu dc/ + dmub);
 * this module provides a minimal, bringup-gated path for those steps plus readback.
 *
 * Implemented:
 *   rdna3_dcn_probe()        read-only. Per pipe: OTG timing, HUBP surface address/format/pitch,
 *                            viewport and tiling/DCC layout. Needs IP discovery (DMU, hw id 271,
 *                            DCN 3.2.x). Never writes.
 *   rdna3_dcn_set_scanout()  write path, opt-in. Moves primary surface address of an
 *                            already-running pipe under SURFACE_UPDATE_LOCK. Timing/format/pitch/link
 *                            left alone; buffer must match reported geometry/layout.
 *   rdna3_dcn_set_mode()     minimal modeset/program-pipe path (gated). Programs OTG timing + HUBP
 *                            surface registers for a linear scanout buffer.
 *   rdna3_dcn_dmub_*()      DMUB firmware load/boot (gated), integrated with rdna3_fw parser.
 *   rdna3_dcn_aux_*()        DP AUX transaction / DPCD read / EDID readback (gated).
 *   rdna3_dcn_link_train_dp() minimal DP link training over AUX/DPCD (gated).
 *   rdna3_dcn_bringup_*()    orchestrated cold bring-up helpers (gated).
 *
 * Register offsets come from amdgpu dcn_3_2_0/3_2_1 headers; DCN base is base index 2 of the DMU
 * block from IP discovery, never hard-coded.
 *
 * Unverified on hardware. If the DCN block is clock/power gated, MMIO reads may return all ones
 * (reported as RDNA3_E_NODEV) or, on some boards, stall; the probe cannot tell. */
#ifndef RDNA3_DCN_H
#define RDNA3_DCN_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_discovery.h"
#include "rdna3_dcn_regs.h"
#include "rdna3_fw.h"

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
    /* Tiling/DCC layout (readback). sw_mode==0 means linear. */
    uint8_t  sw_mode;           /* DCSURF_TILING_CONFIG.SW_MODE */
    uint8_t  pipe_aligned;
    uint8_t  num_pipes;
    uint8_t  pipe_interleave;
    uint8_t  dcc_enable;
    uint8_t  dcc_ind_blk;
    uint16_t _pad_layout;
    uint64_t meta_surface_mc;   /* primary meta/DCC surface address */
} rdna3_dcn_pipe_t;

typedef struct {
    uint8_t  major, minor, revision;
    uint8_t  npipes;            /* pipes read (always RDNA3_DCN_MAX_PIPES here) */
    uint8_t  active_pipes;      /* number of pipes with hubp_active */
    uint8_t  _pad[3];
    uint32_t base;              /* DCN base index 2, dwords */
    rdna3_dcn_pipe_t pipe[RDNA3_DCN_MAX_PIPES];
} rdna3_dcn_info_t;

/* Minimal timing descriptor for modesetting (pixel/line counts, active-first). */
typedef struct {
    uint32_t h_active, v_active;
    uint32_t h_total, v_total;
    uint32_t h_sync_start, h_sync_end;
    uint32_t v_sync_start, v_sync_end;
    uint32_t pixel_format;   /* RDNA3_DCN_FMT_* */
    uint32_t pitch_pixels;   /* bytes_per_line / bpp */
} rdna3_dcn_timing_t;

typedef struct {
    uint8_t  sw_mode;        /* 0 = linear */
    uint8_t  pipe_aligned;
    uint8_t  num_pipes;      /* 0 means 1 pipe in HW encoding */
    uint8_t  pipe_interleave;
    uint8_t  dcc_enable;
    uint8_t  dcc_ind_blk;
    uint16_t _pad;
    uint64_t meta_surface_mc;
} rdna3_dcn_surface_layout_t;

/* Bring-up flags. New hardware write paths must be explicitly enabled. */
enum {
    RDNA3_DCN_BRINGUP_DMUB    = 1u << 0,
    RDNA3_DCN_BRINGUP_DCCG    = 1u << 1,
    RDNA3_DCN_BRINGUP_LINK    = 1u << 2, /* DIO/HPO/AUX/PHY */
    RDNA3_DCN_BRINGUP_MODESET = 1u << 3,
    RDNA3_DCN_BRINGUP_ALL     = 0xFu
};

/* AUX/DPCD result. */
typedef struct {
    uint8_t reply;           /* AUX reply code (low nibble) */
    uint8_t count;           /* bytes returned */
    uint8_t _pad[2];
    uint8_t data[16];
} rdna3_dcn_aux_reply_t;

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

/* Minimal modeset/program-pipe path (bringup-gated). Programs OTG timing, HUBP viewport/format/
 * pitch and primary surface address for a LINEAR surface. Preserves safe boot-fb reuse path:
 * caller may still use rdna3_dcn_set_scanout() on an already-running pipe.
 * Requires RDNA3_DCN_BRINGUP_MODESET in bringup_flags. */
int rdna3_dcn_set_mode(rdna3_core_t* c, uint32_t pipe, const rdna3_dcn_timing_t* tm,
                       uint64_t mc_addr, uint32_t bringup_flags, rdna3_dcn_pipe_t* out_pipe);

/* DMUB firmware load/boot (bringup-gated). Parses/validates firmware with rdna3_fw_parse_ucode()
 * and loads it into DMUB-accessible memory region programming (DMCUB_REGION3). Requires
 * RDNA3_DCN_BRINGUP_DMUB. This is a minimal boot sequence; unverified on hardware. */
int rdna3_dcn_dmub_boot(rdna3_core_t* c, const uint8_t* fw, uint32_t fw_len,
                        uint64_t fb_offset, uint32_t bringup_flags);

/* Enable DCCG display clocks (bringup-gated, minimal). */
int rdna3_dcn_dccg_init(rdna3_core_t* c, uint32_t bringup_flags);

/* DP AUX transaction (bringup-gated). cmd is DP AUX command (e.g. 0x9 native read, 0x8 native
 * write, 0x1 MOT). addr is 20-bit DPCD/I2C address. For writes, payload in `data`/len. */
int rdna3_dcn_aux_transfer(rdna3_core_t* c, uint32_t aux_inst, uint8_t cmd, uint32_t addr,
                           const uint8_t* data, uint8_t len, rdna3_dcn_aux_reply_t* out,
                           uint32_t bringup_flags);

/* Read DPCD bytes over AUX (bringup-gated). */
int rdna3_dcn_dpcd_read(rdna3_core_t* c, uint32_t aux_inst, uint32_t addr, uint8_t* out, uint32_t len,
                        uint32_t bringup_flags);

/* Read EDID block (128 bytes) over AUX I2C (bringup-gated). */
int rdna3_dcn_edid_read(rdna3_core_t* c, uint32_t aux_inst, uint8_t* out128, uint32_t bringup_flags);

/* Minimal DP link training (bringup-gated): reads DPCD caps, sets lane count/link rate, performs
 * CR/EQ training sequence via DPCD writes. This is a software-side training state machine; actual
 * PHY programming is platform/board-specific and marked unverified. */
int rdna3_dcn_link_train_dp(rdna3_core_t* c, uint32_t aux_inst, uint8_t lane_count, uint8_t link_rate,
                            uint32_t bringup_flags);

/* Compute conservative scanout byte span from a probed pipe layout. For linear surfaces returns
 * pitch*bpp/8*rows. For tiled/DCC surfaces returns 0 (unknown) so callers don't assume linear. */
uint64_t rdna3_dcn_surface_span_bytes(const rdna3_dcn_pipe_t* p);

#ifdef __cplusplus
}
#endif
#endif
