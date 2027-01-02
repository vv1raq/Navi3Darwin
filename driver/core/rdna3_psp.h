/* PSP (MP0) secure-OS boot for RDNA 3.
 *
 * Protocol from amdgpu psp_v13_0.c (psp_v13_0_bootloader_load_sos). The MP0
 * register base comes from IP discovery; the register numbers are the MP0
 * block offsets from mp_13_0_0_offset.h:
 *
 *     MP0_SMN_C2PMSG_35  0x0063   command / bootloader status (bit 31 = ready)
 *     MP0_SMN_C2PMSG_36  0x0064   firmware address >> 20
 *     MP0_SMN_C2PMSG_58  0x007a   SOS firmware version
 *     MP0_SMN_C2PMSG_81  0x0091   SOS sign of life (non-zero = running)
 *
 * The firmware must already be in GPU-visible memory. rdna3_psp_load_slot()
 * takes a host-provided DMA buffer (mapped by the user client), validates and
 * compacts the SOS payload in place, and boots from a 1 MB aligned MC address
 * inside that buffer. The buffer must be at least 2 MB so a 1 MB aligned
 * window can always be found. Whether that IOVA is actually reachable by the
 * PSP before the GMC is up is a platform property; see docs/DRIVER.md.
 */
#ifndef RDNA3_PSP_H
#define RDNA3_PSP_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_gfx.h"
#include "rdna3_fw.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Dword offsets inside the MP0 block (base index 0). */
#define RDNA3_MP0_SMN_C2PMSG_35  0x0063u
#define RDNA3_MP0_SMN_C2PMSG_36  0x0064u
#define RDNA3_MP0_SMN_C2PMSG_58  0x007Au
#define RDNA3_MP0_SMN_C2PMSG_81  0x0091u

#define RDNA3_PSP_BL__LOAD_SOSDRV  0x20000u
#define RDNA3_PSP_FW_ALIGN         (1u << 20)   /* C2PMSG_36 carries addr >> 20 */
#define RDNA3_PSP_BOOT_DELAY_MS    20u
#define RDNA3_PSP_POLL_MS          1000u
#define RDNA3_PSP_SOS_POLL_MS      2000u

/* Resolve MP0 and read the current status into c->psp_info / c->psp_valid.
 * Only reads registers. Returns RDNA3_OK even when the SOS is not running;
 * inspect kRDNA3PSPFlagSosAlive. Returns RDNA3_E_NOENT without IP discovery,
 * RDNA3_E_UNSUPP for an MP0 that is not v13, RDNA3_E_DATA for a bad entry. */
int rdna3_psp_probe(rdna3_core_t* c);

/* Boot the SOS from `fw_mc_addr` (1 MB aligned GPU/MC address). `fw_size` is
 * the SOS payload size, at most 1 MB. The payload must already be copied to
 * that address by the caller. Returns immediately with RDNA3_OK if the SOS is
 * already alive. RDNA3_E_INVAL for a misaligned/out-of-range address,
 * RDNA3_E_TIMEDOUT if the bootloader or the SOS never answered,
 * RDNA3_E_NODEV if the device reads all ones. */
int rdna3_psp_load_sos(rdna3_core_t* c, uint64_t fw_mc_addr, uint32_t fw_size);

/* Validate the .bin image held in a host-provided DMA slot, move its SOS
 * payload to a 1 MB aligned offset in the same buffer, and boot it. The host
 * must allocate at least 2 MB and fill the slot with the complete .bin file.
 * The slot must have a CPU mapping (hal.dma_cpu).
 *
 * This stages the firmware in system memory (an IODMACommand buffer). The PSP
 * may not be able to read that IOVA before the GMC is up, so rdna3_psp_load_vram()
 * is the preferred path once the BAR0 aperture is known. */
int rdna3_psp_load_slot(rdna3_core_t* c, uint32_t slot, uint32_t blob_size);

/* Preferred path: take the complete .bin from a DMA slot, validate it, copy the
 * SOS payload into VRAM through BAR0 at `vram_offset` (a VRAM offset, not an MC
 * address), and boot from `c->vram_fb_start + vram_offset`. Requires
 * rdna3_gmc_probe_aperture() to have succeeded and the payload to fit inside
 * `c->vram_visible`; the resulting MC address must be 1 MB aligned. */
int rdna3_psp_load_vram(rdna3_core_t* c, uint32_t slot, uint32_t blob_size,
                        uint64_t vram_offset);

/* Read-only refresh of c->psp_info (PSP status plus C2PMSG_58 version). */
void rdna3_psp_dump_status(rdna3_core_t* c);

