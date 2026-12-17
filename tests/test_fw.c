#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "rdna3_fw.h"

/* ---------- synthetic firmware images ---------- */

static void put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void put16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static void fix_crc(uint8_t* img, uint32_t len)
{
    put32(img + 28, rdna3_fw_crc32(0, img + 32, len - 32));
}

/* v1.0 PSP header: SOS descriptor at 32, payload at ucode_offset. */
static uint32_t build_v1(uint8_t* img, uint32_t len, uint32_t ucode_offset,
                         uint32_t sos_off, uint32_t sos_size, uint16_t minor)
{
    memset(img, 0, len);
    put32(img + 0, len);
    put32(img + 4, 32);
    put16(img + 8, 1);
    put16(img + 10, minor);
    put16(img + 12, 13);
    put16(img + 14, 0);
    put32(img + 16, 0x1234);
    put32(img + 20, len - ucode_offset);
    put32(img + 24, ucode_offset);
    put32(img + 28, 0);

    put32(img + 32, 0xABCD);        /* sos.fw_version */
    put32(img + 36, sos_off);
    put32(img + 40, sos_size);

    for (uint32_t i = 0; i < sos_size; i++)
        img[ucode_offset + sos_off + i] = (uint8_t)(0x40 + i);

    fix_crc(img, len);
    return len;
}

/* v2.0 PSP header: count at 32, descriptors at 36. */
static uint32_t build_v2(uint8_t* img, uint32_t len, uint32_t ucode_offset,
                         uint32_t sys_size, uint32_t sos_off, uint32_t sos_size,
                         int include_sos)
{
    memset(img, 0, len);
    put32(img + 0, len);
    put32(img + 4, 36);
    put16(img + 8, 2);
    put16(img + 10, 0);
    put16(img + 12, 13);
    put16(img + 14, 0);
    put32(img + 16, 0x310036);
    put32(img + 20, len - ucode_offset);
    put32(img + 24, ucode_offset);
    put32(img + 28, 0);

    put32(img + 32, include_sos ? 2u : 1u);

    /* desc[0]: system driver */
    put32(img + 36, 2);
    put32(img + 40, 0x100);
    put32(img + 44, 0);
    put32(img + 48, sys_size);

    if (include_sos) {
        /* desc[1]: SOS */
        put32(img + 52, 1);
        put32(img + 56, 0x310036);
        put32(img + 60, sos_off);
        put32(img + 64, sos_size);
        for (uint32_t i = 0; i < sos_size; i++)
            img[ucode_offset + sos_off + i] = (uint8_t)(0x80 + i);
    }

    fix_crc(img, len);
    return len;
}

/* ---------- tests ---------- */

static void test_crc_vector(void)
{
    static const uint8_t s[] = "123456789";
    assert(rdna3_fw_crc32(0, s, 9) == 0xCBF43926u);
    /* streaming must match one-shot */
    uint32_t a = rdna3_fw_crc32(0, s, 4);
    a = rdna3_fw_crc32(a, s + 4, 5);
    assert(a == 0xCBF43926u);
}

static void test_v1_parse(void)
{
    uint8_t img[256];
    build_v1(img, sizeof(img), 64, 8, 16, 0);

    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse_sos(img, sizeof(img), &fw) == RDNA3_OK);
    assert(fw.header_major == 1 && fw.header_minor == 0);
    assert(fw.ip_major == 13 && fw.ip_minor == 0);
    assert(fw.sos_found && fw.sos_size == 16 && fw.sos_version == 0xABCD);
    assert(fw.sos_offset == 72);
    assert(fw.crc_ok && fw.crc32 == fw.crc32_computed);
    assert(fw.ucode_offset == 64 && fw.ucode_size == 192);
    assert(img[fw.sos_offset] == 0x40);
}

static void test_v1_3_parse(void)
{
    uint8_t img[256];
    build_v1(img, sizeof(img), 128, 0, 32, 3);

    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse_sos(img, sizeof(img), &fw) == RDNA3_OK);
    assert(fw.header_minor == 3);
    assert(fw.sos_offset == 128 && fw.sos_size == 32);
}

