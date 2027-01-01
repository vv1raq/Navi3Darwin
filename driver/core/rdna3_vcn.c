/* VCN 4.0 encode/decode implementation for RDNA 3 */
#include "rdna3_vcn.h"
#include "rdna3_psp.h"
#include "rdna3_fw.h"
#include "rdna3_gmc.h"
#include "rdna3_ring.h"
#include <string.h>

/* VCN 4.0 register offsets from base */
#define VCN_REG(reg) ((reg) * 4u)

/* VCN command packet header */
#define VCN_CMD_HDR(cmd, size)  (((size) << 16) | (cmd))

/* Clock gating registers */
#define VCN_CLOCK_GATING_DYN      (1u << 0)
#define VCN_CLOCK_GATING_STATIC   (1u << 1)
#define VCN_CLOCK_GATING_CGC      (1u << 2)

/* Power gating */
#define VCN_GFX_POWER_GATING_EN   (1u << 0)

/* Session state */
#define VCN_SESSION_STATE_FREE    0
#define VCN_SESSION_STATE_ACTIVE  1

/* Default ring sizes */
#define VCN_DEFAULT_DEC_RING_SIZE  (64u << 10)
#define VCN_DEFAULT_ENC_RING_SIZE  (64u << 10)
#define VCN_DEFAULT_JPEG_RING_SIZE (16u << 10)

/* DOORBELL offset for a ring */
static uint32_t vcn_doorbell_offset(rdna3_vcn_ring_id_t ring)
{
    switch (ring) {
        case RDNA3_VCN_RING_DEC_0 ... RDNA3_VCN_RING_DEC_7:
            return RDNA3_VCN_DOORBELL_DEC_START + (ring - RDNA3_VCN_RING_DEC_0) * 4;
        case RDNA3_VCN_RING_ENC_0 ... RDNA3_VCN_RING_ENC_7:
            return RDNA3_VCN_DOORBELL_ENC_START + (ring - RDNA3_VCN_RING_ENC_0) * 4;
        case RDNA3_VCN_RING_JPEG:
            return RDNA3_VCN_DOORBELL_JPEG;
        default:
            return 0xFFFFFFFFu;
    }
}

/* Ring index from session type */
static rdna3_vcn_ring_id_t vcn_session_to_ring(rdna3_vcn_session_type_t type)
{
    switch (type) {
        case RDNA3_VCN_SESSION_DECODE_H264:
        case RDNA3_VCN_SESSION_DECODE_H265:
        case RDNA3_VCN_SESSION_DECODE_VP9:
        case RDNA3_VCN_SESSION_DECODE_AV1:
            return RDNA3_VCN_RING_DEC_0;  /* Round-robin in real impl */
        case RDNA3_VCN_SESSION_ENCODE_H264:
        case RDNA3_VCN_SESSION_ENCODE_H265:
            return RDNA3_VCN_RING_ENC_0;
        case RDNA3_VCN_SESSION_JPEG_ENC:
        case RDNA3_VCN_SESSION_JPEG_DEC:
            return RDNA3_VCN_RING_JPEG;
        default:
            return RDNA3_VCN_RING_COUNT;
    }
}

/* Get session info pointer */
static void* vcn_get_session(rdna3_vcn_t* vcn, rdna3_vcn_session_handle_t handle, rdna3_vcn_session_type_t* out_type)
{
    if (!vcn || handle == 0) return NULL;
    uint32_t idx = handle - 1;
    uint32_t total = RDNA3_VCN_MAX_DEC_SESSIONS + RDNA3_VCN_MAX_ENC_SESSIONS + RDNA3_VCN_MAX_JPEG_SESSIONS;
    if (idx >= total) return NULL;
    if (!vcn->sessions[idx].used) return NULL;
    if (out_type) *out_type = vcn->sessions[idx].type;
    return &vcn->sessions[idx];
}

/* ---- Probe ---- */

int rdna3_vcn_probe(rdna3_core_t* c, rdna3_vcn_t* vcn)
{
    const RDNA3IPEntry* ip = NULL;
    if (!c || !vcn) return RDNA3_E_INVAL;
    memset(vcn, 0, sizeof(*vcn));

    int rc = rdna3_ip_find(c, RDNA3_HWID_VCN, 0, &ip);
    if (rc) return rc;
    if (!ip->numBase) return RDNA3_E_DATA;

    vcn->vcn_base = ip->base[0];
    vcn->vcn_major = ip->major;
    vcn->vcn_minor = ip->minor;
    vcn->vcn_revision = ip->revision;
    vcn->vcn_version = ((uint32_t)ip->major << 16) | ((uint32_t)ip->minor << 8) | ip->revision;

    /* Validate VCN version */
    if (vcn->vcn_version != RDNA3_VCN_VERSION_4_0_0 &&
        vcn->vcn_version != RDNA3_VCN_VERSION_4_0_4) {
        return RDNA3_E_UNSUPP;
    }

    return RDNA3_OK;
}

