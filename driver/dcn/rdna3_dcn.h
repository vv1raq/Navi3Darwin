/* DCN 3.2 display (Navi 31/32/33): boot-framebuffer readback plus a minimal,
 * bringup-gated modesetting/scanout/page-flip/HPD/EDID path.
 *
 * Scope. This is NOT a full amdgpu DC display stack. Full cold bring-up needs DMUB
 * firmware messaging, DCCG/DIO/HPO/PHY/link programming and plane/OTG/MPC clocks
 * (amdgpu dc/ + dmub). This module provides a coherent, testable subset:
 *   - read-only probe of all pipes (firmware-lit or programmed by us)
 *   - stable scanout/page-flip path (address update under SURFACE_UPDATE_LOCK)
 *   - polled vblank status/wait and flip-pending tracking
 *   - minimal modeset for linear buffers (OTG timing + HUBP surface) (gated)
 *   - HPD sense/read (register-based, offsets UNVERIFIED) + AUX DPCD/EDID (gated)
 *   - output enumeration (logical outputs mapped to aux/hpd/pipe slots)
 *   - DMUB boot / DCCG / DP AUX/link training helpers (gated, unverified)
 *
 * Register offsets come from amdgpu dcn_3_2_0/3_2_1 headers; DCN base is base index 2
 * of the DMU block from IP discovery, never hard-coded.
 *
 * Cold DP bring-up (DMUB, PHY via VBIOS commands, MPC, DIO) is at the end of this header.
 * Not covered: DML (watermark values, HUBP DLG/TTU), global display clocks, power gating, HDMI.
 *
 * Unverified on hardware. If DCN is clock/power gated, reads may return all ones
 * (RDNA3_E_NODEV) or stall on some boards. */
#ifndef RDNA3_DCN_H
#define RDNA3_DCN_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_discovery.h"
#include "rdna3_dcn_regs.h"
#include "rdna3_fw.h"

/* Forward declaration for HDMI types */
struct rdna3_hdmi_phy_config;
struct rdna3_dcn_timing;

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
    RDNA3_DCN_BRINGUP_DMUB       = 1u << 0,
    RDNA3_DCN_BRINGUP_DCCG       = 1u << 1,
    RDNA3_DCN_BRINGUP_LINK       = 1u << 2, /* DIO/HPO/AUX/PHY */
    RDNA3_DCN_BRINGUP_MODESET    = 1u << 3,
    RDNA3_DCN_BRINGUP_HDMI_PHY   = 1u << 4, /* HDMI PHY / USB-C DP Alt Mode (UNVERIFIED) */
    RDNA3_DCN_BRINGUP_ALL        = 0x1Fu
};

/* INCOMPLETE HARDWARE PATHS (return RDNA3_E_UNSUPP even with bringup flags):
 * - rdna3_dcn_set_mode() / rdna3_dcn_modeset_sm(): lack DML watermarks, SMU clock programming,
 *   DPP/OPP/MPC/HUBBUB setup, PHY/DIO/link enable.
 * - rdna3_dcn_link_train_dp() / rdna3_dcn_link_train_dp_ex(): lack PHY voltage swing/pre-emphasis,
 *   adaptive EQ, PHY lock detection. DPCD writes only.
 * - rdna3_dcn_dp_enable(): lacks UNIPHY/PHY programming (UNVERIFIED), DMUB VBIOS sequence untested.
 * - HDMI PHY / USB-C DP Alt Mode (rdna3_hdmi.c): all functions gated by RDNA3_DCN_BRINGUP_HDMI_PHY,
 *   register offsets completely UNVERIFIED on real hardware.
 */

/* Display power management flags. */
enum {
    RDNA3_DCN_PM_DISPCLK_GATE = 1u << 0,  /* gate DISPCLK DCCG */
    RDNA3_DCN_PM_DPPCLK_GATE  = 1u << 1,  /* gate DPPCLK DCCG */
    RDNA3_DCN_PM_DCFCLK_GATE  = 1u << 2,  /* gate DCFCLK DCCG */
    RDNA3_DCN_PM_PHY_GATE     = 1u << 3,  /* gate PHY power */
    RDNA3_DCN_PM_ALL          = 0xFu
};

