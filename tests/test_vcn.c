#include "mock_gmc.h"
#include "rdna3_vcn.h"
#define TEST(name) do { printf("TEST %s: ", name); fflush(stdout); } while (0)
#define PASS() do { printf("PASS\n"); } while (0)
#define FAIL(msg) do { printf("FAIL: %s\n", msg); return -1; } while (0)

static uint32_t fail_reg = UINT32_MAX;
static int read_vcn(void* c, uint8_t b, uint32_t o, uint32_t* v) {
    return o / 4 == fail_reg ? -1 : mr(c,b,o,v);
}
static int write_vcn(void* c, uint8_t b, uint32_t o, uint32_t v) {
    return o / 4 == fail_reg ? -1 : mw(c,b,o,v);
}

static void delay(void* ctx, uint32_t ms) { (void)ctx; (void)ms; }
int main(void) {
    int rc;
    setup(0, 0);
    add_ip(RDNA3_HWID_VCN, 4, 0, 0x3000, 0);
    core.hal.delay_ms = delay;
    core.hal.mmio_read32 = read_vcn;
    core.hal.mmio_write32 = write_vcn;
    TEST("VCN probe");
    rdna3_vcn_t vcn = {0};
    rc = rdna3_vcn_probe(&core, &vcn);
    if (rc) FAIL("vcn_probe failed");
    if (vcn.vcn_version != RDNA3_VCN_VERSION_4_0_0 &&
        vcn.vcn_version != RDNA3_VCN_VERSION_4_0_4) FAIL("wrong VCN version");
    PASS();

    TEST("VCN register errors");
    if (rdna3_vcn_set_clock_gating(&core, &vcn, 1)) FAIL("enable failed");
    uint32_t gate = vcn.vcn_base + RDNA3_VCN_REG_VCPU_CLOCK_GATING;
    uint32_t before = regs[gate];
    fail_reg = vcn.vcn_base + RDNA3_VCN_REG_VCPU_ENGINE_CLOCK_GATING;
    if (rdna3_vcn_set_clock_gating(&core, &vcn, 0) != RDNA3_E_IO ||
        !vcn.clock_gating_enabled || regs[gate] != before) FAIL("clock gating rollback failed");
    fail_reg = UINT32_MAX;
    uint32_t snapshot = UINT32_MAX;
    fail_reg = vcn.vcn_base + RDNA3_VCN_REG_STATUS_ENC_0;
    if (rdna3_vcn_get_status(&core, &vcn, &snapshot) != RDNA3_E_IO ||
        snapshot != UINT32_MAX) FAIL("partial snapshot published");
    fail_reg = UINT32_MAX;
    if (rdna3_vcn_set_clock_gating(&core, &vcn, 0)) FAIL("disable failed");
    PASS();

    TEST("VCN DMA fence and circular queue");
    {
        rdna3_vcn_t q = vcn;
        uint32_t slot;
        uint64_t addr;
        if (rdna3_dma_alloc(&core, 4096, &slot, &addr)) FAIL("DMA allocation");
        uint32_t* words = dc(NULL, core.dma[slot].opaque);
        words[32] = 7;
        if (rdna3_vcn_wait_fence(&core, &q, addr + 128, 7, 0) ||
            rdna3_vcn_wait_fence(&core, &q, addr + 128, 8, 2) != RDNA3_E_TIMEDOUT ||
            rdna3_vcn_wait_fence(&core, &q, addr + 129, 7, 0) != RDNA3_E_INVAL ||
            rdna3_vcn_wait_fence(&core, &q, addr + 4096, 7, 0) != RDNA3_E_NOENT ||
            core.dma[slot].pins) FAIL("DMA fence");
        q.rings_created = q.jpeg_fw_loaded = q.sessions[0].used = 1;
        const rdna3_vcn_ring_id_t rings[] = {
            RDNA3_VCN_RING_DEC_0, RDNA3_VCN_RING_ENC_0, RDNA3_VCN_RING_JPEG
        };
        const rdna3_vcn_session_type_t types[] = {
            RDNA3_VCN_SESSION_DECODE_H264, RDNA3_VCN_SESSION_ENCODE_H265, RDNA3_VCN_SESSION_JPEG_DEC
        };
        int (*submit[])(rdna3_core_t*, rdna3_vcn_t*, const rdna3_vcn_job_t*) = {
            rdna3_vcn_dec_submit, rdna3_vcn_enc_submit, rdna3_vcn_jpeg_submit
        };
        for (unsigned i = 0; i < 3; ++i) {
            q.sessions[0].type = types[i];
            q.ring_slots[rings[i]] = slot;
            q.ring_sizes[rings[i]] = 48;
            q.ring_iovas[rings[i]] = addr;
            words[0] = words[1] = 0;
            rdna3_vcn_job_t job = { .session_handle = 1, .session_type = types[i],
                .cmd_buf_mc = addr + 256, .cmd_buf_size = 32, .fence_mc = addr + 128, .fence_value = 8 };
            if (i == 0) {
                fail_reg = q.vcn_base + RDNA3_VCN_REG_CMD_DEC_0;
                if (submit[i](&core, &q, &job) != RDNA3_E_IO || words[0]) FAIL("doorbell rollback");
                fail_reg = UINT32_MAX;
            }
            if (submit[i](&core, &q, &job) || words[0] != 9 || words[1] || words[9] != 8)
                FAIL("first packet");
            job.fence_value++;
            if (submit[i](&core, &q, &job) != RDNA3_E_BUSY || words[9] != 8) FAIL("full queue");
            words[1] = 9;
            if (submit[i](&core, &q, &job) || words[0] != 8 || words[8] != 9) FAIL("wrap");
        }
        if (rdna3_dma_free(&core, slot)) FAIL("DMA release");
    }
    PASS();

    /* Test 2: GMC Init (required for VCN) */
    TEST("GMC init for VCN");
    if (rdna3_gmc_init(&core, &gmc, NULL)) FAIL("GMC init failed");
    PASS();

    /* Test 3: VCN Init */
    TEST("VCN init");
    rdna3_vcn_config_t vcn_cfg = {
        .dec_ring_size = 64 << 10,
        .enc_ring_size = 64 << 10,
        .jpeg_ring_size = 16 << 10,
        .enable_clock_gating = 1,
    };
    rc = rdna3_vcn_init(&core, &vcn, &gmc, &vcn_cfg);
    if (rc) FAIL("vcn_init failed");
    if (!vcn.rings_created) FAIL("rings not created");
    PASS();

    /* Test 3b: VCN Start */
    TEST("VCN start");
    rc = rdna3_vcn_start(&core, &vcn);
    if (rc) FAIL("vcn_start failed");
    if (!vcn.clock_gating_enabled) FAIL("clock gating not enabled");
    PASS();

    /* Test 4: VCN Firmware Load (Decode) */
    TEST("VCN malformed firmware rejection");
    uint32_t fw_slot;
    uint64_t fw_iova;
    rc = rdna3_dma_alloc(&core, 128 << 10, &fw_slot, &fw_iova);
    if (rc) FAIL("dma_alloc for VCN fw failed");
    void* fw_opaque;
    rc = rdna3_dma_get(&core, fw_slot, &fw_opaque);
    if (rc) FAIL("dma_get for VCN fw failed");
    uint8_t* fw = dc(NULL, fw_opaque);
    memset(fw, 0, 128 << 10);
    /* Minimal VCN firmware header (v1) */
    fw[0] = 0x00; fw[1] = 0x00; fw[2] = 0x20; fw[3] = 0x00;  /* file size 2MB */
    fw[4] = 0x00; fw[5] = 0x00; fw[6] = 0x20; fw[7] = 0x00;  /* header size */
    fw[8] = 0x01; fw[9] = 0x00;  /* header major=1 */
    fw[10] = 0x00; fw[11] = 0x00;
    fw[12] = 0x0C; fw[13] = 0x00;  /* IP major=12 (VCN) */
    fw[14] = 0x04; fw[15] = 0x00;  /* IP minor=4 */
    fw[20] = 0x00; fw[21] = 0x00; fw[22] = 0x20; fw[23] = 0x00;  /* ucode size 2MB */
    fw[24] = 0x44; fw[25] = 0x00; fw[26] = 0x00; fw[27] = 0x00;  /* ucode offset */
    fw[28] = 0x00; fw[29] = 0x00; fw[30] = 0x00; fw[31] = 0x00;  /* crc32=0 */

    rc = rdna3_vcn_load_firmware(&core, &vcn, RDNA3_VCN_FW_DECODE, fw_slot, 128 << 10);
    if (rc != RDNA3_E_DATA || vcn.dec_fw_loaded) FAIL("invalid firmware accepted");
    /* Model firmware already loaded by PSP for the session tests. */
    vcn.dec_fw_loaded = vcn.enc_fw_loaded = 1;
    PASS();

    /* Test 5: Decode Session Create */
    TEST("VCN decode session create (H264)");
    rdna3_vcn_dec_session_info_t dec_info = {
        .codec = RDNA3_VCN_CODEC_H264,
        .width = 1920,
        .height = 1080,
        .dpb_size = 4 << 20,
        .max_ref_frames = 4,
        .enable_crop = 0,
        .bitstream_buf_mc = 0x20000000,
        .dpb_buf_mc = 0x30000000,
        .ctx_buf_mc = 0x40000000,
        .it_buf_mc = 0x50000000,
        .feedback_buf_mc = 0x60000000,
    };
    rdna3_vcn_session_handle_t dec_handle = 0;
    rc = rdna3_vcn_dec_session_create(&core, &vcn, &dec_info, &dec_handle);
    if (rc) FAIL("dec_session_create failed");
    if (dec_handle == 0) FAIL("invalid session handle");
    PASS();

    /* Test 6: Decode Session Create (H265) */
    TEST("VCN decode session create (H265)");
    dec_info.codec = RDNA3_VCN_CODEC_H265;
    rdna3_vcn_session_handle_t dec_handle2 = 0;
    rc = rdna3_vcn_dec_session_create(&core, &vcn, &dec_info, &dec_handle2);
    if (rc) FAIL("dec_session_create H265 failed");
    PASS();

    /* Test 7: Encode Session Create (H264) */
    TEST("VCN encode session create (H264)");
    rdna3_vcn_enc_session_info_t enc_info = {
        .codec = RDNA3_VCN_ENC_CODEC_H264,
        .width = 1920,
        .height = 1080,
        .framerate_num = 30,
        .framerate_den = 1,
        .bitrate = 5000000,
        .max_bitrate = 6000000,
        .vbv_buffer_size = 1000000,
        .gop_size = 30,
        .profile = 100,  /* High */
        .level = 41,
        .tier = 0,
        .enable_bframe = 1,
        .enable_prefetch = 1,
        .bitstream_buf_mc = 0x70000000,
        .ctx_buf_mc = 0x80000000,
        .enc_buf_mc = 0x90000000,
        .feedback_buf_mc = 0xA0000000,
    };
    rdna3_vcn_session_handle_t enc_handle = 0;
    rc = rdna3_vcn_enc_session_create(&core, &vcn, &enc_info, &enc_handle);
    if (rc) FAIL("enc_session_create failed");
    if (enc_handle == 0) FAIL("invalid enc session handle");
    PASS();

    /* Test 8: Encode Session Create (H265) */
    TEST("VCN encode session create (H265)");
    enc_info.codec = RDNA3_VCN_ENC_CODEC_H265;
    rdna3_vcn_session_handle_t enc_handle2 = 0;
    rc = rdna3_vcn_enc_session_create(&core, &vcn, &enc_info, &enc_handle2);
    if (rc) FAIL("enc_session_create H265 failed");
    PASS();

    /* Test 9: Decode Submit */
    TEST("VCN decode submit");
    rdna3_vcn_job_t dec_job = {
        .session_handle = dec_handle,
        .session_type = RDNA3_VCN_SESSION_DECODE_H264,
        .cmd_buf_mc = 0xB0000000,
        .cmd_buf_size = 4096,
        .fence_mc = 0xC0000000,
        .fence_value = 1,
    };
    rc = rdna3_vcn_dec_submit(&core, &vcn, &dec_job);
    if (rc) FAIL("dec_submit failed");
    PASS();

    /* Test 10: Encode Submit */
    TEST("VCN encode submit");
    rdna3_vcn_job_t enc_job = {
        .session_handle = enc_handle,
        .session_type = RDNA3_VCN_SESSION_ENCODE_H264,
        .cmd_buf_mc = 0xD0000000,
        .cmd_buf_size = 4096,
        .fence_mc = 0xE0000000,
        .fence_value = 2,
    };
    rc = rdna3_vcn_enc_submit(&core, &vcn, &enc_job);
    if (rc) FAIL("enc_submit failed");
    PASS();

    /* Test 11: Session Destroy */
    TEST("VCN session destroy");
    rc = rdna3_vcn_dec_session_destroy(&core, &vcn, dec_handle);
    if (rc) FAIL("dec_session_destroy failed");
    rc = rdna3_vcn_dec_session_destroy(&core, &vcn, dec_handle2);
    if (rc) FAIL("dec_session_destroy 2 failed");
    rc = rdna3_vcn_enc_session_destroy(&core, &vcn, enc_handle);
    if (rc) FAIL("enc_session_destroy failed");
    rc = rdna3_vcn_enc_session_destroy(&core, &vcn, enc_handle2);
    if (rc) FAIL("enc_session_destroy 2 failed");
    PASS();

    /* Test 12: Clock Gating Control */
    TEST("VCN clock gating");
    rc = rdna3_vcn_set_clock_gating(&core, &vcn, 0);
    if (rc) FAIL("disable clock gating failed");
    if (vcn.clock_gating_enabled) FAIL("clock gating not disabled");
    rc = rdna3_vcn_set_clock_gating(&core, &vcn, 1);
    if (rc) FAIL("enable clock gating failed");
    if (!vcn.clock_gating_enabled) FAIL("clock gating not enabled");
    PASS();

    /* Test 13: VCN Status */
    TEST("VCN status");
    uint32_t status = 0;
    rc = rdna3_vcn_get_status(&core, &vcn, &status);
    if (rc) FAIL("get_status failed");
    PASS();

    /* Test 14: VCN Stop */
    TEST("VCN stop");
    rc = rdna3_vcn_stop(&core, &vcn);
    if (rc) FAIL("vcn_stop failed");
    if (vcn.clock_gating_enabled) FAIL("clock gating not disabled on stop");
    PASS();

    /* Test 15: VCN Fini */
    TEST("VCN fini");
    rc = rdna3_vcn_fini(&core, &vcn);
    if (rc) FAIL("vcn_fini failed");
    if (vcn.rings_created) FAIL("rings not cleaned up");
    PASS();

    /* Test 16: VCN Probe Failure Cases */
    TEST("VCN probe invalid IP");
    rdna3_vcn_t vcn2 = {0};
    rdna3_core_t core2 = core;
    /* Simulate missing VCN IP by clearing discovery */
    core2.ip_valid = 0;
    rc = rdna3_vcn_probe(&core2, &vcn2);
    if (rc != RDNA3_E_NOENT) FAIL("expected E_NOENT for missing VCN IP");
    PASS();

    assert(!rdna3_gmc_fini(&core, &gmc));
    rdna3_core_shutdown(&core);
    assert(!live);
    printf("\n=== ALL VCN TESTS PASSED ===\n");
    return 0;
}
