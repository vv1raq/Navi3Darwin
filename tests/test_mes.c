#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "rdna3_mes.h"
#include "rdna3_discovery.h"

static uint8_t* g_last_dma;
static uint64_t g_last_dma_size;
static uint64_t g_next_iova = 0x2000000;
static uint64_t g_fence_value;
static int g_mes_started;
static uint8_t g_db_bar = 0xFF;
static uint32_t g_db_off;
static int cfg_r(void* c, uint16_t o, uint16_t* v) { (void)c; if (o == 0) *v = 0x1002; else if (o == 2) *v = 0x747E; else *v = 0; return 0; }
static int cfg_w(void* c, uint16_t o, uint16_t v) { (void)c; (void)o; (void)v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) { (void)c; if (i == 5) { *idx = 5; *sz = 512u << 10; *t = 0; return 0; } if (i == 2) { *idx = 2; *sz = 2u << 20; *t = 0; return 0; } if (i == 0) { *idx = 0; *sz = 16ull << 30; *t = 0; return 0; } return -1; }
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) {
    (void)c; (void)b;
    if (o == (0x3000u + 0x282Au) * 4u) *v = g_mes_started ? 2u : 1u;
    else *v = 0;
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c; (void)b;
    if (o == (0x3000u + 0x2807u) * 4u && (v & (1u << 2))) g_mes_started = 1;
    return 0;
}
static int mw64(void* c, uint8_t b, uint32_t o, uint64_t v) {
    (void)c;
    g_db_bar = b;
    g_db_off = o;
    if (g_last_dma && g_last_dma_size >= 8192) {
        uint32_t* ring = (uint32_t*)g_last_dma;
        uint8_t* wb = g_last_dma + g_last_dma_size - 4096;
        uint32_t ring_dwords = (uint32_t)((g_last_dma_size - 4096) / 4);
        uint32_t first = (uint32_t)((v - 128u) % ring_dwords);
        uint32_t second = (first + 64u) % ring_dwords;
        uint32_t status = (((ring[first] >> 4) & 0xFFu) == 3u) ? 5u : 37u;
        uint64_t api_value = (uint64_t)ring[first + status + 2] |
                             ((uint64_t)ring[first + status + 3] << 32);
        uint64_t ring_value = (uint64_t)ring[second + 3] | ((uint64_t)ring[second + 4] << 32);
        *(uint64_t*)(void*)(wb + RDNA3_MES_WB_API_FENCE_OFF) = api_value;
        *(uint64_t*)(void*)(wb + RDNA3_MES_WB_RING_FENCE_OFF) = ring_value;
        ++g_fence_value;
    }
    return 0;
}
static int da(void* c, uint64_t s, void** op, uint64_t* iova) { (void)c; *op = calloc(1, s); *iova = g_next_iova; g_next_iova += (s + 0xFFFFu) & ~0xFFFFull; if (s >= 8192) { g_last_dma = *op; g_last_dma_size = s; } return *op ? 0 : RDNA3_E_NOMEM; }
static void df(void* c, void* op) { (void)c; if (op == g_last_dma) { g_last_dma = NULL; g_last_dma_size = 0; } free(op); }
static void* dc(void* c, void* op) { (void)c; return op; }
static void put32(uint8_t* p, uint32_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24); }

