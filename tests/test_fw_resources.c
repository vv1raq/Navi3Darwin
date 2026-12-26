/*
 * Validate every firmware blob bundled in driver/kext/Resources and cross-check
 * the Navi 32 (0x747E) catalog against the real file names and headers.
 *
 * This is a host-side structural check: it does not talk to a GPU. It catches
 * truncated/misnamed blobs and parser regressions before packaging a KEXT.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rdna3_fw.h"

#define MAX_RECS 128

typedef struct {
    char name[64];
    int is_dmub;
    rdna3_fw_kind_t kind;
    uint16_t ip_major, ip_minor;
    uint32_t ucode_version;
    uint32_t ucode_offset, ucode_size;
} rec_t;

static rec_t g_recs[MAX_RECS];
static int g_nrec;

static void require_impl(int cond, const char* cond_text, int line)
{
    if (!cond) {
        fprintf(stderr, "fw_resources:%d: requirement failed: %s\n", line, cond_text);
        exit(1);
    }
}
#define REQUIRE(c) require_impl(!!(c), #c, __LINE__)

static int ends_with(const char* s, const char* suffix)
{
    size_t ls = strlen(s), lf = strlen(suffix);
    return ls >= lf && strcmp(s + ls - lf, suffix) == 0;
}

/* Match the linux-firmware naming scheme used by rdna3_fw_file_name_ver(). */
static int classify(const char* name, rdna3_fw_kind_t* kind, int* is_dmub,
                    unsigned* vmaj, unsigned* vmin, unsigned* vrev)
{
    unsigned a, b, c;
    char tail[16];

    if (sscanf(name, "psp_%u_%u_%u_sos.bin%15s", &a, &b, &c, tail) == 3) {
        *kind = RDNA3_FW_SOS; *is_dmub = 0;
    } else if (sscanf(name, "smu_%u_%u_%u.bin%15s", &a, &b, &c, tail) == 3) {
        *kind = RDNA3_FW_SMU; *is_dmub = 0;
    } else if (sscanf(name, "sdma_%u_%u_%u.bin%15s", &a, &b, &c, tail) == 3) {
        *kind = RDNA3_FW_SDMA; *is_dmub = 0;
    } else if (sscanf(name, "vcn_%u_%u_%u.bin%15s", &a, &b, &c, tail) == 3) {
        *kind = RDNA3_FW_VCN; *is_dmub = 0;
    } else if (sscanf(name, "gc_%u_%u_%u_%15[a-z0-9_].bin", &a, &b, &c, tail) == 4) {
        *is_dmub = 0;
        if (!strcmp(tail, "rlc")) *kind = RDNA3_FW_RLC;
        else if (!strcmp(tail, "pfp")) *kind = RDNA3_FW_PFP;
        else if (!strcmp(tail, "me")) *kind = RDNA3_FW_ME;
        else if (!strcmp(tail, "mec")) *kind = RDNA3_FW_MEC;
        else if (!strcmp(tail, "mes_2")) *kind = RDNA3_FW_MES;
        else if (!strcmp(tail, "mes1")) *kind = RDNA3_FW_MES_KIQ;
        else if (!strcmp(tail, "imu")) *kind = RDNA3_FW_IMU;
        else return 0;
    } else if (sscanf(name, "dcn_%u_%u_%u_dmcub.bin%15s", &a, &b, &c, tail) == 3) {
        *kind = RDNA3_FW_SOS; /* unused for DMUB */
        *is_dmub = 1;
    } else {
        return 0;
    }
    *vmaj = a; *vmin = b; *vrev = c;
    return 1;
}

static void validate_file(const char* dir, const char* name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE* f = fopen(path, "rb");
    REQUIRE(f != NULL);
    REQUIRE(fseek(f, 0, SEEK_END) == 0);
    long size = ftell(f);
    REQUIRE(size > 0 && size <= (4L << 20));
    rewind(f);
    uint8_t* buf = (uint8_t*)malloc((size_t)size);
    REQUIRE(buf != NULL);
    REQUIRE(fread(buf, 1, (size_t)size, f) == (size_t)size);
    fclose(f);

    rdna3_fw_kind_t kind;
    int is_dmub = 0;
    unsigned vmaj = 0, vmin = 0, vrev = 0;
    if (!classify(name, &kind, &is_dmub, &vmaj, &vmin, &vrev)) {
        fprintf(stderr, "fw_resources: unrecognized firmware file %s\n", name);
        exit(1);
    }

    REQUIRE(g_nrec < MAX_RECS);
    rec_t* r = &g_recs[g_nrec++];
    memset(r, 0, sizeof(*r));
    snprintf(r->name, sizeof(r->name), "%s", name);
    r->is_dmub = is_dmub;
    r->kind = kind;

    if (is_dmub) {
        rdna3_fw_dmub_t d;
        int rc = rdna3_fw_parse_dmub(buf, (uint32_t)size, &d);
        if (rc != RDNA3_OK) {
            fprintf(stderr, "fw_resources: %s: parse_dmub failed: %d\n", name, rc);
            exit(1);
        }
        /* The 3.2.1 DMUB blob carries a 3.0 IP minor in its header (upstream
         * quirk), so only the major version is enforced here. */
        REQUIRE(d.ip_major == vmaj);
        REQUIRE(d.inst_const_bytes > 0x200u);
        REQUIRE((uint64_t)d.ucode_offset + d.inst_const_bytes <= (uint64_t)size);
        r->ip_major = d.ip_major;
        r->ip_minor = d.ip_minor;
        r->ucode_version = d.ucode_version;
        r->ucode_offset = d.ucode_offset;
        r->ucode_size = d.inst_const_bytes;
    } else {
        rdna3_fw_info_t info;
        int rc = rdna3_fw_validate(kind, buf, (uint32_t)size, &info);
        if (rc != RDNA3_OK) {
            fprintf(stderr, "fw_resources: %s: validate(%s) failed: %d\n",
                    name, rdna3_fw_kind_name(kind), rc);
            exit(1);
        }
        /* The header's IP major/minor must match the version in the file name. */
        if (info.ip_major != vmaj || info.ip_minor != vmin) {
            fprintf(stderr, "fw_resources: %s: header IP %u.%u != filename %u.%u\n",
                    name, info.ip_major, info.ip_minor, vmaj, vmin);
            exit(1);
        }
        if (kind == RDNA3_FW_SOS)
            REQUIRE(info.sos_found && info.crc_ok &&
                    info.sos_size && (uint64_t)info.sos_offset + info.sos_size <= (uint64_t)size);
        r->ip_major = info.ip_major;
        r->ip_minor = info.ip_minor;
        r->ucode_version = info.ucode_version;
        r->ucode_offset = info.ucode_offset;
        r->ucode_size = info.ucode_size;
    }

    /* Keep the vrev in the parsed record semantically useful even though the
     * common firmware header does not carry the IP revision. */
    (void)vrev;
    free(buf);
}

