/* DCN 3.2 pipe replay: register values of one lit pipe captured on a working
 * driver, in programming order. Used to light a pipe when the firmware left
 * the display off (no GOP/LUX base state to inherit).
 *
 * Groups: 1 pixel-clock DTO  2 OPTC/OTG clocks  3 OTG timing  4 OPP/FMT
 *         5 MPC output       6 DIG/DP stream    7 OTG enable  8 test pattern
 *         9 DP stream enable
 */
#ifndef RDNA3_DCN_REPLAY_H
#define RDNA3_DCN_REPLAY_H

#include <stdint.h>
#include "rdna3_core.h"
#include "mode_timing.h"

typedef struct {
    uint8_t  group;      /* programming phase, see header comment */
    uint8_t  base_idx;   /* DMU segment the dword belongs to */
    uint16_t dword;      /* offset inside that segment, in dwords */
    uint32_t value;      /* captured value (1920x1080@60 baseline) */
    const char* name;   /* register name, for the bring-up log */
} rdna3_dcn_replay_entry_t;

/* The baseline capture table (1920x1080@60, DP, pipe 0). */
extern const rdna3_dcn_replay_entry_t rdna3_dcn_replay_table[];
extern const uint32_t rdna3_dcn_replay_count;

/* Write the whole capture to the hardware in programming order, optionally
 * rescaling registers that depend on the video mode (navi3_mode_register).
 * `mc_addr` overrides the HUBP primary surface address when non-zero.
 * Returns RDNA3_OK or the first register write error. */
int rdna3_dcn_replay_pipe(rdna3_core_t* c, uint32_t pipe, uint64_t mc_addr,
                          const struct navi3_mode* mode, uint32_t bringup_flags);

#endif