/* ---- Firmware Loading ---- */

int rdna3_vcn_load_firmware(rdna3_core_t* c, rdna3_vcn_t* vcn, rdna3_vcn_fw_type_t type,
                            uint32_t dma_slot, uint32_t blob_size)
{
    if (!c || !vcn || dma_slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (!c->dma[dma_slot].used) return RDNA3_E_NOENT;
    if (blob_size == 0 || blob_size > c->dma[dma_slot].size) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    /* Validate firmware header */
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, dma_slot, &opaque);
    if (rc) return rc;
    uint8_t* fw = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!fw) return RDNA3_E_UNSUPP;

    rdna3_fw_info_t info;
    rc = rdna3_fw_validate(RDNA3_FW_VCN, fw, blob_size, &info);
    if (rc) return rc;

    /* Store slot based on type */
    switch (type) {
        case RDNA3_VCN_FW_DECODE:
            if (vcn->dec_fw_loaded) return RDNA3_E_REJECT;
            vcn->dec_fw_slot = dma_slot;
            vcn->dec_fw_loaded = 1;
            break;
        case RDNA3_VCN_FW_ENCODE:
            if (vcn->enc_fw_loaded) return RDNA3_E_REJECT;
            vcn->enc_fw_slot = dma_slot;
            vcn->enc_fw_loaded = 1;
            break;
        case RDNA3_VCN_FW_JPEG:
            if (vcn->jpeg_fw_loaded) return RDNA3_E_REJECT;
            vcn->jpeg_fw_slot = dma_slot;
            vcn->jpeg_fw_loaded = 1;
            break;
        default:
            return RDNA3_E_UNSUPP;
    }

    /* Load via PSP LOAD_IP_FW */
    rdna3_psp_ring_t psp_ring;
    memset(&psp_ring, 0, sizeof(psp_ring));
    psp_ring.mapper = vcn->mapper;

    rc = rdna3_psp_ring_init(c, &psp_ring);
    if (rc) return rc;

    rc = rdna3_psp_tmr_init(c, &psp_ring);
    if (rc) { rdna3_psp_ring_destroy(c, &psp_ring); return rc; }

    uint32_t fw_type;
    switch (type) {
        case RDNA3_VCN_FW_DECODE: fw_type = RDNA3_GFX_FW_TYPE_VCN; break;
        case RDNA3_VCN_FW_ENCODE: fw_type = RDNA3_GFX_FW_TYPE_VCN; break;
        case RDNA3_VCN_FW_JPEG:   fw_type = RDNA3_GFX_FW_TYPE_VCN; break;
        default: fw_type = 0xFFFFFFFFu; break;
    }

    /* VCN firmware is loaded as a single image */
    rc = rdna3_psp_load_ip_fw(c, &psp_ring, vcn->dec_fw_loaded ? 0 : c->dma[dma_slot].iova,
                              blob_size, fw_type);

    rdna3_psp_ring_destroy(c, &psp_ring);
    return rc;
}

/* ---- Ring Management ---- */

static int vcn_create_ring(rdna3_core_t* c, rdna3_vcn_t* vcn, rdna3_vcn_ring_id_t ring_id, uint32_t size)
{
    if (size < 48 || size % 4) return RDNA3_E_INVAL;
    uint32_t slot = 0;
    uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, size, &slot, &iova);
    if (rc) return rc;

    void* opaque = NULL;
    rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) { rdna3_dma_free(c, slot); return rc; }
    uint8_t* cpu = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) { rdna3_dma_free(c, slot); return RDNA3_E_UNSUPP; }
    memset(cpu, 0, size);

    if (rdna3_dma_pin(c, slot)) { rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }

    /* Map through GART */
    uint64_t gpu = 0;
    uint32_t npages = (size + 4095) >> 12;
    rc = rdna3_gart_map_contiguous(c, vcn->gmc, iova, npages, &gpu);
    if (rc) {
        rdna3_dma_unpin(c, slot);
        rdna3_dma_free(c, slot);
        return rc;
    }

    vcn->ring_slots[ring_id] = slot;
    vcn->ring_iovas[ring_id] = iova;
    vcn->ring_gpus[ring_id] = gpu;
    vcn->ring_sizes[ring_id] = size;

    /* Initialize ring header (VCN ring format) */
    uint32_t* ring = (uint32_t*)cpu;
    ring[0] = 0;  /* wptr */
    ring[1] = 0;  /* rptr */

    return RDNA3_OK;
}

