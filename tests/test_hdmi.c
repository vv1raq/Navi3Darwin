/* HDMI / USB-C DP Alt Mode host tests (mock HAL) */
#include "rdna3_core.h"
#include "rdna3_hdmi.h"
#include "rdna3_dcn.h"
#include "rdna3_gmc.h"
#include <stdio.h>
#include <string.h>

#define TEST(name) do { printf("TEST %s: ", name); fflush(stdout); } while (0)
#define PASS() do { printf("PASS\n"); } while (0)
#define FAIL(msg) do { printf("FAIL: %s\n", msg); return -1; } while (0)

/* Mock HAL implementation */
static uint32_t mock_regs[65536];
static uint8_t mock_bar_type[6];
static uint64_t mock_bar_size[6];
static uint8_t mock_bar_index[6];
static uint32_t mock_vendor = 0x1002;
static uint32_t mock_device = 0x747E;  /* Navi 32 */
static uint32_t mock_revision = 0x00;
static uint32_t mock_command = 0;

static int mock_cfg_read16(void* ctx, uint16_t off, uint16_t* v) {
    switch (off) {
        case 0x00: *v = mock_vendor; break;
        case 0x02: *v = mock_device; break;
        case 0x08: *v = mock_revision; break;
        case 0x04: *v = mock_command; break;
        default: *v = 0; break;
    }
    return 0;
}

static int mock_cfg_write16(void* ctx, uint16_t off, uint16_t v) {
    if (off == 0x04) mock_command = v;
    return 0;
}

static int mock_bar_info(void* ctx, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) {
    if (i >= 6) return -1;
    *idx = mock_bar_index[i];
    *sz = mock_bar_size[i];
    *t = mock_bar_type[i];
    return 0;
}

static int mock_mmio_read32(void* ctx, uint8_t bar, uint32_t off, uint32_t* v) {
    uint32_t idx = off / 4;
    if (idx < 65536) *v = mock_regs[idx];
    else *v = 0xFFFFFFFFu;
    return 0;
}

static int mock_mmio_write32(void* ctx, uint8_t bar, uint32_t off, uint32_t v) {
    uint32_t idx = off / 4;
    if (idx < 65536) mock_regs[idx] = v;
    return 0;
}

static int mock_dma_alloc(void* ctx, uint64_t sz, void** opaque, uint64_t* iova) {
    static uint64_t next_iova = 0x100000000ull;
    *opaque = (void*)(uintptr_t)next_iova;
    *iova = next_iova;
    next_iova += (sz + 4095) & ~4095ull;
    return 0;
}

static void mock_dma_free(void* ctx, void* opaque) { (void)opaque; }

static void mock_delay_ms(void* ctx, uint32_t ms) { (void)ms; }

static void* mock_dma_cpu(void* ctx, void* opaque) { return opaque; }

/* Setup mock HDMI/USB-C hardware */
static void setup_mock_hdmi(rdna3_core_t* c)
{
    memset(mock_regs, 0, sizeof(mock_regs));
    memset(mock_bar_type, 0, sizeof(mock_bar_type));
    memset(mock_bar_size, 0, sizeof(mock_bar_size));
    memset(mock_bar_index, 0, sizeof(mock_bar_index));

    /* BAR0: VRAM (256 MB) */
    mock_bar_type[0] = 0; mock_bar_size[0] = 256ull << 20; mock_bar_index[0] = 0;
    /* BAR2: Doorbell (2 MB) */
    mock_bar_type[2] = 0; mock_bar_size[2] = 2ull << 20; mock_bar_index[2] = 2;
    /* BAR5: MMIO (512 KB) */
    mock_bar_type[5] = 0; mock_bar_size[5] = 512ull << 10; mock_bar_index[5] = 5;

    /* HDMI PHY base at 0x30000 */
    /* HDMI base at 0x40000 */
    /* HDCP base at 0x50000 */
    /* USB-C base at 0x60000 */
    /* MST base at 0x70000 */
}

/* Minimal GMC for tests */
static void setup_mock_gmc(rdna3_core_t* c, rdna3_gmc_t* gmc)
{
    gmc->ready = 1;
    gmc->info.vramSize = 256ull << 20;
    gmc->info.visibleVramSize = 256ull << 20;
    gmc->info.fbStart = 0;
    gmc->info.fbEnd = (256ull << 20) - 1;
    gmc->info.gartStart = 0xFFFF00000000ull;
    gmc->info.gartEnd = 0xFFFFFFFFFFFFull;
    gmc->gart_pages = 512;
}

