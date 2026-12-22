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

int rdna3_fw_parse_imu(const uint8_t* data, uint32_t len, rdna3_fw_imu_t* out)
{
    if (!data || !out || len < 48u) return RDNA3_E_INVAL;
    if (data[8] != 1 || data[9] != 0 || data[10] != 0 || data[11] != 0) return RDNA3_E_UNSUPP;

    uint32_t off = le32(data + 24);
    uint32_t iram = le32(data + 32), dram = le32(data + 40);
    if (off < 48u || off >= len || !iram || !dram || (iram & 3u) || (dram & 3u)) return RDNA3_E_DATA;
    if (iram > len - off || dram > len - off - iram) return RDNA3_E_DATA;

    out->ucode_version = le32(data + 16);
    out->iram_offset = off;
    out->iram_size = iram;
    out->dram_offset = off + iram;
    out->dram_size = dram;
    return RDNA3_OK;
}

int rdna3_fw_validate(rdna3_fw_kind_t kind, const uint8_t* data, uint32_t len,
                      rdna3_fw_info_t* out)
{
    rdna3_fw_info_t local;
    if (!out) out = &local;
    memset(out, 0, sizeof(*out));

    switch (kind) {
        case RDNA3_FW_SOS:
            return rdna3_fw_parse_sos(data, len, out);
        case RDNA3_FW_RLC: {
            rdna3_fw_rlc_t rlc;
            int rc = rdna3_fw_parse_rlc(data, len, &rlc);
            if (rc) return rc;
            /* Also expose common header fields for diagnostics. */
            return rdna3_fw_parse(data, len, out);
        }
        case RDNA3_FW_PFP:
        case RDNA3_FW_ME:
        case RDNA3_FW_MEC: {
            rdna3_fw_rs64_t rs64;
            int rc = rdna3_fw_parse_rs64(data, len, &rs64);
            if (rc) return rc;
            /* Do NOT use rdna3_fw_parse() for v2.0 RS64: it treats v2.0 as a PSP container. */
            out->header_major = 2;
            out->header_minor = 0;
            out->ip_major = 11;
            out->file_size = len;
            out->ucode_feature_version = rs64.feature_version;
            out->ucode_version = rs64.ucode_version;
            out->ucode_offset = rs64.ucode_offset;
            out->ucode_size = rs64.ucode_size;
            out->crc32 = le32(data + 28);
            out->crc32_computed = rdna3_fw_crc32(0, data + COMMON_HEADER_SIZE, len - COMMON_HEADER_SIZE);
            out->crc_ok = out->crc32 != 0 && out->crc32 == out->crc32_computed;
            return RDNA3_OK;
        }
        case RDNA3_FW_MES: {
            /* MES can be delivered as RS64 (GC11) or as a common ucode image. */
            rdna3_fw_rs64_t rs64;
            int rc = rdna3_fw_parse_rs64(data, len, &rs64);
            if (rc == RDNA3_OK) {
                out->header_major = 2;
                out->header_minor = 0;
                out->ip_major = 11;
                out->file_size = len;
                out->ucode_feature_version = rs64.feature_version;
                out->ucode_version = rs64.ucode_version;
                out->ucode_offset = rs64.ucode_offset;
                out->ucode_size = rs64.ucode_size;
                out->crc32 = le32(data + 28);
                out->crc32_computed = rdna3_fw_crc32(0, data + COMMON_HEADER_SIZE, len - COMMON_HEADER_SIZE);
                out->crc_ok = out->crc32 != 0 && out->crc32 == out->crc32_computed;
                return RDNA3_OK;
            }
            return rdna3_fw_parse_ucode(data, len, out);
        }
        case RDNA3_FW_IMU: {
            rdna3_fw_imu_t imu;
            int rc = rdna3_fw_parse_imu(data, len, &imu);
            if (rc) return rc;
            out->header_major = 1;
            out->file_size = len;
            out->ucode_version = imu.ucode_version;
            out->ucode_offset = imu.iram_offset;
            out->ucode_size = imu.iram_size + imu.dram_size;
            return RDNA3_OK;
        }
        case RDNA3_FW_SDMA:
        case RDNA3_FW_SMU:
        case RDNA3_FW_VCN:
            return rdna3_fw_parse_ucode(data, len, out);
        default:
            return RDNA3_E_NOENT;
    }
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

static int rlc_segment_opt(uint32_t len, uint32_t header_min,
                           uint32_t off, uint32_t size, rdna3_fw_segment_t* out)
{
    if (!size) { out->offset = 0; out->size = 0; return RDNA3_OK; }
    if (off < header_min || (size & 3u) || off > len || size > len - off)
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
    out->ucode_feature_version = le32(data + 32);
    out->jt_offset = le32(data + 36);
    out->jt_size = le32(data + 40);

    /* bytes of header needed for the fields read below */
    uint32_t header = 44u;
    if (out->header_minor >= 1) header = 72u;
    if (out->header_minor >= 2) header = 172u;
    if (out->header_minor >= 3) header = 204u;
    if (out->header_minor >= 4) header = 260u; /* v2.4 adds tap delays */
    if (len < (header < len ? header : COMMON_HEADER_SIZE) || le32(data + 0) != len) return RDNA3_E_DATA;
    if (len < 44u) return RDNA3_E_DATA;

    int rc = rlc_segment(len, 44u, le32(data + 24), le32(data + 20), &out->g);
    if (rc) return rc;

    /* v2.0+ save/restore list control + GPM */
    if (len >= 60u) {
        rc = rlc_segment_opt(len, 60u, le32(data + 48), le32(data + 44), &out->sr_cntl);
        if (rc) return rc;
        rc = rlc_segment_opt(len, 60u, le32(data + 56), le32(data + 52), &out->sr_gpm);
        if (rc) return rc;
    }
    /* v2.1+ SRM list */
    if (out->header_minor >= 1 && len >= 68u) {
        rc = rlc_segment_opt(len, 68u, le32(data + 64), le32(data + 60), &out->sr_srm);
        if (rc) return rc;
    }

    if (out->header_minor >= 2) {
        if (len < 172u) return RDNA3_E_DATA;
        rc = rlc_segment(len, 172u, le32(data + 160), le32(data + 156), &out->iram);
        if (rc) return rc;
        rc = rlc_segment(len, 172u, le32(data + 168), le32(data + 164), &out->dram);
        if (rc) return rc;
    }
    if (out->header_minor >= 3) {
        if (len < 204u) return RDNA3_E_DATA;
        rc = rlc_segment_opt(len, 204u, le32(data + 184), le32(data + 180), &out->rlcp);
        if (rc) return rc;
        rc = rlc_segment_opt(len, 204u, le32(data + 200), le32(data + 196), &out->rlcv);
        if (rc) return rc;
    }
    if (out->header_minor >= 4) {
        /* v2.4 tap delays (offsets/sizes at tail of header; best-effort parse). */
        if (len >= 268u) {
            (void)rlc_segment_opt(len, 268u, le32(data + 216), le32(data + 212), &out->global_tap_delays);
            (void)rlc_segment_opt(len, 268u, le32(data + 224), le32(data + 220), &out->se0_tap_delays);
            (void)rlc_segment_opt(len, 268u, le32(data + 232), le32(data + 228), &out->se1_tap_delays);
            (void)rlc_segment_opt(len, 268u, le32(data + 240), le32(data + 236), &out->se2_tap_delays);
            (void)rlc_segment_opt(len, 268u, le32(data + 248), le32(data + 244), &out->se3_tap_delays);
            (void)rlc_segment_opt(len, 268u, le32(data + 256), le32(data + 252), &out->se0_se1_global_tap_delays);
            (void)rlc_segment_opt(len, 268u, le32(data + 264), le32(data + 260), &out->se2_se3_global_tap_delays);
        }
    }

    /* clear_state_size: for v2.x this is commonly exposed as jt_size in dwords for CSIB usage.
     * Keep explicit field for loader. */
    out->clear_state_size = out->jt_size;
    return RDNA3_OK;
}

/* ---------- catalog ---------- */

/* The default versions below are only a fallback: the dext builds the names from
 * the IP discovery table when it is available. Per amdgpu / linux-firmware:
 *   Navi31 (gfx1100): GC 11.0.0, PSP/SMU 13.0.0,  SDMA 6.0.0, VCN 4.0.0
 *   Navi32 (gfx1101): GC 11.0.3, PSP/SMU 13.0.10, SDMA 6.0.3, VCN 4.0.0
 *   Navi33 (gfx1102): GC 11.0.2, PSP/SMU 13.0.7,  SDMA 6.0.2, VCN 4.0.4
 *
 * PCI IDs cover common SKUs; board-specific variants may share the same IP
 * versions. Unknown SKUs should rely on discovery-derived versions. */
static const rdna3_fw_catalog_t kCatalog[] = {
    /* Navi 31 */
    { AMD_VENDOR_ID, 0x7448, "navi31", { 13, 0, 0 },  { 13, 0, 0 },  { 11, 0, 0 }, { 6, 0, 0 }, { 4, 0, 0 } },
    { AMD_VENDOR_ID, 0x744C, "navi31", { 13, 0, 0 },  { 13, 0, 0 },  { 11, 0, 0 }, { 6, 0, 0 }, { 4, 0, 0 } },
    /* Navi 32 */
    { AMD_VENDOR_ID, 0x7470, "navi32", { 13, 0, 10 }, { 13, 0, 10 }, { 11, 0, 3 }, { 6, 0, 3 }, { 4, 0, 0 } },
    { AMD_VENDOR_ID, 0x747E, "navi32", { 13, 0, 10 }, { 13, 0, 10 }, { 11, 0, 3 }, { 6, 0, 3 }, { 4, 0, 0 } },
    /* Navi 33 */
    { AMD_VENDOR_ID, 0x7480, "navi33", { 13, 0, 7 },  { 13, 0, 7 },  { 11, 0, 2 }, { 6, 0, 2 }, { 4, 0, 4 } },
    { AMD_VENDOR_ID, 0x7481, "navi33", { 13, 0, 7 },  { 13, 0, 7 },  { 11, 0, 2 }, { 6, 0, 2 }, { 4, 0, 4 } },
    { AMD_VENDOR_ID, 0x7483, "navi33", { 13, 0, 7 },  { 13, 0, 7 },  { 11, 0, 2 }, { 6, 0, 2 }, { 4, 0, 4 } },
    { AMD_VENDOR_ID, 0x7489, "navi33", { 13, 0, 7 },  { 13, 0, 7 },  { 11, 0, 2 }, { 6, 0, 2 }, { 4, 0, 4 } },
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
        case RDNA3_FW_IMU:  return "imu";
        default:            return "?";
    }
}

