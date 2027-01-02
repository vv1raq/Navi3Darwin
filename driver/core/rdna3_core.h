/* RDNA3 core: plain C with no DriverKit dependencies.
 * All hardware access goes through HAL callbacks, so the core is
 * compiled into the dext and can also be tested on a host with a mock HAL. */
#ifndef RDNA3_CORE_H
#define RDNA3_CORE_H

#include <stdint.h>
#include "RDNA3Shared.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_OK        0
#define RDNA3_E_INVAL  (-1)
#define RDNA3_E_NODEV  (-2)
#define RDNA3_E_NOMEM  (-3)
#define RDNA3_E_NOSPC  (-4)
#define RDNA3_E_IO     (-5)
#define RDNA3_E_NOENT  (-6)
#define RDNA3_E_DATA   (-7)   /* malformed / corrupt data from the device */
#define RDNA3_E_TIMEDOUT (-8) /* the device did not answer in time */
#define RDNA3_E_REJECT (-9)   /* the device answered with an error (e.g. SMU command rejected) */
#define RDNA3_E_UNSUPP (-10)  /* hardware / IP version not supported */
#define RDNA3_E_NOTREADY (-11) /* a prerequisite is missing (e.g. ring has no VMID bound) */
#define RDNA3_E_BUSY     (-12) /* resource busy / re-entrant mailbox use */

#define AMD_VENDOR_ID  0x1002

/* The RDNA 3 register BAR (BAR5) is 512 KB. The doorbell BAR (BAR2) is 2 MB,
 * so the 1 MB upper bound keeps the doorbell from being mistaken for MMIO. */
#define RDNA3_MMIO_MIN_SIZE (128ull * 1024)
#define RDNA3_MMIO_MAX_SIZE (1024ull * 1024)
#define RDNA3_DMA_MAX_SIZE  (256ull * 1024 * 1024)
#define RDNA3_DMA_DEVICE_LIMIT (1024ull * 1024 * 1024)
#define RDNA3_RING_MAX_TRACKED 256u
#ifndef RDNA3_DCN_MAX_PIPES
#define RDNA3_DCN_MAX_PIPES 4
#endif

typedef struct rdna3_hal {
    void* ctx;
    int  (*cfg_read16)(void* ctx, uint16_t off, uint16_t* v);
    int  (*cfg_write16)(void* ctx, uint16_t off, uint16_t v);
    int  (*bar_info)(void* ctx, uint8_t i, uint8_t* mem_index, uint64_t* size, uint8_t* type);
    int  (*mmio_read32)(void* ctx, uint8_t bar, uint32_t off, uint32_t* v);
    int  (*mmio_write32)(void* ctx, uint8_t bar, uint32_t off, uint32_t v);
    /* Allocate a DMA buffer; opaque is a platform handle, iova is the address the GPU uses. */
    int  (*dma_alloc)(void* ctx, uint64_t size, void** opaque, uint64_t* iova);
    void (*dma_free)(void* ctx, void* opaque);
    /* Optional (may be NULL): sleep for at least ms milliseconds. */
    void (*delay_ms)(void* ctx, uint32_t ms);
    /* Optional (may be NULL): 32-bit config space access, including extended space. */
    int  (*cfg_read32)(void* ctx, uint16_t off, uint32_t* v);
    int  (*cfg_write32)(void* ctx, uint16_t off, uint32_t v);
    /* Optional: give a resized BAR a new address (see rdna3_rebar.h). */
    int  (*bar_reassign)(void* ctx, uint8_t bar, uint64_t size);
    /* Optional: CPU address of a dma_alloc() buffer. Required by GPUVM/GART. */
    void* (*dma_cpu)(void* ctx, void* opaque);
    /* Optional interrupt source handling (DriverKit HAL: IOInterruptDispatchSource /
     * OSAction, MSI-X). irq_create() stores the source handle in *source;
     * irq_dispatch() is called with the source and the interrupt index.
     * All three may be NULL, which disables interrupt-driven rings. */
    int  (*irq_create)(void* ctx, uint32_t* source);
    void (*irq_destroy)(void* ctx, uint32_t source);
    void (*irq_dispatch)(void* ctx, uint32_t source, uint32_t irq_index);
    /* Optional: one 64-bit store to a BAR (doorbells are 64-bit, WDOORBELL64 in amdgpu).
     * When NULL, rdna3_bar_write64() falls back to two 32-bit stores. */
    int  (*mmio_write64)(void* ctx, uint8_t bar, uint32_t off, uint64_t v);
} rdna3_hal_t;

typedef struct {
    void*    opaque;
    uint64_t iova;
    uint64_t size;
    uint8_t  used;
    uint16_t pins; /* non-zero while hardware/firmware may reference this allocation */
} rdna3_dma_slot_t;

