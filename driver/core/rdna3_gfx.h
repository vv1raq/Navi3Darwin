/* GFX11/RDNA3 graphics bring-up state and firmware sequencing. */
#ifndef RDNA3_GFX_H
#define RDNA3_GFX_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_fw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_GFX_RING_SIZE (64u << 10)
#define RDNA3_GFX_RLC_LOAD_ADDR 0x2000u

/* The ring is followed by one writeback page the CP writes into / polls:
 *   +0x00  u32  rptr    (CP -> CPU, CP_RB0_RPTR_ADDR)
 *   +0x08  u64  wptr    (CPU -> CP, CP_RB_WPTR_POLL_ADDR; written before the doorbell)
 *   +0x10  u64  fence   (RELEASE_MEM target, see rdna3_n48n / rdna3_submit)
 *   +0x20  u64  scratch (WRITE_DATA smoke target) */
#define RDNA3_GFX_WB_SIZE       4096u
#define RDNA3_GFX_WB_RPTR_OFF   0x00u
#define RDNA3_GFX_WB_WPTR_OFF   0x08u
#define RDNA3_GFX_WB_FENCE_OFF  0x10u
#define RDNA3_GFX_WB_SCRATCH_OFF 0x20u

/* Doorbell: AMDGPU_NAVI10_DOORBELL_GFX_RING0 is 0x8B (64-bit slots); the CP and
 * amdgpu use the dword index (<< 1). Byte offset inside BAR2 = index * 4. */
#define RDNA3_GFX_DOORBELL_INDEX (0x8Bu << 1)

typedef enum {
    RDNA3_GFX_STAGE_NONE = 0,
    RDNA3_GFX_STAGE_RLC,
    RDNA3_GFX_STAGE_PFP,
    RDNA3_GFX_STAGE_ME,
    RDNA3_GFX_STAGE_MEC,
    RDNA3_GFX_STAGE_MES,
    RDNA3_GFX_STAGE_CONSTANTS,
    RDNA3_GFX_STAGE_RING,
    RDNA3_GFX_STAGE_READY
} rdna3_gfx_stage_t;

/* Makes `npages` 4 KB pages of bus-contiguous system memory at `iova` visible to the GPU
 * (VMID 0) and returns the GPU address. The dext backs this with the GART. */
typedef struct {
    void* ctx;
    int  (*map)(void* ctx, uint64_t iova, uint32_t npages, uint64_t* gpu_addr);
    void (*unmap)(void* ctx, uint64_t gpu_addr, uint32_t npages);
} rdna3_gfx_mapper_t;

/* One staged RS64 image (instructions + data). gpu_addr == 0: nothing staged. */
typedef struct {
    uint32_t slot;
    uint32_t npages;
    uint64_t gpu_addr;
} rdna3_gfx_fwbuf_t;

#define RDNA3_GFX_RS64_BUFS 3u   /* PFP, ME, MEC */

typedef struct {
    rdna3_gfx_stage_t stage;
    uint32_t gc_base;           /* BASE_IDX 0 (CP ring / GRBM_SOFT_RESET / CP_STAT) */
    uint32_t gc_base1;          /* BASE_IDX 1 (CP ucode / RLC GPM / CP_ME_CNTL / GRBM_GFX_CNTL) */
    uint32_t gc_num_base;
    uint32_t gc_major;
    uint32_t gc_minor;
    uint32_t gc_revision;
    uint32_t ring_slot;
    uint32_t ring_index;
    uint64_t ring_iova;
    uint32_t ring_size;
    uint32_t rlc_loaded;
    uint32_t pfp_loaded;
    uint32_t me_loaded;
    uint32_t mec_loaded;
    uint32_t mes_loaded;
    uint32_t constants_initialized;   /* rdna3_gfx_init_constants() ran */
    uint32_t gfx_enabled;
    uint32_t rlc_running;       /* RLC_CNTL.RLC_ENABLE_F32 set by us */
    uint32_t rlc_csib_loaded;
    uint64_t wb_iova;          /* writeback page, bus address */
    uint64_t ring_gpu;         /* address the CP uses for the ring (GART); 0 = ring_iova */
    uint64_t wb_gpu;           /* address the CP uses for the writeback page; 0 = wb_iova */
    uint32_t doorbell_index;   /* dword index in BAR2; 0 = no doorbell */
    uint32_t csib_dw;          /* clear-state buffer size in dwords */
    uint64_t csib_gpu;         /* clear-state buffer GPU address */
    uint32_t csib_slot;        /* DMA slot backing CSIB (0xFFFFFFFF = none) */
    uint32_t csib_npages;
    rdna3_gfx_mapper_t mapper; /* set after rdna3_gfx_probe(); required for RS64 firmware */
    rdna3_gfx_fwbuf_t  rs64[RDNA3_GFX_RS64_BUFS];

    /* Diagnostics for the last failed bring-up step (best-effort snapshot). */
    rdna3_gfx_stage_t fail_stage;
    int32_t  last_error;
    uint32_t last_cp_stat;
    uint32_t last_rb_active;
    uint32_t last_grbm_soft_reset;
    uint32_t last_rlc_cntl;
    uint32_t last_me_cntl;
    uint32_t last_mec_cntl;
    uint32_t last_rb_cntl;
} rdna3_gfx_t;

