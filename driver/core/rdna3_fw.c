#include "rdna3_fw.h"
#if __has_include(<stdio.h>)
#include <stdio.h>
#else
#include <libkern/libkern.h>
#endif
#include <string.h>

#define COMMON_HEADER_SIZE 32u
#define PSP_FW_TYPE_SOS    1u

static uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t* p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

uint32_t rdna3_fw_crc32(uint32_t crc, const uint8_t* data, uint32_t len)
{
    if (!data && len) return 0;

    crc = ~crc;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (unsigned k = 0; k < 8; k++)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
    }
    return ~crc;
}

static int parse_sos_v1(const uint8_t* data, uint32_t len, rdna3_fw_info_t* out)
{
    /* struct psp_firmware_header_v1_0: common header followed by the SOS
     * descriptor. v1.1/v1.2/v1.3 keep the same first descriptor. */
    if (len < COMMON_HEADER_SIZE + 12u) return RDNA3_OK;   /* no descriptor: fine */
    if (out->ucode_offset < COMMON_HEADER_SIZE + 12u) return RDNA3_OK;

    /* A v1 image that is not a PSP container has arbitrary bytes after the
     * common header. Only treat the descriptor as an SOS when it is sane;
     * otherwise the image simply has no SOS (rdna3_fw_parse_sos() rejects it). */
    uint32_t desc = COMMON_HEADER_SIZE;
    uint32_t off = le32(data + desc + 4);
    uint32_t size = le32(data + desc + 8);
    if (!size) return RDNA3_OK;

    if (off > len - out->ucode_offset) return RDNA3_OK;
    uint32_t abs = out->ucode_offset + off;
    if (size > len - abs) return RDNA3_OK;
    if (size > RDNA3_FW_MAX_SIZE) return RDNA3_OK;

    out->sos_found = 1;
    out->sos_version = le32(data + desc);
    out->sos_offset = abs;
    out->sos_size = size;
    return RDNA3_OK;
}

static int parse_sos_v2(const uint8_t* data, uint32_t len, rdna3_fw_info_t* out)
{
    if (len < COMMON_HEADER_SIZE + 4u) return RDNA3_E_DATA;

    /* v2.0: count at 32, descriptors at 36.
     * v2.1: count at 32, aux index at 36, descriptors at 40. */
    uint32_t desc = (out->header_minor >= 1) ? 40u : 36u;
    if (len < desc) return RDNA3_E_DATA;

    uint32_t count = le32(data + COMMON_HEADER_SIZE);
    if (count > (len - desc) / 16u) return RDNA3_E_DATA;

    uint32_t n = count;
    if (out->header_minor >= 1) {
        uint32_t aux = le32(data + 36);
        if (aux > count) return RDNA3_E_DATA;
        /* Non-aux boot: amdgpu iterates 0 .. count-aux-1. */
        n = count - aux;
    }

    for (uint32_t i = 0; i < n; i++) {
        const uint8_t* d = data + desc + i * 16u;
        if (le32(d) != PSP_FW_TYPE_SOS) continue;

        uint32_t off = le32(d + 8);
        uint32_t size = le32(d + 12);
        if (!size) return RDNA3_E_DATA;
        if (off > len - out->ucode_offset) return RDNA3_E_DATA;
        uint32_t abs = out->ucode_offset + off;
        if (size > len - abs) return RDNA3_E_DATA;
        if (size > RDNA3_FW_MAX_SIZE) return RDNA3_E_DATA;

        out->sos_found = 1;
        out->sos_version = le32(d + 4);
        out->sos_offset = abs;
        out->sos_size = size;
        return RDNA3_OK;
    }
    return RDNA3_OK;
}

int rdna3_fw_parse(const uint8_t* data, uint32_t len, rdna3_fw_info_t* out)
{
    if (!data || !out) return RDNA3_E_INVAL;
    memset(out, 0, sizeof(*out));
    if (len < COMMON_HEADER_SIZE) return RDNA3_E_DATA;

    out->file_size = le32(data + 0);
    out->header_size = le32(data + 4);
    out->header_major = le16(data + 8);
    out->header_minor = le16(data + 10);
    out->ip_major = le16(data + 12);
    out->ip_minor = le16(data + 14);
    out->ucode_version = le32(data + 16);
    out->ucode_size = le32(data + 20);
    out->ucode_offset = le32(data + 24);
    out->crc32 = le32(data + 28);

    /* amdgpu_ucode_validate(): the declared size must be the file size. */
    if (out->file_size != len) return RDNA3_E_DATA;
    if (out->ucode_offset < COMMON_HEADER_SIZE) return RDNA3_E_DATA;
    if (out->ucode_offset > len) return RDNA3_E_DATA;
    if (out->ucode_size > len - out->ucode_offset) return RDNA3_E_DATA;
    if (out->header_major != 1 && out->header_major != 2) return RDNA3_E_UNSUPP;

    out->crc32_computed = rdna3_fw_crc32(0, data + COMMON_HEADER_SIZE,
                                         len - COMMON_HEADER_SIZE);
    out->crc_ok = out->crc32 != 0 && out->crc32 == out->crc32_computed;

    if (out->header_major == 1) return parse_sos_v1(data, len, out);
    /* Only v2.0/v2.1 are PSP containers. Other v2.x images (e.g. RLC v2.3)
     * have their own header layout and simply carry no SOS descriptor. */
    if (out->header_minor <= 1) return parse_sos_v2(data, len, out);
    return RDNA3_OK;
}