static void test_v2_parse(void)
{
    uint8_t img[512];
    build_v2(img, sizeof(img), 256, 64, 96, 48, 1);

    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse_sos(img, sizeof(img), &fw) == RDNA3_OK);
    assert(fw.header_major == 2 && fw.header_minor == 0);
    assert(fw.sos_found && fw.sos_size == 48);
    assert(fw.sos_offset == 256 + 96);
    assert(fw.sos_version == 0x310036);
    assert(fw.crc_ok);
    assert(img[fw.sos_offset] == 0x80);
}

static void test_size_mismatch(void)
{
    uint8_t img[256];
    build_v1(img, sizeof(img), 64, 0, 16, 0);

    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse_sos(img, 200, &fw) == RDNA3_E_DATA);
}

static void test_bad_ucode_offset(void)
{
    uint8_t img[256];
    build_v1(img, sizeof(img), 64, 0, 16, 0);
    put32(img + 24, 300);           /* beyond the file */

    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse_sos(img, sizeof(img), &fw) == RDNA3_E_DATA);
}

static void test_sos_out_of_bounds(void)
{
    uint8_t img[256];
    build_v1(img, sizeof(img), 64, 0, 16, 0);
    put32(img + 40, 400);           /* sos.size_bytes too large */

    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse_sos(img, sizeof(img), &fw) == RDNA3_E_DATA);
}

static void test_crc_mismatch(void)
{
    uint8_t img[256];
    build_v1(img, sizeof(img), 64, 0, 16, 0);
    img[100] ^= 0xFF;               /* corrupt the payload */

    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse(img, sizeof(img), &fw) == RDNA3_OK);
    assert(!fw.crc_ok);
    assert(rdna3_fw_parse_sos(img, sizeof(img), &fw) == RDNA3_E_DATA);
}

static void test_no_sos_descriptor(void)
{
    uint8_t img[512];
    build_v2(img, sizeof(img), 256, 64, 0, 0, 0);

    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse(img, sizeof(img), &fw) == RDNA3_OK);
    assert(!fw.sos_found);
    assert(rdna3_fw_parse_sos(img, sizeof(img), &fw) == RDNA3_E_DATA);
}

/* Non-PSP v1 image (e.g. vcn_4_0_0.bin): the legacy descriptor is absent, so
 * the generic parser must succeed and simply report no SOS. */
static void test_v1_without_sos(void)
{
    uint8_t img[256];
    build_v1(img, sizeof(img), 64, 0, 16, 0);
    put32(img + 40, 0);             /* sos.size_bytes = 0 */
    fix_crc(img, sizeof(img));

    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse(img, sizeof(img), &fw) == RDNA3_OK);
    assert(!fw.sos_found);
    assert(rdna3_fw_parse_sos(img, sizeof(img), &fw) == RDNA3_E_DATA);
}

/* v2.2/v2.3 (RLC) uses another descriptor layout; parse generically, no SOS. */
static void test_generic_v2_3(void)
{
    uint8_t img[512];
    build_v2(img, sizeof(img), 256, 64, 0, 0, 0);
    put16(img + 10, 3);             /* header_minor = 3 */
    fix_crc(img, sizeof(img));

    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse(img, sizeof(img), &fw) == RDNA3_OK);
    assert(fw.header_major == 2 && fw.header_minor == 3);
    assert(!fw.sos_found);
    assert(rdna3_fw_parse_sos(img, sizeof(img), &fw) == RDNA3_E_DATA);
}

static void test_unknown_header(void)
{
    uint8_t img[256];
    build_v1(img, sizeof(img), 64, 0, 16, 0);
    put16(img + 8, 7);

    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse_sos(img, sizeof(img), &fw) == RDNA3_E_UNSUPP);
}

static void test_short_and_null(void)
{
    uint8_t img[16] = { 0 };
    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse_sos(img, sizeof(img), &fw) == RDNA3_E_DATA);
    assert(rdna3_fw_parse_sos(NULL, 256, &fw) == RDNA3_E_INVAL);
}