/* Pick a safe 1MB-aligned VRAM offset for SOS staging (VRAM offset, not MC addr).
 * Scans upward from RDNA3_VRAM_RESERVED_PREFIX, skipping reserved/layout regions.
 * Returns RDNA3_OK and writes *out_offset, or RDNA3_E_NOSPC. */
int rdna3_psp_select_vram_offset(const rdna3_core_t* c, uint32_t size,
                                 uint64_t* out_offset);

/* Validate and load a firmware blob by kind from a DMA slot.
 * SOS: boots via PSP (VRAM path when vram_offset != 0 and aperture is valid,
 *      otherwise system-memory slot path).
 * Other kinds: validates format only; actual hardware programming is done by
 * the corresponding engine (GFX/MES/SDMA/VCN/SMU) and may require PSP ring
 * commands not implemented in this bring-up driver. */
int rdna3_psp_load_firmware(rdna3_core_t* c, rdna3_fw_kind_t kind,
                            uint32_t slot, uint32_t blob_size,
                            uint64_t vram_offset);

/* ---------------- PSP GFX ring (MP0 v13, non-SRIOV) ----------------
 * Based on amdgpu psp_v13_0.c + amdgpu_psp.c.
 * Ring lives in GPU-visible memory; commands are submitted via C2PMSG. */
#define RDNA3_MP0_SMN_C2PMSG_64  0x0080u /* ring doorbell / command */
#define RDNA3_MP0_SMN_C2PMSG_67  0x0083u /* ring write pointer */
#define RDNA3_MP0_SMN_C2PMSG_69  0x0085u /* ring base lo */
#define RDNA3_MP0_SMN_C2PMSG_70  0x0086u /* ring base hi */
#define RDNA3_MP0_SMN_C2PMSG_71  0x0087u /* ring size */

#define RDNA3_PSP_RING_SIZE      0x1000u
#define RDNA3_PSP_CMD_BUF_SIZE   0x1000u
#define RDNA3_PSP_FENCE_BUF_SIZE 0x1000u
#define RDNA3_PSP_TMR_SIZE       0x400000u
#define RDNA3_PSP_TMR_ALIGN      0x100000u

#define RDNA3_PSP_RING_TYPE_KM   2u
#define RDNA3_PSP_GFX_FLAG_RESP  0x80000000u
#define RDNA3_PSP_GFX_STATUS_MASK 0x0000FFFFu
#define RDNA3_PSP_GFX_RESP_MASK  (RDNA3_PSP_GFX_FLAG_RESP | RDNA3_PSP_GFX_STATUS_MASK)

enum {
    RDNA3_GFX_CTRL_CMD_ID_DESTROY_RINGS = 0x00030000u,
};

enum {
    RDNA3_GFX_CMD_ID_LOAD_TA     = 0x00000001u,
    RDNA3_GFX_CMD_ID_UNLOAD_TA   = 0x00000002u,
    RDNA3_GFX_CMD_ID_INVOKE_CMD  = 0x00000003u,
    RDNA3_GFX_CMD_ID_SETUP_TMR   = 0x00000005u,
    RDNA3_GFX_CMD_ID_LOAD_IP_FW  = 0x00000006u,
    RDNA3_GFX_CMD_ID_DESTROY_TMR = 0x00000007u,
    RDNA3_GFX_CMD_ID_SETUP_VMR   = 0x00000009u,
    RDNA3_GFX_CMD_ID_LOAD_TOC    = 0x00000020u,
    RDNA3_GFX_CMD_ID_AUTOLOAD_RLC= 0x00000021u,
};