/* ---- Init/Start/Stop/Fini ---- */

int rdna3_vcn_init(rdna3_core_t* c, rdna3_vcn_t* vcn, rdna3_gmc_t* gmc, const rdna3_vcn_config_t* cfg)
{
    if (!c || !vcn || !gmc || !gmc->ready) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    uint32_t dec_size = cfg && cfg->dec_ring_size ? cfg->dec_ring_size : VCN_DEFAULT_DEC_RING_SIZE;
    uint32_t enc_size = cfg && cfg->enc_ring_size ? cfg->enc_ring_size : VCN_DEFAULT_ENC_RING_SIZE;
    uint32_t jpeg_size = cfg && cfg->jpeg_ring_size ? cfg->jpeg_ring_size : VCN_DEFAULT_JPEG_RING_SIZE;

    int rc;

    if (vcn->rings_created) return RDNA3_E_BUSY;
    vcn->gmc = gmc;
    /* Only these rings are selected by vcn_session_to_ring. Slot zero is valid. */
    memset(vcn->ring_slots, 0xff, sizeof(vcn->ring_slots));
    rc = vcn_create_ring(c, vcn, RDNA3_VCN_RING_DEC_0, dec_size);
    if (rc) goto fail;
    rc = vcn_create_ring(c, vcn, RDNA3_VCN_RING_ENC_0, enc_size);
    if (rc) goto fail;

    /* Create JPEG ring (1) */
    rc = vcn_create_ring(c, vcn, RDNA3_VCN_RING_JPEG, jpeg_size);
    if (rc) goto fail;

    vcn->rings_created = 1;
    vcn->next_session_handle = 1;

    /* Allocate VMID for VCN sessions */
    rc = rdna3_vm_create(c, gmc, &vcn->vmid);
    if (rc) goto fail;

    /* Set clock gating if enabled */
    if (cfg && cfg->enable_clock_gating) {
        rc = rdna3_vcn_set_clock_gating(c, vcn, 1);
        if (rc) goto fail;
    }

    return RDNA3_OK;

fail:
    rdna3_vcn_fini(c, vcn);
    return rc;
}

int rdna3_vcn_start(rdna3_core_t* c, rdna3_vcn_t* vcn)
{
    if (!c || !vcn || !vcn->rings_created) return RDNA3_E_NOTREADY;

    int rc = RDNA3_OK;

    rc = rdna3_vcn_set_clock_gating(c, vcn, 1);
    if (rc) return rc;

    /* Ring doorbells */
    for (uint32_t i = 0; i < RDNA3_VCN_RING_COUNT; i++) {
        if (vcn->ring_slots[i] == 0xFFFFFFFFu) continue;
        uint32_t doorbell = vcn_doorbell_offset((rdna3_vcn_ring_id_t)i);
        if (doorbell == 0xFFFFFFFFu) continue;

        /* Program doorbell for this ring */
        uint32_t reg = i == RDNA3_VCN_RING_JPEG ? RDNA3_VCN_REG_CMD_JPEG_0 :
                       i >= RDNA3_VCN_RING_ENC_0 ? RDNA3_VCN_REG_CMD_ENC_0 + i - RDNA3_VCN_RING_ENC_0 :
                       RDNA3_VCN_REG_CMD_DEC_0 + i;
        rc = rdna3_vcn_reg_write(c, vcn, reg, doorbell);
        if (rc) return rc;
    }

    return RDNA3_OK;
}

int rdna3_vcn_stop(rdna3_core_t* c, rdna3_vcn_t* vcn)
{
    if (!c || !vcn) return RDNA3_E_INVAL;
    if (!vcn->rings_created) return RDNA3_OK;

    return rdna3_vcn_set_clock_gating(c, vcn, 0);
}

