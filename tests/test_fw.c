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

static void put64(uint8_t* p, uint64_t v)
{
    for (unsigned i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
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
    assert(rdna3_fw_catalog_check(c, RDNA3_FW_SOS, 13, 0, 0) == RDNA3_OK);
    assert(rdna3_fw_catalog_check(c, RDNA3_FW_SOS, 13, 0, 10) == RDNA3_E_DATA);
    assert(rdna3_fw_catalog_check(c, RDNA3_FW_PFP, 11, 0, 3) == RDNA3_E_DATA);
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

/* ---------- SMU v2.1 ---------- */

static void build_smu(uint8_t* img, uint32_t len, uint32_t hdr, uint16_t minor,
                      uint32_t uoff, uint32_t usize)
{
    memset(img, 0, len);
    put32(img + 0, len);
    put32(img + 4, hdr);
    put16(img + 8, 2);
    put16(img + 10, minor);
    put16(img + 12, 13);
    put16(img + 14, 0);
    put32(img + 16, 0x005c5000);
    put32(img + 20, usize);
    put32(img + 24, uoff);
    put32(img + 28, 0);
    if (hdr >= 44) {
        put32(img + 32, 0x00020000);
        put32(img + 36, 2);
        put32(img + 40, 0x0003ff00);
    }
    fix_crc(img, len);
}

static void test_smu_validate(void)
{
    uint8_t img[128];
    rdna3_fw_info_t info;

    build_smu(img, sizeof(img), 44, 1, 44, 84);
    assert(rdna3_fw_validate(RDNA3_FW_SMU, img, sizeof(img), &info) == RDNA3_OK);
    assert(info.header_major == 2 && info.header_minor == 1);
    assert(info.header_size == 44 && info.ip_major == 13 && info.ucode_offset == 44);
    assert(info.sos_found == 0);   /* header_size 44 is not a PSP container */
    assert(info.jt_size == 0);     /* parse_ucode must not decode SMU +32/+36/+40 as JT */

    /* v2.0 header (36 bytes) is still accepted. */
    build_smu(img, sizeof(img), 36, 0, 36, 92);
    assert(rdna3_fw_validate(RDNA3_FW_SMU, img, sizeof(img), &info) == RDNA3_OK);

    /* 44-byte v2.1 header is required for minor 1. */
    build_smu(img, sizeof(img), 40, 1, 40, 88);
    assert(rdna3_fw_validate(RDNA3_FW_SMU, img, sizeof(img), &info) == RDNA3_E_DATA);

    /* Unknown newer SMU header. */
    build_smu(img, sizeof(img), 48, 2, 48, 80);
    assert(rdna3_fw_validate(RDNA3_FW_SMU, img, sizeof(img), &info) == RDNA3_E_UNSUPP);

    /* ucode starts inside the fixed header. */
    build_smu(img, sizeof(img), 44, 1, 40, 88);
    assert(rdna3_fw_validate(RDNA3_FW_SMU, img, sizeof(img), &info) == RDNA3_E_DATA);

    /* Empty payload. */
    build_smu(img, sizeof(img), 44, 1, 44, 0);
    assert(rdna3_fw_validate(RDNA3_FW_SMU, img, sizeof(img), &info) == RDNA3_E_DATA);

    /* header_size beyond the file. */
    build_smu(img, sizeof(img), 200, 1, 44, 84);
    assert(rdna3_fw_validate(RDNA3_FW_SMU, img, sizeof(img), &info) == RDNA3_E_DATA);

    /* Declared file size mismatch. */
    build_smu(img, sizeof(img), 44, 1, 44, 84);
    assert(rdna3_fw_validate(RDNA3_FW_SMU, img, sizeof(img) - 4, &info) == RDNA3_E_DATA);
}

/* ---------- SDMA v2.0 ---------- */

static void build_sdma(uint8_t* img, uint32_t len, uint32_t hdr, uint32_t uoff,
                       uint32_t usize, uint32_t th0, uint32_t th1_off, uint32_t th1)
{
    memset(img, 0, len);
    put32(img + 0, len);
    put32(img + 4, hdr);
    put16(img + 8, 2);
    put16(img + 10, 0);
    put16(img + 12, 6);
    put16(img + 14, 0);
    put32(img + 16, 0x0000001d);
    put32(img + 20, usize);
    put32(img + 24, uoff);
    put32(img + 28, 0);
    if (hdr >= 64) {
        put32(img + 32, 0x3c);       /* fw_version / reserved block */
        put32(img + 36, th0);
        put32(img + 40, 0);
        put32(img + 44, 0);
        put32(img + 48, th1_off);
        put32(img + 52, th1);
        put32(img + 56, 0);
        put32(img + 60, 0);
    }
    fix_crc(img, len);
}

static void test_sdma_validate(void)
{
    uint8_t img[256];
    rdna3_fw_info_t info;

    build_sdma(img, sizeof(img), 64, 64, 192, 64, 128, 64);
    assert(rdna3_fw_validate(RDNA3_FW_SDMA, img, sizeof(img), &info) == RDNA3_OK);
    assert(info.header_major == 2 && info.header_minor == 0);
    assert(info.header_size == 64 && info.ip_major == 6 && info.ucode_offset == 64);
    assert(info.sos_found == 0);   /* v2.0 with header 64 is not a PSP container */

    /* Missing thread 0 / thread 1 images. */
    build_sdma(img, sizeof(img), 64, 64, 192, 0, 128, 64);
    assert(rdna3_fw_validate(RDNA3_FW_SDMA, img, sizeof(img), &info) == RDNA3_E_DATA);
    build_sdma(img, sizeof(img), 64, 64, 192, 64, 128, 0);
    assert(rdna3_fw_validate(RDNA3_FW_SDMA, img, sizeof(img), &info) == RDNA3_E_DATA);

    /* Segment sizes must be dword aligned. */
    build_sdma(img, sizeof(img), 64, 64, 192, 62, 128, 64);
    assert(rdna3_fw_validate(RDNA3_FW_SDMA, img, sizeof(img), &info) == RDNA3_E_DATA);
    build_sdma(img, sizeof(img), 64, 64, 192, 64, 128, 63);
    assert(rdna3_fw_validate(RDNA3_FW_SDMA, img, sizeof(img), &info) == RDNA3_E_DATA);

    /* Thread 1 outside the file. */
    build_sdma(img, sizeof(img), 64, 64, 192, 64, 240, 64);
    assert(rdna3_fw_validate(RDNA3_FW_SDMA, img, sizeof(img), &info) == RDNA3_E_DATA);

    /* Combined threads exceed the declared ucode span. */
    build_sdma(img, sizeof(img), 64, 64, 100, 64, 128, 64);
    assert(rdna3_fw_validate(RDNA3_FW_SDMA, img, sizeof(img), &info) == RDNA3_E_DATA);

    /* Header too small / wrong version. */
    build_sdma(img, sizeof(img), 60, 64, 192, 64, 128, 64);
    assert(rdna3_fw_validate(RDNA3_FW_SDMA, img, sizeof(img), &info) == RDNA3_E_DATA);
    build_sdma(img, sizeof(img), 64, 64, 192, 64, 128, 64);
    put16(img + 10, 1);
    fix_crc(img, sizeof(img));
    assert(rdna3_fw_validate(RDNA3_FW_SDMA, img, sizeof(img), &info) == RDNA3_E_UNSUPP);

    /* Thread 0 starts before the fixed header. */
    build_sdma(img, sizeof(img), 64, 60, 196, 64, 124, 64);
    assert(rdna3_fw_validate(RDNA3_FW_SDMA, img, sizeof(img), &info) == RDNA3_E_DATA);
}

/* ---------- MES v1.0 ---------- */

static void build_mes(uint8_t* img, uint32_t len, uint32_t hdr, uint16_t major,
                      uint16_t minor, uint32_t uoff, uint32_t usize,
                      uint32_t doff, uint32_t dsize, uint64_t uc_start,
                      uint64_t data_start)
{
    memset(img, 0, len);
    put32(img + 0, len);
    put32(img + 4, hdr);
    put16(img + 8, major);
    put16(img + 10, minor);
    put16(img + 12, 11);
    put16(img + 14, 0);
    put32(img + 16, 0);
    put32(img + 20, len - (hdr < len ? hdr : len));
    put32(img + 24, hdr < len ? hdr : 0);
    put32(img + 28, 0);
    if (hdr >= 72) {
        put32(img + 32, 0x00021240);
        put32(img + 36, usize);
        put32(img + 40, uoff);
        put32(img + 44, 0);
        put32(img + 48, dsize);
        put32(img + 52, doff);
        put64(img + 56, uc_start);
        put64(img + 64, data_start);
    }
    fix_crc(img, len);
}

static void test_mes_parse(void)
{
    uint8_t img[512];
    rdna3_fw_mes_t mes;
    rdna3_fw_info_t info;

    build_mes(img, sizeof(img), 72, 1, 0, 72, 128, 200, 128,
              0xfffffffff0005000ull, 0xfffffffff0100000ull);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_OK);
    assert(mes.ucode_size == 128 && mes.ucode_offset == 72);
    assert(mes.data_size == 128 && mes.data_offset == 200);
    assert(mes.uc_start == 0xfffffffff0005000ull);
    assert(mes.data_start == 0xfffffffff0100000ull);
    assert(rdna3_fw_validate(RDNA3_FW_MES, img, sizeof(img), &info) == RDNA3_OK);
    assert(rdna3_fw_validate(RDNA3_FW_MES_KIQ, img, sizeof(img), &info) == RDNA3_OK);
    assert(info.ip_major == 11 && info.ip_minor == 0);
    assert(info.ucode_offset == 72 && info.ucode_size == 128);

    /* Bad version / header size. */
    build_mes(img, sizeof(img), 72, 2, 0, 72, 128, 200, 128, 0, 0);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_E_UNSUPP);
    build_mes(img, sizeof(img), 72, 1, 0, 72, 128, 200, 128, 0, 0);
    put16(img + 10, 1);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_E_UNSUPP);
    build_mes(img, sizeof(img), 64, 1, 0, 72, 128, 200, 128, 0, 0);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_E_DATA);

    /* Zero or unaligned code/data segments. */
    build_mes(img, sizeof(img), 72, 1, 0, 72, 128, 200, 128, 0, 0);
    put32(img + 36, 0);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_E_DATA);
    build_mes(img, sizeof(img), 72, 1, 0, 72, 128, 200, 128, 0, 0);
    put32(img + 48, 0);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_E_DATA);
    build_mes(img, sizeof(img), 72, 1, 0, 72, 128, 200, 128, 0, 0);
    put32(img + 48, 130);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_E_DATA);

    /* Data image exceeds the MES DRAM limit. */
    build_mes(img, sizeof(img), 72, 1, 0, 72, 128, 200, 128, 0, 0);
    put32(img + 48, 0x80004u);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_E_DATA);

    /* Offsets overlap the header or run past the file. */
    build_mes(img, sizeof(img), 72, 1, 0, 64, 128, 200, 128, 0, 0);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_E_DATA);
    build_mes(img, sizeof(img), 72, 1, 0, 72, 128, 400, 128, 0, 0);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_E_DATA);
    build_mes(img, sizeof(img), 72, 1, 0, 72, 128, 200, 128, 0, 0);
    put32(img + 36, 0x200);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_E_DATA);

    /* Start addresses must be dword aligned. */
    build_mes(img, sizeof(img), 72, 1, 0, 72, 128, 200, 128, 2, 0);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_E_DATA);
    build_mes(img, sizeof(img), 72, 1, 0, 72, 128, 200, 128, 0, 1);
    assert(rdna3_fw_parse_mes(img, sizeof(img), &mes) == RDNA3_E_DATA);

    /* Declared size mismatch. */
    build_mes(img, sizeof(img), 72, 1, 0, 72, 128, 200, 128, 0, 0);
    assert(rdna3_fw_parse_mes(img, sizeof(img) - 4, &mes) == RDNA3_E_DATA);
}