/* AUX/DPCD result. */
typedef struct {
    uint8_t reply;           /* AUX reply code (low nibble) */
    uint8_t count;           /* bytes returned */
    uint8_t _pad[2];
    uint8_t data[16];
} rdna3_dcn_aux_reply_t;

/* HPD sense status (register-based; offsets UNVERIFIED). */
typedef struct {
    uint8_t  hpd;            /* HPD instance */
    uint8_t  connected;      /* DC_HPD_SENSE_DELAYED */
    uint8_t  rx_int;         /* DC_HPD_RX_INT_DELAYED */
    uint8_t  enabled;        /* DC_HPD_EN */
    uint32_t raw_status;
    uint32_t raw_control;
} rdna3_dcn_hpd_t;

/* Vblank/scan position snapshot (polled). */
typedef struct {
    uint8_t  pipe;
    uint8_t  in_vblank;
    uint8_t  in_active;
    uint8_t  v_update_pending;
    uint32_t v_count;
    uint32_t h_count;
    uint64_t vblank_count;   /* software counter tracked by this driver instance */
} rdna3_dcn_vblank_t;

/* Page flip status/result. */
typedef struct {
    uint8_t  pipe;
    uint8_t  pending;        /* SURFACE_FLIP_PENDING */
    uint8_t  locked;         /* SURFACE_UPDATE_LOCK held */
    uint8_t  _pad;
    uint64_t current_mc;     /* primary surface address read from HW */
    uint64_t requested_mc;   /* last address requested through this driver instance */
    uint64_t flip_count;     /* successful flips through this driver instance */
} rdna3_dcn_flip_status_t;

/* Logical output descriptor. This is a stable software mapping, not a full DC link
 * topology. aux_inst/hpd_inst are slot indices; pipe is -1 if not assigned. */
enum {
    RDNA3_DCN_OUT_NONE = 0,
    RDNA3_DCN_OUT_DP   = 1,
    RDNA3_DCN_OUT_EDP  = 2,
    RDNA3_DCN_OUT_HDMI = 3,
};

typedef struct {
    uint8_t  id;
    uint8_t  type;           /* RDNA3_DCN_OUT_* */
    uint8_t  aux_inst;       /* AUX instance */
    uint8_t  hpd_inst;       /* HPD instance */
    int8_t   pipe;           /* assigned pipe or -1 */
    uint8_t  connected;      /* best-effort: HPD sense or AUX/DPCD probe */
    uint8_t  _pad[2];
} rdna3_dcn_output_t;

#ifndef RDNA3_DCN_MAX_OUTPUTS
#define RDNA3_DCN_MAX_OUTPUTS 6u
#endif

typedef struct {
    uint8_t count;
    uint8_t _pad[3];
    rdna3_dcn_output_t out[RDNA3_DCN_MAX_OUTPUTS];
} rdna3_dcn_outputs_t;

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

/* Page flip: same safety/locking as set_scanout but records flip state and can optionally
 * wait for SURFACE_FLIP_PENDING to clear (vsync boundary) when wait_vblank!=0. */
int rdna3_dcn_page_flip(rdna3_core_t* c, uint32_t pipe, uint64_t mc_addr, uint32_t wait_vblank,
                        rdna3_dcn_flip_status_t* out);

/* Read current flip status (no writes). */
int rdna3_dcn_get_flip_status(rdna3_core_t* c, uint32_t pipe, rdna3_dcn_flip_status_t* out);

/* Poll vblank status (no writes). Updates per-pipe software vblank counter on rising edge. */
int rdna3_dcn_get_vblank(rdna3_core_t* c, uint32_t pipe, rdna3_dcn_vblank_t* out);

/* Wait for a vblank edge (polling, bounded). timeout_ms==0 uses a small default.
 * No-op busy wait uses hal.delay_ms when available. */
int rdna3_dcn_wait_vblank(rdna3_core_t* c, uint32_t pipe, uint32_t timeout_ms, rdna3_dcn_vblank_t* out);