int rdna3_vcn_fini(rdna3_core_t* c, rdna3_vcn_t* vcn)
{
    if (!c || !vcn) return RDNA3_E_INVAL;

    int rc = rdna3_vcn_stop(c, vcn);
    if (rc) return rc;

    /* Destroy all sessions */
    uint32_t total = RDNA3_VCN_MAX_DEC_SESSIONS + RDNA3_VCN_MAX_ENC_SESSIONS + RDNA3_VCN_MAX_JPEG_SESSIONS;
    for (uint32_t i = 0; i < total; i++) {
        if (vcn->sessions[i].used) {
            rdna3_vcn_session_handle_t h = vcn->sessions[i].handle;
            if (vcn->sessions[i].type < RDNA3_VCN_SESSION_ENCODE_H264) {
                rdna3_vcn_dec_session_destroy(c, vcn, h);
            } else if (vcn->sessions[i].type < RDNA3_VCN_SESSION_JPEG_ENC) {
                rdna3_vcn_enc_session_destroy(c, vcn, h);
            }
        }
    }

    /* Free rings */
    for (uint32_t i = 0; i < RDNA3_VCN_RING_COUNT; i++) {
        if (vcn->ring_sizes[i] && vcn->ring_slots[i] < RDNA3_MAX_DMA) {
            rc = rdna3_gart_unmap(c, vcn->gmc, vcn->ring_gpus[i], (vcn->ring_sizes[i] + 4095) >> 12);
            if (rc) return rc;
            rdna3_dma_unpin(c, vcn->ring_slots[i]);
            rdna3_dma_free(c, vcn->ring_slots[i]);
            vcn->ring_slots[i] = 0xFFFFFFFFu;
        }
    }

    /* Destroy VMID */
    if (vcn->vmid && vcn->gmc) {
        rc = rdna3_vm_destroy(c, vcn->gmc, vcn->vmid);
        if (rc) return rc;
        vcn->vmid = 0;
    }

    memset(vcn, 0, sizeof(*vcn));
    return RDNA3_OK;
}

/* ---- Session Management ---- */

static rdna3_vcn_session_handle_t vcn_alloc_session(rdna3_vcn_t* vcn, rdna3_vcn_session_type_t type)
{
    uint32_t total = RDNA3_VCN_MAX_DEC_SESSIONS + RDNA3_VCN_MAX_ENC_SESSIONS + RDNA3_VCN_MAX_JPEG_SESSIONS;
    for (uint32_t i = 0; i < total; i++) {
        if (!vcn->sessions[i].used) {
            vcn->sessions[i].used = 1;
            vcn->sessions[i].type = type;
            vcn->sessions[i].handle = vcn->next_session_handle++;
            if (vcn->next_session_handle == 0) vcn->next_session_handle = 1;
            return vcn->sessions[i].handle;
        }
    }
    return 0;
}

static void vcn_free_session(rdna3_vcn_t* vcn, rdna3_vcn_session_handle_t handle)
{
    if (handle == 0) return;
    uint32_t idx = handle - 1;
    uint32_t total = RDNA3_VCN_MAX_DEC_SESSIONS + RDNA3_VCN_MAX_ENC_SESSIONS + RDNA3_VCN_MAX_JPEG_SESSIONS;
    if (idx < total) {
        memset(&vcn->sessions[idx], 0, sizeof(vcn->sessions[idx]));
    }
}

int rdna3_vcn_dec_session_create(rdna3_core_t* c, rdna3_vcn_t* vcn,
                                 const rdna3_vcn_dec_session_info_t* info,
                                 rdna3_vcn_session_handle_t* handle)
{
    if (!c || !vcn || !info || !handle) return RDNA3_E_INVAL;
    if (!vcn->rings_created || !vcn->dec_fw_loaded) return RDNA3_E_NOTREADY;

    rdna3_vcn_session_handle_t h = vcn_alloc_session(vcn, info->codec == RDNA3_VCN_CODEC_H264 ?
                                                      RDNA3_VCN_SESSION_DECODE_H264 :
                                                      info->codec == RDNA3_VCN_CODEC_H265 ?
                                                      RDNA3_VCN_SESSION_DECODE_H265 :
                                                      info->codec == RDNA3_VCN_CODEC_VP9 ?
                                                      RDNA3_VCN_SESSION_DECODE_VP9 :
                                                      RDNA3_VCN_SESSION_DECODE_AV1);
    if (!h) return RDNA3_E_NOSPC;

    uint32_t idx = h - 1;
    vcn->sessions[idx].info.dec = *info;

    /* Submit session create command via VCN ring */
    rdna3_vcn_ring_id_t ring = vcn_session_to_ring(vcn->sessions[idx].type);
    if (ring >= RDNA3_VCN_RING_COUNT) { vcn_free_session(vcn, h); return RDNA3_E_UNSUPP; }

    /* Build VCN command packet for session create */
    uint32_t* ring_cpu = NULL;
    void* opaque = NULL;
    rdna3_dma_get(c, vcn->ring_slots[ring], &opaque);
    ring_cpu = c->hal.dma_cpu(c->hal.ctx, opaque);

    if (ring_cpu) {
        /* VCN_DECODE_SESSION_CREATE packet */
        ring_cpu[0] = VCN_CMD_HDR(RDNA3_VCN_CMD_DECODE_SESSION_CREATE, 16);
        ring_cpu[1] = h;
        ring_cpu[2] = info->codec;
        ring_cpu[3] = info->width;
        ring_cpu[4] = info->height;
        ring_cpu[5] = (uint32_t)info->dpb_buf_mc;
        ring_cpu[6] = (uint32_t)(info->dpb_buf_mc >> 32);
        ring_cpu[7] = (uint32_t)info->ctx_buf_mc;
        ring_cpu[8] = (uint32_t)(info->ctx_buf_mc >> 32);
        ring_cpu[9] = (uint32_t)info->it_buf_mc;
        ring_cpu[10] = (uint32_t)(info->it_buf_mc >> 32);
        ring_cpu[11] = (uint32_t)info->bitstream_buf_mc;
        ring_cpu[12] = (uint32_t)(info->bitstream_buf_mc >> 32);
        ring_cpu[13] = info->dpb_size;
        ring_cpu[14] = info->max_ref_frames;
        ring_cpu[15] = info->enable_crop ? 1 : 0;
        ring_cpu[16] = 0;  /* padding */

        /* Ring doorbell */
        uint32_t doorbell = vcn_doorbell_offset(ring);
        rdna3_vcn_reg_write(c, vcn, RDNA3_VCN_REG_CMD_DEC_0 + ring, doorbell);
    }

    *handle = h;
    return RDNA3_OK;
}