uint32_t rdna3_fw_required_mask(void)
{
    return (1u << RDNA3_FW_KIND_COUNT) - 1u;
}

static int fw_catalog_version(const rdna3_fw_catalog_t* cat, rdna3_fw_kind_t kind,
                               const rdna3_fw_version_t** out)
{
    if (!cat || !out) return RDNA3_E_INVAL;
    switch (kind) {
        case RDNA3_FW_SOS:  *out = &cat->psp;  return RDNA3_OK;
        case RDNA3_FW_SMU:  *out = &cat->smu;  return RDNA3_OK;
        case RDNA3_FW_SDMA: *out = &cat->sdma; return RDNA3_OK;
        case RDNA3_FW_RLC:
        case RDNA3_FW_MEC:
        case RDNA3_FW_PFP:
        case RDNA3_FW_ME:
        case RDNA3_FW_IMU:
        case RDNA3_FW_MES:  *out = &cat->gc;   return RDNA3_OK;
        case RDNA3_FW_VCN:  *out = &cat->vcn;  return RDNA3_OK;
        default: return RDNA3_E_NOENT;
    }
}

int rdna3_fw_catalog_version(const rdna3_fw_catalog_t* cat, rdna3_fw_kind_t kind,
                             rdna3_fw_version_t* out)
{
    const rdna3_fw_version_t* v = NULL;
    int rc = fw_catalog_version(cat, kind, &v);
    if (rc) return rc;
    if (!out) return RDNA3_E_INVAL;
    *out = *v;
    return RDNA3_OK;
}