/* Minimal modeset/program-pipe path (bringup-gated). Programs OTG timing, HUBP viewport/format/
 * pitch and primary surface address for a LINEAR surface. Preserves safe boot-fb reuse path:
 * caller may still use rdna3_dcn_set_scanout() on an already-running pipe.
 * Requires RDNA3_DCN_BRINGUP_MODESET in bringup_flags.
 *
 * INCOMPLETE: Returns RDNA3_E_UNSUPP. Lacks DML watermark calculation (HUBP DLG/TTU/RQ,
 * HUBBUB watermark sets A-D), DISPCLK/DPPCLK/DCFCLK programming via SMU, DPP/OPP/MPC/HUBBUB
 * pipe setup, PHY/DIO/link enable. Only OTG+HUBP are programmed. */
int rdna3_dcn_set_mode(rdna3_core_t* c, uint32_t pipe, const rdna3_dcn_timing_t* tm,
                       uint64_t mc_addr, uint32_t bringup_flags, rdna3_dcn_pipe_t* out_pipe);

/* Disable/blank a pipe (bringup-gated). Clears OTG master enable and blanks HUBP. */
int rdna3_dcn_disable_pipe(rdna3_core_t* c, uint32_t pipe, uint32_t bringup_flags);

/* HPD sense read (no writes). Register offsets are UNVERIFIED on hardware. */
int rdna3_dcn_hpd_read(rdna3_core_t* c, uint32_t hpd_inst, rdna3_dcn_hpd_t* out);

/* HPD interrupt control (bringup-gated, UNVERIFIED offsets). Enables/disables HPD
 * sense/RX interrupts for polling/IRQ hybrid hotplug paths. */
int rdna3_dcn_hpd_set_interrupt(rdna3_core_t* c, uint32_t hpd_inst, uint32_t enable, uint32_t bringup_flags);
/* Ack/clear HPD interrupt status bits (write-1-to-clear style where applicable).
 * Returns current status in status_out (may be NULL). UNVERIFIED. */
int rdna3_dcn_hpd_ack(rdna3_core_t* c, uint32_t hpd_inst, uint32_t* status_out);

typedef enum {
    RDNA3_DCN_HPD_NONE = 0,
    RDNA3_DCN_HPD_CONNECT = 1,
    RDNA3_DCN_HPD_DISCONNECT = 2,
    RDNA3_DCN_HPD_RX = 3,
} rdna3_dcn_hpd_event_t;

typedef struct {
    uint8_t  hpd;
    uint8_t  event;      /* rdna3_dcn_hpd_event_t */
    uint8_t  connected;
    uint8_t  rx_int;
    uint32_t raw_status;
} rdna3_dcn_hpd_event_t_out;

/* Poll HPD status and produce an edge event (software edge tracking). No writes unless ack!=0.
 * This supports polling/hybrid hotplug; real IRQ wiring is platform-specific. */
int rdna3_dcn_hpd_poll_event(rdna3_core_t* c, uint32_t hpd_inst, uint32_t ack, rdna3_dcn_hpd_event_t_out* out);

/* Enumerate logical outputs (static mapping over HPD/AUX slots; no writes). */
int rdna3_dcn_list_outputs(rdna3_core_t* c, rdna3_dcn_outputs_t* out);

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

/* Read EDID extension blocks (128 bytes each, block 0 is base). Returns number of 128-byte blocks
 * read (>=1) on success. bringup-gated (AUX). */
int rdna3_dcn_edid_read_ext(rdna3_core_t* c, uint32_t aux_inst, uint8_t* out, uint32_t out_cap_bytes,
                            uint32_t* out_blocks, uint32_t bringup_flags);

/* Minimal DP link training (bringup-gated): reads DPCD caps, sets lane count/link rate, performs
 * CR/EQ training sequence via DPCD writes. This is a software-side training state machine; actual
 * PHY programming is platform/board-specific and marked unverified.
 *
 * INCOMPLETE: Returns RDNA3_E_UNSUPP. Lacks PHY voltage swing/pre-emphasis programming,
 * adaptive EQ adjustment, PHY lock/symbol lock detection. DPCD writes only. */
int rdna3_dcn_link_train_dp(rdna3_core_t* c, uint32_t aux_inst, uint8_t lane_count, uint8_t link_rate,
                            uint32_t bringup_flags);