/* ---------- DMCUB / DMUB v1.x ---------- */

static void build_dmub(uint8_t* img, uint32_t len, uint32_t hdr, uint16_t major,
                       uint32_t uoff, uint32_t inst, uint32_t common_usize,
                       uint16_t ip_major, uint16_t ip_minor)
{
    memset(img, 0, len);
    put32(img + 0, len);
    put32(img + 4, hdr);
    put16(img + 8, major);
    put16(img + 10, 0);
    put16(img + 12, ip_major);
    put16(img + 14, ip_minor);
    put32(img + 16, 0x07003600);
    put32(img + 20, common_usize);
    put32(img + 24, uoff);
    put32(img + 28, 0);
    if (hdr >= 40) put32(img + 32, inst);
    fix_crc(img, len);
}

static void test_dmub_parse(void)
{
    uint8_t img[1024];
    rdna3_fw_dmub_t dmub;

    build_dmub(img, sizeof(img), 40, 1, 40, 0x300, 0x300, 3, 2);
    assert(rdna3_fw_parse_dmub(img, sizeof(img), &dmub) == RDNA3_OK);
    assert(dmub.ip_major == 3 && dmub.ip_minor == 2);
    assert(dmub.ucode_version == 0x07003600);
    assert(dmub.ucode_offset == 40 && dmub.inst_const_bytes == 0x300);
    assert(dmub.crc_ok);

    /* DMUB 3.0 header carrying the 3.2.1 filename quirk parses the same way. */
    build_dmub(img, sizeof(img), 40, 1, 0x100, 0x300, 0, 3, 0);
    assert(rdna3_fw_parse_dmub(img, sizeof(img), &dmub) == RDNA3_OK);
    assert(dmub.ip_major == 3 && dmub.ip_minor == 0);

    /* Wrong major / bad header size. */
    build_dmub(img, sizeof(img), 40, 2, 40, 0x300, 0x300, 3, 2);
    assert(rdna3_fw_parse_dmub(img, sizeof(img), &dmub) == RDNA3_E_DATA);
    build_dmub(img, sizeof(img), 32, 1, 40, 0x300, 0x300, 3, 2);
    assert(rdna3_fw_parse_dmub(img, sizeof(img), &dmub) == RDNA3_E_DATA);

    /* inst_const must include the 0x200 PSP header/footer overhead. */
    build_dmub(img, sizeof(img), 40, 1, 40, 0x200, 0x200, 3, 2);
    assert(rdna3_fw_parse_dmub(img, sizeof(img), &dmub) == RDNA3_E_DATA);
    build_dmub(img, sizeof(img), 40, 1, 40, 0, 0, 3, 2);
    assert(rdna3_fw_parse_dmub(img, sizeof(img), &dmub) == RDNA3_E_DATA);

    /* Payload placement and common ucode_size agreement. */
    build_dmub(img, sizeof(img), 40, 1, 32, 0x300, 0x300, 3, 2);
    assert(rdna3_fw_parse_dmub(img, sizeof(img), &dmub) == RDNA3_E_DATA);
    build_dmub(img, sizeof(img), 40, 1, 900, 0x300, 0x300, 3, 2);
    assert(rdna3_fw_parse_dmub(img, sizeof(img), &dmub) == RDNA3_E_DATA);
    build_dmub(img, sizeof(img), 40, 1, 40, 0x300, 0x304, 3, 2);
    assert(rdna3_fw_parse_dmub(img, sizeof(img), &dmub) == RDNA3_E_DATA);

    /* Declared file size mismatch. */
    build_dmub(img, sizeof(img), 40, 1, 40, 0x300, 0x300, 3, 2);
    assert(rdna3_fw_parse_dmub(img, sizeof(img) - 4, &dmub) == RDNA3_E_DATA);

    /* CRC status is reported, not required. */
    img[100] ^= 0xFF;
    assert(rdna3_fw_parse_dmub(img, sizeof(img), &dmub) == RDNA3_OK);
    assert(!dmub.crc_ok);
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
    test_smu_validate();
    test_sdma_validate();
    test_mes_parse();
    test_dmub_parse();

    printf("fw: OK\n");
    return 0;
}
