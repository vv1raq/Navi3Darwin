#include "rdna3_discovery.h"
#include <string.h>

/* Binary layout: see drivers/gpu/drm/amd/include/discovery.h in the Linux kernel.
 * Everything is little-endian and packed, so fields are read by hand instead of
 * casting the buffer to structs. */
#define BH_SIGNATURE   0
#define BH_VER_MAJOR   4
#define BH_VER_MINOR   6
#define BH_CHECKSUM    8
#define BH_SIZE        10
#define BH_V1_TABLES   12                 /* 7 x table_info */
#define BH_V2_NUMTABLES 12
#define BH_V2_TABLES   16
#define BH_V1_NTABLES  7
#define TI_SIZE        8                  /* offset, checksum, size, padding (u16 each) */
#define TABLE_IP_DISCOVERY 0

#define IH_SIGNATURE   0
#define IH_VERSION     4
#define IH_SIZE        6
#define IH_NUM_DIES    12                 /* after signature, version, size, id */
#define IH_DIE_INFO    14                 /* 16 x { die_id, die_offset } */
#define IH_MAX_DIES    16
#define IH_FLAGS       (IH_DIE_INFO + IH_MAX_DIES * 4)   /* v4: bit0 = 64-bit bases */
#define IH_LEN         (IH_FLAGS + 2)

#define DH_LEN         4                  /* die_id, num_ips */
#define IP_HDR_LEN     8                  /* hw_id, inst, nbase, major, minor, rev, extra */

static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static uint16_t sum_bytes(const uint8_t* p, uint32_t n)
{
    uint16_t s = 0;
    while (n--) s = (uint16_t)(s + *p++);
    return s;
}