/* Link training result (software-side state; no PHY register programming). */
typedef struct {
    uint8_t  lane_count;
    uint8_t  link_rate;
    uint8_t  cr_done;
    uint8_t  eq_done;
    uint8_t  lane_status[2];   /* DPCD 0x202-0x203 */
    uint8_t  adjusted[4];      /* DPCD 0x206-0x207 decoded per lane (vswing<<2|preemph) */
    uint8_t  _pad[2];
} rdna3_dcn_link_train_result_t;

/* DP link training with lane-status polling/adjust loop (bringup-gated).
 *
 * INCOMPLETE: Returns RDNA3_E_UNSUPP. Lacks PHY voltage swing/pre-emphasis programming,
 * adaptive EQ adjustment based on lane status, PHY lock/symbol lock detection via HW registers. */
int rdna3_dcn_link_train_dp_ex(rdna3_core_t* c, uint32_t aux_inst, uint8_t lane_count, uint8_t link_rate,
                               uint32_t max_cr_iters, uint32_t max_eq_iters,
                               rdna3_dcn_link_train_result_t* out, uint32_t bringup_flags);

/* Compute conservative scanout byte span from a probed pipe layout. For linear surfaces returns
 * pitch*bpp/8*rows. For tiled/DCC surfaces returns 0 (unknown) so callers don't assume linear. */
uint64_t rdna3_dcn_surface_span_bytes(const rdna3_dcn_pipe_t* p);

/* Plane/surface layout programming (bringup-gated). Applies DCSURF tiling/DCC/meta fields for a
 * pipe's primary surface. For tiled surfaces, caller is responsible for correct layout. */
int rdna3_dcn_set_plane_layout(rdna3_core_t* c, uint32_t pipe, const rdna3_dcn_surface_layout_t* layout,
                               uint32_t bringup_flags);

/* Cursor descriptor (software state + optional hardware programming). Hardware cursor register
 * offsets for DCN 3.2 are not fully verified in this codebase; when unavailable the API tracks
 * state and returns RDNA3_E_UNSUPP for hardware programming requests. */
typedef struct {
    uint64_t surface_mc;  /* 256-byte aligned cursor surface MC address */
    uint32_t width;       /* pixels */
    uint32_t height;      /* pixels */
    uint32_t pitch_pixels;
    uint32_t format;      /* RDNA3_DCN_FMT_* (ARGB8888 typical) */
    int32_t  x;           /* signed position relative to pipe origin */
    int32_t  y;
    uint8_t  enabled;
    uint8_t  _pad[3];
} rdna3_dcn_cursor_t;

int rdna3_dcn_cursor_set(rdna3_core_t* c, uint32_t pipe, const rdna3_dcn_cursor_t* cur, uint32_t bringup_flags);
int rdna3_dcn_cursor_move(rdna3_core_t* c, uint32_t pipe, int32_t x, int32_t y, uint32_t bringup_flags);
int rdna3_dcn_cursor_disable(rdna3_core_t* c, uint32_t pipe, uint32_t bringup_flags);

/* Format helpers. */
int rdna3_dcn_format_is_valid(uint32_t fmt);

/* Wait for page flip pending to clear on a pipe (polling). */
int rdna3_dcn_wait_flip_pending_clear(rdna3_core_t* c, uint32_t pipe, uint32_t timeout_ms);

/* Read current OTG frame/vblank status summary for all pipes (no writes). */
int rdna3_dcn_snapshot_vblank(rdna3_core_t* c, rdna3_dcn_vblank_t out[RDNA3_DCN_MAX_PIPES], uint32_t* active_count);

/* Simple hotplug poll across all HPDs. Returns number of events written. */
int rdna3_dcn_poll_hotplug(rdna3_core_t* c, uint32_t ack, rdna3_dcn_hpd_event_t_out* out, uint32_t max_out,
                           uint32_t* count);

/* DMUB GPINT command (minimal mailbox). UNVERIFIED; bringup-gated. */
int rdna3_dcn_dmub_gpint_command(rdna3_core_t* c, uint32_t cmd, uint32_t param, uint32_t* out_status,
                                 uint32_t timeout_ms, uint32_t bringup_flags);

/* ---- Cold bring-up: DMUB, PHY, MPC, DIO. Untested on hardware. ---- */

/* A memory window already allocated and filled by the caller. */
typedef struct { uint64_t mc; uint32_t size; } rdna3_dcn_window_t;