int rdna3_fw_parse_sos(const uint8_t* data, uint32_t len, rdna3_fw_info_t* out)
{
    int rc = rdna3_fw_parse(data, len, out);
    if (rc) return rc;
    if (!out->sos_found || out->sos_size == 0) return RDNA3_E_DATA;
    if (!out->crc_ok) return RDNA3_E_DATA;
    return RDNA3_OK;
}

int rdna3_fw_parse_ucode(const uint8_t* data, uint32_t len,
                         rdna3_fw_info_t* out)
{
    int rc = rdna3_fw_parse(data, len, out);
    if (rc) return rc;
    if (out->ucode_size == 0) return RDNA3_E_DATA;
    if (out->ucode_offset > len ||
        out->ucode_size > len - out->ucode_offset)
        return RDNA3_E_DATA;

    /* gfx_firmware_header_v1_0 / rlc_firmware_header_v2_0 share the same JT
     * fields at +32/+36/+40 (feature_version, jt_offset, jt_size in dwords). */
    if (out->header_size >= 44u && len >= 44u) {
        out->ucode_feature_version = le32(data + 32);
        out->jt_offset = le32(data + 36);
        out->jt_size = le32(data + 40);
        if (out->jt_size) {
            uint64_t start = (uint64_t)out->jt_offset * 4u;
            uint64_t bytes = (uint64_t)out->jt_size * 4u;
            if (start > out->ucode_size || bytes > out->ucode_size - start)
                return RDNA3_E_DATA;
        }
    }
    return RDNA3_OK;
}

#define RS64_HEADER_SIZE 60u

static int segment_ok(uint32_t off, uint32_t size, uint32_t len)
{
    return size && !(size & 3u) && off >= RS64_HEADER_SIZE && off <= len && size <= len - off;
}

/* Deliberately not built on rdna3_fw_parse(): that treats a v2.0 header as a PSP container
 * and would read the RS64 fields as PSP descriptors. */
int rdna3_fw_parse_rs64(const uint8_t* data, uint32_t len, rdna3_fw_rs64_t* out)
{
    if (!data || !out) return RDNA3_E_INVAL;
    memset(out, 0, sizeof(*out));
    if (len < COMMON_HEADER_SIZE) return RDNA3_E_DATA;
    if (le16(data + 8) != 2 || le16(data + 10) != 0) return RDNA3_E_UNSUPP;
    if (len < RS64_HEADER_SIZE || le32(data + 0) != len || le32(data + 4) < RS64_HEADER_SIZE)
        return RDNA3_E_DATA;
    /* Expect GC11 RS64 (gfx) firmware by IP version in the common header (safely checked). */
    if (le16(data + 12) != 11) return RDNA3_E_UNSUPP;

    out->ucode_version   = le32(data + 16);
    out->feature_version = le32(data + 32);
    out->ucode_size      = le32(data + 36);
    out->ucode_offset    = le32(data + 40);
    out->data_size       = le32(data + 44);
    out->data_offset     = le32(data + 48);
    out->start_addr      = (uint64_t)le32(data + 52) | ((uint64_t)le32(data + 56) << 32);

    if (!segment_ok(out->ucode_offset, out->ucode_size, len) ||
        !segment_ok(out->data_offset, out->data_size, len))
        return RDNA3_E_DATA;
    if (out->start_addr & 3u)
        return RDNA3_E_DATA;
    return RDNA3_OK;
}

static int rlc_segment(uint32_t len, uint32_t header,
                       uint32_t off, uint32_t size, rdna3_fw_segment_t* out)
{
    if (!size || (size & 3u) || off < header || off > len || size > len - off)
        return RDNA3_E_DATA;
    out->offset = off;
    out->size = size;
    return RDNA3_OK;
}

/* Like rdna3_fw_parse_rs64(): not built on rdna3_fw_parse(), which would read v2.0/v2.1
 * RLC headers as PSP containers. */
int rdna3_fw_parse_rlc(const uint8_t* data, uint32_t len, rdna3_fw_rlc_t* out)
{
    if (!data || !out) return RDNA3_E_INVAL;
    memset(out, 0, sizeof(*out));
    if (len < COMMON_HEADER_SIZE) return RDNA3_E_DATA;
    if (le16(data + 8) != 2) return RDNA3_E_UNSUPP;
    out->header_minor = le16(data + 10);
    out->ucode_version = le32(data + 16);

    /* bytes of header needed for the fields read below */
    uint32_t header = out->header_minor >= 3 ? 204u : out->header_minor == 2 ? 172u : 44u;
    if (len < header || le32(data + 0) != len) return RDNA3_E_DATA;

    int rc = rlc_segment(len, header, le32(data + 24), le32(data + 20), &out->g);
    if (!rc && out->header_minor >= 2) {
        rc = rlc_segment(len, header, le32(data + 160), le32(data + 156), &out->iram);
        if (!rc) rc = rlc_segment(len, header, le32(data + 168), le32(data + 164), &out->dram);
    }
    if (!rc && out->header_minor == 3) {
        rc = rlc_segment(len, header, le32(data + 184), le32(data + 180), &out->rlcp);
        if (!rc) rc = rlc_segment(len, header, le32(data + 200), le32(data + 196), &out->rlcv);
    }
    return rc;
}