typedef struct {
    rdna3_gfx_stage_t stage;
    rdna3_gfx_stage_t fail_stage;
    int32_t  error;
    uint32_t cp_stat;
    uint32_t rb_active;
    uint32_t grbm_soft_reset;
    uint32_t rlc_cntl;
    uint32_t me_cntl;
    uint32_t mec_cntl;
    uint32_t rb_cntl;
} rdna3_gfx_status_t;

/* Emit backend for rdna3_n48n_ring_t. The dext owns this and passes its address
 * as the ring ctx; it stays valid across gfx stop/start as long as core/gfx do. */
typedef struct {
    rdna3_core_t* core;
    rdna3_gfx_t*  gfx;
    uint8_t  doorbell_bar;
    uint8_t  doorbell_bar_valid;
    uint8_t  _pad[2];
    uint32_t wptr;             /* software write pointer in dwords (free-running, 32-bit) */
} rdna3_gfx_ring_t;

int rdna3_gfx_probe(rdna3_core_t* c, rdna3_gfx_t* gfx);
/* RLC (v2.x) stops the RLC, loads every sub-image of the blob and starts it, as
 * gfx_v11_0_rlc_resume() does for direct load (without the clear-state buffer).
 * PFP/ME/MEC accept only v2.0 (RS64) images; legacy v1 images are refused with RDNA3_E_UNSUPP
 * before any register is written. An RS64 image is copied into its own
 * DMA buffer, mapped through gfx->mapper and stays allocated until reload or rdna3_gfx_stop().
 * RDNA3_E_NOTREADY without a mapper.
 *
 * RS64 (GC11) limitations (explicit): graphics pipe 0 only is programmed for PFP/ME;
 * MEC is loaded then left HALTED with all pipes reset/invalidate state set by the loader
 * (no compute queues are created/enabled here). Compute bring-up is out of scope. */
/* Direct IMU load and start, as imu_v11_0.c does for direct loading. Only valid
 * before any other GC firmware is loaded. A running IMU is left untouched. */
int rdna3_gfx_load_imu(rdna3_core_t* c, rdna3_gfx_t* gfx,
                       uint32_t dma_slot, uint32_t blob_size);

int rdna3_gfx_load_ucode(rdna3_core_t* c, rdna3_gfx_t* gfx,
                         rdna3_fw_kind_t kind, uint32_t dma_slot,
                         uint32_t blob_size);
/* Take over PFP/ME/MEC that the PSP loaded (RLC autoload complete): set the program counters.
 * Follow with rdna3_gfx_start() and rdna3_gfx_mec_start(). */
int rdna3_gfx_adopt_psp(rdna3_core_t* c, rdna3_gfx_t* gfx, const rdna3_fw_rs64_t* pfp,
                        const rdna3_fw_rs64_t* me, const rdna3_fw_rs64_t* mec);

int rdna3_gfx_init_ring(rdna3_core_t* c, rdna3_gfx_t* gfx,
                        uint32_t ring_size);
/* Address of the ring / writeback page as the CP sees it (GART once mapped, else bus). */
uint64_t rdna3_gfx_ring_addr(const rdna3_gfx_t* gfx);
uint64_t rdna3_gfx_wb_addr(const rdna3_gfx_t* gfx);
int rdna3_gfx_start(rdna3_core_t* c, rdna3_gfx_t* gfx);
int rdna3_gfx_stop(rdna3_core_t* c, rdna3_gfx_t* gfx);
/* Split shutdown for callers with an external ring mapping. Release only
 * after successful quiesce and removal of the GART mapping. */
int rdna3_gfx_quiesce(rdna3_core_t* c, rdna3_gfx_t* gfx);
int rdna3_gfx_release_stopped(rdna3_core_t* c, rdna3_gfx_t* gfx);

/* gfx_v11_0_constants_init(): GRBM read timeout, golden registers, per-VMID
 * SH_MEM_CONFIG/SH_MEM_BASES and compute-VMID (8..15) GDS/debug setup.
 * Call once between the memory hub init and rdna3_gfx_start(). Idempotent. */
int rdna3_gfx_init_constants(rdna3_core_t* c, rdna3_gfx_t* gfx);

/* GRBM soft reset of GFX/CP (see gfx_v11_0_soft_reset). Disables the ring, pulses the reset
 * bits, clears the *_loaded flags (the microcode must be loaded again). The ring memory is
 * kept. RDNA3_E_NODEV if the register reads as all ones, RDNA3_E_IO on a HAL failure. */
int rdna3_gfx_soft_reset(rdna3_core_t* c, rdna3_gfx_t* gfx);

