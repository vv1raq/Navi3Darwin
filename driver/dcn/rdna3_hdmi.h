/* RDNA 3 HDMI / USB-C DP Alt Mode Support
 *
 * Implements HDMI 2.1 / DP 2.0 over USB-C Alt Mode for RDNA 3 (Navi 31/32/33).
 * Covers PHY programming, infoframes, HDCP, MST, and USB-C PD coordination.
 *
 * References:
 * - HDMI 2.1 Specification
 * - DisplayPort 2.0 / USB-C DP Alt Mode Specification
 * - HDCP 2.2/2.3 Specification
 * - AMDGPU DCN HDMI/DP drivers
 */
#ifndef RDNA3_HDMI_H
#define RDNA3_HDMI_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_dcn.h"
#include "rdna3_gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * HDMI Definitions
 * ============================================================================ */

/* HDMI PHY register offsets (from HDMI PHY offset.h) */
#define RDNA3_HDMI_PHY_REG_BASE              0x0000
#define RDNA3_HDMI_PHY_REG_TX_CTRL           0x0000
#define RDNA3_HDMI_PHY_REG_TX_PATTERN_GEN    0x0004
#define RDNA3_HDMI_PHY_REG_TX_TMDS_CLK_RATIO 0x0008
#define RDNA3_HDMI_PHY_REG_TX_SCRAMBLER_CTRL 0x000C
#define RDNA3_HDMI_PHY_REG_TX_FRL_CONFIG     0x0010
#define RDNA3_HDMI_PHY_REG_TX_FRL_LANE_MAP   0x0014
#define RDNA3_HDMI_PHY_REG_TX_FRL_TRAINING   0x0018
#define RDNA3_HDMI_PHY_REG_RX_CTRL           0x0100
#define RDNA3_HDMI_PHY_REG_RX_EQ_CONFIG      0x0104
#define RDNA3_HDMI_PHY_REG_RX_CDR_CONFIG     0x0108

/* HDMI 2.1 FRL (Fixed Rate Link) rates */
typedef enum {
    RDNA3_HDMI_FRL_NONE = 0,     /* TMDS mode */
    RDNA3_HDMI_FRL_3G  = 3,      /* 3 Gbps per lane */
    RDNA3_HDMI_FRL_6G  = 6,      /* 6 Gbps per lane */
    RDNA3_HDMI_FRL_8G  = 8,      /* 8 Gbps per lane */
    RDNA3_HDMI_FRL_10G = 10,     /* 10 Gbps per lane */
    RDNA3_HDMI_FRL_12G = 12,     /* 12 Gbps per lane */
} rdna3_hdmi_frl_rate_t;

/* HDMI TMDS clock ratios */
typedef enum {
    RDNA3_HDMI_TMDS_CLOCK_RATIO_1X = 0,  /* <= 340 MHz */
    RDNA3_HDMI_TMDS_CLOCK_RATIO_4X = 1,  /* > 340 MHz, <= 600 MHz */
} rdna3_hdmi_tmds_clock_ratio_t;

/* HDMI infoframe types */
typedef enum {
    RDNA3_HDMI_INFOFRAME_AVI      = 0x82,  /* Auxiliary Video Information */
    RDNA3_HDMI_INFOFRAME_AUDIO    = 0x84,  /* Audio InfoFrame */
    RDNA3_HDMI_INFOFRAME_VENDOR   = 0x81,  /* Vendor Specific (HDR, etc.) */
    RDNA3_HDMI_INFOFRAME_DRM      = 0x87,  /* Dynamic Range Mastering */
    RDNA3_HDMI_INFOFRAME_SPD      = 0x83,  /* Source Product Description */
    RDNA3_HDMI_INFOFRAME_MPEG     = 0x85,  /* MPEG Source InfoFrame */
} rdna3_hdmi_infoframe_type_t;

/* HDMI AVI InfoFrame colorspace */
typedef enum {
    RDNA3_HDMI_COLORSPACE_RGB     = 0,
    RDNA3_HDMI_COLORSPACE_YCBCR422 = 1,
    RDNA3_HDMI_COLORSPACE_YCBCR444 = 2,
    RDNA3_HDMI_COLORSPACE_YCBCR420 = 3,
} rdna3_hdmi_colorspace_t;