static void test_catalog(void)
{
    const rdna3_fw_catalog_t* c = rdna3_fw_catalog_for(0x1002, 0x744C);
    assert(c && strcmp(c->family, "navi31") == 0);
    assert(rdna3_fw_catalog_for(0x1002, 0x9999) == NULL);
    assert(rdna3_fw_catalog_for(0x1234, 0x744C) == NULL);

    char name[RDNA3_FW_NAME_MAX];
    assert(rdna3_fw_file_name(c, RDNA3_FW_SOS, name, sizeof(name)) == RDNA3_OK);
    assert(strcmp(name, "psp_13_0_0_sos.bin") == 0);
    assert(rdna3_fw_file_name(c, RDNA3_FW_RLC, name, sizeof(name)) == RDNA3_OK);
    assert(strcmp(name, "gc_11_0_0_rlc.bin") == 0);
    assert(rdna3_fw_file_name(c, RDNA3_FW_SDMA, name, sizeof(name)) == RDNA3_OK);
    assert(strcmp(name, "sdma_6_0_0.bin") == 0);

    const rdna3_fw_catalog_t* n32 = rdna3_fw_catalog_for(0x1002, 0x747E);
    assert(n32 && strcmp(n32->family, "navi32") == 0);
    assert(rdna3_fw_file_name(n32, RDNA3_FW_VCN, name, sizeof(name)) == RDNA3_OK);
    assert(strcmp(name, "vcn_4_0_0.bin") == 0);
    assert(rdna3_fw_file_name(n32, RDNA3_FW_RLC, name, sizeof(name)) == RDNA3_OK);
    assert(strcmp(name, "gc_11_0_3_rlc.bin") == 0);
    assert(rdna3_fw_file_name(n32, RDNA3_FW_SOS, name, sizeof(name)) == RDNA3_OK);
    assert(strcmp(name, "psp_13_0_10_sos.bin") == 0);
    assert(rdna3_fw_file_name(n32, RDNA3_FW_SMU, name, sizeof(name)) == RDNA3_OK);
    assert(strcmp(name, "smu_13_0_10.bin") == 0);
    assert(rdna3_fw_file_name(n32, RDNA3_FW_SDMA, name, sizeof(name)) == RDNA3_OK);
    assert(strcmp(name, "sdma_6_0_3.bin") == 0);

    for (unsigned i = 0; i < 2; i++) {
        const rdna3_fw_catalog_t* n33 = rdna3_fw_catalog_for(0x1002, i ? 0x7483 : 0x7480);
        assert(n33 && strcmp(n33->family, "navi33") == 0);
        assert(rdna3_fw_file_name(n33, RDNA3_FW_RLC, name, sizeof(name)) == RDNA3_OK);
        assert(strcmp(name, "gc_11_0_2_rlc.bin") == 0);
        assert(rdna3_fw_file_name(n33, RDNA3_FW_SOS, name, sizeof(name)) == RDNA3_OK);
        assert(strcmp(name, "psp_13_0_7_sos.bin") == 0);
        assert(rdna3_fw_file_name(n33, RDNA3_FW_SMU, name, sizeof(name)) == RDNA3_OK);
        assert(strcmp(name, "smu_13_0_7.bin") == 0);
        assert(rdna3_fw_file_name(n33, RDNA3_FW_SDMA, name, sizeof(name)) == RDNA3_OK);
        assert(strcmp(name, "sdma_6_0_2.bin") == 0);
        assert(rdna3_fw_file_name(n33, RDNA3_FW_VCN, name, sizeof(name)) == RDNA3_OK);
        assert(strcmp(name, "vcn_4_0_4.bin") == 0);
    }

    assert(rdna3_fw_required_mask() == (1u << RDNA3_FW_KIND_COUNT) - 1u);
    assert(strcmp(rdna3_fw_kind_name(RDNA3_FW_MEC), "mec") == 0);
    assert(strcmp(rdna3_fw_kind_name(RDNA3_FW_KIND_COUNT), "?") == 0);

    assert(rdna3_fw_file_name(c, RDNA3_FW_SOS, name, 4) == RDNA3_E_NOSPC);
    assert(rdna3_fw_file_name(c, RDNA3_FW_KIND_COUNT, name, sizeof(name)) == RDNA3_E_NOENT);
}

int main(void)
{
    test_crc_vector();
    test_v1_parse();
    test_v1_3_parse();
    test_v2_parse();
    test_size_mismatch();
    test_bad_ucode_offset();
    test_sos_out_of_bounds();
    test_crc_mismatch();
    test_no_sos_descriptor();
    test_v1_without_sos();
    test_generic_v2_3();
    test_unknown_header();
    test_short_and_null();
    test_catalog();

    printf("fw: OK\n");
    return 0;
}