enum {
    RDNA3_GFX_FW_TYPE_CP_ME  = 1,
    RDNA3_GFX_FW_TYPE_CP_PFP = 2,
    RDNA3_GFX_FW_TYPE_CP_CE  = 3,
    RDNA3_GFX_FW_TYPE_CP_MEC = 4,
    RDNA3_GFX_FW_TYPE_RLC_G  = 8,
    RDNA3_GFX_FW_TYPE_SDMA0  = 9,
    RDNA3_GFX_FW_TYPE_SDMA1  = 10,
    RDNA3_GFX_FW_TYPE_VCN    = 13,
    RDNA3_GFX_FW_TYPE_SMU    = 18,
    RDNA3_GFX_FW_TYPE_RLC_RESTORE_LIST_GPM_MEM  = 20,
    RDNA3_GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_MEM  = 21,
    RDNA3_GFX_FW_TYPE_RLC_RESTORE_LIST_SRM_CNTL = 22,
    RDNA3_GFX_FW_TYPE_RLC_P  = 25,
    RDNA3_GFX_FW_TYPE_RLC_IRAM = 26,
    RDNA3_GFX_FW_TYPE_SDMA0_JT = 31,
    RDNA3_GFX_FW_TYPE_RLC_V = 7,
    RDNA3_GFX_FW_TYPE_GLOBAL_TAP_DELAYS = 27, /* SE0 = 28, SE1 = 29 */
    RDNA3_GFX_FW_TYPE_CP_MES = 33,
    RDNA3_GFX_FW_TYPE_MES_STACK = 34,
    RDNA3_GFX_FW_TYPE_RLC_DRAM_BOOT = 48,
    RDNA3_GFX_FW_TYPE_DMUB = 51,
    RDNA3_GFX_FW_TYPE_SE2_TAP_DELAYS = 65,    /* SE3 = 66 */
    RDNA3_GFX_FW_TYPE_SDMA_TH0 = 71,
    RDNA3_GFX_FW_TYPE_SDMA_TH1 = 72,
    RDNA3_GFX_FW_TYPE_CP_MES_KIQ = 81,
    RDNA3_GFX_FW_TYPE_MES_KIQ_STACK = 82,
    RDNA3_GFX_FW_TYPE_IMU_I = 68,
    RDNA3_GFX_FW_TYPE_IMU_D = 69,
    RDNA3_GFX_FW_TYPE_RS64_PFP = 87,
    RDNA3_GFX_FW_TYPE_RS64_ME  = 88,
    RDNA3_GFX_FW_TYPE_RS64_MEC = 89,
    RDNA3_GFX_FW_TYPE_RS64_PFP_P0_STACK = 90, /* P1 = 91 */
    RDNA3_GFX_FW_TYPE_RS64_ME_P0_STACK  = 92, /* P1 = 93 */
    RDNA3_GFX_FW_TYPE_RS64_MEC_P0_STACK = 94, /* P1..P3 = 95..97 */
    RDNA3_GFX_FW_TYPE_MAX
};

typedef struct {
    uint32_t cmd_id;
    uint32_t status;
} rdna3_psp_gfx_resp_t;

/* Minimal command payloads (layouts follow psp_gfx_if.h). */
typedef struct {
    uint32_t buf_phy_addr_lo;
    uint32_t buf_phy_addr_hi;
    uint32_t buf_size;
    uint32_t tmr_flags;
    uint32_t system_phy_addr_lo;
    uint32_t system_phy_addr_hi;
} rdna3_psp_cmd_setup_tmr_t;

typedef struct {
    uint32_t fw_phy_addr_lo;
    uint32_t fw_phy_addr_hi;
    uint32_t fw_size;
    uint32_t fw_type;
    uint32_t sub_prog;
} rdna3_psp_cmd_load_ip_fw_t;

/* Header of struct psp_gfx_cmd_resp (psp_gfx_if.h). */
typedef struct {
    uint32_t buf_size;
    uint32_t buf_version;
    uint32_t cmd_id;            /* +8 */
    uint32_t resp_buf_addr_lo;  /* RBI only, 0 for GPCOM */
    uint32_t resp_buf_addr_hi;
    uint32_t resp_offset;
    uint32_t resp_buf_size;
    union {
        rdna3_psp_cmd_setup_tmr_t setup_tmr;
        rdna3_psp_cmd_load_ip_fw_t load_ip_fw;
        uint8_t _pad[256];
    } cmd; /* +28 */
} rdna3_psp_gfx_cmd_t;

/* Response is written by PSP into the same command buffer; status is at +864. */
typedef struct {
    uint32_t status;
    uint32_t session_id;
    uint32_t reserved[6];
} rdna3_psp_gfx_resp_t_full;

typedef struct {
    uint8_t  initialized;
    uint8_t  use_vram;     /* 1 when ring/cmd/fence/tmr are staged in VRAM BAR0 window */
    uint8_t  pending_control; /* outstanding KM ring mailbox operation */
    uint8_t  needs_stop;
    uint32_t ring_slot;
    uint32_t cmd_slot;
    uint32_t fence_slot;
    uint32_t tmr_slot;
    uint64_t ring_mc;
    uint64_t cmd_mc;
    uint64_t fence_mc;
    uint64_t tmr_mc;
    uint64_t ring_voff;    /* VRAM offsets when use_vram=1 */
    uint64_t cmd_voff;
    uint64_t fence_voff;
    uint64_t tmr_voff;
    uint32_t ring_size;
    uint32_t fence_value;
    uint32_t tmr_size;     /* 0 = RDNA3_PSP_TMR_SIZE; set from the TOC before tmr_init */
    uint8_t  alloc_mask;   /* which *_slot fields own a DMA buffer (slot 0 is valid) */
    /* Optional: maps DMA buffers into the GPU address space. Set before
     * rdna3_psp_ring_init(); without it the bus address is used as is. */
    rdna3_gfx_mapper_t mapper;
} rdna3_psp_ring_t;