typedef struct {
    rdna3_hal_t      hal;
    RDNA3Info        info;
    uint8_t          mmio_bar;      /* 0xFF = not found */
    uint64_t         mmio_size;
    uint8_t          vram_bar;      /* BAR index for VRAM aperture (usually BAR0), 0xFF = none */
    uint64_t         vram_bar_size;
    uint8_t          doorbell_bar;  /* BAR index for doorbell BAR (usually BAR2), 0xFF = none */
    uint64_t         doorbell_bar_size;
    rdna3_dma_slot_t dma[RDNA3_MAX_DMA];
    uint8_t          ip_valid;      /* set once IP discovery has succeeded */
    RDNA3IPSummary   ip_info;
    RDNA3IPEntry     ip[RDNA3_MAX_IP];
    uint8_t          smu_valid;     /* set once the SMU v13 probe has succeeded */
    uint8_t          smu_busy;      /* mailbox in-flight guard (single-threaded bring-up) */
    RDNA3SMUInfo     smu_info;
    uint8_t          psp_valid;     /* complete PSP register snapshot */
    uint32_t         sos_pending;   /* DMA slot + 1 until SOS boot is confirmed */
    uint64_t         sos_pending_addr; /* also tracks uploads staged in VRAM */
    uint32_t         sos_pending_size;
    RDNA3PSPInfo     psp_info;
    uint8_t          vram_aperture_valid;  /* rdna3_gmc_probe_aperture() succeeded */
    uint64_t         vram_fb_start;        /* MC address of VRAM offset 0 (fb_start) */
    uint64_t         vram_visible;         /* bytes of VRAM reachable through BAR0 */
    uint8_t          gart_aperture_valid;
    uint64_t         gart_start, gart_end; /* inclusive MC/GPU virtual aperture bounds */
    uint8_t          vram_reserved_count;
    struct { uint64_t offset, size; } vram_reserved[4]; /* active firmware/display scanout surfaces */
    struct rdna3_vram_layout* vram_layout; /* single source of truth, owned by GMC */
    RDNA3Ring       rings[RDNA3_MAX_RINGS];   /* rings created through rdna3_ring_* */
    uint32_t        nrings;
    uint16_t        ring_dma_refs[RDNA3_MAX_RINGS][RDNA3_MAX_DMA]; /* outstanding submit refs per DMA slot */
    uint16_t        ring_submit_dma[RDNA3_MAX_RINGS][RDNA3_RING_MAX_TRACKED]; /* DMA slot per tracked in-flight submit position */
    uint8_t         ring_submit_live[RDNA3_MAX_RINGS][RDNA3_RING_MAX_TRACKED]; /* 1 if position holds an in-flight submit ref */
    uint32_t        ring_retired_seq[RDNA3_MAX_RINGS]; /* next submission seq to retire (free-running, matches rptr) */
    /* DCN display state (software bookkeeping, no HW side effects). */
    uint64_t        dcn_requested_mc[RDNA3_DCN_MAX_PIPES];
    uint64_t        dcn_flip_count[RDNA3_DCN_MAX_PIPES];
    uint64_t        dcn_vblank_count[RDNA3_DCN_MAX_PIPES];
    uint8_t         dcn_last_vblank[RDNA3_DCN_MAX_PIPES];
    uint8_t         dcn_vblank_irq_enabled[RDNA3_DCN_MAX_PIPES];
    uint8_t         dcn_cursor_enabled[RDNA3_DCN_MAX_PIPES];
    uint64_t        dcn_cursor_mc[RDNA3_DCN_MAX_PIPES];
} rdna3_core_t;

int  rdna3_core_probe_passive(rdna3_core_t* c); /* PCI IDs and BAR metadata only */
static inline int rdna3_mmio_range_valid(uint64_t length, uint32_t offset, uint32_t width)
{
    return (width == 4 || width == 8) && !(offset & (width - 1)) &&
           length >= width && offset <= length - width;
}
int  rdna3_is_supported(uint16_t vendor, uint16_t device);
int  rdna3_core_init(rdna3_core_t* c, const rdna3_hal_t* hal);
int  rdna3_core_probe(rdna3_core_t* c);      /* IDs, bus master enable, BAR classification */
void rdna3_core_shutdown(rdna3_core_t* c);   /* frees all DMA slots and rings */

/* Re-read BAR info from HAL and classify MMIO/VRAM/doorbell roles.
 * Safe to call after BAR resize/reassignment. */
int  rdna3_core_refresh_bars(rdna3_core_t* c);

/* 64-bit store to BAR `bar` at byte offset `off` (8-byte aligned). Uses hal.mmio_write64
 * if present; otherwise writes the high dword first and the low dword last, so the low
 * dword (the one that changes on every update of a free-running pointer) lands last.
 * Returns RDNA3_OK, RDNA3_E_INVAL (misaligned) or RDNA3_E_IO. */
int  rdna3_bar_write64(rdna3_core_t* c, uint8_t bar, uint32_t off, uint64_t v);

int  rdna3_reg_read(rdna3_core_t* c, uint32_t off, uint32_t* v);
int  rdna3_reg_write(rdna3_core_t* c, uint32_t off, uint32_t v);

int  rdna3_dma_alloc(rdna3_core_t* c, uint64_t size, uint32_t* slot, uint64_t* iova);
int  rdna3_dma_free(rdna3_core_t* c, uint32_t slot);
int  rdna3_dma_pin(rdna3_core_t* c, uint32_t slot);
int  rdna3_dma_unpin(rdna3_core_t* c, uint32_t slot);
int  rdna3_dma_get(rdna3_core_t* c, uint32_t slot, void** opaque);

#ifdef __cplusplus
}
#endif
#endif


