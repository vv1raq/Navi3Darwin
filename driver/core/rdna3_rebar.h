/* PCIe Resizable BAR (extended capability 0x0015) for BAR0, the CPU window into VRAM.
 *
 * Full ReBAR relocation includes:
 *  - BAR0 size programming (ReBAR capability)
 *  - PCIe bridge window programming (upstream/downstream bridges)
 *  - Root complex / switch window updates
 *  - BAR address reassignment via platform firmware
 */
#ifndef RDNA3_REBAR_H
#define RDNA3_REBAR_H

#include <stdint.h>
#include "rdna3_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_PCI_EXT_CAP_START  0x100u
#define RDNA3_PCI_EXT_CAP_REBAR  0x0015u

/* ReBAR capability structure */
typedef struct {
    uint16_t cap_off;          /* config offset of the capability */
    uint8_t  entry;            /* entry that describes BAR0 */
    uint8_t  current_code;     /* size = 1 MB << code */
    uint32_t supported;        /* bit n set: size 1 MB << n is supported */
} rdna3_rebar_t;

/* ReBAR relocation configuration */
typedef struct {
    uint8_t  enable_bridge_windows;    /* program upstream/downstream bridge windows */
    uint8_t  enable_root_complex;      /* program root complex windows */
    uint8_t  enable_switch_ports;      /* program switch port windows */
    uint8_t  require_platform_firmware;/* require platform firmware for BAR assignment */
    uint64_t alignment_mask;           /* required alignment for new BAR address */
    uint64_t min_address;              /* minimum allowed BAR address */
    uint64_t max_address;              /* maximum allowed BAR address */
} rdna3_rebar_relocation_config_t;

/* ReBAR relocation result */
typedef struct {
    uint64_t new_bar0_address;         /* new BAR0 base address */
    uint64_t new_bar0_size;            /* new BAR0 size */
    uint64_t bridge_window_base;       /* upstream bridge window base */
    uint64_t bridge_window_size;       /* upstream bridge window size */
    uint8_t  relocation_performed;     /* whether relocation was actually performed */
} rdna3_rebar_relocation_result_t;

/* Find the capability and the BAR0 entry. RDNA3_E_UNSUPP if the HAL has no 32-bit config
 * access, RDNA3_E_NOENT if the device has no resizable BAR0. */
int rdna3_rebar_query(rdna3_core_t* c, rdna3_rebar_t* out);

/* Largest supported size code that is not bigger than needed to cover vram_size. */
int rdna3_rebar_best_code(const rdna3_rebar_t* r, uint64_t vram_size, uint8_t* code);

/* Program a new BAR0 size with full relocation support.
 * Must run while nothing uses BAR0 and before the MMIO BAR is used by anyone else.
 * If relocation_config is NULL, uses default conservative behavior.
 * If relocation_result is not NULL, it will be filled with relocation details. */
int rdna3_rebar_resize(rdna3_core_t* c, uint8_t code);

/* Full ReBAR relocation with bridge window programming.
 * This performs the complete relocation sequence including bridge window programming.
 * Returns RDNA3_OK on success, or negative error code. */
int rdna3_rebar_relocate(rdna3_core_t* c, uint8_t code,
                         const rdna3_rebar_relocation_config_t* config,
                         rdna3_rebar_relocation_result_t* result);

/* Query ReBAR relocation capability without performing relocation.
 * Returns RDNA3_OK if relocation is supported, fills result with capabilities. */
int rdna3_rebar_query_relocation(rdna3_core_t* c, rdna3_rebar_t* out);

/* Platform-specific BAR address assignment callback.
 * Platform firmware must provide a suitable address within the allowed range.
 * Returns RDNA3_OK with assigned address in *address, or RDNA3_E_NOSPC if no space. */
typedef int (*rdna3_rebar_assign_addr_fn)(void* ctx, uint64_t size, uint64_t alignment,
                                          uint64_t min_addr, uint64_t max_addr,
                                          uint64_t* address);

/* Set platform-specific BAR address assignment callback.
 * If not set, rdna3_rebar_relocate will use hal.bar_reassign for legacy behavior. */
void rdna3_rebar_set_assign_addr_fn(rdna3_core_t* c, rdna3_rebar_assign_addr_fn fn, void* ctx);

#ifdef __cplusplus
}
#endif
#endif