int rdna3_discovery_parse(const uint8_t* bin, uint32_t len, RDNA3IPSummary* sum,
                          RDNA3IPEntry* ents, uint32_t max_ents)
{
    if (!bin || !sum || (!ents && max_ents)) return RDNA3_E_INVAL;
    memset(sum, 0, sizeof(*sum));

    if (len < BH_V1_TABLES + TI_SIZE) return RDNA3_E_DATA;
    if (rd32(bin + BH_SIGNATURE) != RDNA3_DISCOVERY_BINARY_SIGNATURE) return RDNA3_E_DATA;

    uint16_t vmaj = rd16(bin + BH_VER_MAJOR), vmin = rd16(bin + BH_VER_MINOR);
    uint32_t bsize = rd16(bin + BH_SIZE);
    if (bsize <= BH_SIZE + 2 || bsize > len) return RDNA3_E_DATA;
    if (sum_bytes(bin + BH_SIZE, bsize - BH_SIZE) != rd16(bin + BH_CHECKSUM)) return RDNA3_E_DATA;

    /* table_list[0] is the IP discovery table. v2/v3/v4 share the same
     * num_tables + table_list layout (amdgpu_discovery.c). */
    uint32_t tl;
    if (vmaj == 0 || vmaj == 1) {
        tl = BH_V1_TABLES;
    } else if (vmaj >= 2 && vmaj <= 4) {
        if (bsize < BH_V2_TABLES + TI_SIZE || rd16(bin + BH_V2_NUMTABLES) == 0) return RDNA3_E_DATA;
        tl = BH_V2_TABLES;
    } else {
        return RDNA3_E_DATA;
    }
    uint32_t toff = rd16(bin + tl + 0), tsum = rd16(bin + tl + 2);
    uint32_t tsize_hint = rd16(bin + tl + 4);
    if (!toff || toff + IH_LEN > bsize) return RDNA3_E_DATA;
    /* table_info.size is a hint; prefer the table's own header size, but reject
     * a hint that points outside the binary. */
    if (tsize_hint && toff + tsize_hint > bsize) return RDNA3_E_DATA;

    const uint8_t* ih = bin + toff;
    if (rd32(ih + IH_SIGNATURE) != RDNA3_DISCOVERY_TABLE_SIGNATURE) return RDNA3_E_DATA;
    /* Like amdgpu, trust the size in the table's own header (table_info.size is not checked). */
    uint32_t tsize = rd16(ih + IH_SIZE);
    if (tsize < IH_LEN || toff + tsize > bsize || sum_bytes(ih, tsize) != tsum) return RDNA3_E_DATA;

    uint16_t tver = rd16(ih + IH_VERSION);
    uint16_t ndies = rd16(ih + IH_NUM_DIES);
    if (ndies == 0 || ndies > IH_MAX_DIES) return RDNA3_E_DATA;
    /* v4 adds a 64-bit base-address flag at the end of the fixed header. */
    int b64 = (tver >= 4) && (ih[IH_FLAGS] & 1);

    sum->binVerMajor = vmaj; sum->binVerMinor = vmin; sum->binarySize = bsize;
    sum->tableVersion = tver; sum->numDies = ndies;
    if (b64) sum->flags |= kRDNA3IPFlag64BitBase;

    uint32_t stored = 0, total = 0;
    for (uint32_t d = 0; d < ndies; d++) {
        uint32_t doff = rd16(ih + IH_DIE_INFO + d * 4 + 2);
        if (doff + DH_LEN > bsize) return RDNA3_E_DATA;
        if (rd16(bin + doff) != d) return RDNA3_E_DATA;      /* die ids must be 0..n-1 */
        uint32_t nips = rd16(bin + doff + 2);
        uint32_t off = doff + DH_LEN;

        for (uint32_t i = 0; i < nips; i++) {
            if (off + IP_HDR_LEN > bsize) return RDNA3_E_DATA;
            const uint8_t* p = bin + off;
            uint32_t nb = p[3];
            uint32_t esz = IP_HDR_LEN + nb * (b64 ? 8u : 4u);
            if (off + esz > bsize) return RDNA3_E_DATA;

            if (stored < max_ents && stored < RDNA3_MAX_IP) {
                RDNA3IPEntry* e = &ents[stored++];
                memset(e, 0, sizeof(*e));
                e->hwID = rd16(p); e->instance = p[2]; e->numBase = (uint8_t)nb;
                e->major = p[4]; e->minor = p[5]; e->revision = p[6]; e->extra = p[7];
                for (uint32_t k = 0; k < nb && k < RDNA3_IP_MAX_BASES; k++) {
                    /* 64-bit bases: amdgpu keeps the low 32 bits with the top two cleared. */
                    e->base[k] = b64 ? (rd32(p + IP_HDR_LEN + k * 8) & 0x3FFFFFFFu)
                                     : rd32(p + IP_HDR_LEN + k * 4);
                }
                if (nb > RDNA3_IP_MAX_BASES) sum->flags |= kRDNA3IPFlagTruncated;
            } else {
                sum->flags |= kRDNA3IPFlagTruncated;
            }
            total++;
            off += esz;
        }
    }
    sum->numIPs = (uint16_t)stored;
    sum->totalIPs = (uint16_t)(total > 0xFFFF ? 0xFFFF : total);
    return RDNA3_OK;
}

/* ---------- reading the binary out of VRAM ---------- */

/* Same sequence as amdgpu_device_mm_access(): index (bit 31 = VRAM), high bits, data. */
static int vram_read(rdna3_core_t* c, uint64_t pos, uint8_t* dst, uint32_t size)
{
    uint32_t hi = ~0u;
    if ((pos & 3) || (size & 3)) return RDNA3_E_INVAL;
    for (uint64_t last = pos + size; pos < last; pos += 4, dst += 4) {
        uint32_t tmp = (uint32_t)(pos >> 31), v = 0;
        int rc = rdna3_reg_write(c, RDNA3_REG_MM_INDEX, (uint32_t)pos | 0x80000000u);
        if (!rc && tmp != hi) { rc = rdna3_reg_write(c, RDNA3_REG_MM_INDEX_HI, tmp); hi = tmp; }
        if (!rc) rc = rdna3_reg_read(c, RDNA3_REG_MM_DATA, &v);
        if (rc) return rc;
        dst[0] = (uint8_t)v; dst[1] = (uint8_t)(v >> 8); dst[2] = (uint8_t)(v >> 16); dst[3] = (uint8_t)(v >> 24);
    }
    return RDNA3_OK;
}

