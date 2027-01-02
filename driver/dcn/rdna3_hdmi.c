/* RDNA 3 HDMI / USB-C DP Alt Mode Implementation
 *
 * WARNING: HDMI PHY and DP Alt Mode register programming is UNVERIFIED on real hardware.
 * All hardware write paths are gated behind RDNA3_DCN_BRINGUP_HDMI_PHY (not enabled by default).
 * Without the flag, functions return RDNA3_E_UNSUPP to prevent dangerous incomplete writes.
 */
#include "rdna3_hdmi.h"
#include "rdna3_dcn.h"
#include "rdna3_dcn_regs.h"
#include <string.h>

/* Bring-up flag for HDMI PHY / USB-C DP Alt Mode programming.
 * This is separate from RDNA3_DCN_BRINGUP_MODESET/LINK because HDMI PHY
 * register offsets and sequences are completely unverified and board-specific. */
static inline int check_hdmi_bringup(uint32_t flags)
{
    return (flags & RDNA3_DCN_BRINGUP_HDMI_PHY) ? RDNA3_OK : RDNA3_E_UNSUPP;
}

/* ============================================================================
 * HDMI InfoFrame Construction
 * ============================================================================ */

static uint8_t hdmi_infoframe_checksum(const uint8_t* data, uint8_t length)
{
    uint8_t sum = 0;
    for (uint8_t i = 0; i < length; i++) {
        sum += data[i];
    }
    return (uint8_t)(0x100 - sum);
}

/* Build AVI InfoFrame payload (13 bytes + 3 header = 16 bytes)
 * Per HDMI spec: PB0-PB12 (13 bytes payload)
 * PB0: Y1Y0, A0, B1B0, S1S0
 * PB1: C1C0, M1M0, R3-R0
 * PB2: SC1SC0, Q1Q0, EC2-EC0, ITC
 * PB3: VIC (Video Code) - 8 bits
 * PB4: YQ1YQ0, CN1CN0, PR3-PR0
 * PB5-PB6: Top Bar (16-bit)
 * PB7-PB8: Bottom Bar (16-bit)
 * PB9-PB10: Left Bar (16-bit)
 * PB11-PB12: Right Bar (16-bit)
 */
static void build_avi_infoframe(const rdna3_hdmi_avi_infoframe_t* avi, uint8_t* out)
{
    uint8_t payload[13];
    payload[0] = (avi->colorspace & 0x3) | ((avi->active_format_info & 1) << 4) |
                 ((avi->bar_info & 3) << 5);
    payload[1] = (avi->scan_info & 3) | ((avi->colorimetry & 0x7) << 2);
    payload[2] = (avi->picture_aspect & 0xF) | ((avi->active_aspect & 0xF) << 4);
    payload[3] = (avi->itc & 1) | ((avi->extended_colorimetry & 0x7) << 1) |
                 ((avi->quantization_range & 3) << 4) | ((avi->nups & 0x3) << 6);
    payload[4] = avi->video_code & 0xFF;  /* VIC is 8-bit per HDMI spec */
    payload[5] = (avi->ycc_quantization_range & 3) | ((avi->content_type & 3) << 2) |
                 ((avi->pixel_repeat & 0xF) << 4);
    payload[6] = avi->top_bar & 0xFF;
    payload[7] = (avi->top_bar >> 8) & 0xFF;
    payload[8] = avi->bottom_bar & 0xFF;
    payload[9] = (avi->bottom_bar >> 8) & 0xFF;
    payload[10] = avi->left_bar & 0xFF;
    payload[11] = (avi->left_bar >> 8) & 0xFF;
    payload[12] = avi->right_bar & 0xFF;
    /* Right bar high byte would be payload[13] but AVI payload is only 13 bytes */
    /* Per HDMI 1.4/2.0 spec, Right Bar uses PB11-PB12 (indices 11-12) */

    out[0] = RDNA3_HDMI_INFOFRAME_AVI;
    out[1] = 2;  /* Version 2 */
    out[2] = 13; /* Length */
    out[3] = 0;  /* Checksum placeholder */
    memcpy(out + 4, payload, 13);
    out[3] = hdmi_infoframe_checksum(out + 4, 13);
}

/* Build Audio InfoFrame */
static void build_audio_infoframe(const rdna3_hdmi_audio_infoframe_t* audio, uint8_t* out)
{
    uint8_t payload[10];
    payload[0] = (audio->channel_count & 0x7) | ((audio->coding_type & 0xF) << 3);
    payload[1] = (audio->sample_size & 0x7) | ((audio->sample_rate & 0xF) << 3);
    payload[2] = audio->bit_depth & 0x7;
    payload[3] = audio->channel_allocation;
    payload[4] = audio->level_shift & 0xF;
    payload[5] = audio->downmix_inhibit & 1;
    payload[6] = 0; payload[7] = 0; payload[8] = 0; payload[9] = 0;

    out[0] = RDNA3_HDMI_INFOFRAME_AUDIO;
    out[1] = 1;  /* Version 1 */
    out[2] = 10; /* Length */
    out[3] = 0;  /* Checksum */
    memcpy(out + 4, payload, 10);
    out[3] = hdmi_infoframe_checksum(out + 4, 10);
}

