/* Host-side test of IP discovery:  make test-c
 * Builds synthetic discovery binaries, parses them, and runs rdna3_discovery_load()
 * against a mock GPU that emulates MM_INDEX/MM_DATA over a sparse "VRAM". */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rdna3_discovery.h"

/* ---------- synthetic binary builder ---------- */
#define TOFF 0x40                      /* where the IP discovery table is placed */

static void w16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t* p, uint32_t v) { w16(p, (uint16_t)v); w16(p + 2, (uint16_t)(v >> 16)); }
static uint16_t r16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint16_t csum(const uint8_t* p, uint32_t n) { uint16_t s = 0; while (n--) s = (uint16_t)(s + *p++); return s; }

typedef struct { uint16_t hw; uint8_t inst, major, minor, rev, extra, nb; uint64_t base[20]; } ip_in;

/* Recompute table + binary checksums after a test has edited the contents. */
static void reseal(uint8_t* b, uint32_t binsize, uint32_t tl)
{
    w16(b + tl + 2, csum(b + TOFF, r16(b + TOFF + 6)));
    w16(b + 8, csum(b + 10, binsize - 10));
}

/* v1 binary header, one die. Returns the binary size. */
static uint32_t build(uint8_t* b, uint16_t binmaj, uint16_t tver, int b64, const ip_in* ips, int n)
{
    memset(b, 0, 4096);
    uint8_t* ih = b + TOFF;
    uint32_t doff = TOFF + 80, off;
    w32(ih + 0, RDNA3_DISCOVERY_TABLE_SIGNATURE); w16(ih + 4, tver);
    w16(ih + 12, 1);                         /* num_dies */
    w16(ih + 14, 0); w16(ih + 16, (uint16_t)doff);   /* die 0: id, offset */
    if (b64) ih[78] = 1;
    w16(b + doff, 0); w16(b + doff + 2, (uint16_t)n);
    off = doff + 4;
    for (int i = 0; i < n; i++) {
        uint8_t* p = b + off;
        w16(p, ips[i].hw); p[2] = ips[i].inst; p[3] = ips[i].nb;
        p[4] = ips[i].major; p[5] = ips[i].minor; p[6] = ips[i].rev; p[7] = ips[i].extra;
        for (int k = 0; k < ips[i].nb; k++) {
            if (b64) { w32(p + 8 + 8 * k, (uint32_t)ips[i].base[k]); w32(p + 12 + 8 * k, (uint32_t)(ips[i].base[k] >> 32)); }
            else w32(p + 8 + 4 * k, (uint32_t)ips[i].base[k]);
        }
        off += 8 + ips[i].nb * (b64 ? 8u : 4u);
    }
    w16(ih + 6, (uint16_t)(off - TOFF));                 /* table size */
    w32(b, RDNA3_DISCOVERY_BINARY_SIGNATURE);
    w16(b + 4, binmaj);
    w16(b + 10, (uint16_t)off);                          /* binary_size */
    w16(b + 12, TOFF);                                   /* table_list[0].offset (v1 layout) */
    w16(b + 16, (uint16_t)(off - TOFF));                 /* table_list[0].size */
    reseal(b, off, 12);
    return off;
}

static const ip_in kIps[] = {
    { RDNA3_HWID_GC,    0, 11, 0, 0,  0, 3, { 0x1260, 0xA000, 0x2402C00 } },
    { RDNA3_HWID_SDMA0, 0, 6,  0, 0,  0, 2, { 0x4980, 0x1260 } },
    { RDNA3_HWID_UMC,   0, 8,  10, 0, 0, 1, { 0x14000 } },
    { RDNA3_HWID_UMC,   1, 8,  10, 0, 0, 1, { 0x14100 } },
    { RDNA3_HWID_MP0,   0, 13, 0, 10, 0, 1, { 0x16000 } },
    { 999,              0, 1,  2, 3,  0, 0, { 0 } },
};
#define NIPS ((int)(sizeof(kIps) / sizeof(kIps[0])))