/* Best-effort snapshot of key CP/GRBM/RLC registers for diagnostics/logging. */
int rdna3_gfx_get_status(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_status_t* out);

/* Bind an emit backend to a probed core/gfx pair. Does not touch hardware. */
int rdna3_gfx_ring_init(rdna3_gfx_ring_t* r, rdna3_core_t* c, rdna3_gfx_t* gfx);
/* rdna3_n48n_ring_t.emit: append ndw PM4 dwords to the GFX ring and ring the
 * doorbell. Fails with RDNA3_E_NOTREADY while the GFX ring/CP is not active. */
int rdna3_gfx_ring_emit(void* ctx, const uint32_t* dw, uint32_t ndw);
void rdna3_gfx_ring_fini(rdna3_gfx_ring_t* r);

/* Returns RDNA3_OK only when the GFX ring is programmed and CP_RB_ACTIVE indicates
 * the CP is actually running. Does not modify state. */
int rdna3_gfx_ring_active(rdna3_core_t* c, rdna3_gfx_t* gfx);

/* Minimal PM4 smoke submit on the real GFX ring:
 *   NOP + WRITE_DATA (memory) to WB scratch + RELEASE_MEM writing fence.
 * Polls the WB fence for completion. No userspace register writes. */
int rdna3_gfx_smoke_submit(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_ring_t* ring,
                           uint32_t timeout_ms, uint64_t* fence_out);

/* Submit a PM4 indirect buffer (IB) on the real GFX ring and append a RELEASE_MEM
 * fence to the WB fence page. `ib_gpu` must be 4-byte aligned; `ib_dw` is in dwords.
 * Polls the WB fence for completion. Returns RDNA3_E_TIMEDOUT on timeout and snapshots
 * diagnostics. */
int rdna3_gfx_submit_ib(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_ring_t* ring,
                        uint64_t ib_gpu, uint32_t ib_dw,
                        uint32_t timeout_ms, uint64_t* fence_out);

/* Read the current GFX WB fence value. */
int rdna3_gfx_read_fence(rdna3_core_t* c, rdna3_gfx_t* gfx, uint64_t* fence_out);

/* Wait for the GFX WB fence to reach (or pass) `value`. */
int rdna3_gfx_wait_fence(rdna3_core_t* c, rdna3_gfx_t* gfx, uint64_t value, uint32_t timeout_ms);

/* Wait until CP has consumed all submitted ring dwords (rptr == wptr). */
int rdna3_gfx_ring_wait_idle(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_ring_t* ring, uint32_t timeout_ms);
/* Best-effort recovery: soft reset GFX/CP and mark ring as not ready.
 * Caller must reload firmware and re-init/start ring before reuse. */
int rdna3_gfx_ring_recover(rdna3_core_t* c, rdna3_gfx_t* gfx, rdna3_gfx_ring_t* ring);

/* Controlled MEC start (unhalt) after RS64 load. Safe no-op if already started.
 * This only unhals MEC; compute queue creation is handled by MES. */
int rdna3_gfx_mec_start(rdna3_core_t* c, rdna3_gfx_t* gfx);

/* Program RLC clear-state indirect buffer (CSIB) registers. */
int rdna3_gfx_rlc_program_csib(rdna3_core_t* c, rdna3_gfx_t* gfx, uint64_t gpu_addr, uint32_t size_dw);
/* Copy CSIB payload from a DMA slot into a pinned/mapped buffer and program RLC_CSIB_*. */
int rdna3_gfx_load_csib(rdna3_core_t* c, rdna3_gfx_t* gfx, uint32_t dma_slot, uint32_t size_bytes);

/* ---- Power Management ---- */

/* GFXOFF sequence: coordinate RLC PG/CG with SMU for graphics engine power gating.
 * Requires: RLC loaded, CP idle, SMU probed. */
int rdna3_gfx_enter_gfxoff(rdna3_core_t* c, rdna3_gfx_t* gfx);
int rdna3_gfx_exit_gfxoff(rdna3_core_t* c, rdna3_gfx_t* gfx);

/* RLC PG/CG control (independent of GFXOFF, for runtime power management). */
int rdna3_gfx_rlc_enable_pg(rdna3_core_t* c, rdna3_gfx_t* gfx, uint8_t enable);
int rdna3_gfx_rlc_enable_cgcg(rdna3_core_t* c, rdna3_gfx_t* gfx, uint8_t enable);

/* Sleep/wake preparation: quiesce engines, save/restore minimal state.
 * These are called from the KEXT setPowerState handler. */
int rdna3_gfx_prepare_sleep(rdna3_core_t* c, rdna3_gfx_t* gfx);
int rdna3_gfx_resume_wake(rdna3_core_t* c, rdna3_gfx_t* gfx);

/* PCIe link power management (L1/L2 sub-states) via SMU. */
int rdna3_gfx_pcie_set_l1_l2(rdna3_core_t* c, rdna3_gfx_t* gfx, uint8_t enable);

#ifdef __cplusplus
}
#endif
#endif