typedef struct {
    rdna3_dcn_window_t inst;     /* CW0: DMCUB instruction/const, PSP header and footer stripped */
    rdna3_dcn_window_t stack;    /* CW1: stack + context */
    rdna3_dcn_window_t bios;     /* CW3: VBIOS image, used by the VBIOS commands */
    rdna3_dcn_window_t mailbox;  /* CW4: inbox1 + outbox1, >= 2 * RDNA3_DCN_DMUB_RB_SIZE, inside BAR0 */
    rdna3_dcn_window_t trace;    /* CW5 + region5 */
    rdna3_dcn_window_t state;    /* CW6: firmware state */
} rdna3_dcn_dmub_params_t;

#define RDNA3_DCN_DMUB_CMD_SIZE 64u
#define RDNA3_DCN_DMUB_RB_SIZE  (64u * 128u)

typedef struct {
    uint64_t ring_off;           /* VRAM offset of inbox1 */
    uint32_t wptr;
    uint8_t  ready;
} rdna3_dcn_dmub_t;

/* Backdoor-load windows, set up inbox1 and release DMCUB from reset. */
int rdna3_dcn_dmub_boot(rdna3_core_t* c, const rdna3_dcn_dmub_params_t* p,
                        rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags);

/* VRAM consumed by rdna3_dcn_dmub_load() starting at vram_offset. */
#define RDNA3_DCN_DMUB_VRAM_SPAN 0x400000u

/* Stage a dmcub .bin (dmcub_firmware_header_v1_0) and a copy of the VBIOS from the start of
 * VRAM into [vram_offset, vram_offset + SPAN), then boot. Returns RDNA3_E_NOSPC, without
 * writing anything, if the range overlaps a reservation or an active scanout surface.
 * This is the unauthenticated backdoor load; production parts may require a PSP load. */
int rdna3_dcn_dmub_load(rdna3_core_t* c, const uint8_t* fw, uint32_t fw_len, uint64_t vram_offset,
                        rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags);

/* Same staging and boot for firmware the PSP has already accepted (rdna3_psp_load_dmub()).
 * The PSP owns the instruction copy and the secure windows, so this does not copy code and
 * does not program CW0, CW1 or DMCUB_SEC_CNTL. */
int rdna3_dcn_dmub_start_psp(rdna3_core_t* c, const uint8_t* fw, uint32_t fw_len, uint64_t vram_offset,
                             rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags);

/* GPINT: command is 12 bits; waits for firmware to clear the status nibble. */
int rdna3_dcn_dmub_gpint_command(rdna3_core_t* c, uint32_t cmd, uint32_t param, uint32_t* out_response,
                                 uint32_t timeout_ms, uint32_t bringup_flags);

typedef struct {
    uint8_t  otg, opp, dpp;      /* pipe resources */
    uint8_t  dig;                /* DIG front end / DP stream encoder */
    uint8_t  phy;                /* 0 = UNIPHYA */
    uint8_t  aux_inst, hpd_inst;
    uint8_t  connector_obj_id;   /* board specific */
    uint8_t  lane_count;         /* 1, 2 or 4 */
    uint8_t  link_rate;          /* DPCD code: 0x06, 0x0A, 0x14, 0x1E */
    uint32_t pixclk_100hz;
    uint8_t  bpc;                /* 8 only */
    uint32_t dprefclk_khz;       /* DP DTO reference clock, board/SMU specific */
} rdna3_dcn_dp_config_t;

/* MPC: dpp -> MPCC[dpp] -> OPP[opp], opaque single layer. */
int rdna3_dcn_mpc_connect(rdna3_core_t* c, uint32_t dpp, uint32_t opp, uint32_t bringup_flags);

/* Cold DP path: DP DTO pixel clock, encoder setup, PHY enable, link training, DP M/N, stream on.
 * The OTG/HUBP must already be programmed (rdna3_dcn_set_mode).
 *
 * INCOMPLETE: Returns RDNA3_E_UNSUPP. Lacks UNIPHY/PHY programming (register offsets UNVERIFIED),
 * VBIOS/DMUB command sequence untested on hardware, link training PHY config stubbed. */