/* ---------- parse tests ---------- */
static void test_parse(void)
{
    uint8_t b[4096]; RDNA3IPSummary s; RDNA3IPEntry e[RDNA3_MAX_IP];
    uint32_t n = build(b, 1, 2, 0, kIps, NIPS);

    assert(rdna3_discovery_parse(b, n, &s, e, RDNA3_MAX_IP) == RDNA3_OK);
    assert(s.numDies == 1 && s.numIPs == NIPS && s.totalIPs == NIPS && s.tableVersion == 2 && s.flags == 0);
    assert(s.binVerMajor == 1 && s.binarySize == n);
    assert(e[0].hwID == RDNA3_HWID_GC && e[0].numBase == 3 && e[0].base[2] == 0x2402C00 && e[0].major == 11);
    assert(e[3].hwID == RDNA3_HWID_UMC && e[3].instance == 1 && e[3].base[0] == 0x14100);
    assert(e[5].hwID == 999 && e[5].numBase == 0);

    /* binary header v2: num_tables + padding push table_list from offset 12 to 16 */
    uint8_t v2[4096];
    memcpy(v2, b, n);
    memset(v2 + 12, 0, 8);
    w16(v2 + 12, 7); w16(v2 + 14, 0);
    w16(v2 + 16, TOFF); w16(v2 + 20, r16(b + 16));
    w16(v2 + 4, 2);
    reseal(v2, n, 16);
    assert(rdna3_discovery_parse(v2, n, &s, e, RDNA3_MAX_IP) == RDNA3_OK && s.binVerMajor == 2 && s.numIPs == NIPS);

    /* v4 table with 64-bit bases: the top two bits are cleared, like amdgpu does */
    ip_in x = { RDNA3_HWID_NBIF, 0, 4, 3, 0, 0x21, 2, { 0xD00ull, 0xC000000000012345ull } };
    n = build(b, 1, 4, 1, &x, 1);
    assert(rdna3_discovery_parse(b, n, &s, e, RDNA3_MAX_IP) == RDNA3_OK);
    assert((s.flags & kRDNA3IPFlag64BitBase) && e[0].base[0] == 0xD00 && e[0].base[1] == 0x12345 && e[0].extra == 0x21);

    /* the 64-bit flag does not exist before v4 and must be ignored */
    n = build(b, 1, 3, 1, &x, 1);
    assert(rdna3_discovery_parse(b, n, &s, e, RDNA3_MAX_IP) == RDNA3_OK && !(s.flags & kRDNA3IPFlag64BitBase));
}

static void test_truncation(void)
{
    uint8_t b[4096]; RDNA3IPSummary s; RDNA3IPEntry e[2];
    uint32_t n = build(b, 1, 2, 0, kIps, NIPS);
    assert(rdna3_discovery_parse(b, n, &s, e, 2) == RDNA3_OK);        /* more IPs than room */
    assert(s.numIPs == 2 && s.totalIPs == NIPS && (s.flags & kRDNA3IPFlagTruncated));

    ip_in many = { RDNA3_HWID_GC, 0, 11, 0, 0, 0, 20, { 0 } };        /* more bases than slots */
    for (int i = 0; i < 20; i++) many.base[i] = 0x100 + i;
    RDNA3IPEntry e1[1];
    n = build(b, 1, 2, 0, &many, 1);
    assert(rdna3_discovery_parse(b, n, &s, e1, 1) == RDNA3_OK);
    assert(e1[0].numBase == 20 && e1[0].base[RDNA3_IP_MAX_BASES - 1] == 0x100 + RDNA3_IP_MAX_BASES - 1);
    assert(s.flags & kRDNA3IPFlagTruncated);
}