int rdna3_vcn_dec_session_destroy(rdna3_core_t* c, rdna3_vcn_t* vcn,
                                  rdna3_vcn_session_handle_t handle)
{
    if (!c || !vcn || !handle) return RDNA3_E_INVAL;

    rdna3_vcn_session_type_t type;
    void* sess = vcn_get_session(vcn, handle, &type);
    if (!sess || type >= RDNA3_VCN_SESSION_ENCODE_H264) return RDNA3_E_NOENT;

    rdna3_vcn_ring_id_t ring = vcn_session_to_ring(type);
    if (ring >= RDNA3_VCN_RING_COUNT) return RDNA3_E_UNSUPP;

    /* Submit session destroy command */
    uint32_t* ring_cpu = NULL;
    void* opaque = NULL;
    rdna3_dma_get(c, vcn->ring_slots[ring], &opaque);
    ring_cpu = c->hal.dma_cpu(c->hal.ctx, opaque);

    if (ring_cpu) {
        ring_cpu[0] = VCN_CMD_HDR(RDNA3_VCN_CMD_DECODE_SESSION_DESTROY, 2);
        ring_cpu[1] = handle;
        ring_cpu[2] = 0;

        uint32_t doorbell = vcn_doorbell_offset(ring);
        rdna3_vcn_reg_write(c, vcn, RDNA3_VCN_REG_CMD_DEC_0 + ring, doorbell);
    }

    vcn_free_session(vcn, handle);
    return RDNA3_OK;
}