/* HDMI AVI InfoFrame colorimetry */
typedef enum {
    RDNA3_HDMI_COLORIMETRY_NONE        = 0,
    RDNA3_HDMI_COLORIMETRY_ITU601      = 1,
    RDNA3_HDMI_COLORIMETRY_ITU709      = 2,
    RDNA3_HDMI_COLORIMETRY_DCI_P3      = 3,
    RDNA3_HDMI_COLORIMETRY_BT2020_CYCC = 4,
    RDNA3_HDMI_COLORIMETRY_BT2020_NCYC = 5,
    RDNA3_HDMI_COLORIMETRY_DCI_WIDE    = 6,
} rdna3_hdmi_colorimetry_t;

/* HDMI AVI InfoFrame extended colorimetry */
typedef enum {
    RDNA3_HDMI_EC_NONE         = 0,
    RDNA3_HDMI_EC_XVYCC_601    = 1,
    RDNA3_HDMI_EC_XVYCC_709    = 2,
    RDNA3_HDMI_EC_S_YCC_601    = 3,
    RDNA3_HDMI_EC_ADOBE_YCC    = 4,
    RDNA3_HDMI_EC_ADOBE_RGB    = 5,
    RDNA3_HDMI_EC_BT2020_CYCC  = 6,
    RDNA3_HDMI_EC_BT2020_NCYC  = 7,
    RDNA3_HDMI_EC_DCI_P3       = 8,
} rdna3_hdmi_extended_colorimetry_t;

/* HDMI HDR metadata (Dynamic Range Mastering InfoFrame) */
typedef struct {
    uint8_t  eotf;                 /* Electro-Optical Transfer Function */
    uint8_t  display_primaries_x[3];
    uint8_t  display_primaries_y[3];
    uint16_t white_point_x, white_point_y;
    uint16_t max_display_luminance;
    uint16_t min_display_luminance;
    uint16_t max_content_light_level;
    uint16_t max_frame_avg_light_level;
} rdna3_hdmi_hdr_metadata_t;

/* EOTF values */
#define RDNA3_HDMI_EOTF_SDR          0
#define RDNA3_HDMI_EOTF_HDR_PQ       1  /* SMPTE ST 2084 */
#define RDNA3_HDMI_EOTF_HDR_HLG      2  /* Hybrid Log-Gamma */

/* HDMI PHY configuration */
typedef struct {
    rdna3_hdmi_frl_rate_t frl_rate;
    rdna3_hdmi_tmds_clock_ratio_t tmds_ratio;
    uint8_t lanes;              /* 1, 2, or 4 lanes */
    uint8_t scrambling_en;
    uint8_t frl_training_pattern;
    uint32_t pixel_clock_khz;
    uint8_t bpc;                /* bits per component: 8, 10, 12, 16 */
    rdna3_hdmi_colorspace_t colorspace;
    rdna3_hdmi_colorimetry_t colorimetry;
    rdna3_hdmi_extended_colorimetry_t ext_colorimetry;
} rdna3_hdmi_phy_config_t;

/* HDMI AVI InfoFrame */
typedef struct {
    uint8_t  checksum;
    uint8_t  version;
    uint8_t  length;
    uint8_t  colorspace;         /* rdna3_hdmi_colorspace_t */
    uint8_t  active_format_info;
    uint8_t  bar_info;
    uint8_t  scan_info;
    uint8_t  colorimetry;        /* rdna3_hdmi_colorimetry_t */
    uint8_t  picture_aspect;
    uint8_t  active_aspect;
    uint8_t  itc;                /* IT Content */
    uint8_t  extended_colorimetry; /* rdna3_hdmi_extended_colorimetry_t */
    uint8_t  quantization_range;
    uint8_t  nups;
    uint16_t video_code;
    uint16_t ycc_quantization_range;
    uint8_t  content_type;
    uint8_t  pixel_repeat;
    int16_t  top_bar, bottom_bar, left_bar, right_bar;
} rdna3_hdmi_avi_infoframe_t;