static void test_corrupt(void)
{
    uint8_t b[4096], c[4096]; RDNA3IPSummary s; RDNA3IPEntry e[RDNA3_MAX_IP];
    uint32_t n = build(b, 1, 2, 0, kIps, NIPS);
    uint32_t doff = TOFF + 80;

    assert(rdna3_discovery_parse(NULL, n, &s, e, RDNA3_MAX_IP) == RDNA3_E_INVAL);
    assert(rdna3_discovery_parse(b, 8, &s, e, RDNA3_MAX_IP) == RDNA3_E_DATA);          /* too short */
    assert(rdna3_discovery_parse(b, n - 1, &s, e, RDNA3_MAX_IP) == RDNA3_E_DATA);      /* binary_size > len */

    memcpy(c, b, n); c[0] ^= 1;                                                         /* signature */
    assert(rdna3_discovery_parse(c, n, &s, e, RDNA3_MAX_IP) == RDNA3_E_DATA);
    memcpy(c, b, n); c[n - 1] ^= 1;                                                     /* checksum mismatch */
    assert(rdna3_discovery_parse(c, n, &s, e, RDNA3_MAX_IP) == RDNA3_E_DATA);
    memcpy(c, b, n); w16(c + 4, 9); reseal(c, n, 12);                                   /* unknown version */
    assert(rdna3_discovery_parse(c, n, &s, e, RDNA3_MAX_IP) == RDNA3_E_DATA);
    memcpy(c, b, n); w32(c + TOFF, 0); reseal(c, n, 12);                                /* table signature */
    assert(rdna3_discovery_parse(c, n, &s, e, RDNA3_MAX_IP) == RDNA3_E_DATA);
    memcpy(c, b, n); w16(c + TOFF + 12, 17); reseal(c, n, 12);                          /* > 16 dies */
    assert(rdna3_discovery_parse(c, n, &s, e, RDNA3_MAX_IP) == RDNA3_E_DATA);
    memcpy(c, b, n); w16(c + doff, 3); reseal(c, n, 12);                                /* die id != index */
    assert(rdna3_discovery_parse(c, n, &s, e, RDNA3_MAX_IP) == RDNA3_E_DATA);
    memcpy(c, b, n); w16(c + TOFF + 16, (uint16_t)(n + 100)); reseal(c, n, 12);         /* die offset outside */
    assert(rdna3_discovery_parse(c, n, &s, e, RDNA3_MAX_IP) == RDNA3_E_DATA);

    memcpy(c, b, n); w16(c + doff + 2, 500); reseal(c, n, 12);                          /* claims too many IPs */
    assert(rdna3_discovery_parse(c, n, &s, e, RDNA3_MAX_IP) == RDNA3_E_DATA);
    memcpy(c, b, n); c[doff + 4 + 3] = 255; reseal(c, n, 12);                           /* IP base list runs past the end */
    assert(rdna3_discovery_parse(c, n, &s, e, RDNA3_MAX_IP) == RDNA3_E_DATA);

    for (uint32_t cut = 0; cut < n; cut++)                                              /* no truncation may crash */
        (void)rdna3_discovery_parse(b, cut, &s, e, RDNA3_MAX_IP);
}

/* ---------- mock GPU for rdna3_discovery_load() ---------- */
static uint16_t g_cmd;
static uint32_t g_idx, g_hi, g_memsize, g_c2p, g_s0, g_s1, g_s2;
static uint64_t g_blob_pos;
static const uint8_t* g_blob; static uint32_t g_blob_len;
static int g_delays, g_data_reads;