int rdna3_vcn_enc_session_create(rdna3_core_t* c, rdna3_vcn_t* vcn,
                                 const rdna3_vcn_enc_session_info_t* info,
                                 rdna3_vcn_session_handle_t* handle)
{
    if (!c || !vcn || !info || !handle) return RDNA3_E_INVAL;
    if (!vcn->rings_created || !vcn->enc_fw_loaded) return RDNA3_E_NOTREADY;

    rdna3_vcn_session_handle_t h = vcn_alloc_session(vcn,
        info->codec == RDNA3_VCN_ENC_CODEC_H264 ? RDNA3_VCN_SESSION_ENCODE_H264 :
                                                 RDNA3_VCN_SESSION_ENCODE_H265);
    if (!h) return RDNA3_E_NOSPC;

    uint32_t idx = h - 1;
    vcn->sessions[idx].info.enc = *info;

    rdna3_vcn_ring_id_t ring = vcn_session_to_ring(vcn->sessions[idx].type);
    if (ring >= RDNA3_VCN_RING_COUNT) { vcn_free_session(vcn, h); return RDNA3_E_UNSUPP; }

    /* Build VCN_ENCODE_SESSION_CREATE packet */
    uint32_t* ring_cpu = NULL;
    void* opaque = NULL;
    rdna3_dma_get(c, vcn->ring_slots[ring], &opaque);
    ring_cpu = c->hal.dma_cpu(c->hal.ctx, opaque);

    if (ring_cpu) {
        ring_cpu[0] = VCN_CMD_HDR(RDNA3_VCN_CMD_ENCODE_SESSION_CREATE, 24);
        ring_cpu[1] = h;
        ring_cpu[2] = info->codec;
        ring_cpu[3] = info->width;
        ring_cpu[4] = info->height;
        ring_cpu[5] = info->framerate_num;
        ring_cpu[6] = info->framerate_den;
        ring_cpu[7] = info->bitrate;
        ring_cpu[8] = info->max_bitrate;
        ring_cpu[9] = info->vbv_buffer_size;
        ring_cpu[10] = info->gop_size;
        ring_cpu[11] = info->profile;
        ring_cpu[12] = info->level;
        ring_cpu[13] = info->tier;
        ring_cpu[14] = info->enable_bframe ? 1 : 0;
        ring_cpu[15] = info->enable_prefetch ? 1 : 0;
        ring_cpu[16] = (uint32_t)info->bitstream_buf_mc;
        ring_cpu[17] = (uint32_t)(info->bitstream_buf_mc >> 32);
        ring_cpu[18] = (uint32_t)info->ctx_buf_mc;
        ring_cpu[19] = (uint32_t)(info->ctx_buf_mc >> 32);
        ring_cpu[20] = (uint32_t)info->enc_buf_mc;
        ring_cpu[21] = (uint32_t)(info->enc_buf_mc >> 32);
        ring_cpu[22] = (uint32_t)info->feedback_buf_mc;
        ring_cpu[23] = (uint32_t)(info->feedback_buf_mc >> 32);
        ring_cpu[24] = 0;
        ring_cpu[25] = 0;

        uint32_t doorbell = vcn_doorbell_offset(ring);
        rdna3_vcn_reg_write(c, vcn, RDNA3_VCN_REG_CMD_ENC_0 + (ring - RDNA3_VCN_RING_ENC_0), doorbell);
    }

    *handle = h;
    return RDNA3_OK;
}

int rdna3_vcn_enc_session_destroy(rdna3_core_t* c, rdna3_vcn_t* vcn,
                                  rdna3_vcn_session_handle_t handle)
{
    if (!c || !vcn || !handle) return RDNA3_E_INVAL;

    rdna3_vcn_session_type_t type;
    void* sess = vcn_get_session(vcn, handle, &type);
    if (!sess || type < RDNA3_VCN_SESSION_ENCODE_H264 || type >= RDNA3_VCN_SESSION_JPEG_ENC)
        return RDNA3_E_NOENT;

    rdna3_vcn_ring_id_t ring = vcn_session_to_ring(type);
    if (ring >= RDNA3_VCN_RING_COUNT) return RDNA3_E_UNSUPP;

    uint32_t* ring_cpu = NULL;
    void* opaque = NULL;
    rdna3_dma_get(c, vcn->ring_slots[ring], &opaque);
    ring_cpu = c->hal.dma_cpu(c->hal.ctx, opaque);

    if (ring_cpu) {
        ring_cpu[0] = VCN_CMD_HDR(RDNA3_VCN_CMD_ENCODE_SESSION_DESTROY, 2);
        ring_cpu[1] = handle;
        ring_cpu[2] = 0;

        uint32_t doorbell = vcn_doorbell_offset(ring);
        rdna3_vcn_reg_write(c, vcn, RDNA3_VCN_REG_CMD_ENC_0 + (ring - RDNA3_VCN_RING_ENC_0), doorbell);
    }

    vcn_free_session(vcn, handle);
    return RDNA3_OK;
}

/* ---- Job Submission ---- */

/* Portable ring model: two cursor words, then a circular payload in dwords.
 * The caller serializes producers. Leave one word unused to distinguish full. */