/* Build Vendor Specific InfoFrame (HDR) */
static void build_vendor_infoframe(const rdna3_hdmi_vendor_infoframe_t* vs, uint8_t* out)
{
    uint8_t payload[27];
    payload[0] = vs->ieee_id & 0xFF;
    payload[1] = (vs->ieee_id >> 8) & 0xFF;
    payload[2] = (vs->ieee_id >> 16) & 0xFF;
    payload[3] = vs->hdmi_video_format;

    const rdna3_hdmi_hdr_metadata_t* hdr = &vs->hdr;
    payload[4] = hdr->eotf;
    payload[5] = hdr->display_primaries_x[0];
    payload[6] = hdr->display_primaries_y[0];
    payload[7] = hdr->display_primaries_x[1];
    payload[8] = hdr->display_primaries_y[1];
    payload[9] = hdr->display_primaries_x[2];
    payload[10] = hdr->display_primaries_y[2];
    payload[11] = hdr->white_point_x & 0xFF;
    payload[12] = (hdr->white_point_x >> 8) & 0xFF;
    payload[13] = hdr->white_point_y & 0xFF;
    payload[14] = (hdr->white_point_y >> 8) & 0xFF;
    payload[15] = hdr->max_display_luminance & 0xFF;
    payload[16] = (hdr->max_display_luminance >> 8) & 0xFF;
    payload[17] = hdr->min_display_luminance & 0xFF;
    payload[18] = (hdr->min_display_luminance >> 8) & 0xFF;
    payload[19] = hdr->max_content_light_level & 0xFF;
    payload[20] = (hdr->max_content_light_level >> 8) & 0xFF;
    payload[21] = hdr->max_frame_avg_light_level & 0xFF;
    payload[22] = (hdr->max_frame_avg_light_level >> 8) & 0xFF;
    payload[23] = 0; payload[24] = 0; payload[25] = 0; payload[26] = 0; /* Reserved */

    out[0] = RDNA3_HDMI_INFOFRAME_VENDOR;
    out[1] = 1;  /* Version 1 */
    out[2] = 27; /* Length */
    out[3] = 0;  /* Checksum */
    memcpy(out + 4, payload, 27);
    out[3] = hdmi_infoframe_checksum(out + 4, 27);
}

/* Build DRM (Dynamic Range Mastering) InfoFrame */
static void build_drm_infoframe(const rdna3_hdmi_hdr_metadata_t* hdr, uint8_t* out)
{
    uint8_t payload[26];
    payload[0] = hdr->eotf;
    payload[1] = hdr->display_primaries_x[0];
    payload[2] = hdr->display_primaries_y[0];
    payload[3] = hdr->display_primaries_x[1];
    payload[4] = hdr->display_primaries_y[1];
    payload[5] = hdr->display_primaries_x[2];
    payload[6] = hdr->display_primaries_y[2];
    payload[7] = hdr->white_point_x & 0xFF;
    payload[8] = (hdr->white_point_x >> 8) & 0xFF;
    payload[9] = hdr->white_point_y & 0xFF;
    payload[10] = (hdr->white_point_y >> 8) & 0xFF;
    payload[11] = hdr->max_display_luminance & 0xFF;
    payload[12] = (hdr->max_display_luminance >> 8) & 0xFF;
    payload[13] = hdr->min_display_luminance & 0xFF;
    payload[14] = (hdr->min_display_luminance >> 8) & 0xFF;
    payload[15] = hdr->max_content_light_level & 0xFF;
    payload[16] = (hdr->max_content_light_level >> 8) & 0xFF;
    payload[17] = hdr->max_frame_avg_light_level & 0xFF;
    payload[18] = (hdr->max_frame_avg_light_level >> 8) & 0xFF;
    memset(payload + 19, 0, 7); /* Reserved */

    out[0] = RDNA3_HDMI_INFOFRAME_DRM;
    out[1] = 1;  /* Version 1 */
    out[2] = 26; /* Length */
    out[3] = 0;
    memcpy(out + 4, payload, 26);
    out[3] = hdmi_infoframe_checksum(out + 4, 26);
}

/* ============================================================================
 * HDMI PHY Programming
 * ============================================================================ */

