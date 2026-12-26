/* AMD firmware image parsing and the per-GPU blob catalog.
 *
 * The .bin files shipped for amdgpu start with struct common_firmware_header
 * (32 bytes, little endian):
 *
 *     u32 size_bytes             size of the whole file
 *     u32 header_size_bytes      size of the fixed header
 *     u16 header_version_major  1 or 2 for PSP images
 *     u16 header_version_minor
 *     u16 ip_version_major
 *     u16 ip_version_minor
 *     u32 ucode_version
 *     u32 ucode_size_bytes
 *     u32 ucode_array_offset_bytes
 *     u32 crc32                  checksum of the payload
 *
 * PSP secure-OS images (card-specific PSP SOS blob) use a v1 or v2 PSP header:
 *   v1: struct psp_fw_legacy_bin_desc sos at offset 32
 *   v2: u32 count at 32, struct psp_fw_bin_desc[] at 36 (v2.0) or 40 (v2.1),
 *       and the SOS is the descriptor with fw_type == 1.
 * Descriptor offsets are relative to ucode_array_offset_bytes.
 *
 * The CRC is checked with the standard IEEE CRC-32 over [32, size_bytes).
 * That matches the current card-specific PSP SOS blob. Some other blobs in
 * linux-firmware carry a CRC generated over a different range, so the CRC is
 * only enforced for the SOS image; for the rest it is reported in the info
 * structure but not treated as an error.
 */
#ifndef RDNA3_FW_H
#define RDNA3_FW_H

#include <stdint.h>
#include "rdna3_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The PSP bootloader copies at most 1 MB of firmware (PSP_1_MEG in amdgpu). */
#define RDNA3_FW_MAX_SIZE (1u << 20)
#define RDNA3_FW_NAME_MAX 32

typedef enum {
    RDNA3_FW_SOS = 0,   /* psp_<ip>_sos.bin  - secure OS, booted by this driver */
    RDNA3_FW_SMU,       /* smu_<ip>.bin */
    RDNA3_FW_SDMA,      /* sdma_<ip>.bin */
    RDNA3_FW_RLC,       /* gc_<ip>_rlc.bin */
    RDNA3_FW_MEC,       /* gc_<ip>_mec.bin */
    RDNA3_FW_PFP,       /* gc_<ip>_pfp.bin */
    RDNA3_FW_ME,        /* gc_<ip>_me.bin */
    RDNA3_FW_MES,       /* gc_<ip>_mes_2.bin, scheduler pipe */
    RDNA3_FW_VCN,       /* vcn_<ip>.bin */
    RDNA3_FW_IMU,       /* gc_<ip>_imu.bin */
    RDNA3_FW_MES_KIQ,   /* gc_<ip>_mes1.bin, KIQ pipe */
    RDNA3_FW_KIND_COUNT
} rdna3_fw_kind_t;

typedef struct {
    uint8_t major, minor, revision;
} rdna3_fw_version_t;

/* One PCI device and the IP versions it normally ships with. The firmware file
 * names are derived from these versions, exactly like
 * amdgpu_ucode_ip_version_decode() does. The IP discovery table is the runtime
 * authority; this table is the fallback and documents what to download. */
typedef struct {
    uint16_t vendor_id;
    uint16_t device_id;
    const char* family;          /* "navi31", "navi32", "navi33" */
    rdna3_fw_version_t psp;      /* MP0 */
    rdna3_fw_version_t smu;      /* MP1 */
    rdna3_fw_version_t gc;
    rdna3_fw_version_t sdma;     /* SDMA0 */
    rdna3_fw_version_t vcn;      /* UVD/VCN */
} rdna3_fw_catalog_t;

typedef struct {
    uint32_t file_size;
    uint32_t header_size;
    uint16_t header_major;
    uint16_t header_minor;
    uint16_t ip_major;
    uint16_t ip_minor;
    uint32_t ucode_version;
    uint32_t ucode_size;
    uint32_t ucode_offset;

    uint32_t crc32;              /* value from the header */
    uint32_t crc32_computed;     /* CRC-32 over [32, file_size) */
    uint8_t  crc_ok;             /* crc32 != 0 && crc32 == crc32_computed */

    uint8_t  sos_found;
    uint8_t  _pad[2];
    uint32_t sos_version;
    uint32_t sos_size;
    uint32_t sos_offset;         /* absolute offset of the SOS payload in the file */

    /* GFX v1 (gfx_firmware_header_v1_0 / rlc_firmware_header_v2_0): the jump
     * table the CP executes from. jt_offset is in dwords from ucode_offset. */
    uint32_t ucode_feature_version;
    uint32_t jt_offset;
    uint32_t jt_size;
} rdna3_fw_info_t;