static int vcn_queue_job(rdna3_core_t* c, rdna3_vcn_t* vcn, const rdna3_vcn_job_t* job,
                         rdna3_vcn_ring_id_t ring, uint32_t cmd, uint32_t reg)
{
    if (!job->cmd_buf_size || (job->cmd_buf_mc & 3) || (job->fence_mc & 3) ||
        job->cmd_buf_mc > UINT64_MAX - (job->cmd_buf_size - 1u))
        return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    uint32_t slot = vcn->ring_slots[ring];
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) return rc;
    uint32_t size = vcn->ring_sizes[ring];
    if (size < 12 * sizeof(uint32_t) || size % 4 || size > c->dma[slot].size ||
        vcn->ring_iovas[ring] != c->dma[slot].iova) return RDNA3_E_INVAL;
    uint32_t* words = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!words) return RDNA3_E_IO;
    uint32_t capacity = size / 4 - 2;
    uint32_t w = __atomic_load_n(words, __ATOMIC_RELAXED);
    uint32_t r = __atomic_load_n(words + 1, __ATOMIC_ACQUIRE);
    if (w >= capacity || r >= capacity) return RDNA3_E_IO;
    const uint32_t packet[] = {
        VCN_CMD_HDR(cmd, 8), job->session_handle, (uint32_t)job->cmd_buf_mc,
        (uint32_t)(job->cmd_buf_mc >> 32), job->cmd_buf_size,
        (uint32_t)job->fence_mc, (uint32_t)(job->fence_mc >> 32), job->fence_value, 0
    };
    const uint32_t count = sizeof(packet) / sizeof(packet[0]);
    if ((r + capacity - w - 1) % capacity < count) return RDNA3_E_BUSY;
    for (uint32_t i = 0; i < count; ++i)
        words[2 + (w + i) % capacity] = packet[i];
    __atomic_store_n(words, (w + count) % capacity, __ATOMIC_RELEASE);
    rc = rdna3_vcn_reg_write(c, vcn, reg, vcn_doorbell_offset(ring));
    if (rc) __atomic_store_n(words, w, __ATOMIC_RELEASE);
    return rc;
}

int rdna3_vcn_dec_submit(rdna3_core_t* c, rdna3_vcn_t* vcn,
                         const rdna3_vcn_job_t* job)
{
    if (!c || !vcn || !job) return RDNA3_E_INVAL;
    if (!vcn->rings_created) return RDNA3_E_NOTREADY;

    rdna3_vcn_session_type_t type;
    void* sess = vcn_get_session(vcn, job->session_handle, &type);
    if (!sess || type >= RDNA3_VCN_SESSION_ENCODE_H264) return RDNA3_E_NOENT;

    rdna3_vcn_ring_id_t ring = vcn_session_to_ring(type);
    if (ring >= RDNA3_VCN_RING_COUNT) return RDNA3_E_UNSUPP;
    if (job->session_type != type) return RDNA3_E_INVAL;
    return vcn_queue_job(c, vcn, job, ring,
        RDNA3_VCN_CMD_DECODE_START, RDNA3_VCN_REG_CMD_DEC_0 + ring);
}

int rdna3_vcn_enc_submit(rdna3_core_t* c, rdna3_vcn_t* vcn,
                         const rdna3_vcn_job_t* job)
{
    if (!c || !vcn || !job) return RDNA3_E_INVAL;
    if (!vcn->rings_created) return RDNA3_E_NOTREADY;

    rdna3_vcn_session_type_t type;
    void* sess = vcn_get_session(vcn, job->session_handle, &type);
    if (!sess || type < RDNA3_VCN_SESSION_ENCODE_H264 || type >= RDNA3_VCN_SESSION_JPEG_ENC)
        return RDNA3_E_NOENT;

    rdna3_vcn_ring_id_t ring = vcn_session_to_ring(type);
    if (ring >= RDNA3_VCN_RING_COUNT) return RDNA3_E_UNSUPP;
    if (job->session_type != type) return RDNA3_E_INVAL;
    return vcn_queue_job(c, vcn, job, ring,
        RDNA3_VCN_CMD_ENCODE_START, RDNA3_VCN_REG_CMD_ENC_0 + (ring - RDNA3_VCN_RING_ENC_0));
}

int rdna3_vcn_jpeg_submit(rdna3_core_t* c, rdna3_vcn_t* vcn,
                          const rdna3_vcn_job_t* job)
{
    if (!c || !vcn || !job) return RDNA3_E_INVAL;
    if (!vcn->rings_created || !vcn->jpeg_fw_loaded) return RDNA3_E_NOTREADY;

    rdna3_vcn_session_type_t type;
    void* sess = vcn_get_session(vcn, job->session_handle, &type);
    if (!sess || (type != RDNA3_VCN_SESSION_JPEG_ENC && type != RDNA3_VCN_SESSION_JPEG_DEC))
        return RDNA3_E_NOENT;

    rdna3_vcn_ring_id_t ring = RDNA3_VCN_RING_JPEG;
    if (ring >= RDNA3_VCN_RING_COUNT) return RDNA3_E_UNSUPP;
    if (job->session_type != type) return RDNA3_E_INVAL;
    return vcn_queue_job(c, vcn, job, ring,
        type == RDNA3_VCN_SESSION_JPEG_ENC ? RDNA3_VCN_CMD_JPEG_ENCODE : RDNA3_VCN_CMD_JPEG_DECODE,
        RDNA3_VCN_REG_CMD_JPEG_0);
}