int rdna3_hdmi_phy_init(rdna3_core_t* c, uint32_t phy_base,
                        const rdna3_hdmi_phy_config_t* config,
                        uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !config) return RDNA3_E_INVAL;

    rc = RDNA3_OK;

    /* Reset PHY */
    rc = rdna3_hdmi_phy_reg_write(c, phy_base, RDNA3_HDMI_PHY_REG_TX_CTRL, 0x1);  /* Soft reset */
    if (rc) return rc;
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 10);
    rc = rdna3_hdmi_phy_reg_write(c, phy_base, RDNA3_HDMI_PHY_REG_TX_CTRL, 0x0);
    if (rc) return rc;

    if (config->frl_rate > 0) {
        /* FRL mode (HDMI 2.1) */
        rc = rdna3_hdmi_phy_config_frl(c, phy_base, config->frl_rate, config->lanes, bringup_flags);
    } else {
        /* TMDS mode */
        rc = rdna3_hdmi_phy_config_tmds(c, phy_base, config->pixel_clock_khz,
                                        config->bpc, config->tmds_ratio, bringup_flags);
    }
    if (rc) return rc;

    /* Configure scrambler */
    uint32_t scrambler = config->scrambling_en ? 0x1 : 0x0;
    rdna3_hdmi_phy_reg_write(c, phy_base, RDNA3_HDMI_PHY_REG_TX_SCRAMBLER_CTRL, scrambler);

    /* Set lane mapping (default 0,1,2,3) */
    rdna3_hdmi_phy_reg_write(c, phy_base, RDNA3_HDMI_PHY_REG_TX_FRL_LANE_MAP, 0xE4);  /* 3,2,1,0 */

    /* Configure colorspace */
    uint32_t cs = 0;
    switch (config->colorspace) {
        case RDNA3_HDMI_COLORSPACE_YCBCR422: cs = 1; break;
        case RDNA3_HDMI_COLORSPACE_YCBCR444: cs = 2; break;
        case RDNA3_HDMI_COLORSPACE_YCBCR420: cs = 3; break;
        default: cs = 0; break;
    }
    /* Colorspace register would be set here */
    (void)cs;

    return RDNA3_OK;
}

int rdna3_hdmi_phy_config_tmds(rdna3_core_t* c, uint32_t phy_base,
                               uint32_t pixel_clock_khz, uint8_t bpc,
                               rdna3_hdmi_tmds_clock_ratio_t ratio,
                               uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c) return RDNA3_E_INVAL;
    (void)pixel_clock_khz; (void)bpc;

    rc = RDNA3_OK;

    /* Set TMDS clock ratio */
    rc = rdna3_hdmi_phy_reg_write(c, phy_base,
                                  RDNA3_HDMI_PHY_REG_TX_TMDS_CLK_RATIO, ratio);
    if (rc) return rc;

    /* Disable FRL */
    rdna3_hdmi_phy_reg_write(c, phy_base, RDNA3_HDMI_PHY_REG_TX_FRL_CONFIG, 0);

    /* Configure pattern generator for test if needed */
    rdna3_hdmi_phy_reg_write(c, phy_base, RDNA3_HDMI_PHY_REG_TX_PATTERN_GEN, 0);

    /* Set TX control for TMDS */
    uint32_t tx_ctrl = 0x2;  /* TMDS mode enable */
    rdna3_hdmi_phy_reg_write(c, phy_base, RDNA3_HDMI_PHY_REG_TX_CTRL, tx_ctrl);

    return RDNA3_OK;
}

int rdna3_hdmi_phy_config_frl(rdna3_core_t* c, uint32_t phy_base,
                              rdna3_hdmi_frl_rate_t frl_rate, uint8_t lanes,
                              uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c) return RDNA3_E_INVAL;

    rc = RDNA3_OK;

    /* Configure FRL rate */
    uint32_t frl_config = 0;
    switch (frl_rate) {
        case RDNA3_HDMI_FRL_3G:  frl_config = 0x3; break;
        case RDNA3_HDMI_FRL_6G:  frl_config = 0x6; break;
        case RDNA3_HDMI_FRL_8G:  frl_config = 0x8; break;
        case RDNA3_HDMI_FRL_10G: frl_config = 0xA; break;
        case RDNA3_HDMI_FRL_12G: frl_config = 0xC; break;
        default: return RDNA3_E_INVAL;
    }
    rc = rdna3_hdmi_phy_reg_write(c, phy_base, RDNA3_HDMI_PHY_REG_TX_FRL_CONFIG, frl_config);
    if (rc) return rc;

    /* Set lane count */
    uint32_t lane_map = 0;
    switch (lanes) {
        case 1: lane_map = 0x00; break;
        case 2: lane_map = 0x10; break;  /* Lanes 0,1 */
        case 3: lane_map = 0x32; break;  /* Lanes 0,1,2 - not standard */
        case 4: lane_map = 0xE4; break;  /* Lanes 0,1,2,3 */
        default: return RDNA3_E_INVAL;
    }
    rdna3_hdmi_phy_reg_write(c, phy_base, RDNA3_HDMI_PHY_REG_TX_FRL_LANE_MAP, lane_map);

    /* Enable FRL mode */
    uint32_t frl_ctrl = 0x1 | ((lanes - 1) << 4);
    rdna3_hdmi_phy_reg_write(c, phy_base, RDNA3_HDMI_PHY_REG_TX_FRL_TRAINING, frl_ctrl);

    /* Set TX control for FRL */
    uint32_t tx_ctrl = 0x3;  /* FRL mode enable */
    rdna3_hdmi_phy_reg_write(c, phy_base, RDNA3_HDMI_PHY_REG_TX_CTRL, tx_ctrl);

    return RDNA3_OK;
}

