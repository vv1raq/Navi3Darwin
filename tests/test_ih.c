#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "rdna3_ih.h"

static void put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

int main(void)
{
    uint8_t raw[RDNA3_IH_ENTRY_SIZE] = { 0 };
    put32(raw + 0, 0x80000000u | (0xAu << 24) | (0x34u << 16) |
                   (0x56u << 8) | 0x78u);
    put32(raw + 4, 0x89ABCDEFu);
    put32(raw + 8, 0x80001234u);
    put32(raw + 12, (0x9Au << 16) | 0xBCDEu);
    put32(raw + 16, 0x01020304u);
    put32(raw + 20, 0x11121314u);
    put32(raw + 24, 0x21222324u);
    put32(raw + 28, 0x31323334u);

    RDNA3IHEntry entry;
    assert(rdna3_ih_decode(raw, sizeof(raw), &entry) == 0);
    assert(entry.client_id == 0x78);
    assert(entry.source_id == 0x56);
    assert(entry.ring_id == 0x34);
    assert(entry.vmid == 0xA && entry.vmid_type == 1 && entry.timestamp_type == 1);
    assert(entry.timestamp == 0x123489ABCDEFULL);
    assert(entry.pasid == 0xBCDE && entry.node_id == 0x9A);
    assert(entry.context[0] == 0x01020304u && entry.context[3] == 0x31323334u);
    assert(rdna3_ih_decode(raw, sizeof(raw) - 1, &entry) != 0);
    assert(rdna3_ih_decode(NULL, sizeof(raw), &entry) != 0);
    assert(rdna3_ih_decode(raw, sizeof(raw), NULL) != 0);

    puts("ih: OK");
    return 0;
}