int rdna3_vcn_wait_fence(rdna3_core_t* c, rdna3_vcn_t* vcn,
                         uint64_t fence_mc, uint32_t fence_value,
                         uint32_t timeout_ms)
{
    if (!c || !vcn) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    if (fence_mc & 3) return RDNA3_E_INVAL;
    /* Only direct IOVAs backed by a live, CPU-visible DMA allocation. */
    for (uint32_t slot = 0; slot < RDNA3_MAX_DMA; ++slot) {
        rdna3_dma_slot_t* dma = &c->dma[slot];
        if (!dma->used || fence_mc < dma->iova || dma->size < 4) continue;
        uint64_t offset = fence_mc - dma->iova;
        if (offset > dma->size - 4) continue;
        int rc = rdna3_dma_pin(c, slot);
        if (rc) return rc;
        uint8_t* base = c->hal.dma_cpu(c->hal.ctx, dma->opaque);
        rc = RDNA3_E_IO;
        if (base) {
            uint32_t* fence = (uint32_t*)(base + offset);
            rc = RDNA3_E_TIMEDOUT;
            for (;;) {
                uint32_t current = __atomic_load_n(fence, __ATOMIC_ACQUIRE);
                if (current - fence_value < 0x80000000u) { rc = RDNA3_OK; break; }
                if (!timeout_ms) break;
                if (!c->hal.delay_ms) { rc = RDNA3_E_UNSUPP; break; }
                c->hal.delay_ms(c->hal.ctx, 1);
                --timeout_ms;
            }
        }
        rdna3_dma_unpin(c, slot);
        return rc;
    }
    return RDNA3_E_NOENT;
}

/* ---- Helpers ---- */

int rdna3_vcn_get_fw_version(rdna3_core_t* c, rdna3_vcn_t* vcn,
                             uint32_t* dec_version, uint32_t* enc_version, uint32_t* jpeg_version)
{
    if (!c || !vcn) return RDNA3_E_INVAL;
    if (dec_version) *dec_version = vcn->dec_fw_loaded ? 1 : 0;
    if (enc_version) *enc_version = vcn->enc_fw_loaded ? 1 : 0;
    if (jpeg_version) *jpeg_version = vcn->jpeg_fw_loaded ? 1 : 0;
    return RDNA3_OK;
}

int rdna3_vcn_set_clock_gating(rdna3_core_t* c, rdna3_vcn_t* vcn, uint8_t enable)
{
    if (!c || !vcn) return RDNA3_E_INVAL;

    uint32_t val = enable ? (VCN_CLOCK_GATING_DYN | VCN_CLOCK_GATING_STATIC | VCN_CLOCK_GATING_CGC) : 0;
    int rc = rdna3_vcn_reg_write(c, vcn, RDNA3_VCN_REG_VCPU_CLOCK_GATING, val);
    if (rc) return rc;

    if (enable) {
        rc = rdna3_vcn_reg_write(c, vcn, RDNA3_VCN_REG_VCPU_ENGINE_CLOCK_GATING, 0xFFFFFFFFu);
    } else {
        rc = rdna3_vcn_reg_write(c, vcn, RDNA3_VCN_REG_VCPU_ENGINE_CLOCK_GATING, 0);
    }

    if (rc) {
        /* Best effort restore of the last confirmed VCPU setting. */
        uint32_t previous = vcn->clock_gating_enabled ?
            (VCN_CLOCK_GATING_DYN | VCN_CLOCK_GATING_STATIC | VCN_CLOCK_GATING_CGC) : 0;
        (void)rdna3_vcn_reg_write(c, vcn, RDNA3_VCN_REG_VCPU_CLOCK_GATING, previous);
        return rc;
    }
    vcn->clock_gating_enabled = !!enable;
    return RDNA3_OK;
}

int rdna3_vcn_get_status(rdna3_core_t* c, rdna3_vcn_t* vcn, uint32_t* status)
{
    if (!c || !vcn || !status) return RDNA3_E_INVAL;

    uint32_t dec_status = 0, enc_status = 0, jpeg_status = 0;
    if (rdna3_vcn_reg_read(c, vcn, RDNA3_VCN_REG_STATUS_DEC_0, &dec_status) ||
        rdna3_vcn_reg_read(c, vcn, RDNA3_VCN_REG_STATUS_ENC_0, &enc_status) ||
        rdna3_vcn_reg_read(c, vcn, RDNA3_VCN_REG_STATUS_JPEG, &jpeg_status))
        return RDNA3_E_IO;

    *status = (dec_status | (enc_status << 8) | (jpeg_status << 16));
    return RDNA3_OK;
}