/* ---------- catalog ---------- */

/* The default versions below are only a fallback: the dext builds the names from
 * the IP discovery table when it is available. Per amdgpu / linux-firmware:
 *   Navi31: GC 11.0.0, PSP/SMU 13.0.0,  SDMA 6.0.0, VCN 4.0.0
 *   Navi32: GC 11.0.3, PSP/SMU 13.0.10, SDMA 6.0.3, VCN 4.0.0
 *   Navi33: GC 11.0.2, PSP/SMU 13.0.7,  SDMA 6.0.2, VCN 4.0.4 */
static const rdna3_fw_catalog_t kCatalog[] = {
    { AMD_VENDOR_ID, 0x744C, "navi31", { 13, 0, 0 }, { 13, 0, 0 }, { 11, 0, 0 }, { 6, 0, 0 }, { 4, 0, 0 } },
    { AMD_VENDOR_ID, 0x747E, "navi32", { 13, 0, 10 }, { 13, 0, 10 }, { 11, 0, 3 }, { 6, 0, 3 }, { 4, 0, 0 } },
    { AMD_VENDOR_ID, 0x7480, "navi33", { 13, 0, 7 }, { 13, 0, 7 }, { 11, 0, 2 }, { 6, 0, 2 }, { 4, 0, 4 } },
    { AMD_VENDOR_ID, 0x7483, "navi33", { 13, 0, 7 }, { 13, 0, 7 }, { 11, 0, 2 }, { 6, 0, 2 }, { 4, 0, 4 } },
};

const rdna3_fw_catalog_t* rdna3_fw_catalog_for(uint16_t vendor, uint16_t device)
{
    for (unsigned i = 0; i < sizeof(kCatalog) / sizeof(kCatalog[0]); i++)
        if (kCatalog[i].vendor_id == vendor && kCatalog[i].device_id == device)
            return &kCatalog[i];
    return NULL;
}

const char* rdna3_fw_kind_name(rdna3_fw_kind_t kind)
{
    switch (kind) {
        case RDNA3_FW_SOS:  return "sos";
        case RDNA3_FW_SMU:  return "smu";
        case RDNA3_FW_SDMA: return "sdma";
        case RDNA3_FW_RLC:  return "rlc";
        case RDNA3_FW_MEC:  return "mec";
        case RDNA3_FW_PFP:  return "pfp";
        case RDNA3_FW_ME:   return "me";
        case RDNA3_FW_MES:  return "mes";
        case RDNA3_FW_VCN:  return "vcn";
        default:            return "?";
    }
}

uint32_t rdna3_fw_required_mask(void)
{
    return (1u << RDNA3_FW_KIND_COUNT) - 1u;
}

int rdna3_fw_file_name(const rdna3_fw_catalog_t* cat, rdna3_fw_kind_t kind,
                       char* buf, uint32_t len)
{
    if (!cat || !buf || !len) return RDNA3_E_INVAL;

    const rdna3_fw_version_t* v;
    const char* fmt;
    switch (kind) {
        case RDNA3_FW_SOS:
            v = &cat->psp; fmt = "psp_%u_%u_%u_sos.bin"; break;
        case RDNA3_FW_SMU:
            v = &cat->smu; fmt = "smu_%u_%u_%u.bin"; break;
        case RDNA3_FW_SDMA:
            v = &cat->sdma; fmt = "sdma_%u_%u_%u.bin"; break;
        case RDNA3_FW_RLC:
            v = &cat->gc; fmt = "gc_%u_%u_%u_rlc.bin"; break;
        case RDNA3_FW_MEC:
            v = &cat->gc; fmt = "gc_%u_%u_%u_mec.bin"; break;
        case RDNA3_FW_PFP:
            v = &cat->gc; fmt = "gc_%u_%u_%u_pfp.bin"; break;
        case RDNA3_FW_ME:
            v = &cat->gc; fmt = "gc_%u_%u_%u_me.bin"; break;
        case RDNA3_FW_MES:
            v = &cat->gc; fmt = "gc_%u_%u_%u_mes.bin"; break;
        case RDNA3_FW_VCN:
            v = &cat->vcn; fmt = "vcn_%u_%u_%u.bin"; break;
        default:
            return RDNA3_E_NOENT;
    }

    int n = snprintf(buf, len, fmt, (unsigned)v->major, (unsigned)v->minor,
                     (unsigned)v->revision);
    if (n < 0) return RDNA3_E_INVAL;
    if ((uint32_t)n >= len) return RDNA3_E_NOSPC;
    return RDNA3_OK;
}