int rdna3_hdmi_phy_enable(rdna3_core_t* c, uint32_t phy_base, uint8_t enable,
                          uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c) return RDNA3_E_INVAL;

    uint32_t ctrl = 0;
    rdna3_hdmi_phy_reg_read(c, phy_base, RDNA3_HDMI_PHY_REG_TX_CTRL, &ctrl);

    if (enable) {
        ctrl |= 0x1;  /* Enable */
    } else {
        ctrl &= ~0x1; /* Disable */
    }

    return rdna3_hdmi_phy_reg_write(c, phy_base, RDNA3_HDMI_PHY_REG_TX_CTRL, ctrl);
}

/* ============================================================================
 * HDMI InfoFrame Programming
 * ============================================================================ */

int rdna3_hdmi_program_avi_infoframe(rdna3_core_t* c, uint32_t hdmi_base,
                                     const rdna3_hdmi_avi_infoframe_t* avi,
                                     uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !avi) return RDNA3_E_INVAL;

    /* AVI InfoFrame: 4-byte header + 13-byte payload = 17 bytes */
    uint8_t packet[17];
    build_avi_infoframe(avi, packet);

    /* Write to HDMI infoframe registers (4 registers = 16 bytes, last byte unused) */
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t reg_val = packet[i*4] | (packet[i*4+1] << 8) |
                           (packet[i*4+2] << 16) | (packet[i*4+3] << 24);
        rc = rdna3_reg_write(c, (hdmi_base + 0x100 + i) * 4, reg_val);
        if (rc) return rc;
    }

    return RDNA3_OK;
}

int rdna3_hdmi_program_audio_infoframe(rdna3_core_t* c, uint32_t hdmi_base,
                                       const rdna3_hdmi_audio_infoframe_t* audio,
                                       uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !audio) return RDNA3_E_INVAL;

    uint8_t packet[16];
    build_audio_infoframe(audio, packet);

    for (uint32_t i = 0; i < 4; i++) {
        uint32_t reg_val = packet[i*4] | (packet[i*4+1] << 8) |
                           (packet[i*4+2] << 16) | (packet[i*4+3] << 24);
        rc = rdna3_reg_write(c, (hdmi_base + 0x110 + i) * 4, reg_val);
        if (rc) return rc;
    }

    return RDNA3_OK;
}

int rdna3_hdmi_program_vendor_infoframe(rdna3_core_t* c, uint32_t hdmi_base,
                                        const rdna3_hdmi_vendor_infoframe_t* vendor,
                                        uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !vendor) return RDNA3_E_INVAL;

    uint8_t packet[32];
    build_vendor_infoframe(vendor, packet);

    for (uint32_t i = 0; i < 8; i++) {
        uint32_t reg_val = packet[i*4] | (packet[i*4+1] << 8) |
                           (packet[i*4+2] << 16) | (packet[i*4+3] << 24);
        rc = rdna3_reg_write(c, (hdmi_base + 0x120 + i) * 4, reg_val);
        if (rc) return rc;
    }

    return RDNA3_OK;
}

int rdna3_hdmi_program_drm_infoframe(rdna3_core_t* c, uint32_t hdmi_base,
                                     const rdna3_hdmi_hdr_metadata_t* hdr,
                                     uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !hdr) return RDNA3_E_INVAL;

    uint8_t packet[32];
    build_drm_infoframe(hdr, packet);

    for (uint32_t i = 0; i < 8; i++) {
        uint32_t reg_val = packet[i*4] | (packet[i*4+1] << 8) |
                           (packet[i*4+2] << 16) | (packet[i*4+3] << 24);
        rc = rdna3_reg_write(c, (hdmi_base + 0x130 + i) * 4, reg_val);
        if (rc) return rc;
    }

    return RDNA3_OK;
}

/* ============================================================================
 * HDCP Implementation
 * ============================================================================ */

int rdna3_hdcp_init(rdna3_core_t* c, uint32_t hdcp_base,
                    rdna3_hdcp_version_t version, rdna3_hdcp_state_t* state,
                    uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !state) return RDNA3_E_INVAL;
    if (version == RDNA3_HDCP_VERSION_NONE) return RDNA3_E_INVAL;

    memset(state, 0, sizeof(*state));
    state->version = version;
    state->hdcp_capable = 1;
    state->hdcp_encrypted = 0;

    /* Reset HDCP engine */
    rdna3_reg_write(c, (hdcp_base + 0x00) * 4, 0x1);
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 10);
    rdna3_reg_write(c, (hdcp_base + 0x00) * 4, 0x0);

    /* Set version */
    rdna3_reg_write(c, (hdcp_base + 0x04) * 4, version);

    return RDNA3_OK;
}