/* Standard CRC-32 (reflected, polynomial 0xEDB88320). Pass 0 as the seed and
 * feed chunks with the previous return value. */
uint32_t rdna3_fw_crc32(uint32_t crc, const uint8_t* data, uint32_t len);

/* Parse and structurally validate the common header. Fills `out`; `sos_*`
 * fields are filled when a PSP SOS descriptor is present but are not required.
 * Returns RDNA3_OK, RDNA3_E_INVAL for bad arguments, RDNA3_E_DATA for a
 * malformed image and RDNA3_E_UNSUPP for an unknown header version. Images
 * that are not PSP containers (v1 without a legacy descriptor, v2.2+) parse
 * fine with `sos_found == 0`. */
int rdna3_fw_parse(const uint8_t* data, uint32_t len, rdna3_fw_info_t* out);

/* Same as rdna3_fw_parse() but requires a valid SOS descriptor and a matching
 * CRC. This is what the PSP loader accepts. */
int rdna3_fw_parse_sos(const uint8_t* data, uint32_t len, rdna3_fw_info_t* out);

/* PCI ID -> expected IP versions. Returns NULL for unknown devices. */
const rdna3_fw_catalog_t* rdna3_fw_catalog_for(uint16_t vendor, uint16_t device);

const char* rdna3_fw_kind_name(rdna3_fw_kind_t kind);
uint32_t rdna3_fw_required_mask(void);   /* bit per rdna3_fw_kind_t */

/* Build the linux-firmware file name for `kind`, e.g. "psp_13_0_10_sos.bin".
 * Returns RDNA3_E_INVAL, RDNA3_E_NOENT (unknown kind/device) or RDNA3_E_NOSPC. */
int rdna3_fw_file_name(const rdna3_fw_catalog_t* cat, rdna3_fw_kind_t kind,
                       char* buf, uint32_t len);

/* Build the linux-firmware file name from an explicit IP version (preferred when
 * IP discovery is available). */
int rdna3_fw_file_name_ver(const rdna3_fw_version_t* ver, rdna3_fw_kind_t kind,
                           char* buf, uint32_t len);

/* Return the catalog's expected IP version for `kind`. Returns RDNA3_E_INVAL /
 * RDNA3_E_NOENT when unavailable. */
int rdna3_fw_catalog_version(const rdna3_fw_catalog_t* cat, rdna3_fw_kind_t kind,
                             rdna3_fw_version_t* out);

/* Compare a discovered IP version against the catalog (fallback). Returns
 * RDNA3_OK on match, RDNA3_E_DATA on mismatch, RDNA3_E_NOENT when the catalog
 * has no expectation for the kind/device. */
int rdna3_fw_catalog_check(const rdna3_fw_catalog_t* cat, rdna3_fw_kind_t kind,
                           uint16_t major, uint16_t minor, uint16_t revision);

/* RS64 CP firmware (gfx_firmware_header_v2_0): PFP, ME and MEC of GC 11. Separate
 * instruction and data segments; offsets are from the start of the file. */
typedef struct {
    uint32_t ucode_version;
    uint32_t feature_version;
    uint32_t ucode_offset, ucode_size;
    uint32_t data_offset,  data_size;
    uint64_t start_addr;         /* RS64 program counter at reset (bytes) */
} rdna3_fw_rs64_t;

/* Returns RDNA3_OK, RDNA3_E_INVAL, RDNA3_E_UNSUPP (not a v2.0 header) or RDNA3_E_DATA. */
int rdna3_fw_parse_rs64(const uint8_t* data, uint32_t len, rdna3_fw_rs64_t* out);

/* IMU firmware (imu_firmware_header_v1_0). Offsets are from the start of the
 * file; DRAM follows IRAM, as amdgpu reads it. */
typedef struct {
    uint32_t ucode_version;
    uint32_t iram_offset, iram_size;
    uint32_t dram_offset, dram_size;
} rdna3_fw_imu_t;

/* Returns RDNA3_OK, RDNA3_E_INVAL, RDNA3_E_UNSUPP (not a v1.0 header) or RDNA3_E_DATA. */
int rdna3_fw_parse_imu(const uint8_t* data, uint32_t len, rdna3_fw_imu_t* out);

/* MES firmware (mes_firmware_header_v1_0, 72-byte header). MES carries a
 * separate instruction image and data/stack image; offsets are from the start
 * of the file. */
