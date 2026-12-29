// Navi3Darwin display mode timing and register recomputation.
// No kernel dependencies; builds in kext and host tests.

#ifndef NAVI3_MODE_TIMING_H
#define NAVI3_MODE_TIMING_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct navi3_mode {
    uint32_t pclk_khz;          // pixel clock in kHz
    uint16_t h_active, h_fp, h_sync, h_bp, h_total;
    uint16_t v_active, v_fp, v_sync, v_bp, v_total;
    uint8_t  h_sync_pos, v_sync_pos;   // 1 = positive polarity
    uint8_t  preferred;
    uint8_t  vic;                   // CTA-861 VIC, or 0
    uint16_t refresh_hz;            // rounded
};

struct navi3_mode_ctx {
    const struct navi3_mode *mode;
    unsigned pitch_pixels;        // scanout pitch in pixels
    unsigned lanes;               // DisplayPort lanes in use
};

// Baseline capture: CTA VIC 16, 1920x1080@60, 148.5 MHz.
const struct navi3_mode *navi3_base_mode(void);

unsigned navi3_pitch_pixels(unsigned width);

// Returns 1 and fills *out when the register `name` depends on the video mode;
// baseValue is the value from the baseline capture. Returns 0 when the register
// keeps its baseline value.
int navi3_mode_register(const char *name, uint32_t base_value,
                        const struct navi3_mode_ctx *ctx, uint32_t *out);

// DENTIST_DISPCLK_CNTL for a mode. VBIOS leaves DISPCLK around 165 MHz, enough for
// pixel clocks up to ~160 MHz. Above that the divider code (bits 30-24, mirrored into
// bits 14-8 and 6-0 for the two DPPCLK dividers) must be lowered. The DENTIST VCO is
// 4.3 GHz; the divider runs in quarter steps: DISPCLK = 4.3 GHz * 4 / units.
// Returns the register value; *changed is set when it differs from `current`.
uint32_t navi3_dispclk_register(uint32_t current, const struct navi3_mode *mode, int *changed);

// Convert a DENTIST_DISPCLK_CNTL value to kHz.
uint32_t navi3_dispclk_khz(uint32_t value);

#ifdef __cplusplus
}
#endif

#endif // NAVI3_MODE_TIMING_H