int main(void) {
    rdna3_core_t core = {0};
    rdna3_hal_t hal = {
        .ctx = NULL,
        .cfg_read16 = mock_cfg_read16,
        .cfg_write16 = mock_cfg_write16,
        .bar_info = mock_bar_info,
        .mmio_read32 = mock_mmio_read32,
        .mmio_write32 = mock_mmio_write32,
        .dma_alloc = mock_dma_alloc,
        .dma_free = mock_dma_free,
        .delay_ms = mock_delay_ms,
        .dma_cpu = mock_dma_cpu,
    };

    int rc = rdna3_core_init(&core, &hal);
    if (rc) FAIL("core_init failed");
    setup_mock_hdmi(&core);
    rc = rdna3_core_probe(&core);
    if (rc) FAIL("core_probe failed");

    /* Test 1: HDMI PHY Init - TMDS Mode */
    TEST("HDMI PHY init (TMDS)");
    rdna3_hdmi_phy_config_t phy_config = {
        .frl_rate = RDNA3_HDMI_FRL_NONE,
        .tmds_ratio = RDNA3_HDMI_TMDS_CLOCK_RATIO_1X,
        .lanes = 4,
        .scrambling_en = 1,
        .frl_training_pattern = 0,
        .pixel_clock_khz = 148500,  /* 1080p60 */
        .bpc = 8,
        .colorspace = RDNA3_HDMI_COLORSPACE_RGB,
        .colorimetry = RDNA3_HDMI_COLORIMETRY_ITU709,
        .ext_colorimetry = RDNA3_HDMI_EC_NONE,
    };
    rc = rdna3_hdmi_phy_init(&core, 0x30000/4, &phy_config);
    if (rc) FAIL("hdmi_phy_init failed");
    PASS();

    /* Test 2: HDMI PHY Init - FRL Mode (HDMI 2.1) */
    TEST("HDMI PHY init (FRL)");
    phy_config.frl_rate = RDNA3_HDMI_FRL_12G;
    phy_config.lanes = 4;
    phy_config.pixel_clock_khz = 0;  /* Not used in FRL */
    rc = rdna3_hdmi_phy_init(&core, 0x30000/4, &phy_config);
    if (rc) FAIL("hdmi_phy_init FRL failed");
    PASS();

    /* Test 3: HDMI TMDS Config */
    TEST("HDMI TMDS config");
    rc = rdna3_hdmi_phy_config_tmds(&core, 0x30000/4, 148500, 8, RDNA3_HDMI_TMDS_CLOCK_RATIO_1X);
    if (rc) FAIL("hdmi_phy_config_tmds failed");
    PASS();

    /* Test 4: HDMI FRL Config */
    TEST("HDMI FRL config");
    rc = rdna3_hdmi_phy_config_frl(&core, 0x30000/4, RDNA3_HDMI_FRL_10G, 4);
    if (rc) FAIL("hdmi_phy_config_frl failed");
    PASS();

    /* Test 5: HDMI PHY Enable/Disable */
    TEST("HDMI PHY enable/disable");
    rc = rdna3_hdmi_phy_enable(&core, 0x30000/4, 1);
    if (rc) FAIL("hdmi_phy_enable failed");
    rc = rdna3_hdmi_phy_enable(&core, 0x30000/4, 0);
    if (rc) FAIL("hdmi_phy_disable failed");
    PASS();

    /* Test 6: AVI InfoFrame Programming */
    TEST("HDMI AVI InfoFrame");
    rdna3_hdmi_avi_infoframe_t avi = {0};
    avi.colorspace = RDNA3_HDMI_COLORSPACE_RGB;
    avi.colorimetry = RDNA3_HDMI_COLORIMETRY_ITU709;
    avi.extended_colorimetry = RDNA3_HDMI_EC_NONE;
    avi.video_code = 0x63;  /* 1080p60 */
    avi.picture_aspect = 0x8;  /* 16:9 */
    avi.active_aspect = 0x8;
    avi.itc = 0;
    avi.quantization_range = 0;  /* Default */
    avi.nups = 0;
    avi.content_type = 0;  /* Graphics */
    avi.pixel_repeat = 0;
    rc = rdna3_hdmi_program_avi_infoframe(&core, 0x40000/4, &avi);
    if (rc) FAIL("hdmi_program_avi_infoframe failed");
    PASS();

    /* Test 5: Audio InfoFrame Programming */
    TEST("HDMI Audio InfoFrame");
    rdna3_hdmi_audio_infoframe_t audio = {0};
    audio.channel_count = 2;
    audio.coding_type = 1;  /* LPCM */
    audio.sample_size = 2;  /* 16-bit */
    audio.sample_rate = 3;  /* 48 kHz */
    audio.bit_depth = 16;
    audio.channel_allocation = 0;  /* FL, FR */
    audio.level_shift = 0;
    audio.downmix_inhibit = 0;
    rc = rdna3_hdmi_program_audio_infoframe(&core, 0x40000/4, &audio);
    if (rc) FAIL("hdmi_program_audio_infoframe failed");
    PASS();

    /* Test 6: Vendor InfoFrame (HDR) */
    TEST("HDMI Vendor InfoFrame (HDR)");
    rdna3_hdmi_hdr_metadata_t hdr = {0};
    hdr.eotf = RDNA3_HDMI_EOTF_HDR_PQ;
    hdr.display_primaries_x[0] = 175; hdr.display_primaries_y[0] = 85;   /* Red */
    hdr.display_primaries_x[1] = 85;  hdr.display_primaries_y[1] = 355;  /* Green */
    hdr.display_primaries_x[2] = 40;  hdr.display_primaries_y[2] = 200;  /* Blue */
    hdr.white_point_x = 500; hdr.white_point_y = 500;  /* D65 */
    hdr.max_display_luminance = 1000;  /* 1000 nits */
    hdr.min_display_luminance = 1;     /* 0.01 nits */
    hdr.max_content_light_level = 800;
    hdr.max_frame_avg_light_level = 400;

    rdna3_hdmi_vendor_infoframe_t vendor = {0};
    vendor.ieee_id = 0x000C03;  /* HDMI Forum */
    vendor.hdmi_video_format = 1;  /* HDR metadata */
    vendor.hdr = hdr;

    rc = rdna3_hdmi_program_vendor_infoframe(&core, 0x40000/4, &vendor);
    if (rc) FAIL("hdmi_program_vendor_infoframe failed");
    PASS();

    /* Test 7: DRM InfoFrame */
    TEST("HDMI DRM InfoFrame");
    rc = rdna3_hdmi_program_drm_infoframe(&core, 0x40000/4, &hdr);
    if (rc) FAIL("hdmi_program_drm_infoframe failed");
    PASS();

    /* Test 8: HDCP 2.2 Init */
    TEST("HDCP 2.2 init");
    rdna3_hdcp_state_t hdcp_state = {0};
    rc = rdna3_hdcp_init(&core, 0x50000/4, RDNA3_HDCP_VERSION_2_2, &hdcp_state);
    if (rc) FAIL("hdcp_init failed");
    if (hdcp_state.version != RDNA3_HDCP_VERSION_2_2) FAIL("HDCP version mismatch");
    PASS();

    /* Test 9: HDCP 2.2 Authenticate */
    TEST("HDCP 2.2 authenticate");
    rc = rdna3_hdcp_authenticate(&core, 0x50000/4, &hdcp_state);
    if (rc) FAIL("hdcp_authenticate failed");
    if (!hdcp_state.hdcp_encrypted) FAIL("HDCP not encrypted after auth");
    PASS();

    /* Test 10: HDCP 1.4 Authenticate */
    TEST("HDCP 1.4 authenticate");
    rdna3_hdcp_state_t hdcp14_state = {0};
    hdcp14_state.version = RDNA3_HDCP_VERSION_1_4;
    rc = rdna3_hdcp14_authenticate(&core, 0x50000/4, &hdcp14_state);
    if (rc) FAIL("hdcp14_authenticate failed");
    PASS();

    /* Test 11: HDCP Encryption Enable/Disable */
    TEST("HDCP encryption enable/disable");
    rc = rdna3_hdcp_set_encryption(&core, 0x50000/4, 1);
    if (rc) FAIL("hdcp_set_encryption(1) failed");
    rc = rdna3_hdcp_set_encryption(&core, 0x50000/4, 0);
    if (rc) FAIL("hdcp_set_encryption(0) failed");
    PASS();

    /* Test 12: HDCP Repeater Auth */
    TEST("HDCP repeater auth");
    uint8_t ksv_list[5 * 2] = {0x01,0x02,0x03,0x04,0x05, 0x06,0x07,0x08,0x09,0x0A};
    rc = rdna3_hdcp_repeater_auth(&core, 0x50000/4, &hdcp_state, ksv_list, 2);
    if (rc) FAIL("hdcp_repeater_auth failed");
    if (hdcp_state.device_count != 2) FAIL("device count mismatch");
    PASS();

    /* Test 13: USB-C DP Alt Mode Detect */
    TEST("USB-C DP Alt Mode detect");
    rdna3_usbc_dp_alt_mode_config_t usbc_config = {0};
    rc = rdna3_usbc_dp_alt_mode_detect(&core, 0x60000/4, &usbc_config);
    if (rc) FAIL("usbc_dp_alt_mode_detect failed");
    if (!usbc_config.enabled) FAIL("alt mode not enabled");
    if (usbc_config.num_lanes != 2) FAIL("unexpected lane count");
    PASS();

    /* Test 14: USB-C DP Alt Mode Configure */
    TEST("USB-C DP Alt Mode configure");
    rc = rdna3_usbc_dp_alt_mode_configure(&core, 0x60000/4, &usbc_config);
    if (rc) FAIL("usbc_dp_alt_mode_configure failed");
    PASS();

    /* Test 15: USB-C Cable Event */
    TEST("USB-C cable event");
    rdna3_usbc_cable_info_t cable = {0};
    rc = rdna3_usbc_cable_event(&core, 0x60000/4, 1, &cable);
    if (rc) FAIL("usbc_cable_event failed");
    rc = rdna3_usbc_cable_event(&core, 0x60000/4, 0, &cable);
    if (rc) FAIL("usbc_cable_event unplug failed");
    PASS();

    /* Test 16: USB-C Partner Query */
    TEST("USB-C partner query");
    rdna3_usbc_partner_caps_t partner = {0};
    rc = rdna3_usbc_query_partner(&core, 0x60000/4, &partner);
    if (rc) FAIL("usbc_query_partner failed");
    if (!partner.supports_dp_alt) FAIL("partner doesn't support DP alt");
    PASS();

    /* Test 17: USB-C PD Negotiate */
    TEST("USB-C PD negotiate");
    rc = rdna3_usbc_pd_negotiate(&core, 0x60000/4, 45);  /* 45W */
    if (rc) FAIL("usbc_pd_negotiate failed");
    PASS();

    /* Test 18: MST Init */
    TEST("MST init");
    rdna3_mst_state_t mst_state = {0};
    rc = rdna3_mst_init(&core, 0x70000/4, &mst_state);
    if (rc) FAIL("mst_init failed");
    PASS();

    /* Test 19: MST Add Stream */
    TEST("MST add stream");
    rdna3_mst_stream_t stream = {0};
    stream.pbn = 1000;  /* PBN for 1080p60 */
    stream.priority = 0;
    rc = rdna3_mst_add_stream(&core, 0x70000/4, &mst_state, &stream);
    if (rc) FAIL("mst_add_stream failed");
    if (mst_state.num_streams != 1) FAIL("stream not added");
    if (stream.vcpi == 0) FAIL("VCPI not allocated");
    PASS();

    /* Test 20: MST Add Second Stream */
    TEST("MST add second stream");
    rdna3_mst_stream_t stream2 = {0};
    stream2.pbn = 2000;  /* PBN for 4K60 */
    stream2.priority = 1;
    rc = rdna3_mst_add_stream(&core, 0x70000/4, &mst_state, &stream2);
    if (rc) FAIL("mst_add_stream 2 failed");
    if (mst_state.num_streams != 2) FAIL("second stream not added");
    PASS();

    /* Test 21: MST Update Stream */
    TEST("MST update stream");
    rc = rdna3_mst_update_stream(&core, 0x70000/4, &mst_state, 0, 1500);
    if (rc) FAIL("mst_update_stream failed");
    if (mst_state.streams[0].pbn != 1500) FAIL("PBN not updated");
    PASS();

    /* Test 22: MST Remove Stream */
    TEST("MST remove stream");
    rc = rdna3_mst_remove_stream(&core, 0x70000/4, &mst_state, 0);
    if (rc) FAIL("mst_remove_stream failed");
    if (mst_state.num_streams != 1) FAIL("stream not removed");
    if (mst_state.total_pbn != 2000) FAIL("total PBN incorrect");
    PASS();

    /* Test 23: MST VCPI Allocate */
    TEST("MST VCPI allocate");
    rc = rdna3_mst_allocate_vcpi(&core, 0x70000/4, &mst_state, 0, 5, 2000);
    if (rc) FAIL("mst_allocate_vcpi failed");
    PASS();

    /* Test 24: HDMI Cold Bring-up */
    TEST("HDMI cold bring-up");
    rdna3_dcn_timing_t timing = {0};
    timing.h_active = 1920;
    timing.v_active = 1080;
    timing.h_total = 2200;
    timing.v_total = 1125;
    timing.h_sync_start = 1920 + 88;
    timing.h_sync_end = 1920 + 88 + 44;
    timing.v_sync_start = 1080 + 4;
    timing.v_sync_end = 1080 + 4 + 5;
    timing.pixel_format = RDNA3_DCN_FMT_ARGB8888;
    timing.pitch_pixels = 1920;

    rdna3_hdmi_phy_config_t phy_cfg = {
        .frl_rate = RDNA3_HDMI_FRL_NONE,
        .tmds_ratio = RDNA3_HDMI_TMDS_CLOCK_RATIO_1X,
        .lanes = 4,
        .scrambling_en = 1,
        .pixel_clock_khz = 148500,
        .bpc = 8,
        .colorspace = RDNA3_HDMI_COLORSPACE_RGB,
        .colorimetry = RDNA3_HDMI_COLORIMETRY_ITU709,
    };

    rc = rdna3_hdmi_cold_bringup(&core, 0x40000/4, 0x30000/4, 0x50000/4,
                                 &timing, &phy_cfg);
    if (rc) FAIL("hdmi_cold_bringup failed");
    PASS();

    /* Test 25: USB-C DP Cold Bring-up */
    TEST("USB-C DP cold bring-up");
    rdna3_dcn_timing_t dp_timing = timing;
    rc = rdna3_usbc_dp_cold_bringup(&core, 0x60000/4, 0x40000/4, 0x70000/4,
                                    &dp_timing);
    if (rc) FAIL("usbc_dp_cold_bringup failed");
    PASS();

    /* Test 26: Display Hotplug Handle */
    TEST("Display hotplug handle");
    rc = rdna3_display_hotplug_handle(&core, 1, 0, 1);
    if (rc) FAIL("display_hotplug_handle failed");
    PASS();

    /* Test 27: Audio InfoFrame */
    TEST("Audio InfoFrame programming");
    rdna3_hdmi_audio_infoframe_t audio = {0};
    audio.channel_count = 2;
    audio.coding_type = 1;
    audio.sample_size = 2;
    audio.sample_rate = 3;
    audio.bit_depth = 16;
    audio.channel_allocation = 0;
    rc = rdna3_hdmi_program_audio_infoframe(&core, 0x40000/4, &audio);
    if (rc) FAIL("audio infoframe failed");
    PASS();

    /* Test 28: DRM InfoFrame */
    TEST("DRM InfoFrame programming");
    rc = rdna3_hdmi_program_drm_infoframe(&core, 0x40000/4, &hdr);
    if (rc) FAIL("drm infoframe failed");
    PASS();

    /* Test 29: HDCP Get Status */
    TEST("HDCP get status");
    rdna3_hdcp_state_t status = {0};
    rc = rdna3_hdcp_get_status(&core, 0x50000/4, &status);
    if (rc) FAIL("hdcp_get_status failed");
    PASS();

    /* Test 30: USB-C Cable Event (Plug/Unplug) */
    TEST("USB-C cable plug/unplug");
    rdna3_usbc_cable_info_t cable = {0};
    rc = rdna3_usbc_cable_event(&core, 0x60000/4, 1, &cable);
    if (rc) FAIL("cable plug failed");
    rc = rdna3_usbc_cable_event(&core, 0x60000/4, 0, &cable);
    if (rc) FAIL("cable unplug failed");
    PASS();

    printf("\n=== ALL HDMI/USB-C TESTS PASSED ===\n");
    return 0;
}