int rdna3_fw_catalog_check(const rdna3_fw_catalog_t* cat, rdna3_fw_kind_t kind,
                           uint16_t major, uint16_t minor, uint16_t revision)
{
    const rdna3_fw_version_t* v = NULL;
    int rc = fw_catalog_version(cat, kind, &v);
    if (rc) return rc;
    if (v->major == major && v->minor == minor && v->revision == revision)
        return RDNA3_OK;
    return RDNA3_E_DATA;
}

static int fw_name_fmt(rdna3_fw_kind_t kind, const char** fmt)
{
    switch (kind) {
        case RDNA3_FW_SOS:  *fmt = "psp_%u_%u_%u_sos.bin"; return RDNA3_OK;
        case RDNA3_FW_SMU:  *fmt = "smu_%u_%u_%u.bin"; return RDNA3_OK;
        case RDNA3_FW_SDMA: *fmt = "sdma_%u_%u_%u.bin"; return RDNA3_OK;
        case RDNA3_FW_RLC:  *fmt = "gc_%u_%u_%u_rlc.bin"; return RDNA3_OK;
        case RDNA3_FW_MEC:  *fmt = "gc_%u_%u_%u_mec.bin"; return RDNA3_OK;
        case RDNA3_FW_PFP:  *fmt = "gc_%u_%u_%u_pfp.bin"; return RDNA3_OK;
        case RDNA3_FW_ME:   *fmt = "gc_%u_%u_%u_me.bin"; return RDNA3_OK;
        case RDNA3_FW_MES:  *fmt = "gc_%u_%u_%u_mes.bin"; return RDNA3_OK;
        case RDNA3_FW_VCN:  *fmt = "vcn_%u_%u_%u.bin"; return RDNA3_OK;
        case RDNA3_FW_IMU:  *fmt = "gc_%u_%u_%u_imu.bin"; return RDNA3_OK;
        default: return RDNA3_E_NOENT;
    }
}

int rdna3_fw_file_name_ver(const rdna3_fw_version_t* ver, rdna3_fw_kind_t kind,
                           char* buf, uint32_t len)
{
    if (!ver || !buf || !len) return RDNA3_E_INVAL;
    const char* fmt = NULL;
    int rc = fw_name_fmt(kind, &fmt);
    if (rc) return rc;
    int n = snprintf(buf, len, fmt, (unsigned)ver->major, (unsigned)ver->minor,
                     (unsigned)ver->revision);
    if (n < 0) return RDNA3_E_INVAL;
    if ((uint32_t)n >= len) return RDNA3_E_NOSPC;
    return RDNA3_OK;
}

int rdna3_fw_file_name(const rdna3_fw_catalog_t* cat, rdna3_fw_kind_t kind,
                       char* buf, uint32_t len)
{
    if (!cat || !buf || !len) return RDNA3_E_INVAL;
    const rdna3_fw_version_t* v = NULL;
    int rc = fw_catalog_version(cat, kind, &v);
    if (rc) return rc;
    return rdna3_fw_file_name_ver(v, kind, buf, len);
}