static uint8_t vram_byte(uint64_t pos)
{
    return (pos >= g_blob_pos && pos < g_blob_pos + g_blob_len) ? g_blob[pos - g_blob_pos] : 0;
}
static int cfg_r(void* c, uint16_t o, uint16_t* v) {
    (void)c;
    switch (o) { case 0: *v = 0x1002; break; case 2: *v = 0x744C; break; case 4: *v = g_cmd; break;
                 case 8: *v = 0xC8; break; default: *v = 0; }
    return 0;
}
static int cfg_w(void* c, uint16_t o, uint16_t v) { (void)c; if (o == 4) g_cmd = v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) {
    (void)c; *t = 0;
    if (i == 0) { *idx = 0; *sz = 24ull << 30; return 0; }
    if (i == 2) { *idx = 2; *sz = 2ull << 20; return 0; }
    if (i == 5) { *idx = 5; *sz = 512ull << 10; return 0; }
    return -1;
}
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) {
    (void)c; assert(b == 5);
    switch (o) {
        case RDNA3_REG_MM_DATA: {
            assert(g_idx & 0x80000000u);                             /* VRAM access must set bit 31 */
            uint64_t pos = ((uint64_t)g_hi << 31) | (g_idx & 0x7FFFFFFFu);
            *v = (uint32_t)vram_byte(pos) | ((uint32_t)vram_byte(pos + 1) << 8) |
                 ((uint32_t)vram_byte(pos + 2) << 16) | ((uint32_t)vram_byte(pos + 3) << 24);
            g_data_reads++; break;
        }
        case RDNA3_REG_RCC_CONFIG_MEMSIZE: *v = g_memsize; break;
        case RDNA3_REG_MP0_C2PMSG_33:      *v = g_c2p; break;
        case RDNA3_REG_DRIVER_SCRATCH_0:   *v = g_s0; break;
        case RDNA3_REG_DRIVER_SCRATCH_1:   *v = g_s1; break;
        case RDNA3_REG_DRIVER_SCRATCH_2:   *v = g_s2; break;
        default: *v = 0;
    }
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c; assert(b == 5);
    if (o == RDNA3_REG_MM_INDEX) g_idx = v;
    else if (o == RDNA3_REG_MM_INDEX_HI) g_hi = v;
    else assert(!"discovery must only write MM_INDEX / MM_INDEX_HI");
    return 0;
}
static int da(void* c, uint64_t s, void** op, uint64_t* iova) { (void)c; (void)s; (void)op; (void)iova; return -1; }
static void df(void* c, void* op) { (void)c; (void)op; }
static void dly(void* c, uint32_t ms) { (void)c; (void)ms; g_delays++; }

static rdna3_core_t g_core;
static uint8_t g_buf[RDNA3_DISCOVERY_BUF_SIZE];

static void gpu_setup(const uint8_t* blob, uint32_t len, uint32_t vram_mb)
{
    rdna3_hal_t hal = { 0, cfg_r, cfg_w, bar, mr, mw, da, df, dly, 0, 0, 0, 0, 0, 0, 0, 0 };
    g_memsize = vram_mb; g_c2p = 0x80000000u; g_s0 = g_s1 = g_s2 = 0; g_idx = g_hi = 0;
    g_blob = blob; g_blob_len = len; g_blob_pos = ((uint64_t)vram_mb << 20) - RDNA3_DISCOVERY_TMR_OFFSET;
    g_delays = 0; g_data_reads = 0;
    assert(rdna3_core_init(&g_core, &hal) == RDNA3_OK);
    assert(rdna3_core_probe(&g_core) == RDNA3_OK);
}