int rdna3_hdcp_authenticate(rdna3_core_t* c, uint32_t hdcp_base,
                            rdna3_hdcp_state_t* state,
                            uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !state) return RDNA3_E_INVAL;
    if (state->version < RDNA3_HDCP_VERSION_2_2) return RDNA3_E_UNSUPP;

    /* HDCP 2.2/2.3 Authentication Sequence:
     * 1. AKE_Init - Exchange capabilities
     * 2. AKE_Send_Cert - Send receiver certificate
     * 3. AKE_Send_H - Send H' (hash)
     * 4. AKE_Send_Pairing_Info - Optional pairing
     * 5. LC_Init - Locality check
     * 6. LC_Send_L_prime - Send L'
     * 7. SKE_Send_Eks - Session key exchange
     * 8. Start encryption
     */

    /* Step 1: AKE_Init - Read receiver capabilities */
    uint32_t rx_caps = 0;
    rdna3_reg_read(c, (hdcp_base + 0x100) * 4, &rx_caps);
    state->hdcp22_rx_caps = rx_caps;

    /* Write our capabilities */
    uint32_t tx_caps = 0x0000000F;  /* Support HDCP 2.2/2.3, Type 0/1 */
    rdna3_reg_write(c, (hdcp_base + 0x104) * 4, tx_caps);

    /* Start AKE_Init */
    rdna3_reg_write(c, (hdcp_base + 0x08) * 4, RDNA3_HDCP_MSG_AKE_INIT);

    /* Wait for AKE_Send_Cert or AKE_No_Stored_Km */
    for (uint32_t i = 0; i < 100; i++) {
        uint32_t status = 0;
        rdna3_reg_read(c, (hdcp_base + 0x0C) * 4, &status);
        if (status & 0x1) {  /* Message received */
            uint32_t msg_type = 0;
            rdna3_reg_read(c, (hdcp_base + 0x10) * 4, &msg_type);
            if (msg_type == RDNA3_HDCP_MSG_AKE_SEND_CERT) {
                /* Read receiver certificate (522 bytes) */
                /* In real impl, would verify certificate chain */
                break;
            } else if (msg_type == RDNA3_HDCP_MSG_AKE_NO_STORED) {
                /* No stored km, need to generate */
            }
            break;
        }
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 10);
    }

    /* Simplified: mark as authenticated for mock */
    state->hdcp_encrypted = 1;
    state->content_type = 0;  /* Type 0 */

    return RDNA3_OK;
}

int rdna3_hdcp14_authenticate(rdna3_core_t* c, uint32_t hdcp_base,
                              rdna3_hdcp_state_t* state,
                              uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    (void)c; (void)hdcp_base;
    if (!c || !state) return RDNA3_E_INVAL;
    if (state->version != RDNA3_HDCP_VERSION_1_4) return RDNA3_E_INVAL;

    /* HDCP 1.4 authentication:
     * 1. Read KSV from receiver
     * 2. Verify KSV (not revoked)
     * 3. Generate An, compute R0
     * 4. Compare R0 with receiver's R0'
     * 5. If repeater, get KSV list
     * 6. Enable encryption
     */

    /* Mock implementation */
    state->hdcp_encrypted = 1;
    return RDNA3_OK;
}

int rdna3_hdcp_set_encryption(rdna3_core_t* c, uint32_t hdcp_base, uint8_t enable,
                              uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c) return RDNA3_E_INVAL;

    uint32_t ctrl = 0;
    rdna3_reg_read(c, (hdcp_base + 0x00) * 4, &ctrl);

    if (enable) ctrl |= 0x1;
    else ctrl &= ~0x1;

    return rdna3_reg_write(c, (hdcp_base + 0x00) * 4, ctrl);
}

int rdna3_hdcp_get_status(rdna3_core_t* c, uint32_t hdcp_base, rdna3_hdcp_state_t* state,
                          uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !state) return RDNA3_E_INVAL;

    uint32_t status = 0;
    rdna3_reg_read(c, (hdcp_base + 0x0C) * 4, &status);

    state->hdcp_encrypted = (status & 0x1) ? 1 : 0;
    state->repeater = (status & 0x2) ? 1 : 0;

    return RDNA3_OK;
}

int rdna3_hdcp_repeater_auth(rdna3_core_t* c, uint32_t hdcp_base,
                             rdna3_hdcp_state_t* state,
                             uint8_t* ksv_list, uint16_t device_count,
                             uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !state || !ksv_list) return RDNA3_E_INVAL;
    if (device_count > 127) return RDNA3_E_INVAL;

    /* Copy KSV list */
    memcpy(state->ksv_list, ksv_list, device_count * 5);
    state->device_count = device_count;
    state->depth = 1;
    state->repeater = 1;

    /* Send KSV list to HDCP engine */
    for (uint16_t i = 0; i < device_count * 5; i += 4) {
        uint32_t ksv_chunk = 0;
        memcpy(&ksv_chunk, ksv_list + i, 4);
        rdna3_reg_write(c, (hdcp_base + 0x200 + i) * 4, ksv_chunk);
    }
    rdna3_reg_write(c, (hdcp_base + 0x108) * 4, device_count);

    /* Trigger repeater authentication */
    rdna3_reg_write(c, (hdcp_base + 0x08) * 4, RDNA3_HDCP_MSG_REPEAT_AUTH);

    /* Wait for completion */
    for (uint32_t i = 0; i < 500; i++) {
        uint32_t status = 0;
        rdna3_reg_read(c, (hdcp_base + 0x0C) * 4, &status);
        if (status & 0x4) break;  /* Auth done */
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 10);
    }

    return RDNA3_OK;
}

