/* VCN 4.0 (Video Core Next) encode/decode for RDNA 3 (Navi 31/32/33).
 *
 * This implements the VCN 4.0.x firmware interface as used by amdgpu.
 * VCN handles H.264/H.265 encode and decode, with JPEG support on some ASICs.
 *
 * The VCN firmware is loaded via PSP (LOAD_IP_FW with type VCN).
 * Queue management and command submission follow the amdgpu VCN model.
 *
 * References:
 *   - drivers/gpu/drm/amd/amdgpu/../vcn/vcn_4_0_0.c/h
 *   - drivers/gpu/drm/amd/include/ivcn/vcn_4_0_0_cmd.h
 */
#ifndef RDNA3_VCN_H
#define RDNA3_VCN_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_gfx.h"
#include "rdna3_gmc.h"
#include "rdna3_ring.h"
#include "rdna3_fw.h"

#ifdef __cplusplus
extern "C" {
#endif

/* VCN IP version from catalog */
#define RDNA3_VCN_VERSION_4_0_0   0x040000
#define RDNA3_VCN_VERSION_4_0_4   0x040004

/* VCN 4.0 register offsets (from vcn_4_0_0_offset.h, dword indices in VCN block) */
#define RDNA3_VCN_REG_VCPU_CACHE_OFFSET         0x0000
#define RDNA3_VCN_REG_JPEG_PITCH                0x0001
#define RDNA3_VCN_REG_VCPU_CLOCK_GATING         0x0002
#define RDNA3_VCN_REG_VCPU_GLOBAL_TIMER         0x0003
#define RDNA3_VCN_REG_VCPU_ENGINE_CLOCK_GATING  0x0004
#define RDNA3_VCN_REG_VCPU_CLOCK_GATING2        0x0005
#define RDNA3_VCN_REG_VCPU_GFX_POWER_GATING     0x0006
#define RDNA3_VCN_REG_VCPU_CGTT_CTRL            0x0007
#define RDNA3_VCN_REG_VCPU_CGTT_CLK_CTRL        0x0008
#define RDNA3_VCN_REG_VCPU_CGTT_MEM_CTRL        0x0009

/* VCPU command/doorbell registers */
#define RDNA3_VCN_REG_CMD_DEC_0                 0x0100
#define RDNA3_VCN_REG_CMD_DEC_1                 0x0101
#define RDNA3_VCN_REG_CMD_DEC_2                 0x0102
#define RDNA3_VCN_REG_CMD_DEC_3                 0x0103
#define RDNA3_VCN_REG_CMD_DEC_4                 0x0104
#define RDNA3_VCN_REG_CMD_DEC_5                 0x0105
#define RDNA3_VCN_REG_CMD_DEC_6                 0x0106
#define RDNA3_VCN_REG_CMD_DEC_7                 0x0107

#define RDNA3_VCN_REG_CMD_ENC_0                 0x0200
#define RDNA3_VCN_REG_CMD_ENC_1                 0x0201
#define RDNA3_VCN_REG_CMD_ENC_2                 0x0202
#define RDNA3_VCN_REG_CMD_ENC_3                 0x0203
#define RDNA3_VCN_REG_CMD_ENC_4                 0x0204
#define RDNA3_VCN_REG_CMD_ENC_5                 0x0205
#define RDNA3_VCN_REG_CMD_ENC_6                 0x0206
#define RDNA3_VCN_REG_CMD_ENC_7                 0x0207

#define RDNA3_VCN_REG_CMD_JPEG_0                0x0300

/* VCPU status registers */
#define RDNA3_VCN_REG_STATUS_DEC_0              0x1000
#define RDNA3_VCN_REG_STATUS_DEC_1              0x1001
#define RDNA3_VCN_REG_STATUS_DEC_2              0x1002
#define RDNA3_VCN_REG_STATUS_DEC_3              0x1003
#define RDNA3_VCN_REG_STATUS_DEC_4              0x1004
#define RDNA3_VCN_REG_STATUS_DEC_5              0x1005
#define RDNA3_VCN_REG_STATUS_DEC_6              0x1006
#define RDNA3_VCN_REG_STATUS_DEC_7              0x1007

#define RDNA3_VCN_REG_STATUS_ENC_0              0x1100
#define RDNA3_VCN_REG_STATUS_ENC_1              0x1101
#define RDNA3_VCN_REG_STATUS_ENC_2              0x1102
#define RDNA3_VCN_REG_STATUS_ENC_3              0x1103
#define RDNA3_VCN_REG_STATUS_ENC_4              0x1104
#define RDNA3_VCN_REG_STATUS_ENC_5              0x1105
#define RDNA3_VCN_REG_STATUS_ENC_6              0x1106
#define RDNA3_VCN_REG_STATUS_ENC_7              0x1107

#define RDNA3_VCN_REG_STATUS_JPEG               0x1200

/* VCPU clock/power gating */
#define RDNA3_VCN_VCPU_CLOCK_GATING__DYN_CLK_GATING_EN    (1u << 0)
#define RDNA3_VCN_VCPU_CLOCK_GATING__STATIC_CLK_GATING_EN (1u << 1)
#define RDNA3_VCN_VCPU_CLOCK_GATING__CGC_GATING_EN        (1u << 2)

/* VCPU command definitions (vcn_4_0_0_cmd.h) */
#define RDNA3_VCN_CMD_DECODE_SESSION_CREATE       0x01
#define RDNA3_VCN_CMD_DECODE_SESSION_DESTROY      0x02
#define RDNA3_VCN_CMD_DECODE_START                0x03
#define RDNA3_VCN_CMD_DECODE_END                  0x04
#define RDNA3_VCN_CMD_DECODE_FLUSH                0x05
#define RDNA3_VCN_CMD_DECODE_GET_VERSION          0x06

#define RDNA3_VCN_CMD_ENCODE_SESSION_CREATE       0x11
#define RDNA3_VCN_CMD_ENCODE_SESSION_DESTROY      0x12
#define RDNA3_VCN_CMD_ENCODE_START                0x13
#define RDNA3_VCN_CMD_ENCODE_END                  0x14
#define RDNA3_VCN_CMD_ENCODE_GET_VERSION          0x15

#define RDNA3_VCN_CMD_JPEG_SESSION_CREATE         0x21
#define RDNA3_VCN_CMD_JPEG_SESSION_DESTROY        0x22
#define RDNA3_VCN_CMD_JPEG_ENCODE                 0x23
#define RDNA3_VCN_CMD_JPEG_DECODE                 0x24

/* VCN session types */
typedef enum {
    RDNA3_VCN_SESSION_DECODE_H264 = 0,
    RDNA3_VCN_SESSION_DECODE_H265 = 1,
    RDNA3_VCN_SESSION_DECODE_VP9  = 2,
    RDNA3_VCN_SESSION_DECODE_AV1  = 3,  /* Navi 32/33 only */
    RDNA3_VCN_SESSION_ENCODE_H264 = 16,
    RDNA3_VCN_SESSION_ENCODE_H265 = 17,
    RDNA3_VCN_SESSION_JPEG_ENC    = 32,
    RDNA3_VCN_SESSION_JPEG_DEC    = 33,
} rdna3_vcn_session_type_t;

/* VCN decode codec */
typedef enum {
    RDNA3_VCN_CODEC_H264 = 0,
    RDNA3_VCN_CODEC_H265 = 1,
    RDNA3_VCN_CODEC_VP9  = 2,
    RDNA3_VCN_CODEC_AV1  = 3,
} rdna3_vcn_codec_t;

/* VCN encode codec */
typedef enum {
    RDNA3_VCN_ENC_CODEC_H264 = 0,
    RDNA3_VCN_ENC_CODEC_H265 = 1,
} rdna3_vcn_enc_codec_t;

/* VCN firmware types (loaded via PSP) */
typedef enum {
    RDNA3_VCN_FW_DECODE = 0,
    RDNA3_VCN_FW_ENCODE = 1,
    RDNA3_VCN_FW_JPEG   = 2,
} rdna3_vcn_fw_type_t;

/* VCN ring types */
typedef enum {
    RDNA3_VCN_RING_DEC_0 = 0,
    RDNA3_VCN_RING_DEC_1 = 1,
    RDNA3_VCN_RING_DEC_2 = 2,
    RDNA3_VCN_RING_DEC_3 = 3,
    RDNA3_VCN_RING_DEC_4 = 4,
    RDNA3_VCN_RING_DEC_5 = 5,
    RDNA3_VCN_RING_DEC_6 = 6,
    RDNA3_VCN_RING_DEC_7 = 7,
    RDNA3_VCN_RING_ENC_0 = 8,
    RDNA3_VCN_RING_ENC_1 = 9,
    RDNA3_VCN_RING_ENC_2 = 10,
    RDNA3_VCN_RING_ENC_3 = 11,
    RDNA3_VCN_RING_ENC_4 = 12,
    RDNA3_VCN_RING_ENC_5 = 13,
    RDNA3_VCN_RING_ENC_6 = 14,
    RDNA3_VCN_RING_ENC_7 = 15,
    RDNA3_VCN_RING_JPEG  = 16,
    RDNA3_VCN_RING_COUNT = 17,
} rdna3_vcn_ring_id_t;

/* VCN doorbell indices (from amdgpu vcn_v4_0.c) */
#define RDNA3_VCN_DOORBELL_DEC_START    0x140
#define RDNA3_VCN_DOORBELL_ENC_START    0x180
#define RDNA3_VCN_DOORBELL_JPEG         0x1C0

/* Maximum sessions per type */
#define RDNA3_VCN_MAX_DEC_SESSIONS  32
#define RDNA3_VCN_MAX_ENC_SESSIONS  32
#define RDNA3_VCN_MAX_JPEG_SESSIONS 4

/* VCN session handle (opaque to user, managed by driver) */
typedef uint32_t rdna3_vcn_session_handle_t;

/* VCN decode session parameters */
typedef struct {
    rdna3_vcn_codec_t      codec;
    uint32_t               width;
    uint32_t               height;
    uint32_t               dpb_size;        /* Decoded Picture Buffer size */
    uint32_t               max_ref_frames;
    uint8_t                enable_crop;
    uint32_t               crop_left, crop_top, crop_right, crop_bottom;
    uint64_t               bitstream_buf_mc;  /* MC address of bitstream buffer */
    uint64_t               dpb_buf_mc;        /* MC address of DPB buffer */
    uint64_t               ctx_buf_mc;        /* MC address of context buffer */
    uint64_t               it_buf_mc;         /* MC address of IT (inverse transform) buffer */
    uint64_t               feedback_buf_mc;   /* MC address of feedback buffer */
} rdna3_vcn_dec_session_info_t;

/* VCN encode session parameters */
typedef struct {
    rdna3_vcn_enc_codec_t  codec;
    uint32_t               width;
    uint32_t               height;
    uint32_t               framerate_num;
    uint32_t               framerate_den;
    uint32_t               bitrate;
    uint32_t               max_bitrate;
    uint32_t               vbv_buffer_size;
    uint32_t               gop_size;
    uint32_t               profile;
    uint32_t               level;
    uint32_t               tier;
    uint8_t                enable_bframe;
    uint8_t                enable_prefetch;
    uint64_t               bitstream_buf_mc;
    uint64_t               ctx_buf_mc;
    uint64_t               enc_buf_mc;
    uint64_t               feedback_buf_mc;
} rdna3_vcn_enc_session_info_t;

/* VCN job descriptor for submission */
typedef struct {
    uint32_t                    session_handle;
    rdna3_vcn_session_type_t    session_type;
    uint64_t                    cmd_buf_mc;     /* MC address of command buffer */
    uint32_t                    cmd_buf_size;   /* Size in bytes */
    uint64_t                    fence_mc;       /* MC address for fence */
    uint32_t                    fence_value;
} rdna3_vcn_job_t;

/* VCN device state */
typedef struct rdna3_vcn {
    /* VCN IP info */
    uint32_t        vcn_version;
    uint32_t        vcn_base;        /* Register base (dwords) */
    uint8_t         vcn_major, vcn_minor, vcn_revision;

    /* Firmware loaded state */
    uint32_t        dec_fw_slot;
    uint32_t        enc_fw_slot;
    uint32_t        jpeg_fw_slot;
    uint8_t         dec_fw_loaded;
    uint8_t         enc_fw_loaded;
    uint8_t         jpeg_fw_loaded;

    /* Rings */
    uint32_t        ring_slots[RDNA3_VCN_RING_COUNT];
    uint64_t        ring_iovas[RDNA3_VCN_RING_COUNT];
    uint64_t        ring_gpus[RDNA3_VCN_RING_COUNT];
    uint32_t        ring_sizes[RDNA3_VCN_RING_COUNT];
    uint8_t         rings_created;

    /* Session management */
    uint32_t        next_session_handle;
    struct {
        rdna3_vcn_session_handle_t handle;
        rdna3_vcn_session_type_t   type;
        uint8_t                    used;
        union {
            rdna3_vcn_dec_session_info_t dec;
            rdna3_vcn_enc_session_info_t enc;
        } info;
    } sessions[RDNA3_VCN_MAX_DEC_SESSIONS + RDNA3_VCN_MAX_ENC_SESSIONS + RDNA3_VCN_MAX_JPEG_SESSIONS];

    /* GMC/VM for session buffers */
    rdna3_gmc_t*    gmc;
    uint32_t        vmid;
    rdna3_vram_layout_t* vram_layout;

    /* Clock gating state */
    uint8_t         clock_gating_enabled;

    /* Mapper for firmware buffers */
    rdna3_gfx_mapper_t mapper;
} rdna3_vcn_t;

/* Configuration for VCN init */
typedef struct {
    uint32_t dec_ring_size;    /* Default 64 KB */
    uint32_t enc_ring_size;    /* Default 64 KB */
    uint32_t jpeg_ring_size;   /* Default 16 KB */
    uint8_t  enable_clock_gating;
} rdna3_vcn_config_t;

/* Probe VCN IP block (read-only, no hardware writes) */
int rdna3_vcn_probe(rdna3_core_t* c, rdna3_vcn_t* vcn);

/* Initialize VCN: create rings, load firmware via PSP, enable clock gating */
int rdna3_vcn_init(rdna3_core_t* c, rdna3_vcn_t* vcn, rdna3_gmc_t* gmc, const rdna3_vcn_config_t* cfg);

/* Load VCN firmware (decode, encode, or JPEG) via PSP */
int rdna3_vcn_load_firmware(rdna3_core_t* c, rdna3_vcn_t* vcn, rdna3_vcn_fw_type_t type,
                            uint32_t dma_slot, uint32_t blob_size);

/* Start VCN engine (enable rings, clock gating) */
int rdna3_vcn_start(rdna3_core_t* c, rdna3_vcn_t* vcn);

/* Stop VCN engine */
int rdna3_vcn_stop(rdna3_core_t* c, rdna3_vcn_t* vcn);

/* Destroy VCN (cleanup rings, firmware) */
int rdna3_vcn_fini(rdna3_core_t* c, rdna3_vcn_t* vcn);

/* ---- Session Management ---- */

/* Create decode session */
int rdna3_vcn_dec_session_create(rdna3_core_t* c, rdna3_vcn_t* vcn,
                                 const rdna3_vcn_dec_session_info_t* info,
                                 rdna3_vcn_session_handle_t* handle);

/* Destroy decode session */
int rdna3_vcn_dec_session_destroy(rdna3_core_t* c, rdna3_vcn_t* vcn,
                                  rdna3_vcn_session_handle_t handle);

/* Create encode session */
int rdna3_vcn_enc_session_create(rdna3_core_t* c, rdna3_vcn_t* vcn,
                                 const rdna3_vcn_enc_session_info_t* info,
                                 rdna3_vcn_session_handle_t* handle);

/* Destroy encode session */
int rdna3_vcn_enc_session_destroy(rdna3_core_t* c, rdna3_vcn_t* vcn,
                                  rdna3_vcn_session_handle_t handle);

/* ---- Job Submission ---- */

/* Submit decode job (frame) */
int rdna3_vcn_dec_submit(rdna3_core_t* c, rdna3_vcn_t* vcn,
                         const rdna3_vcn_job_t* job);

/* Submit encode job (frame) */
int rdna3_vcn_enc_submit(rdna3_core_t* c, rdna3_vcn_t* vcn,
                         const rdna3_vcn_job_t* job);

/* Submit JPEG job */
int rdna3_vcn_jpeg_submit(rdna3_core_t* c, rdna3_vcn_t* vcn,
                          const rdna3_vcn_job_t* job);

/* Wait for job completion (poll fence) */
int rdna3_vcn_wait_fence(rdna3_core_t* c, rdna3_vcn_t* vcn,
                         uint64_t fence_mc, uint32_t fence_value,
                         uint32_t timeout_ms);

/* ---- Helper Functions ---- */

/* Get VCN firmware version info */
int rdna3_vcn_get_fw_version(rdna3_core_t* c, rdna3_vcn_t* vcn,
                             uint32_t* dec_version, uint32_t* enc_version, uint32_t* jpeg_version);

/* Enable/disable clock gating */
int rdna3_vcn_set_clock_gating(rdna3_core_t* c, rdna3_vcn_t* vcn, uint8_t enable);

/* Get VCN status (busy/idle) */
int rdna3_vcn_get_status(rdna3_core_t* c, rdna3_vcn_t* vcn, uint32_t* status);

/* Read VCN register */
static inline int rdna3_vcn_reg_read(rdna3_core_t* c, rdna3_vcn_t* vcn, uint32_t reg, uint32_t* value) {
    if (!c || !vcn || !value) return RDNA3_E_INVAL;
    uint32_t byte_off = (vcn->vcn_base + reg) * 4u;
    return rdna3_reg_read(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

/* Write VCN register */
static inline int rdna3_vcn_reg_write(rdna3_core_t* c, rdna3_vcn_t* vcn, uint32_t reg, uint32_t value) {
    if (!c || !vcn) return RDNA3_E_INVAL;
    uint32_t byte_off = (vcn->vcn_base + reg) * 4u;
    return rdna3_reg_write(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

#ifdef __cplusplus
}
#endif
#endif /* RDNA3_VCN_H */