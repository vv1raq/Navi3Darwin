#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "rdna3_mes.h"
#include "rdna3_discovery.h"

static int cfg_r(void* c, uint16_t o, uint16_t* v) { (void)c; if (o == 0) *v = 0x1002; else if (o == 2) *v = 0x747E; else *v = 0; return 0; }
static int cfg_w(void* c, uint16_t o, uint16_t v) { (void)c; (void)o; (void)v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) { (void)c; if (i == 5) { *idx = 5; *sz = 512u << 10; *t = 0; return 0; } if (i == 2) { *idx = 2; *sz = 2u << 20; *t = 0; return 0; } if (i == 0) { *idx = 0; *sz = 16ull << 30; *t = 0; return 0; } return -1; }
static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) { (void)c; (void)b; (void)o; *v = 0; return 0; }
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) { (void)c; (void)b; (void)o; (void)v; return 0; }
static int da(void* c, uint64_t s, void** op, uint64_t* iova) { (void)c; *op = calloc(1, s); *iova = 0x2000000; return *op ? 0 : RDNA3_E_NOMEM; }
static void df(void* c, void* op) { (void)c; free(op); }
static void* dc(void* c, void* op) { (void)c; return op; }

int main(void)
{
    rdna3_hal_t h = {
        .cfg_read16 = cfg_r, .cfg_write16 = cfg_w, .bar_info = bar,
        .mmio_read32 = mr, .mmio_write32 = mw, .dma_alloc = da, .dma_free = df,
        .dma_cpu = dc
    };
    rdna3_core_t c;
    assert(rdna3_core_init(&c, &h) == RDNA3_OK);
    assert(rdna3_core_probe(&c) == RDNA3_OK);
    c.ip_valid = 1;
    c.ip_info.numIPs = 1;
    c.ip[0].hwID = RDNA3_HWID_GC;
    c.ip[0].major = 11;
    c.ip[0].minor = 0;
    c.ip[0].numBase = 1;
    c.ip[0].base[0] = 0x2000;

    rdna3_mes_t mes;
    assert(rdna3_mes_probe(&c, &mes) == RDNA3_OK);
    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    rdna3_mes_queue_t q = {
        .queue_type = RDNA3_MES_QUEUE_COMPUTE,
        .pipe_id = 2, .queue_id = 3, .doorbell_index = 0x1234,
        .mqd_iova = 0x400000001ULL, .wptr_iova = 0x500000002ULL,
        .page_table_iova = 0x600000003ULL, .vmid = 4
    };
    assert(rdna3_mes_build_add_queue(&mes, &q, packet) == RDNA3_E_UNSUPP);
    mes.ready = 1;
    assert(rdna3_mes_build_add_queue(&mes, &q, packet) == RDNA3_OK);
    assert(packet[0] == 1 && packet[1] == 0 && packet[2] == 64);
    assert(packet[3] == 2 && packet[4] == 3 && packet[5] == 0x1234);
    assert(packet[6] == 1 && packet[7] == 4);
    assert(packet[13] == RDNA3_MES_QUEUE_COMPUTE && packet[14] == 1);
    assert(rdna3_mes_build_add_queue(&mes, &(rdna3_mes_queue_t){.queue_type = 99}, packet) == RDNA3_E_INVAL);
    assert(rdna3_mes_init_ring(&c, &mes, 4096) == RDNA3_OK);
    assert(rdna3_mes_add_queue(&c, &mes, &q) == RDNA3_E_UNSUPP);
    assert(rdna3_mes_remove_queue(&c, &mes, RDNA3_MES_QUEUE_COMPUTE, 2, 3) == RDNA3_E_UNSUPP);

    rdna3_mes_stop(&c, &mes);
    rdna3_core_shutdown(&c);
    puts("mes: OK");
    return 0;
}