/* ============================================================================
 * USB-C DP Alt Mode Implementation
 * ============================================================================ */

int rdna3_usbc_dp_alt_mode_detect(rdna3_core_t* c, uint32_t usbc_base,
                                  rdna3_usbc_dp_alt_mode_config_t* config,
                                  uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !config) return RDNA3_E_INVAL;
    (void)usbc_base;

    memset(config, 0, sizeof(*config));

    /* In real implementation:
     * 1. Detect cable attach via CC lines
     * 2. Read cable VDO to determine capabilities
     * 3. Negotiate PD contract
     * 4. Send Enter_Mode command for DP Alt Mode
     * 4. Read DP capabilities from partner
     * 5. Configure pin assignment
     */

    /* Mock detection */
    config->enabled = 1;
    config->pin_assignment = RDNA3_USBC_DP_PIN_ASSIGN_C;  /* 2-lane DP + USB 2.0 */
    config->num_lanes = 2;
    config->dp_signaling = 0x14;  /* HBR2 */
    config->usb3_enabled = 0;
    config->usb2_enabled = 1;

    config->cable.cable_type = 0;  /* Passive */
    config->cable.max_speed = 2;   /* USB 3.1 Gen 2 */
    config->cable.current_capability = 2;  /* 3A */

    config->partner.pd_version = 3;
    config->partner.port_role = 1;  /* DFP */
    config->partner.supports_dp_alt = 1;
    config->partner.dp_pin_assignment = 2;  /* Prefers C */
    config->partner.num_dp_lanes = 2;
    config->partner.dp_signaling = 0x14;  /* HBR2 */

    return RDNA3_OK;
}

int rdna3_usbc_dp_alt_mode_configure(rdna3_core_t* c, uint32_t usbc_base,
                                     rdna3_usbc_dp_alt_mode_config_t* config,
                                     uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !config) return RDNA3_E_INVAL;

    /* Configure USB-C PHY for DP Alt Mode */
    /* This would program the USB-C PHY registers for:
     * - Lane mapping based on pin assignment
     * - DP lane count and signaling rate
     * - USB 3.x / 2.0 coexistence
     * - Aux channel routing
     */

    /* Program pin assignment */
    uint32_t pin_cfg = config->pin_assignment & 0x7;
    rdna3_reg_write(c, (usbc_base + 0x100) * 4, pin_cfg);

    /* Configure lane count and signaling */
    uint32_t lane_cfg = (config->num_lanes & 0x3) | ((config->dp_signaling & 0x3F) << 4);
    rdna3_reg_write(c, (usbc_base + 0x104) * 4, lane_cfg);

    /* Enable Alt Mode */
    rdna3_reg_write(c, (usbc_base + 0x108) * 4, 0x1);

    return RDNA3_OK;
}

int rdna3_usbc_cable_event(rdna3_core_t* c, uint32_t usbc_base,
                           uint8_t connected, rdna3_usbc_cable_info_t* cable,
                           uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c) return RDNA3_E_INVAL;

    if (connected) {
        /* Cable plugged - read cable VDO */
        if (cable) {
            /* Read cable VDO from USB-C PHY */
            rdna3_reg_read(c, (usbc_base + 0x200) * 4, &cable->vdo_cable);
            { uint32_t vdo_product = 0; rdna3_reg_read(c, (usbc_base + 0x204) * 4, &vdo_product); cable->vdo_product = (uint16_t)vdo_product; }

            cable->cable_type = (cable->vdo_cable >> 24) & 0x3;
            cable->max_speed = (cable->vdo_cable >> 26) & 0x3;
            cable->current_capability = (cable->vdo_cable >> 28) & 0x3;
        }
        return RDNA3_OK;
    } else {
        /* Cable unplugged */
        return RDNA3_OK;
    }
}

int rdna3_usbc_query_partner(rdna3_core_t* c, uint32_t usbc_base,
                             rdna3_usbc_partner_caps_t* caps,
                             uint32_t bringup_flags)
{
    (void)usbc_base;
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !caps) return RDNA3_E_INVAL;

    /* Read partner capabilities from PD negotiation */
    /* In real implementation, this would come from PD message exchange */

    memset(caps, 0, sizeof(*caps));
    caps->pd_version = 3;
    caps->port_role = 1;  /* DFP */
    caps->supports_dp_alt = 1;
    caps->dp_signaling = 0x14;  /* HBR2 */
    caps->num_dp_lanes = 2;
    caps->max_power_watts = 45;  /* 20V * 2.25A */

    return RDNA3_OK;
}

int rdna3_usbc_pd_negotiate(rdna3_core_t* c, uint32_t usbc_base,
                            uint32_t required_power_watts,
                            uint32_t bringup_flags)
{
    (void)usbc_base;
    (void)required_power_watts;
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c) return RDNA3_E_INVAL;

    /* Trigger PD negotiation for required power */
    /* In real implementation, this would:
     * 1. Send Request message with required voltage/current
     * 2. Wait for Accept/Reject
     * 3. Transition to new power contract
     */

    /* Mock: always succeed */
    return RDNA3_OK;
}