int main(void)
{
    rdna3_hal_t h = {
        .cfg_read16 = cfg_r, .cfg_write16 = cfg_w, .bar_info = bar,
        .mmio_read32 = mr, .mmio_write32 = mw, .mmio_write64 = mw64,
        .dma_alloc = da, .dma_free = df, .dma_cpu = dc
    };
    rdna3_core_t c;
    assert(rdna3_core_init(&c, &h) == RDNA3_OK);
    assert(rdna3_core_probe(&c) == RDNA3_OK);
    c.ip_valid = 1;
    c.ip_info.numIPs = 1;
    c.ip[0].hwID = RDNA3_HWID_GC;
    c.ip[0].major = 11;
    c.ip[0].numBase = 2;
    c.ip[0].base[0] = 0x2000;
    c.ip[0].base[1] = 0x3000;

    rdna3_mes_t mes;
    assert(rdna3_mes_probe(&c, &mes) == RDNA3_OK);
    uint32_t fw_slot; uint64_t fw_iova;
    assert(rdna3_dma_alloc(&c, 4096, &fw_slot, &fw_iova) == RDNA3_OK);
    void* fw_opaque = NULL;
    assert(rdna3_dma_get(&c, fw_slot, &fw_opaque) == RDNA3_OK);
    uint8_t* fw = (uint8_t*)dc(NULL, fw_opaque);
    put32(fw, 104); put32(fw + 4, 72); put32(fw + 8, 1); /* MES fw v1.0 */
    put32(fw + 32, 0x1234); /* MES ucode version */
    put32(fw + 36, 16); put32(fw + 40, 72);
    put32(fw + 44, 0x5678); /* MES data version */
    put32(fw + 48, 16); put32(fw + 52, 88);
    put32(fw + 56, 0x3000); /* ucode start address */
    put32(fw + 64, 0x4000); /* data start address */
    memcpy(fw + 72, "abcdefghijklmnop", 16);
    memcpy(fw + 88, "ponmlkjihgfedcba", 16);
    assert(rdna3_mes_load_fw(&c, &mes, fw_slot, 104) == RDNA3_OK);
    assert(mes.mes_fw_size == 16 && mes.mes_data_size == 16);
    assert(mes.mes_uc_start_addr == 0x3000 && mes.mes_data_start_addr == 0x4000);

    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    rdna3_mes_queue_t q = {
        .queue_type = RDNA3_MES_QUEUE_COMPUTE,
        .pipe_id = 2, .queue_id = 3, .doorbell_index = 0x1234,
        .mqd_iova = 0x400000000ULL, .wptr_iova = 0x500000008ULL,
        .page_table_iova = 0x600001000ULL, .vmid = 4
    };
    assert(rdna3_mes_build_add_queue(&mes, &q, packet) == RDNA3_OK);
    assert(packet[0] == (1u | (2u << 4) | (64u << 12)));
    assert(packet[16] == 0 && packet[17] == 1 && packet[18] == 0x1234);
    assert(packet[19] == 0 && packet[20] == 4); /* MQD address */
    assert(packet[21] == 8 && packet[22] == 5); /* wptr address */
    assert(packet[27] == RDNA3_MES_QUEUE_COMPUTE);
    assert(packet[36] == (4u << 1));
    assert(packet[48] == 2 && packet[49] == 3); /* pipe / queue IDs */
    assert(rdna3_mes_build_add_queue(&mes, &(rdna3_mes_queue_t){.queue_type = 99}, packet) == RDNA3_E_INVAL);

    assert(rdna3_mes_init_ring(&c, &mes, 4096) == RDNA3_OK);
    /* A failed re-init must not leave a stale slot handle behind. */
    assert(rdna3_mes_init_ring(&c, &mes, RDNA3_DMA_MAX_SIZE) == RDNA3_E_INVAL);
    assert(mes.mes_ring_slot == 0xFFFFFFFFu && mes.mes_ring_iova == 0 && mes.mes_ring_size == 0);
    assert(rdna3_mes_init_ring(&c, &mes, 4096) == RDNA3_OK);
    assert(rdna3_mes_add_queue(&c, &mes, &q) == RDNA3_E_NOTREADY);
    assert(rdna3_mes_start(&c, &mes) == RDNA3_E_NOTREADY);
    assert(rdna3_mes_set_doorbell(&mes, 2, RDNA3_MES_DOORBELL_OFFSET + 4u) == RDNA3_E_INVAL);
    assert(rdna3_mes_set_doorbell(&mes, 2, RDNA3_MES_DOORBELL_OFFSET) == RDNA3_OK);
    assert(rdna3_mes_start(&c, &mes) == RDNA3_OK);
    assert(mes.booted && mes.running);

    /* Queue parameters come from user space: MQD / wptr / page table must be real DMA slots. */
    uint32_t mqd_slot, wptr_slot, pt_slot;
    uint64_t mqd_iova, wptr_iova, pt_iova;
    assert(rdna3_dma_alloc(&c, 4096, &mqd_slot, &mqd_iova) == RDNA3_OK);
    assert(rdna3_dma_alloc(&c, 4096, &wptr_slot, &wptr_iova) == RDNA3_OK);
    assert(rdna3_dma_alloc(&c, 4096, &pt_slot, &pt_iova) == RDNA3_OK);
    (void)mqd_slot; (void)pt_slot;
    rdna3_mes_queue_t uq = {
        .queue_type = RDNA3_MES_QUEUE_COMPUTE,
        .pipe_id = 2, .queue_id = 3, .doorbell_index = 0x1238,
        .mqd_iova = mqd_iova, .wptr_iova = wptr_iova + 8,
        .page_table_iova = pt_iova, .vmid = 4
    };
    rdna3_mes_queue_t bad;

    /* arbitrary addresses that are not inside any allocation */
    bad = uq; bad.mqd_iova = 0x400000000ULL;                 assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.wptr_iova = 0x500000008ULL;                assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.page_table_iova = 0x600001000ULL;          assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    /* wrap-around */
    bad = uq; bad.mqd_iova = 0xFFFFFFFFFFFFFFFCULL;          assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    /* range runs past the end of its slot */
    bad = uq; bad.mqd_iova = mqd_iova + 8;                   assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    /* the driver's own MES ring is off limits */
    bad = uq; bad.wptr_iova = mes.mes_ring_iova + 16;        assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.mqd_iova = mes.mes_fw_iova;                assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    /* the three objects must not overlap */
    bad = uq; bad.wptr_iova = mqd_iova + 8;                  assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.page_table_iova = mqd_iova;                assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    /* VMID 0 is the kernel's, pipe/queue out of range, bad type */
    bad = uq; bad.vmid = 0;                                  assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.vmid = 16;                                 assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.pipe_id = RDNA3_MES_MAX_PIPES;             assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.queue_type = RDNA3_MES_QUEUE_GFX; bad.pipe_id = 2;
                                                            assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.queue_type = RDNA3_MES_QUEUE_GFX; bad.queue_id = 2;
                                                            assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.queue_id = RDNA3_MES_MAX_HW_QUEUES;        assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.queue_type = (rdna3_mes_queue_type_t)99;   assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    /* doorbell: aligned, inside the BAR, not the MES ring's */
    bad = uq; bad.doorbell_index = 0x1234;                   assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.doorbell_index = 2u << 20;                 assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.doorbell_index = 0xFFFFFFF8u;              assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.doorbell_index = RDNA3_MES_DOORBELL_OFFSET; assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_REJECT);
    assert(mes.compute_mapped == 0);                          /* nothing leaked through */

    assert(rdna3_mes_add_queue(&c, &mes, &uq) == RDNA3_OK);
    assert(rdna3_dma_free(&c, mqd_slot) == RDNA3_E_REJECT);
    assert(rdna3_dma_free(&c, wptr_slot) == RDNA3_E_REJECT);
    assert(rdna3_dma_free(&c, pt_slot) == RDNA3_E_REJECT);
    assert(g_db_bar == 2 && g_db_off == RDNA3_MES_DOORBELL_OFFSET);
    assert(mes.compute_mapped == 1);
    assert(rdna3_mes_add_queue(&c, &mes, &uq) == RDNA3_E_REJECT);
    bad = uq; bad.pipe_id = 1;                               /* second queue, same doorbell */
    assert(rdna3_mes_add_queue(&c, &mes, &bad) == RDNA3_E_REJECT);
    assert(rdna3_mes_remove_queue(&c, &mes, RDNA3_MES_QUEUE_COMPUTE, 2, 3) == RDNA3_OK);
    assert(mes.compute_mapped == 0);
    assert(rdna3_dma_free(&c, mqd_slot) == RDNA3_OK);
    assert(rdna3_dma_free(&c, wptr_slot) == RDNA3_OK);
    assert(rdna3_dma_free(&c, pt_slot) == RDNA3_OK);

    assert(rdna3_mes_stop(&c, &mes) == RDNA3_OK);
    rdna3_core_shutdown(&c);
    puts("mes: OK");
    return 0;
}