/* HDMI Audio InfoFrame */
typedef struct {
    uint8_t  checksum;
    uint8_t  version;
    uint8_t  length;
    uint8_t  channel_count;
    uint8_t  coding_type;
    uint8_t  sample_size;
    uint8_t  sample_rate;
    uint8_t  bit_depth;
    uint8_t  channel_allocation;
    uint8_t  level_shift;
    uint8_t  downmix_inhibit;
} rdna3_hdmi_audio_infoframe_t;

/* HDMI Vendor Specific InfoFrame (for HDR) */
typedef struct {
    uint8_t  checksum;
    uint8_t  version;
    uint8_t  length;
    uint32_t ieee_id;            /* 0x000C03 for HDMI Forum */
    uint8_t  hdmi_video_format;  /* 1 = HDR metadata */
    rdna3_hdmi_hdr_metadata_t hdr;
} rdna3_hdmi_vendor_infoframe_t;

/* ============================================================================
 * HDCP 2.2/2.3 Definitions
 * ============================================================================ */

typedef enum {
    RDNA3_HDCP_VERSION_NONE = 0,
    RDNA3_HDCP_VERSION_1_4  = 1,
    RDNA3_HDCP_VERSION_2_2  = 2,
    RDNA3_HDCP_VERSION_2_3  = 3,
} rdna3_hdcp_version_t;

typedef struct {
    rdna3_hdcp_version_t version;
    uint8_t  hdcp_capable;
    uint8_t  repeater;
    uint8_t  content_type;      /* 0=Type 0, 1=Type 1 */
    uint32_t hdcp22_rx_caps;    /* Receiver capabilities */
    uint8_t  rx_id[5];          /* Receiver ID */
    uint8_t  rx_id_list[5 * 31]; /* For repeaters */
    uint16_t device_count;
    uint8_t  depth;
    uint8_t  hdcp_encrypted;
    uint8_t  ksv_list[5 * 127]; /* For HDCP 1.4 */
} rdna3_hdcp_state_t;

/* HDCP 2.2 messages */
typedef enum {
    RDNA3_HDCP_MSG_AKE_INIT       = 0x00,
    RDNA3_HDCP_MSG_AKE_SEND_CERT  = 0x01,
    RDNA3_HDCP_MSG_AKE_NO_STORED  = 0x02,
    RDNA3_HDCP_MSG_AKE_STORED     = 0x03,
    RDNA3_HDCP_MSG_AKE_SEND_H     = 0x04,
    RDNA3_HDCP_MSG_AKE_SEND_PAIRING = 0x05,
    RDNA3_HDCP_MSG_LC_INIT        = 0x10,
    RDNA3_HDCP_MSG_LC_SEND_L_PRIME = 0x11,
    RDNA3_HDCP_MSG_SKE_SEND_EKS   = 0x20,
    RDNA3_HDCP_MSG_REPEAT_AUTH    = 0x30,
    RDNA3_HDCP_MSG_CONTENT_STREAM = 0x40,
} rdna3_hdcp_msg_type_t;

/* ============================================================================
 * USB-C DP Alt Mode Definitions
 * ============================================================================ */

/* USB-C DP Alt Mode SVID */
#define RDNA3_USBC_DP_ALT_MODE_SVID      0xFF01

/* USB-C DP Alt Mode VDOs */
#define RDNA3_USBC_DP_ALT_MODE_VDO_1     0x00000001  /* Pin assignment, signaling */
#define RDNA3_USBC_DP_ALT_MODE_VDO_2     0x00000002  /* USB-C cable info */

/* DP Alt Mode pin assignments */
typedef enum {
    RDNA3_USBC_DP_PIN_ASSIGN_A = 0,  /* Pin assignment A: 2-lane DP + USB 3.1 */
    RDNA3_USBC_DP_PIN_ASSIGN_B = 1,  /* Pin assignment B: 4-lane DP */
    RDNA3_USBC_DP_PIN_ASSIGN_C = 2,  /* Pin assignment C: 2-lane DP + USB 2.0 */
    RDNA3_USBC_DP_PIN_ASSIGN_D = 3,  /* Pin assignment D: 4-lane DP + USB 2.0 */
    RDNA3_USBC_DP_PIN_ASSIGN_E = 4,  /* Pin assignment E: 2-lane DP + USB 3.1 (alt) */
    RDNA3_USBC_DP_PIN_ASSIGN_F = 5,  /* Pin assignment F: 4-lane DP (alt) */
} rdna3_usbc_dp_pin_assignment_t;