int rdna3_dcn_dp_enable(rdna3_core_t* c, rdna3_dcn_dmub_t* dmub, const rdna3_dcn_dp_config_t* cfg,
                        uint32_t bringup_flags);

/* ---- Pipe setup: clocks, watermarks, DPP, OPP. Call before rdna3_dcn_dp_enable(). ---- */

/* Per-pipe DPPCLK DTO: phase/modulo = dppclk_khz/ref_dppclk_khz. Both come from the clock owner.
 *
 * INCOMPLETE: Returns RDNA3_E_UNSUPP. DPPCLK DTO programming without SMU clock programming.
 * DML does not calculate required DPPCLK; values supplied by caller may be incorrect. */
int rdna3_dcn_dccg_set_dppclk(rdna3_core_t* c, uint32_t dpp, uint32_t dppclk_khz, uint32_t ref_dppclk_khz,
                              uint32_t bringup_flags);

/* All times in ns. There are no defaults: the values depend on memory clocks and the mode
 * (amdgpu computes them with DML, which is not ported). */
typedef struct {
    uint32_t urgent_ns, urgent_latency_ns;
    uint32_t sr_enter_ns, sr_exit_ns;
    uint32_t uclk_pstate_ns, fclk_pstate_ns;
    uint32_t frac_urg_bw_nom, frac_urg_bw_flip; /* raw register values */
} rdna3_dcn_watermarks_t;

/* Writes the same values to watermark sets A-D.
 *
 * INCOMPLETE: Returns RDNA3_E_UNSUPP. Watermark values must come from DML (not ported).
 * Caller-supplied values may be incorrect and cause display underruns. */
int rdna3_dcn_hubbub_set_watermarks(rdna3_core_t* c, const rdna3_dcn_watermarks_t* wm, uint32_t refclk_mhz,
                                    uint32_t bringup_flags);

/* 1:1 ARGB8888 pipe: scaler and colour management bypassed.
 *
 * INCOMPLETE: Returns RDNA3_E_UNSUPP. DPP setup is a stub (1:1 ARGB8888, scaler/CM bypass).
 * Real hardware needs proper CSC, gamma, scaler, LUT programming per mode. */
int rdna3_dcn_dpp_setup(rdna3_core_t* c, uint32_t dpp, uint32_t width, uint32_t height, uint32_t bringup_flags);

/* RGB 8 bpc output, no ODM combine.
 *
 * INCOMPLETE: Returns RDNA3_E_UNSUPP. OPP/OPTC setup is a stub (RGB 8bpc, no ODM combine).
 * Real hardware needs proper bit-depth, dithering, FMT, and ODM programming per mode. */
int rdna3_dcn_opp_setup(rdna3_core_t* c, uint32_t opp, uint32_t width, uint32_t bringup_flags);

#include "rdna3_dcn_replay.h"


/* ---- Software state machine / mock-testable bring-up path ---- */

typedef struct {
    void* ctx;
    /* Set display engine clock (kHz). Return RDNA3_OK / negative error. */
    int (*set_dispclk_khz)(void* ctx, uint32_t khz);
    /* Set DPP clock for a pipe (kHz). */
    int (*set_dppclk_khz)(void* ctx, uint32_t pipe, uint32_t khz);
    /* Optional: query current clocks. */
    int (*get_dispclk_khz)(void* ctx, uint32_t* out_khz);
    int (*get_dppclk_khz)(void* ctx, uint32_t pipe, uint32_t* out_khz);
} rdna3_dcn_clock_if_t;

typedef struct {
    uint32_t dispclk_khz;
    uint32_t dppclk_khz[RDNA3_DCN_MAX_PIPES];
    uint32_t dispclk_calls;
    uint32_t dppclk_calls[RDNA3_DCN_MAX_PIPES];
    uint32_t fail_dispclk;
    uint32_t fail_dppclk;
    uint32_t min_dispclk_khz;
    uint32_t min_dppclk_khz;
} rdna3_dcn_mock_clock_t;

void rdna3_dcn_mock_clock_init(rdna3_dcn_mock_clock_t* m);
void rdna3_dcn_mock_clock_if(rdna3_dcn_mock_clock_t* m, rdna3_dcn_clock_if_t* out);