typedef struct {
    uint32_t ucode_version;
    uint32_t ucode_offset, ucode_size;
    uint32_t data_version;
    uint32_t data_offset, data_size;
    uint64_t uc_start;
    uint64_t data_start;
} rdna3_fw_mes_t;

/* Returns RDNA3_OK, RDNA3_E_INVAL, RDNA3_E_UNSUPP (not v1.0) or RDNA3_E_DATA. */
int rdna3_fw_parse_mes(const uint8_t* data, uint32_t len, rdna3_fw_mes_t* out);

/* DMCUB/DMUB firmware (dmcub_firmware_header_v1_0, 40-byte header). The
 * ucode payload at ucode_offset starts with a 0x100-byte PSP header and ends
 * with a 0x100-byte PSP footer; inst_const_bytes includes both. */
typedef struct {
    uint16_t ip_major, ip_minor;
    uint32_t ucode_version;
    uint32_t ucode_offset;
    uint32_t inst_const_bytes;
    uint32_t crc32;
    uint32_t crc32_computed;
    uint8_t  crc_ok;
} rdna3_fw_dmub_t;

/* Returns RDNA3_OK, RDNA3_E_INVAL, RDNA3_E_DATA (bad size/version/offsets). */
int rdna3_fw_parse_dmub(const uint8_t* data, uint32_t len, rdna3_fw_dmub_t* out);

/* RLC firmware (rlc_firmware_header_v2_x). Offsets are from the start of the file.
 * g: RLCG (all versions).
 * sr_*: save/restore list segments (v2.0+ / v2.1+).
 * iram/dram: v2.2+.
 * rlcp/rlcv: v2.3 only.
 * global_tap_delays / se*_tap_delays / se*_global_tap_delays: v2.4+.
 * Absent = size 0. */
typedef struct { uint32_t offset, size; } rdna3_fw_segment_t;
typedef struct {
    uint16_t header_minor;
    uint32_t ucode_version;
    uint32_t ucode_feature_version;
    uint32_t jt_offset;   /* dwords from ucode_offset (v2.0) */
    uint32_t jt_size;     /* dwords */
    uint32_t clear_state_size; /* dwords, v2.0+ (CSIB payload size in dwords) */
    rdna3_fw_segment_t g, iram, dram, rlcp, rlcv;
    /* Save/restore lists (optional; present in v2.0/v2.1+ headers). */
    rdna3_fw_segment_t sr_cntl;      /* save_restore_list_cntl */
    rdna3_fw_segment_t sr_gpm;       /* save_restore_list_gpm */
    rdna3_fw_segment_t sr_srm;       /* save_restore_list_srm (v2.1+) */
    /* v2.4+ tap delays */
    rdna3_fw_segment_t global_tap_delays;
    rdna3_fw_segment_t se0_tap_delays;
    rdna3_fw_segment_t se1_tap_delays;
    rdna3_fw_segment_t se2_tap_delays;
    rdna3_fw_segment_t se3_tap_delays;
    rdna3_fw_segment_t se0_se1_global_tap_delays;
    rdna3_fw_segment_t se2_se3_global_tap_delays;
} rdna3_fw_rlc_t;

/* Returns RDNA3_OK, RDNA3_E_INVAL, RDNA3_E_UNSUPP (not a v2.x header) or RDNA3_E_DATA. */
int rdna3_fw_parse_rlc(const uint8_t* data, uint32_t len, rdna3_fw_rlc_t* out);

/* Validate a GC/SDMA/MES firmware blob and locate its primary ucode payload.
 * The payload is `data + ucode_offset`, with size `ucode_size`; it uses the
 * common firmware header and is independent of the PSP SOS container format. */
int rdna3_fw_parse_ucode(const uint8_t* data, uint32_t len,
                         rdna3_fw_info_t* out);

/* Validate a firmware blob for `kind`.
 * - SOS: requires valid PSP SOS descriptor and CRC.
 * - RLC: parses rlc_firmware_header_v2_x.
 * - PFP/ME/MEC/MES: parses RS64 or MES v1.0 header as appropriate.
 * - SMU/SDMA/VCN: parses the version-specific/common header and ucode payload.
 * Returns RDNA3_OK or a specific error. `out` may be NULL. */
int rdna3_fw_validate(rdna3_fw_kind_t kind, const uint8_t* data, uint32_t len,
                      rdna3_fw_info_t* out);

#ifdef __cplusplus
}
#endif
#endif