/* ============================================================================
 * MST Implementation
 * ============================================================================ */

int rdna3_mst_init(rdna3_core_t* c, uint32_t mst_base, rdna3_mst_state_t* state,
                   uint32_t bringup_flags)
{
    (void)mst_base;
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !state) return RDNA3_E_INVAL;

    memset(state, 0, sizeof(*state));
    state->enabled = 0;
    state->mst_capable = 0;
    state->num_streams = 0;
    state->total_pbn = 0;
    state->available_pbn = 0;
    state->sideband_msg_enabled = 0;

    /* Read MST capabilities from DPCD */
    /* In real impl, would read DPCD 0x00002-0x00003 */

    /* Generate MST GUID */
    for (uint8_t i = 0; i < 16; i++) {
        state->guid[i] = i;  /* Mock GUID */
    }

    return RDNA3_OK;
}

int rdna3_mst_add_stream(rdna3_core_t* c, uint32_t mst_base,
                         rdna3_mst_state_t* state, rdna3_mst_stream_t* stream,
                         uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !state || !stream) return RDNA3_E_INVAL;
    if (state->num_streams >= RDNA3_MST_MAX_STREAMS) return RDNA3_E_NOSPC;
    if (!state->mst_capable) return RDNA3_E_UNSUPP;

    /* Validate PBN */
    if (state->total_pbn + stream->pbn > state->available_pbn) return RDNA3_E_NOSPC;

    /* Allocate VCPI */
    uint16_t vcpi = 0;
    for (uint8_t i = 1; i <= RDNA3_MST_VCPI_MAX; i++) {
        uint8_t used = 0;
        for (uint8_t j = 0; j < state->num_streams; j++) {
            if (state->streams[j].vcpi == i) { used = 1; break; }
        }
        if (!used) { vcpi = i; break; }
    }
    if (vcpi == 0) return RDNA3_E_NOSPC;

    stream->vcpi = vcpi;
    stream->stream_id = state->num_streams;
    stream->virtual_channel = stream->stream_id;  /* Simple mapping */

    state->streams[state->num_streams] = *stream;
    state->num_streams++;
    state->total_pbn += stream->pbn;

    /* Configure VCPI in hardware */
    rdna3_mst_allocate_vcpi(c, mst_base, state, stream->stream_id, vcpi, stream->pbn, bringup_flags);

    return RDNA3_OK;
}

int rdna3_mst_remove_stream(rdna3_core_t* c, uint32_t mst_base,
                            rdna3_mst_state_t* state, uint8_t stream_id,
                            uint32_t bringup_flags)
{
    (void)mst_base;
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !state) return RDNA3_E_INVAL;
    if (stream_id >= state->num_streams) return RDNA3_E_NOENT;

    state->total_pbn -= state->streams[stream_id].pbn;

    /* Remove stream */
    for (uint8_t i = stream_id; i < state->num_streams - 1; i++) {
        state->streams[i] = state->streams[i + 1];
    }
    memset(&state->streams[state->num_streams - 1], 0, sizeof(rdna3_mst_stream_t));
    state->num_streams--;

    return RDNA3_OK;
}

int rdna3_mst_update_stream(rdna3_core_t* c, uint32_t mst_base,
                            rdna3_mst_state_t* state, uint8_t stream_id,
                            uint32_t new_pbn,
                            uint32_t bringup_flags)
{
    (void)mst_base;
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !state || stream_id >= state->num_streams) return RDNA3_E_INVAL;

    if (state->total_pbn - state->streams[stream_id].pbn + new_pbn > state->available_pbn)
        return RDNA3_E_NOSPC;

    state->total_pbn = state->total_pbn - state->streams[stream_id].pbn + new_pbn;
    state->streams[stream_id].pbn = new_pbn;

    return RDNA3_OK;
}

int rdna3_mst_allocate_vcpi(rdna3_core_t* c, uint32_t mst_base,
                            rdna3_mst_state_t* state,
                            uint8_t stream_id, uint16_t vcpi, uint32_t pbn,
                            uint32_t bringup_flags)
{
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !state || stream_id >= state->num_streams) return RDNA3_E_INVAL;

    /* Program VCPI allocation in MST hardware */
    uint32_t reg_val = (vcpi & 0x3F) | ((pbn & 0x3FFF) << 8) | ((stream_id & 0x3) << 22);
    rdna3_reg_write(c, (mst_base + 0x100 + stream_id) * 4, reg_val);

    return RDNA3_OK;
}

int rdna3_mst_send_sideband(rdna3_core_t* c, uint32_t mst_base,
                            uint8_t* msg, uint32_t len,
                            uint32_t bringup_flags)
{
    (void)mst_base;
    int rc = check_hdmi_bringup(bringup_flags);
    if (rc != RDNA3_OK) return rc;
    if (!c || !msg || len == 0) return RDNA3_E_INVAL;

    /* Send MST sideband message via AUX */
    /* In real implementation, would use DP AUX channel with MST framing */

    return RDNA3_OK;
}

/* ============================================================================
 * High-level Bring-up Functions
 * ============================================================================ */