/* Conservative software DML/watermark/timing calculation result (mock-testable). */
typedef struct {
    uint32_t pixel_clock_khz;
    uint32_t dispclk_khz;
    uint32_t dppclk_khz;
    uint32_t refclk_mhz;
    uint32_t bytes_per_pixel;
    uint32_t bandwidth_kbps;
    rdna3_dcn_watermarks_t wm;
    uint8_t  valid;
    uint8_t  _pad[3];
} rdna3_dcn_mode_calc_t;

int rdna3_dcn_calc_mode(const rdna3_dcn_timing_t* tm, uint32_t refclk_mhz, rdna3_dcn_mode_calc_t* out);

typedef enum {
    RDNA3_DCN_PIPE_OFF = 0,
    RDNA3_DCN_PIPE_PROGRAMMED = 1,
    RDNA3_DCN_PIPE_ENABLED = 2,
    RDNA3_DCN_PIPE_ERROR = 3
} rdna3_dcn_pipe_state_t;

typedef struct {
    uint8_t  state;          /* rdna3_dcn_pipe_state_t */
    uint8_t  output_id;      /* logical output index, 0xFF = none */
    uint8_t  connector_type; /* RDNA3_DCN_OUT_* */
    uint8_t  link_trained;
    uint32_t mode_w, mode_h, mode_pitch_px, mode_fmt;
    uint64_t scanout_mc;
    uint64_t pending_mc;
    uint64_t committed_mc;
    uint64_t last_good_mc;
    uint32_t flip_pending;
    uint32_t vsync_waits;
    uint32_t flip_timeouts;
    uint32_t flip_errors;
    uint32_t tear_blocks;
    uint32_t recovery_count;
    uint32_t modeset_count;
    rdna3_dcn_mode_calc_t calc;
} rdna3_dcn_pipe_sm_t;

typedef struct {
    uint8_t  connected;
    uint8_t  enabled;
    uint8_t  link_trained;
    uint8_t  type;           /* RDNA3_DCN_OUT_* */
    uint8_t  aux_inst;
    uint8_t  hpd_inst;
    int8_t   pipe;           /* -1 none */
    uint8_t  _pad;
    uint32_t hotplug_count;
    uint32_t irq_count;
    uint32_t last_irq_status;
} rdna3_dcn_output_sm_t;

typedef struct {
    uint32_t width, height, pitch_pixels, format;
    uint64_t surface_mc;
    int32_t  x, y;
    uint8_t  enabled;
    uint8_t  _pad[3];
} rdna3_dcn_cursor_sm_t;

#define RDNA3_DCN_MAX_PLANES 4u
typedef struct {
    uint32_t format, pitch_pixels, width, height;
    uint64_t surface_mc;
    uint8_t  enabled;
    uint8_t  _pad[3];
    rdna3_dcn_surface_layout_t layout;
} rdna3_dcn_plane_sm_t;

typedef struct {
    uint8_t  initialized;
    uint8_t  _pad[3];
    rdna3_dcn_clock_if_t clock;
    uint32_t refclk_mhz;
    rdna3_dcn_pipe_sm_t pipe[RDNA3_DCN_MAX_PIPES];
    rdna3_dcn_output_sm_t output[RDNA3_DCN_MAX_OUTPUTS];
    rdna3_dcn_cursor_sm_t cursor[RDNA3_DCN_MAX_PIPES];
    rdna3_dcn_plane_sm_t plane[RDNA3_DCN_MAX_PIPES][RDNA3_DCN_MAX_PLANES];
    uint32_t hotplug_irq_events;
    uint32_t modeset_failures;
    uint32_t atomic_flip_failures;
} rdna3_dcn_state_t;

void rdna3_dcn_state_init(rdna3_dcn_state_t* st, const rdna3_dcn_clock_if_t* clock, uint32_t refclk_mhz);
int rdna3_dcn_calc_mode(const rdna3_dcn_timing_t* tm, uint32_t refclk_mhz, rdna3_dcn_mode_calc_t* out);

/* Adopt an active firmware-configured linear scanout, without touching clocks or PHY. */
int rdna3_dcn_adopt_scanout(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t pipe);

