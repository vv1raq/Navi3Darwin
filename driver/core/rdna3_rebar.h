/* PCIe Resizable BAR (extended capability 0x0015) for BAR0, the CPU window into VRAM.
 *
 * Without resizing, BAR0 is usually 256 MB. Changing the size moves the BAR, so the host
 * has to assign it a new address (and possibly grow the bridge windows above it). A driver
 * cannot do that by itself: rdna3_rebar_resize() needs the hal.bar_reassign callback and
 * returns RDNA3_E_UNSUPP without touching the device when there is none. PCIDriverKit has
 * no such service, so in the dext this is query-only: enable Resizable BAR in the firmware
 * setup and the driver picks up the large BAR. */
#ifndef RDNA3_REBAR_H
#define RDNA3_REBAR_H

#include <stdint.h>
#include "rdna3_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_PCI_EXT_CAP_START  0x100u
#define RDNA3_PCI_EXT_CAP_REBAR  0x0015u

typedef struct {
    uint16_t cap_off;          /* config offset of the capability */
    uint8_t  entry;            /* entry that describes BAR0 */
    uint8_t  current_code;     /* size = 1 MB << code */
    uint32_t supported;        /* bit n set: size 1 MB << n is supported */
} rdna3_rebar_t;

/* Find the capability and the BAR0 entry. RDNA3_E_UNSUPP if the HAL has no 32-bit config
 * access, RDNA3_E_NOENT if the device has no resizable BAR0. */
int rdna3_rebar_query(rdna3_core_t* c, rdna3_rebar_t* out);

/* Largest supported size code that is not bigger than needed to cover vram_size. */
int rdna3_rebar_best_code(const rdna3_rebar_t* r, uint64_t vram_size, uint8_t* code);

/* Program a new BAR0 size. Must run while nothing uses BAR0 and before the MMIO BAR is
 * used by anyone else (memory decoding is switched off for the duration). */
int rdna3_rebar_resize(rdna3_core_t* c, uint8_t code);

#ifdef __cplusplus
}
#endif
#endif