/* USB-C cable capabilities */
typedef struct {
    uint8_t  cable_type;          /* 0=passive, 1=active, 2=optical */
    uint8_t  max_speed;           /* 0=USB 2.0, 1=USB 3.1 Gen1, 2=USB 3.1 Gen2, 3=USB4 */
    uint8_t  current_capability;  /* 0=Default, 1=1.5A, 2=3A, 3=5A */
    uint8_t  vbus_through;        /* VBUS through cable */
    uint8_t  sop_prime_controller; /* SOP' controller present */
    uint16_t vdo_product;         /* Product VDO */
    uint32_t vdo_cable;           /* Cable VDO */
} rdna3_usbc_cable_info_t;

/* USB-C port partner capabilities (from PD negotiation) */
typedef struct {
    uint8_t  pd_version;          /* PD spec version */
    uint8_t  port_role;           /* 0=UFP, 1=DFP, 2=DRP */
    uint8_t  data_role;           /* 0=UFP, 1=DFP */
    uint8_t  power_role;          /* 0=Sink, 1=Source */
    uint8_t  cable_type;          /* From cable VDO */
    uint8_t  supports_dp_alt;     /* DP Alt Mode supported */
    uint8_t  dp_pin_assignment;   /* Preferred pin assignment */
    uint8_t  dp_signaling;        /* DP signaling rate */
    uint8_t  num_dp_lanes;        /* Number of DP lanes */
    uint32_t max_power_watts;     /* Max power in watts */
} rdna3_usbc_partner_caps_t;

/* USB-C DP Alt Mode configuration */
typedef struct {
    uint8_t  enabled;
    rdna3_usbc_dp_pin_assignment_t pin_assignment;
    uint8_t  num_lanes;           /* 1, 2, or 4 */
    uint8_t  dp_signaling;        /* 0x06=RBR, 0x0A=HBR, 0x14=HBR2, 0x1E=HBR3, 0x28=UHBR10, 0x2C=UHBR13.5, 0x30=UHBR20 */
    uint8_t  usb3_enabled;        /* USB 3.x also enabled */
    uint8_t  usb2_enabled;        /* USB 2.0 also enabled */
    rdna3_usbc_cable_info_t cable;
    rdna3_usbc_partner_caps_t partner;
} rdna3_usbc_dp_alt_mode_config_t;

/* ============================================================================
 * MST (Multi-Stream Transport) Definitions
 * ============================================================================ */

#define RDNA3_MST_MAX_STREAMS        4
#define RDNA3_MST_MAX_PAYLOADS       64
#define RDNA3_MST_VCPI_MAX           63

typedef struct {
    uint8_t  stream_id;
    uint8_t  virtual_channel;      /* 0-63 */
    uint16_t vcpi;                 /* Virtual Channel Payload Identifier */
    uint8_t  priority;             /* 0-7 */
    uint32_t pbn;                  /* Payload Bandwidth Number */
    uint32_t slot_count;           /* Number of MST slots */
    uint64_t stream_mc;            /* Stream buffer MC address */
} rdna3_mst_stream_t;

typedef struct {
    uint8_t  enabled;
    uint8_t  mst_capable;
    uint8_t  num_streams;
    uint32_t total_pbn;
    uint32_t available_pbn;
    uint8_t  sideband_msg_enabled;
    rdna3_mst_stream_t streams[RDNA3_MST_MAX_STREAMS];
    uint8_t  guid[16];             /* MST GUID */
} rdna3_mst_state_t;

/* ============================================================================
 * HDMI/DP PHY Register Access
 * ============================================================================ */