/* Full software modeset state machine: validate -> calc DML/watermarks/timing -> clocks (SMU)
 * -> DCCG/DPPCLK -> DPP/OPP/MPC/HUBBUB/watermarks -> HUBP/OTG -> commit state.
 * On failure rolls back to previous pipe state (no half-programmed committed state).
 *
 * INCOMPLETE: Returns RDNA3_E_UNSUPP. Lacks DML watermark calculation (HUBP DLG/TTU/RQ,
 * HUBBUB watermark sets A-D), DISPCLK/DPPCLK/DCFCLK programming via SMU (mock clock only),
 * DPP/OPP/MPC/HUBBUB pipe setup (stubs only), PHY/DIO/link enable. */
int rdna3_dcn_modeset_sm(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t pipe, uint32_t output_id,
                         const rdna3_dcn_timing_t* tm, uint64_t mc_addr, uint32_t bringup_flags);

/* Atomic page flip with vblank sync / tearing protection / timeout / recovery.
 * If wait_vblank!=0, waits for pending clear; on timeout returns RDNA3_E_TIMEDOUT and
 * performs recovery (restores last_good_mc when possible). */
int rdna3_dcn_atomic_flip_sm(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t pipe, uint64_t mc_addr,
                             uint32_t wait_vblank, uint32_t timeout_ms, rdna3_dcn_flip_status_t* out);

/* DP/HDMI cold bring-up wrappers with error handling and state updates. */
int rdna3_dcn_dp_cold_bringup_sm(rdna3_core_t* c, rdna3_dcn_state_t* st, rdna3_dcn_dmub_t* dmub,
                                 const rdna3_dcn_dp_config_t* cfg, uint32_t bringup_flags);
/* HDMI cold bring-up: calls rdna3_dcn_modeset_sm() (returns RDNA3_E_UNSUPP) and marks
 * link_trained=1 in software state. No real HDMI PHY programming. */
int rdna3_dcn_hdmi_cold_bringup_sm(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t output_id,
                                   const rdna3_dcn_timing_t* tm, uint64_t mc_addr, uint32_t bringup_flags);

/* Hotplug IRQ ingestion (software-side). Reads/acks HPD status and updates output state. */
int rdna3_dcn_hotplug_irq_handle(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t hpd_mask, uint32_t ack);

/* Cursor/plane state machine (mock-testable; HW programming best-effort/unverified). */
int rdna3_dcn_cursor_set_sm(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t pipe,
                            const rdna3_dcn_cursor_t* cur, uint32_t bringup_flags);
int rdna3_dcn_plane_set_sm(rdna3_core_t* c, rdna3_dcn_state_t* st, uint32_t pipe, uint32_t plane,
                           const rdna3_dcn_plane_sm_t* pl, uint32_t bringup_flags);

/* ---- Display Power Management ---- */

/* Gate/ungate display clocks via SMU (DISPCLK, DPPCLK, DCFCLK).
 * Requires RDNA3_DCN_BRINGUP_DCCG and SMU probed. */
int rdna3_dcn_clocks_gate(rdna3_core_t* c, uint32_t pm_flags, uint8_t gate);
int rdna3_dcn_clocks_set_min(rdna3_core_t* c, uint32_t dispclk_khz, uint32_t dppclk_khz, uint32_t dcfclk_khz,
                             uint32_t bringup_flags);

/* PHY power gating (UNIPHY). bringup-gated, UNVERIFIED offsets. */
int rdna3_dcn_phy_power_gate(rdna3_core_t* c, uint32_t phy_inst, uint8_t gate, uint32_t bringup_flags);

/* Display pipe power state: disable/enable pipes for sleep/wake.
 * This blanks HUBP and clears OTG master enable for all active pipes (gate)
 * or re-enables previously active pipes (ungate). */
int rdna3_dcn_pipes_power_state(rdna3_core_t* c, uint8_t enable, uint32_t bringup_flags);

/* Full display sleep/wake preparation (called from KEXT setPowerState).
 * Sleep: gates clocks, disables pipes, gates PHYs.
 * Wake: ungates PHYs, ungates clocks, re-enables pipes. */
int rdna3_dcn_prepare_sleep(rdna3_core_t* c, uint32_t bringup_flags);
int rdna3_dcn_resume_wake(rdna3_core_t* c, uint32_t bringup_flags);

#ifdef __cplusplus
}
#endif
#endif