static void test_load(void)
{
    uint8_t b[4096]; uint32_t n = build(b, 1, 2, 0, kIps, NIPS);
    const RDNA3IPEntry* e; uint32_t base;

    /* lookups before anything is loaded */
    gpu_setup(b, n, 24576);
    assert(rdna3_ip_find(&g_core, RDNA3_HWID_GC, 0, &e) == RDNA3_E_NOENT);
    assert(rdna3_ip_count(&g_core, RDNA3_HWID_UMC) == 0);

    /* 24 GB: the offset is above 2 GB, so MM_INDEX_HI has to be programmed */
    assert(rdna3_discovery_load(&g_core, g_buf, sizeof(g_buf)) == RDNA3_OK);
    assert(g_core.ip_valid && g_core.ip_info.numIPs == NIPS && g_core.ip_info.vramSizeMB == 24576);
    assert(g_core.ip_info.tmrOffset == (24576ull << 20) - RDNA3_DISCOVERY_TMR_OFFSET);
    assert(g_delays == 0 && g_data_reads == (int)(RDNA3_DISCOVERY_TMR_SIZE / 4) + 1);

    assert(rdna3_ip_base(&g_core, RDNA3_HWID_GC, 0, 2, &base) == RDNA3_OK && base == 0x2402C00);
    assert(rdna3_ip_find(&g_core, RDNA3_HWID_UMC, 1, &e) == RDNA3_OK && e->base[0] == 0x14100);
    assert(rdna3_ip_get(&g_core, 4, &e) == RDNA3_OK && e->hwID == RDNA3_HWID_MP0);
    assert(rdna3_ip_get(&g_core, NIPS, &e) == RDNA3_E_NOENT);
    assert(rdna3_ip_count(&g_core, RDNA3_HWID_UMC) == 2 && rdna3_ip_count(&g_core, RDNA3_HWID_GC) == 1);
    assert(rdna3_ip_find(&g_core, RDNA3_HWID_GC, 1, &e) == RDNA3_E_NOENT);      /* no such instance */
    assert(rdna3_ip_find(&g_core, RDNA3_HWID_DMU, 0, &e) == RDNA3_E_NOENT);     /* no such IP */
    assert(rdna3_ip_base(&g_core, RDNA3_HWID_GC, 0, 3, &base) == RDNA3_E_INVAL);/* only 3 bases */
    assert(!strcmp(rdna3_ip_name(RDNA3_HWID_GC), "GC") && !strcmp(rdna3_ip_name(999), "?"));

    /* IFWI not ready: poll with delays, then carry on (amdgpu does the same) */
    gpu_setup(b, n, 16384); g_c2p = 0;
    assert(rdna3_discovery_load(&g_core, g_buf, sizeof(g_buf)) == RDNA3_OK && g_delays == 2000);

    /* device does not respond / table in system memory */
    gpu_setup(b, n, 20480); g_c2p = 0xFFFFFFFFu;
    assert(rdna3_discovery_load(&g_core, g_buf, sizeof(g_buf)) == RDNA3_E_NODEV);
    assert(!g_core.ip_valid && !g_data_reads && !g_delays && !g_idx);
    gpu_setup(b, n, 16384); g_memsize = 0xFFFFFFFFu;
    assert(rdna3_discovery_load(&g_core, g_buf, sizeof(g_buf)) == RDNA3_E_NODEV && !g_core.ip_valid);
    gpu_setup(b, n, 16384); g_memsize = 0;
    assert(rdna3_discovery_load(&g_core, g_buf, sizeof(g_buf)) == RDNA3_E_NOENT);

    /* binary not at the default spot: follow the PSP scratch registers */
    gpu_setup(b, n, 16384);
    g_blob_pos = 0x123450000ull; g_s0 = (uint32_t)g_blob_pos; g_s1 = (uint32_t)(g_blob_pos >> 32); g_s2 = (n + 3) & ~3u;
    assert(rdna3_discovery_load(&g_core, g_buf, sizeof(g_buf)) == RDNA3_OK);
    assert(g_core.ip_info.tmrOffset == 0x123450000ull && g_core.ip_info.numIPs == NIPS);

    /* ... and when they do not say anything either */
    gpu_setup(b, n, 16384); g_blob_pos = 0x1000;
    assert(rdna3_discovery_load(&g_core, g_buf, sizeof(g_buf)) == RDNA3_E_NOENT);
    g_s2 = RDNA3_DISCOVERY_BUF_SIZE + 4;
    assert(rdna3_discovery_load(&g_core, g_buf, sizeof(g_buf)) == RDNA3_E_NOSPC);

    /* garbage at the default location, valid signature but bad checksum */
    uint8_t bad[4096]; memcpy(bad, b, n); bad[n - 1] ^= 0x55;
    gpu_setup(bad, n, 16384);
    assert(rdna3_discovery_load(&g_core, g_buf, sizeof(g_buf)) == RDNA3_E_DATA && !g_core.ip_valid);

    /* argument checks */
    gpu_setup(b, n, 16384);
    assert(rdna3_discovery_load(&g_core, g_buf, 100) == RDNA3_E_INVAL);
    assert(rdna3_discovery_load(&g_core, NULL, sizeof(g_buf)) == RDNA3_E_INVAL);
}

int main(void)
{
    test_parse();
    test_truncation();
    test_corrupt();
    test_load();
    assert(sizeof(RDNA3IPSummary) == 32 && sizeof(RDNA3IPEntry) == 8 + 4 * RDNA3_IP_MAX_BASES);
    puts("discovery: OK");
    return 0;
}