/* Initialize PSP KM ring (allocates DMA buffers, programs C2PMSG_64/69/70/71). */
int rdna3_psp_ring_init(rdna3_core_t* c, rdna3_psp_ring_t* r);
/* Destroy PSP KM ring and free DMA buffers. */
int rdna3_psp_ring_destroy(rdna3_core_t* c, rdna3_psp_ring_t* r);
/* Submit one GFX command through the ring and wait for fence/response. */
int rdna3_psp_cmd_submit(rdna3_core_t* c, rdna3_psp_ring_t* r, const rdna3_psp_gfx_cmd_t* cmd);
/* Setup TMR region (GFX_CMD_ID_SETUP_TMR). */
int rdna3_psp_tmr_init(rdna3_core_t* c, rdna3_psp_ring_t* r);
/* Load one firmware image via GFX_CMD_ID_LOAD_IP_FW. fw_mc is GPU MC address of the image. */
int rdna3_psp_load_ip_fw(rdna3_core_t* c, rdna3_psp_ring_t* r,
                         uint64_t fw_mc, uint32_t fw_size, uint32_t fw_type);

/* Load an RS64 PFP/ME/MEC image through the PSP: the code segment and each
 * pipe stack are submitted separately. Ring and TMR must be ready. */
int rdna3_psp_load_rs64(rdna3_core_t* c, rdna3_psp_ring_t* r, rdna3_fw_kind_t kind,
                        uint32_t slot, uint32_t blob_size);

/* Hand IMU IRAM and DRAM to the PSP. Ring and TMR must be ready. */
int rdna3_psp_load_imu(rdna3_core_t* c, rdna3_psp_ring_t* r,
                       uint32_t slot, uint32_t blob_size);

/* Authenticate and load DMUB through the PSP. `fw` is the complete dmcub .bin; the whole
 * inst_const block (PSP header and signature included) is submitted as GFX_FW_TYPE_DMUB.
 * Ring and TMR must be ready. RDNA3_E_REJECT means the PSP refused the image. */
int rdna3_psp_load_dmub(rdna3_core_t* c, rdna3_psp_ring_t* r, const uint8_t* fw, uint32_t fw_len);

/* One image of the full load: the complete .bin file. */
typedef struct { const uint8_t* data; uint32_t len; } rdna3_psp_image_t;
typedef struct {
    rdna3_psp_image_t sos;      /* psp_*_sos.bin, only its TOC is used */
    rdna3_psp_image_t smu;      /* optional */
    rdna3_psp_image_t sdma, pfp, me, mec, mes, mes_kiq, imu, rlc;  /* required */
    rdna3_psp_image_t vcn;      /* optional */
} rdna3_psp_fw_set_t;

/* Load every image through the PSP in amdgpu's order (SMU, SDMA, CP, MES, IMU, RLC), issue
 * AUTOLOAD_RLC, load VCN, then wait for the RLC bootloader. All images are parsed before
 * anything is sent. The ring must be ready and the TMR not yet set up. Starts no queues.
 * Needs IP discovery. On failure *failed_type (may be NULL) is the rejected fw type, or 0. */
int rdna3_psp_load_all(rdna3_core_t* c, rdna3_psp_ring_t* r, const rdna3_psp_fw_set_t* set,
                       uint32_t* failed_type);

/* What is needed to start the engines after rdna3_psp_load_all(). */
typedef struct {
    rdna3_fw_rs64_t pfp, me, mec;
    uint64_t mes_start, mes_kiq_start;   /* byte addresses */
} rdna3_psp_boot_info_t;
int rdna3_psp_boot_info(const rdna3_psp_fw_set_t* set, rdna3_psp_boot_info_t* out);

/* VRAM offset for a TMR of `size` bytes: searched downward, 96 MB below the visible end,
 * never under 64 MB so the boot framebuffer at the start of VRAM is left alone. */
int rdna3_psp_select_tmr_offset(const rdna3_core_t* c, uint32_t size, uint64_t* out_offset);

/* High-level: ensure ring+TMR are ready, stage firmware into VRAM, and load via PSP. */
int rdna3_psp_load_fw_vram(rdna3_core_t* c, rdna3_psp_ring_t* r,
                           rdna3_fw_kind_t kind, uint32_t slot, uint32_t blob_size,
                           uint64_t vram_offset);

#ifdef __cplusplus
}
#endif
#endif