static inline int rdna3_hdmi_phy_reg_read(rdna3_core_t* c, uint32_t base, uint32_t reg, uint32_t* value) {
    if (!c || !value) return RDNA3_E_INVAL;
    uint32_t byte_off = (base + reg) * 4u;
    return rdna3_reg_read(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

static inline int rdna3_hdmi_phy_reg_write(rdna3_core_t* c, uint32_t base, uint32_t reg, uint32_t value) {
    if (!c) return RDNA3_E_INVAL;
    uint32_t byte_off = (base + reg) * 4u;
    return rdna3_reg_write(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

/* ============================================================================
 * HDMI API
 * ============================================================================ */

/* Initialize HDMI PHY for TMDS or FRL mode. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags,
 * otherwise returns RDNA3_E_UNSUPP (register offsets UNVERIFIED on real hardware). */
int rdna3_hdmi_phy_init(rdna3_core_t* c, uint32_t phy_base,
                        const rdna3_hdmi_phy_config_t* config,
                        uint32_t bringup_flags);

/* Configure HDMI TMDS mode. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdmi_phy_config_tmds(rdna3_core_t* c, uint32_t phy_base,
                               uint32_t pixel_clock_khz, uint8_t bpc,
                               rdna3_hdmi_tmds_clock_ratio_t ratio,
                               uint32_t bringup_flags);

/* Configure HDMI FRL mode (HDMI 2.1). Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdmi_phy_config_frl(rdna3_core_t* c, uint32_t phy_base,
                              rdna3_hdmi_frl_rate_t frl_rate, uint8_t lanes,
                              uint32_t bringup_flags);

/* Enable/disable HDMI PHY. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdmi_phy_enable(rdna3_core_t* c, uint32_t phy_base, uint8_t enable,
                          uint32_t bringup_flags);

/* Build and program HDMI AVI InfoFrame. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdmi_program_avi_infoframe(rdna3_core_t* c, uint32_t hdmi_base,
                                     const rdna3_hdmi_avi_infoframe_t* avi,
                                     uint32_t bringup_flags);

/* Build and program HDMI Audio InfoFrame. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdmi_program_audio_infoframe(rdna3_core_t* c, uint32_t hdmi_base,
                                       const rdna3_hdmi_audio_infoframe_t* audio,
                                       uint32_t bringup_flags);

/* Build and program HDMI Vendor Specific InfoFrame (HDR). Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdmi_program_vendor_infoframe(rdna3_core_t* c, uint32_t hdmi_base,
                                        const rdna3_hdmi_vendor_infoframe_t* vendor,
                                        uint32_t bringup_flags);

/* Build and program HDMI DRM InfoFrame (Dynamic Range Mastering). Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdmi_program_drm_infoframe(rdna3_core_t* c, uint32_t hdmi_base,
                                     const rdna3_hdmi_hdr_metadata_t* hdr,
                                     uint32_t bringup_flags);

/* ============================================================================
 * HDCP API
 * ============================================================================ */

/* Initialize HDCP for HDMI/DP. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdcp_init(rdna3_core_t* c, uint32_t hdcp_base,
                    rdna3_hdcp_version_t version, rdna3_hdcp_state_t* state,
                    uint32_t bringup_flags);

/* HDCP 2.2/2.3 authentication sequence. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdcp_authenticate(rdna3_core_t* c, uint32_t hdcp_base,
                            rdna3_hdcp_state_t* state,
                            uint32_t bringup_flags);

/* HDCP 1.4 authentication (legacy). Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdcp14_authenticate(rdna3_core_t* c, uint32_t hdcp_base,
                              rdna3_hdcp_state_t* state,
                              uint32_t bringup_flags);

/* Enable/disable HDCP encryption. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdcp_set_encryption(rdna3_core_t* c, uint32_t hdcp_base, uint8_t enable,
                              uint32_t bringup_flags);

/* Query HDCP status. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdcp_get_status(rdna3_core_t* c, uint32_t hdcp_base, rdna3_hdcp_state_t* state,
                          uint32_t bringup_flags);

/* HDCP repeater support. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_hdcp_repeater_auth(rdna3_core_t* c, uint32_t hdcp_base,
                             rdna3_hdcp_state_t* state,
                             uint8_t* ksv_list, uint16_t device_count,
                             uint32_t bringup_flags);

/* ============================================================================
 * USB-C DP Alt Mode API
 * ============================================================================ */

/* Detect USB-C cable and negotiate DP Alt Mode via PD. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_usbc_dp_alt_mode_detect(rdna3_core_t* c, uint32_t usbc_base,
                                  rdna3_usbc_dp_alt_mode_config_t* config,
                                  uint32_t bringup_flags);

/* Configure DP Alt Mode pin assignment. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_usbc_dp_alt_mode_configure(rdna3_core_t* c, uint32_t usbc_base,
                                     rdna3_usbc_dp_alt_mode_config_t* config,
                                     uint32_t bringup_flags);

/* Handle USB-C cable plug/unplug events. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_usbc_cable_event(rdna3_core_t* c, uint32_t usbc_base,
                           uint8_t connected, rdna3_usbc_cable_info_t* cable,
                           uint32_t bringup_flags);

/* Query USB-C partner capabilities. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_usbc_query_partner(rdna3_core_t* c, uint32_t usbc_base,
                             rdna3_usbc_partner_caps_t* caps,
                             uint32_t bringup_flags);

/* Configure USB-C PD contract for display. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_usbc_pd_negotiate(rdna3_core_t* c, uint32_t usbc_base,
                            uint32_t required_power_watts,
                            uint32_t bringup_flags);

/* ============================================================================
 * MST API
 * ============================================================================ */

/* Initialize MST topology. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_mst_init(rdna3_core_t* c, uint32_t mst_base, rdna3_mst_state_t* state,
                   uint32_t bringup_flags);

/* Add MST stream. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_mst_add_stream(rdna3_core_t* c, uint32_t mst_base,
                         rdna3_mst_state_t* state, rdna3_mst_stream_t* stream,
                         uint32_t bringup_flags);

/* Remove MST stream. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_mst_remove_stream(rdna3_core_t* c, uint32_t mst_base,
                            rdna3_mst_state_t* state, uint8_t stream_id,
                            uint32_t bringup_flags);

/* Update MST stream PBN (bandwidth). Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_mst_update_stream(rdna3_core_t* c, uint32_t mst_base,
                            rdna3_mst_state_t* state, uint8_t stream_id,
                            uint32_t new_pbn,
                            uint32_t bringup_flags);

/* Configure MST VCPI allocation. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_mst_allocate_vcpi(rdna3_core_t* c, uint32_t mst_base,
                            rdna3_mst_state_t* state,
                            uint8_t stream_id, uint16_t vcpi, uint32_t pbn,
                            uint32_t bringup_flags);

/* Send MST sideband message. Requires RDNA3_DCN_BRINGUP_HDMI_PHY in bringup_flags. */
int rdna3_mst_send_sideband(rdna3_core_t* c, uint32_t mst_base,
                            uint8_t* msg, uint32_t len,
                            uint32_t bringup_flags);

/* ============================================================================
 * High-level HDMI/DP/USB-C Bring-up
 * ============================================================================
 */

/* HDMI cold bring-up: PHY, infoframes, HDCP, audio.
 * Requires RDNA3_DCN_BRINGUP_HDMI_PHY and RDNA3_DCN_BRINGUP_MODESET in bringup_flags. */
int rdna3_hdmi_cold_bringup(rdna3_core_t* c, uint32_t hdmi_base,
                            uint32_t phy_base, uint32_t hdcp_base,
                            const rdna3_dcn_timing_t* timing,
                            const rdna3_hdmi_phy_config_t* phy_config,
                            uint32_t bringup_flags);

/* USB-C DP Alt Mode cold bring-up.
 * Requires RDNA3_DCN_BRINGUP_HDMI_PHY, RDNA3_DCN_BRINGUP_MODESET, and RDNA3_DCN_BRINGUP_LINK in bringup_flags. */
int rdna3_usbc_dp_cold_bringup(rdna3_core_t* c, uint32_t usbc_base,
                               uint32_t dp_base, uint32_t mst_base,
                               const rdna3_dcn_timing_t* timing,
                               uint32_t bringup_flags);

/* Combined HDMI/DP/USB-C hotplug handling */
int rdna3_display_hotplug_handle(rdna3_core_t* c,
                                 uint8_t hdmi_connected,
                                 uint8_t dp_connected,
                                 uint8_t usbc_connected);

#ifdef __cplusplus
}
#endif
#endif /* RDNA3_HDMI_H */