static const rec_t* find_rec(const char* name)
{
    for (int i = 0; i < g_nrec; i++)
        if (strcmp(g_recs[i].name, name) == 0) return &g_recs[i];
    return NULL;
}

static int name_has_kind(const char* name, rdna3_fw_kind_t kind)
{
    rdna3_fw_kind_t k;
    int dmub;
    unsigned a, b, c;
    return classify(name, &k, &dmub, &a, &b, &c) && !dmub && k == kind;
}

/* Every firmware referenced by a catalog entry must exist and have a header
 * whose IP major/minor agrees with the catalog version. */
static void check_catalog_device(uint16_t device)
{
    const rdna3_fw_catalog_t* cat = rdna3_fw_catalog_for(0x1002, device);
    REQUIRE(cat != NULL);
    for (int kind = 0; kind < RDNA3_FW_KIND_COUNT; kind++) {
        char name[64];
        rdna3_fw_version_t ver;
        REQUIRE(rdna3_fw_catalog_version(cat, (rdna3_fw_kind_t)kind, &ver) == RDNA3_OK);
        REQUIRE(rdna3_fw_file_name(cat, (rdna3_fw_kind_t)kind, name, sizeof(name)) == RDNA3_OK);
        /* The kext builds the resource name from IP discovery fields with the
         * same formatter; it must resolve to the identical file name. */
        char disc_name[64];
        REQUIRE(rdna3_fw_file_name_ver(&ver, (rdna3_fw_kind_t)kind, disc_name,
                                       sizeof(disc_name)) == RDNA3_OK);
        REQUIRE(strcmp(disc_name, name) == 0);
        const rec_t* r = find_rec(name);
        if (!r) {
            fprintf(stderr, "fw_resources: catalog 0x%04x (%s) missing %s\n",
                    device, cat->family, name);
            exit(1);
        }
        REQUIRE(!r->is_dmub);
        REQUIRE(r->kind == (rdna3_fw_kind_t)kind);
        REQUIRE(name_has_kind(name, (rdna3_fw_kind_t)kind));
        if (r->ip_major != ver.major || r->ip_minor != ver.minor) {
            fprintf(stderr, "fw_resources: %s header IP %u.%u != catalog %u.%u.%u\n",
                    name, r->ip_major, r->ip_minor, ver.major, ver.minor, ver.revision);
            exit(1);
        }
    }
}

int main(int argc, char** argv)
{
    const char* dir = argc > 1 ? argv[1] : "driver/kext/Resources";
    DIR* d = opendir(dir);
    if (!d) {
        fprintf(stderr, "fw_resources: cannot open %s\n", dir);
        return 1;
    }
    struct dirent* de;
    while ((de = readdir(d)) != NULL) {
        if (!ends_with(de->d_name, ".bin")) continue;
        validate_file(dir, de->d_name);
    }
    closedir(d);

    REQUIRE(g_nrec > 0);

    /* RX 7800 XT / Navi 32 is the primary bring-up card. */
    check_catalog_device(0x747E);
    /* Also verify the rest of the bundled families so packaging never drops
     * a blob that another supported card needs. */
    check_catalog_device(0x744C); /* Navi 31 */
    check_catalog_device(0x7480); /* Navi 33 */
    check_catalog_device(0x7483); /* Navi 33 */

    /* Both DCN 3.2 DMUB revisions are referenced by LoadDMUB(). */
    REQUIRE(find_rec("dcn_3_2_0_dmcub.bin") != NULL);
    REQUIRE(find_rec("dcn_3_2_1_dmcub.bin") != NULL);

    /* Every bundled .bin must have been classified and validated. */
    REQUIRE(g_nrec >= 11 + 2);

    printf("fw_resources: %d blobs validated, Navi 31/32/33 catalog OK\n", g_nrec);
    return 0;
}
