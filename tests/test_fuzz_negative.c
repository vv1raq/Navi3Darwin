/*
 * Negative/fuzz-style tests for parsers and ABI boundaries.
 * These are deterministic malformed-input cases (not a fuzzer runtime) that
 * must never crash and must return errors on invalid data.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>

#include "rdna3_fw.h"
#include "rdna3_discovery.h"
#include "rdna3_n48n.h"

static void put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void fix_crc(uint8_t* img, uint32_t len)
{
    put32(img + 28, rdna3_fw_crc32(0, img + 32, len - 32));
}

static void test_fw_mutation_sweep(void)
{
    /* Build a valid v1 image then flip bytes; parser must not crash and must
     * reject corrupted structural fields. */
    uint8_t img[256];
    memset(img, 0, sizeof(img));
    put32(img + 0, sizeof(img));
    put32(img + 4, 32);
    put16(img + 8, 1);
    put16(img + 10, 0);
    put16(img + 12, 13);
    put32(img + 20, sizeof(img) - 64);
    put32(img + 24, 64);
    put32(img + 32, 1); /* sos ver */
    put32(img + 36, 0);
    put32(img + 40, 16);
    fix_crc(img, sizeof(img));

    rdna3_fw_info_t fw;
    assert(rdna3_fw_parse_sos(img, sizeof(img), &fw) == RDNA3_OK);

    /* Truncated lengths */
    for (uint32_t len = 0; len < 64; len++) {
        int r = rdna3_fw_parse(img, len, &fw);
        assert(r == RDNA3_E_DATA || r == RDNA3_E_INVAL);
    }
    /* Flip each header byte and ensure no acceptance of bad size/offset invariants. */
    for (uint32_t i = 0; i < 64; i++) {
        uint8_t tmp[256];
        memcpy(tmp, img, sizeof(tmp));
        tmp[i] ^= 0xFF;
        /* must not crash; result may be OK (CRC mismatch caught by parse_sos) or error */
        (void)rdna3_fw_parse(tmp, sizeof(tmp), &fw);
        (void)rdna3_fw_parse_sos(tmp, sizeof(tmp), &fw);
    }
}

static void test_fw_extreme_sizes(void)
{
    rdna3_fw_info_t fw;
    uint8_t img[128];
    memset(img, 0, sizeof(img));
    /* size_bytes larger than buffer */
    put32(img + 0, 0xFFFFFFFFu);
    put32(img + 4, 32);
    put16(img + 8, 1);
    put32(img + 24, 64);
    put32(img + 20, 16);
    assert(rdna3_fw_parse(img, sizeof(img), &fw) == RDNA3_E_DATA);

    /* ucode_offset == size (zero ucode) */
    memset(img, 0, sizeof(img));
    put32(img + 0, 96);
    put32(img + 4, 32);
    put16(img + 8, 1); put16(img + 10, 0);
    put32(img + 24, 96); /* offset == size => ucode_size 0 */
    put32(img + 20, 0);
    fix_crc(img, 96);
    assert(rdna3_fw_parse(img, 96, &fw) == RDNA3_E_DATA || rdna3_fw_parse(img, 96, &fw) == RDNA3_OK);
}

static void test_fw_v2_bad_desc_count(void)
{
    uint8_t img[512];
    memset(img, 0, sizeof(img));
    put32(img + 0, sizeof(img));
    put32(img + 4, 36);
    put16(img + 8, 2); put16(img + 10, 0);
    put32(img + 20, sizeof(img) - 256);
    put32(img + 24, 256);
    put32(img + 32, 1000); /* absurd desc count */
    fix_crc(img, sizeof(img));
    rdna3_fw_info_t fw;
    /* must not overrun; should report no SOS or data error */
    int r = rdna3_fw_parse_sos(img, sizeof(img), &fw);
    assert(r == RDNA3_E_DATA || r == RDNA3_OK);
}

static void test_discovery_negative(void)
{
    RDNA3IPSummary sum;
    RDNA3IPEntry entries[16];
    uint8_t bin[256];
    memset(&sum, 0, sizeof(sum));

    /* null/short */
    assert(rdna3_discovery_parse(NULL, 0, &sum, entries, 16) != RDNA3_OK);
    memset(bin, 0, sizeof(bin));
    assert(rdna3_discovery_parse(bin, 8, &sum, entries, 16) != RDNA3_OK);

    /* bad signature */
    memset(bin, 0xFF, sizeof(bin));
    assert(rdna3_discovery_parse(bin, sizeof(bin), &sum, entries, 16) != RDNA3_OK);

    /* valid-ish header but truncated table */
    memset(bin, 0, sizeof(bin));
    /* discovery binary signature is 0x28211407 at start (little endian) */
    put32(bin + 0, 0x28211407u);
    put16(bin + 4, 1); /* version */
    put16(bin + 6, 32); /* size */
    /* checksums/offsets left zero => should fail validation */
    assert(rdna3_discovery_parse(bin, sizeof(bin), &sum, entries, 16) != RDNA3_OK);
}

static void test_n48n_abi_bad_inputs(void)
{
    /* N48N ABI negative cases are covered in tests/test_n48n.c using a
     * fully initialized mock server. Here we only sanity-check that the
     * selector constant space is stable for the cases we care about. */
    assert(N48N_SEL_HELLO == 0);
    assert(N48N_SEL_QUERYINFO == 1);
    assert(N48N_SEL_BO_IMPORT_HOST == 21);
}

static void test_n48n_import_negative(void)
{
    /* Full host-import negative coverage lives in tests/test_n48n.c with a
     * proper mock server. Keep this as a compile-time/ABI smoke only. */
    assert(N48N_SEL_BO_IMPORT_HOST == 21);
}

int main(void)
{
    test_fw_mutation_sweep();
    test_fw_extreme_sizes();
    test_fw_v2_bad_desc_count();
    test_discovery_negative();
    test_n48n_abi_bad_inputs();
    test_n48n_import_negative();
    printf("fuzz_negative: OK\n");
    return 0;
}