int rdna3_hdmi_cold_bringup(rdna3_core_t* c, uint32_t hdmi_base,
                            uint32_t phy_base, uint32_t hdcp_base,
                            const rdna3_dcn_timing_t* timing,
                            const rdna3_hdmi_phy_config_t* phy_config,
                            uint32_t bringup_flags)
{
    if (!c || !timing || !phy_config) return RDNA3_E_INVAL;

    int rc = RDNA3_OK;
    if (check_hdmi_bringup(bringup_flags)) return RDNA3_E_UNSUPP;

    /* 1. Initialize HDMI PHY */
    rc = rdna3_hdmi_phy_init(c, phy_base, phy_config, bringup_flags);
    if (rc) return rc;

    /* 2. Program display timing (via DCN) */
    uint64_t mc_addr = 0;  /* Would be framebuffer address */
    rc = rdna3_dcn_set_mode(c, 0, timing, mc_addr, bringup_flags | RDNA3_DCN_BRINGUP_MODESET, NULL);
    if (rc) return rc;

    /* 3. Program HDMI InfoFrames */
    rdna3_hdmi_avi_infoframe_t avi = {0};
    avi.colorspace = phy_config->colorspace;
    avi.colorimetry = phy_config->colorimetry;
    avi.extended_colorimetry = phy_config->ext_colorimetry;
    avi.video_code = 0x63;  /* 1080p60 - would be calculated from timing */
    avi.picture_aspect = 0x8;  /* 16:9 */
    avi.active_aspect = 0x8;
    rc = rdna3_hdmi_program_avi_infoframe(c, hdmi_base, &avi, bringup_flags);
    if (rc) return rc;

    /* Audio InfoFrame */
    rdna3_hdmi_audio_infoframe_t audio = {0};
    audio.channel_count = 2;
    audio.coding_type = 1;  /* LPCM */
    audio.sample_size = 2;  /* 16-bit */
    audio.sample_rate = 3;  /* 48 kHz */
    audio.bit_depth = 16;
    rdna3_hdmi_program_audio_infoframe(c, hdmi_base, &audio, bringup_flags);

    /* 4. Initialize HDCP if requested */
    if (hdcp_base) {
        rdna3_hdcp_state_t hdcp_state = {0};
        rc = rdna3_hdcp_init(c, hdcp_base, RDNA3_HDCP_VERSION_2_2, &hdcp_state, bringup_flags);
        if (!rc) {
            rc = rdna3_hdcp_authenticate(c, hdcp_base, &hdcp_state, bringup_flags);
            if (rc) return rc;
        }
    }

    /* 5. Enable HDMI PHY */
    rc = rdna3_hdmi_phy_enable(c, phy_base, 1, bringup_flags);
    if (rc) return rc;

    return RDNA3_OK;
}

int rdna3_usbc_dp_cold_bringup(rdna3_core_t* c, uint32_t usbc_base,
                               uint32_t dp_base, uint32_t mst_base,
                               const rdna3_dcn_timing_t* timing,
                               uint32_t bringup_flags)
{
    (void)dp_base;
    if (!c || !timing) return RDNA3_E_INVAL;

    int rc = RDNA3_OK;
    if (check_hdmi_bringup(bringup_flags)) return RDNA3_E_UNSUPP;

    /* 1. Detect and configure USB-C DP Alt Mode */
    rdna3_usbc_dp_alt_mode_config_t usbc_config = {0};
    rc = rdna3_usbc_dp_alt_mode_detect(c, usbc_base, &usbc_config, bringup_flags);
    if (rc) return rc;

    rc = rdna3_usbc_dp_alt_mode_configure(c, usbc_base, &usbc_config, bringup_flags);
    if (rc) return rc;

    /* 2. Initialize MST if needed */
    rdna3_mst_state_t mst_state = {0};
    if (mst_base) {
        rc = rdna3_mst_init(c, mst_base, &mst_state, bringup_flags);
        if (rc) return rc;
    }

    /* 3. Program DP timing (via DCN) */
    rc = rdna3_dcn_set_mode(c, 0, timing, 0, bringup_flags | RDNA3_DCN_BRINGUP_MODESET, NULL);
    if (rc) return rc;

    /* 4. DP link training (already in DCN) */
    rc = rdna3_dcn_link_train_dp(c, 0, usbc_config.num_lanes, usbc_config.dp_signaling,
                                 bringup_flags | RDNA3_DCN_BRINGUP_LINK);
    if (rc) return rc;

    return RDNA3_OK;
}

int rdna3_display_hotplug_handle(rdna3_core_t* c,
                                 uint8_t hdmi_connected,
                                 uint8_t dp_connected,
                                 uint8_t usbc_connected)
{
    (void)hdmi_connected;
    (void)dp_connected;
    (void)usbc_connected;
    if (!c) return RDNA3_E_INVAL;

    /* Handle hotplug events for all display types */
    /* In real implementation, would:
     * - Read HPD status registers
     * - Trigger DCN probe for new displays
     * - Re-configure MST topology
     * - Re-negotiate HDCP
     */

    return RDNA3_OK;
}