int rdna3_discovery_load(rdna3_core_t* c, uint8_t* buf, uint32_t buf_size)
{
    if (!c || !buf || buf_size < RDNA3_DISCOVERY_BUF_SIZE) return RDNA3_E_INVAL;
    c->ip_valid = 0;
    if (c->mmio_bar == 0xFF) return RDNA3_E_NODEV;

    /* The IFWI can still be initialising right after power-up; wait for it (up to 2 s).
     * If the bit never sets we still try: some boards/bring-up states expose the TMR. */
    uint32_t msg = 0;
    for (int i = 0; i < 2000; i++) {
        if (rdna3_reg_read(c, RDNA3_REG_MP0_C2PMSG_33, &msg)) return RDNA3_E_IO;
        if (msg == 0xFFFFFFFFu) return RDNA3_E_NODEV;
        if (msg & 0x80000000u) break;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }

    uint32_t mb = 0;
    int rc = rdna3_reg_read(c, RDNA3_REG_RCC_CONFIG_MEMSIZE, &mb);
    if (rc) return rc;
    if (mb == 0xFFFFFFFFu) return RDNA3_E_NODEV;     /* reads of all ones: the device is not responding */

    /* Default location: last 64KB of VRAM (amdgpu). Board-specific deviation: some
     * systems report memsize==0 or place the table elsewhere; fall back to PSP scratch. */
    uint64_t off = 0;
    uint32_t size = 0;
    int used_scratch = 0;
    if (mb != 0) {
        off = ((uint64_t)mb << 20) - RDNA3_DISCOVERY_TMR_OFFSET;
        uint8_t sig[4] = {0};
        if ((rc = vram_read(c, off, sig, 4))) return rc;
        if (rd32(sig) == RDNA3_DISCOVERY_BINARY_SIGNATURE) {
            size = RDNA3_DISCOVERY_TMR_SIZE;
        }
    }

    if (size == 0) {
        uint32_t lo = 0, hi = 0, sz = 0;
        if ((rc = rdna3_reg_read(c, RDNA3_REG_DRIVER_SCRATCH_2, &sz)) ||
            (rc = rdna3_reg_read(c, RDNA3_REG_DRIVER_SCRATCH_0, &lo)) ||
            (rc = rdna3_reg_read(c, RDNA3_REG_DRIVER_SCRATCH_1, &hi)))
            return rc;
        if (!sz) return RDNA3_E_NOENT;
        off = ((uint64_t)hi << 32) | lo;
        size = sz;
        used_scratch = 1;
    }

    if (off & 3u) return RDNA3_E_DATA;
    if (size < 16u) return RDNA3_E_DATA;
    size = (size + 3u) & ~3u;
    if (size > buf_size) return RDNA3_E_NOSPC;

    memset(buf, 0, buf_size);
    if ((rc = vram_read(c, off, buf, size))) return rc;

    /* If the default TMR window was too small, read the real binary size. */
    if (!used_scratch && rd32(buf) == RDNA3_DISCOVERY_BINARY_SIGNATURE) {
        uint32_t real = rd16(buf + BH_SIZE);
        if (real > size) {
            uint32_t real_aligned = (real + 3u) & ~3u;
            if (real_aligned > buf_size) return RDNA3_E_NOSPC;
            if ((rc = vram_read(c, off + size, buf + size, real_aligned - size))) return rc;
            size = real_aligned;
        } else if (real >= 16u) {
            size = (real + 3u) & ~3u;
        }
    }

    rc = rdna3_discovery_parse(buf, size, &c->ip_info, c->ip, RDNA3_MAX_IP);
    if (rc) return rc;
    c->ip_info.tmrOffset = off;
    c->ip_info.vramSizeMB = mb;
    c->ip_valid = 1;
    return RDNA3_OK;
}

/* ---------- lookups ---------- */

int rdna3_ip_find(const rdna3_core_t* c, uint16_t hw_id, uint8_t instance, const RDNA3IPEntry** out)
{
    if (!c || !out) return RDNA3_E_INVAL;
    if (!c->ip_valid) return RDNA3_E_NOENT;
    for (uint32_t i = 0; i < c->ip_info.numIPs; i++) {
        if (c->ip[i].hwID == hw_id && c->ip[i].instance == instance) { *out = &c->ip[i]; return RDNA3_OK; }
    }
    return RDNA3_E_NOENT;
}

int rdna3_ip_get(const rdna3_core_t* c, uint32_t index, const RDNA3IPEntry** out)
{
    if (!c || !out) return RDNA3_E_INVAL;
    if (!c->ip_valid || index >= c->ip_info.numIPs) return RDNA3_E_NOENT;
    *out = &c->ip[index];
    return RDNA3_OK;
}

int rdna3_ip_base(const rdna3_core_t* c, uint16_t hw_id, uint8_t instance, uint32_t base_idx, uint32_t* base)
{
    const RDNA3IPEntry* e;
    int rc = rdna3_ip_find(c, hw_id, instance, &e);
    if (rc) return rc;
    if (!base || base_idx >= e->numBase || base_idx >= RDNA3_IP_MAX_BASES) return RDNA3_E_INVAL;
    *base = e->base[base_idx];
    return RDNA3_OK;
}

uint32_t rdna3_ip_count(const rdna3_core_t* c, uint16_t hw_id)
{
    uint32_t n = 0;
    if (!c || !c->ip_valid) return 0;
    for (uint32_t i = 0; i < c->ip_info.numIPs; i++) n += (c->ip[i].hwID == hw_id);
    return n;
}

/* Names from amdgpu's soc15_hw_ip.h (hw_id_names[] in amdgpu_discovery.c). */
static const struct { uint16_t id; const char* name; } kNames[] = {
    {1, "MP1"}, {2, "MP2"}, {3, "THM"}, {4, "SMUIO"}, {5, "FUSE"}, {6, "CLKA"}, {10, "PWR"},
    {11, "GC"}, {12, "UVD/VCN"}, {13, "AUDIO_AZ"}, {14, "ACP"}, {15, "DCI"}, {16, "DCO"},
    {17, "XDMA"}, {18, "DCEAZ"}, {19, "SDPMUX"}, {20, "NTB"}, {21, "VPE"}, {22, "UMSCH"},
    {24, "IOHC"}, {28, "L2IMU"}, {32, "VCE"}, {34, "MMHUB"}, {35, "ATHUB"}, {36, "DBGU_NBIO"},
    {37, "DFX"}, {38, "DBGU0"}, {39, "DBGU1"}, {40, "OSSSYS"}, {41, "HDP"}, {42, "SDMA0"},
    {43, "SDMA1"}, {44, "ISP"}, {45, "DBGU_IO"}, {46, "DF"}, {47, "CLKB"}, {48, "FCH"},
    {49, "DFX_DAP"}, {50, "L1IMU_PCIE"}, {51, "L1IMU_NBIF"}, {52, "L1IMU_IOAGR"},
    {66, "WAFLC"}, {67, "FCH_USB_PD"}, {68, "SDMA2"}, {69, "SDMA3"}, {70, "PCIE"},
    {80, "PCS"}, {89, "DDCL"}, {90, "SST"}, {91, "LSDMA"}, {100, "IOAGR"}, {108, "NBIF"},
    {124, "IOAPIC"}, {128, "SYSTEMHUB"}, {144, "NTBCCP"}, {150, "UMC"}, {168, "SATA"},
    {170, "USB"}, {176, "CCXSEC"}, {200, "XGMI"}, {216, "XGBE"}, {255, "MP0"},
    {271, "DMU"}, {272, "DIO"}, {274, "DAZ"}, {294, "ATU"}, {295, "AIGC"},
};

const char* rdna3_ip_name(uint16_t hw_id)
{
    for (unsigned i = 0; i < sizeof(kNames) / sizeof(kNames[0]); i++)
        if (kNames[i].id == hw_id) return kNames[i].name;
    return "?";
}
