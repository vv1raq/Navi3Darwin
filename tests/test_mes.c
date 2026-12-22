#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "rdna3_mes.h"
#include "rdna3_discovery.h"

static uint8_t* g_last_dma;
static uint64_t g_last_dma_size;
static uint8_t* g_ring_dma[8];
static uint64_t g_ring_dma_size[8];
static uint32_t g_ring_dma_count;
static uint64_t g_next_iova = 0x2000000;
static uint64_t g_fence_value;
static int g_mes_started;
static uint8_t g_db_bar = 0xFF;
static uint32_t g_db_off;
static uint32_t g_db_writes;
static uint64_t g_last_db_value;
static uint32_t g_last_ring_opcode;
static uint32_t g_last_api_status_dword;
static uint64_t g_last_wb_wptr_at_doorbell;
static uint32_t g_first_ring_opcode;
static uint32_t g_first_api_status_dword;
static uint64_t g_first_db_value;
static uint64_t g_first_wb_wptr_at_doorbell;
static uint8_t g_first_db_bar;
static uint32_t g_first_db_off;
static uint32_t g_capture_ring[RDNA3_MES_API_FRAME_DWORDS];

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
static void mes_mock_complete_ring(uint8_t* dma, uint64_t dma_size, uint64_t v)
{
    if (!dma || dma_size < 8192) return;
    const uint32_t ring_bytes = 4096;
    uint32_t* ring = (uint32_t*)dma;
    uint8_t* wb = dma + ring_bytes;
    uint32_t ring_dwords = ring_bytes / 4;
    uint32_t first = (uint32_t)((v - 128u) % ring_dwords);
    uint32_t second = (first + 64u) % ring_dwords;
    uint32_t op = (ring[first] >> 4) & 0xFFu;
    uint32_t status = 37u;
    if (op == RDNA3_MES_SCH_API_REMOVE_QUEUE) status = 5u;
    else if (op == RDNA3_MES_SCH_API_SET_HW_RESOURCES) status = 50u;
    else if (op == RDNA3_MES_SCH_API_SET_HW_RESOURCES_1) status = 1u;
    else if (op == RDNA3_MES_SCH_API_SET_SCHEDULING_CONFIG) status = 32u;
    else if (op == RDNA3_MES_SCH_API_SET_LOG_BUFFER) status = 6u;
    g_last_ring_opcode = op;
    g_last_api_status_dword = status;
    g_last_wb_wptr_at_doorbell = *(uint64_t*)(void*)(wb + RDNA3_MES_WB_WPTR_OFF);
    if (g_db_writes == 1) {
        g_first_ring_opcode = op;
        g_first_api_status_dword = status;
        g_first_db_value = v;
        g_first_wb_wptr_at_doorbell = g_last_wb_wptr_at_doorbell;
        g_first_db_bar = g_db_bar;
        g_first_db_off = g_db_off;
        memcpy(g_capture_ring, ring + first, sizeof(g_capture_ring));
    }
    uint64_t api_value = (uint64_t)ring[first + status + 2] |
                         ((uint64_t)ring[first + status + 3] << 32);
    uint64_t ring_value = (uint64_t)ring[second + 4] | ((uint64_t)ring[second + 5] << 32);
    *(uint64_t*)(void*)(wb + RDNA3_MES_WB_API_FENCE_OFF) = api_value;
    *(uint64_t*)(void*)(wb + RDNA3_MES_WB_RING_FENCE_OFF) = ring_value;
    ++g_fence_value;
}

static int mw64(void* c, uint8_t b, uint32_t o, uint64_t v) {
    (void)c;
    g_db_bar = b;
    g_db_off = o;
    g_last_db_value = v;
    g_db_writes++;
    /* Select ring buffer whose WB wptr matches the doorbell value.
     * Iterate in reverse so the most recently allocated/used ring wins when
     * multiple rings share the same wptr value. */
    uint8_t* dma = NULL; uint64_t dma_size = 0;
    for (int32_t i = (int32_t)g_ring_dma_count - 1; i >= 0; i--) {
        uint8_t* d = g_ring_dma[i]; uint64_t sz = g_ring_dma_size[i];
        if (!d || sz < 8192) continue;
        uint64_t wb_wptr = *(uint64_t*)(void*)(d + 4096 + RDNA3_MES_WB_WPTR_OFF);
        if (wb_wptr == v) { dma = d; dma_size = sz; break; }
    }
    if (!dma && g_last_dma && g_last_dma_size >= 8192) { dma = g_last_dma; dma_size = g_last_dma_size; }
    mes_mock_complete_ring(dma, dma_size, v);
    return 0;
}
static int da(void* c, uint64_t s, void** op, uint64_t* iova) {
    (void)c; *op = calloc(1, s); *iova = g_next_iova; g_next_iova += (s + 0xFFFFu) & ~0xFFFFull;
    if (s >= 8192) {
        g_last_dma = *op; g_last_dma_size = s;
        if (s == (4096u + RDNA3_MES_WB_SIZE + 4096u) && g_ring_dma_count < 8) {
            g_ring_dma[g_ring_dma_count] = (uint8_t*)*op;
            g_ring_dma_size[g_ring_dma_count] = s;
            g_ring_dma_count++;
        }
    }
    return *op ? 0 : RDNA3_E_NOMEM;
}
static void df(void* c, void* op) {
    (void)c;
    if (op == g_last_dma) { g_last_dma = NULL; g_last_dma_size = 0; }
    for (uint32_t i = 0; i < g_ring_dma_count; i++) {
        if (g_ring_dma[i] == (uint8_t*)op) {
            g_ring_dma[i] = g_ring_dma[g_ring_dma_count - 1];
            g_ring_dma_size[i] = g_ring_dma_size[g_ring_dma_count - 1];
            g_ring_dma[g_ring_dma_count - 1] = NULL;
            g_ring_dma_size[g_ring_dma_count - 1] = 0;
            g_ring_dma_count--;
            break;
        }
    }
    free(op);
}
static void* dc(void* c, void* op) { (void)c; return op; }
static void put32(uint8_t* p, uint32_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24); }

/* ---- firmware model for rdna3_mes_hw_init(): sees only GPU addresses ---- */
#define GPU_BIAS 0x7000000000ull
static struct { uint8_t* cpu; uint64_t gpu; uint32_t pages, maps, unmaps; int kiq_dead;
                uint32_t scratch, version, ops[64], nops; uint64_t done; } fwm;
static int fwm_map(void* x, uint64_t iova, uint32_t n, uint64_t* gpu)
{
    (void)x; (void)iova;
    fwm.cpu = g_last_dma; fwm.pages = n; fwm.maps++;
    fwm.gpu = *gpu = GPU_BIAS;
    return 0;
}
static void fwm_unmap(void* x, uint64_t gpu, uint32_t n)
{ (void)x; assert(gpu == fwm.gpu && n == fwm.pages); fwm.unmaps++; }
static void* at(uint64_t gpu)
{
    assert(gpu >= fwm.gpu && gpu < fwm.gpu + fwm.pages * 4096ull);
    return fwm.cpu + (gpu - fwm.gpu);
}
static uint64_t u64at(const uint32_t* p) { return p[0] | ((uint64_t)p[1] << 32); }
static int fwm_read(void* x, uint8_t b, uint32_t o, uint32_t* v)
{
    (void)x; (void)b; *v = 0;
    if (o == (0xA000u + 0x282Au) * 4u) *v = g_mes_started ? 2u : 1u;
    if (o == (0xA000u + 0x2040u) * 4u) *v = fwm.scratch;
    if (o == (0xA000u + 0x2849u) * 4u) *v = fwm.version;
    return 0;
}
static int fwm_write(void* x, uint8_t b, uint32_t o, uint32_t v)
{
    (void)x; (void)b;
    if (o == (0xA000u + 0x2807u) * 4u && (v & (1u << 2))) g_mes_started = 1;
    if (o == (0xA000u + 0x2040u) * 4u) fwm.scratch = v;
    return 0;
}
static int fwm_doorbell(void* x, uint8_t b, uint32_t o, uint64_t wptr)
{
    (void)x; (void)b;
    if (o == RDNA3_MES_KIQ_DOORBELL_OFFSET) {
        const uint32_t* r = at(GPU_BIAS + 5u * 4096u);
        const uint32_t* mqd = at(u64at(r + 3));
        if (fwm.kiq_dead) return 0;
        assert(wptr == 256 && r[0] == 0xC005A200u && r[2] == RDNA3_MES_DOORBELL_INDEX << 2);
        assert(mqd[0] == 0xC0310800u && u64at(mqd + 136) << 8 == GPU_BIAS);
        assert(r[7] == 0xC0017900u && r[8] == 0xC040u - 0xC000u);
        fwm.scratch = r[9];
    } else if (o == RDNA3_MES_DOORBELL_OFFSET) {
        const uint32_t* ring = at(GPU_BIAS);
        for (; fwm.done < wptr; fwm.done += 64) {
            const uint32_t* f = ring + fwm.done % 1024;
            uint32_t op = (f[0] >> 4) & 0xFF;
            uint32_t st = op == 0 ? 50 : op == 19 ? 1 : 2;
            assert(op == 0 || op == 19 || op == 11);
            if (op == 0) { /* offsets as in union MESAPI_SET_HW_RESOURCES */
                assert(f[1] == 0xFF00 && f[5] == 0xC && f[13] == 2 && f[15] == 0xFC);
                assert(u64at(f + 22) == GPU_BIAS + 2 * 4096);
            }
            if (fwm.nops < 64) fwm.ops[fwm.nops++] = op;
            *(uint64_t*)at(u64at(f + st)) = u64at(f + st + 2);
        }
    }
    return 0;
}

static void test_hw_init(rdna3_core_t* c)
{
    rdna3_hal_t saved = c->hal;
    c->hal.mmio_read32 = fwm_read; c->hal.mmio_write32 = fwm_write;
    c->hal.mmio_write64 = fwm_doorbell;
    c->ip[0].base[1] = 0xA000; c->mmio_size = 512u << 10;
    rdna3_gfx_mapper_t map = { NULL, fwm_map, fwm_unmap };

    rdna3_mes_t m;
    assert(rdna3_mes_probe(c, &m) == RDNA3_OK);
    assert(rdna3_mes_hw_init(c, &m, &map) == RDNA3_E_NOTREADY);
    g_mes_started = 0;
    assert(rdna3_mes_boot_psp(c, &m, 0x3000, 0x5000) == RDNA3_OK);
    fwm.version = 0x70;
    assert(rdna3_mes_hw_init(c, &m, &map) == RDNA3_OK);
    assert(m.running && m.hw_resources_set && m.hw_resources_1_set);
    /* Each command is followed by QUERY_SCHEDULER_STATUS (11). */
    const uint32_t want[] = { 0, 11, 19, 11, 11, 11 };
    assert(fwm.nops == 6 && !memcmp(fwm.ops, want, sizeof(want)));
    for (int i = 0; i < 20; i++) assert(rdna3_mes_set_hw_resources(c, &m) == RDNA3_OK); /* wraps */
    assert(rdna3_mes_hw_init(c, &m, &map) == RDNA3_E_REJECT);
    assert(rdna3_mes_stop(c, &m) == RDNA3_OK && fwm.unmaps == 1);

    /* A silent KIQ: the error is reported and everything is released. */
    assert(rdna3_mes_probe(c, &m) == RDNA3_OK);
    g_mes_started = 0; fwm.kiq_dead = 1; fwm.done = 0;
    assert(rdna3_mes_boot_psp(c, &m, 0x3000, 0x5000) == RDNA3_OK);
    assert(rdna3_mes_hw_init(c, &m, &map) == RDNA3_E_TIMEDOUT);
    assert(!m.running && !m.booted && fwm.unmaps == 2);
    c->hal = saved; c->ip[0].base[1] = 0x3000; g_mes_started = 0;
}

int main(void)
{
    rdna3_hal_t h = {
        .cfg_read16 = cfg_r, .cfg_write16 = cfg_w, .bar_info = bar,
        .mmio_read32 = mr, .mmio_write32 = mw, .mmio_write64 = mw64,
        .dma_alloc = da, .dma_free = df, .dma_cpu = dc
    };
    static rdna3_core_t c;
    assert(rdna3_core_init(&c, &h) == RDNA3_OK);
    assert(rdna3_core_probe(&c) == RDNA3_OK);
    c.ip_valid = 1;
    c.ip_info.numIPs = 3;
    c.ip[0].hwID = RDNA3_HWID_GC;
    c.ip[0].major = 11;
    c.ip[0].numBase = 2;
    c.ip[0].base[0] = 0x2000;
    c.ip[0].base[1] = 0x3000;
    c.ip[1].hwID = RDNA3_HWID_MMHUB;
    c.ip[1].numBase = 2;
    c.ip[1].base[0] = 0x100;
    c.ip[1].base[1] = 0x200;
    c.ip[2].hwID = RDNA3_HWID_OSSSYS;
    c.ip[2].numBase = 2;
    c.ip[2].base[0] = 0x500;
    c.ip[2].base[1] = 0x600;

    /* PSP-loaded MES: only program counters and release; no command queue. */
    {
        rdna3_mes_t m;
        assert(rdna3_mes_probe(&c, &m) == RDNA3_OK);
        assert(rdna3_mes_boot_psp(&c, &m, 0, 0x5000) == RDNA3_E_INVAL);
        g_mes_started = 0;
        assert(rdna3_mes_boot_psp(&c, &m, 0x3000, 0x5000) == RDNA3_OK);
        assert(m.booted && m.kiq_booted && !m.running);
        assert(rdna3_mes_boot_psp(&c, &m, 0x3000, 0x5000) == RDNA3_E_REJECT);
        g_mes_started = 0;
    }

    test_hw_init(&c);

    static rdna3_mes_t mes;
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

    /* SET_HW_RESOURCES must fail on incomplete initialization. */
    {
        static rdna3_mes_t bad;
        memset(&bad, 0, sizeof(bad));
        bad.mes_fw_slot = bad.mes_data_slot = bad.mes_ring_slot = 0xFFFFFFFFu;
        assert(rdna3_mes_set_hw_resources(&c, &bad) == RDNA3_E_NOTREADY);
        assert(rdna3_mes_build_set_hw_resources(&c, &bad, packet) == RDNA3_E_NOTREADY);
    }

    assert(rdna3_mes_init_ring(&c, &mes, 4096) == RDNA3_OK);
    /* Ring layout includes a driver-owned scheduler context page. */
    assert(mes.mes_sch_ctx_iova == mes.mes_ring_iova + mes.mes_ring_size + RDNA3_MES_WB_SIZE);

    /* SET_HW_RESOURCES packet layout (verified driver data only). */
    memset(packet, 0xAA, sizeof(packet));
    assert(rdna3_mes_build_set_hw_resources(&c, &mes, packet) == RDNA3_E_NOTREADY); /* no doorbell yet */
    assert(rdna3_mes_set_doorbell(&mes, 2, RDNA3_MES_DOORBELL_OFFSET) == RDNA3_OK);
    assert(rdna3_mes_build_set_hw_resources(&c, &mes, packet) == RDNA3_OK);
    assert(packet[0] == (1u | (RDNA3_MES_SCH_API_SET_HW_RESOURCES << 4) | (64u << 12)));
    assert(packet[1] == 0 && packet[2] == 0 && packet[3] == 0 && packet[4] == 0); /* vmid/gds/paging */
    assert(packet[22] == (uint32_t)mes.mes_sch_ctx_iova);
    assert(packet[23] == (uint32_t)(mes.mes_sch_ctx_iova >> 32));
    {
        uint64_t qf = mes.mes_ring_iova + mes.mes_ring_size + RDNA3_MES_WB_RING_FENCE_OFF;
        assert(packet[24] == (uint32_t)qf && packet[25] == (uint32_t)(qf >> 32));
    }
    /* GC/MMHUB/OSSSYS bases copied from IP discovery. */
    assert(packet[26] == 0x2000 && packet[27] == 0x3000);
    assert(packet[34] == 0x100 && packet[35] == 0x200);
    assert(packet[42] == 0x500 && packet[43] == 0x600);
    /* api_status left zero for mes_submit_wait() to fill. */
    assert(packet[50] == 0 && packet[51] == 0 && packet[52] == 0 && packet[53] == 0);
    assert(packet[54] == ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 6) | (1u << 10)));
    assert(packet[55] == 50u);

    /* A failed re-init must not leave a stale slot handle behind. */
    assert(rdna3_mes_set_doorbell(&mes, 0, 0) == RDNA3_E_INVAL);
    mes.doorbell_configured = 0; /* keep state explicit for the next init */
    assert(rdna3_mes_init_ring(&c, &mes, RDNA3_DMA_MAX_SIZE) == RDNA3_E_INVAL);
    assert(mes.mes_ring_slot == 0xFFFFFFFFu && mes.mes_ring_iova == 0 && mes.mes_ring_size == 0);
    assert(mes.mes_sch_ctx_iova == 0 && mes.hw_resources_set == 0);
    assert(rdna3_mes_init_ring(&c, &mes, 4096) == RDNA3_OK);
    assert(rdna3_mes_add_queue(&c, &mes, NULL, &q) == RDNA3_E_NOTREADY);
    assert(rdna3_mes_start(&c, &mes) == RDNA3_E_NOTREADY);
    assert(rdna3_mes_set_doorbell(&mes, 2, RDNA3_MES_DOORBELL_OFFSET + 4u) == RDNA3_E_INVAL);
    assert(rdna3_mes_set_doorbell(&mes, 2, RDNA3_MES_DOORBELL_OFFSET) == RDNA3_OK);

    /* start() boots pipe 0 then sends SET_HW_RESOURCES. */
    g_db_writes = 0;
    g_first_ring_opcode = 0xFFFFFFFFu;
    g_first_db_value = 0;
    g_first_wb_wptr_at_doorbell = 0;
    assert(rdna3_mes_start(&c, &mes) == RDNA3_OK);
    assert(mes.booted && mes.running && mes.hw_resources_set == 1);
    /* Doorbell/ring order: WB wptr was visible before doorbell write, doorbell rang value == wptr. */
    assert(g_db_writes >= 1);
    assert(g_first_ring_opcode == RDNA3_MES_SCH_API_SET_HW_RESOURCES);
    assert(g_first_api_status_dword == 50u);
    assert(g_first_db_bar == 2 && g_first_db_off == RDNA3_MES_DOORBELL_OFFSET);
    assert(g_first_wb_wptr_at_doorbell == g_first_db_value);
    assert(g_first_wb_wptr_at_doorbell == 128u); /* 2 frames * 64 dwords */
    /* Captured ring packet matches SET_HW_RESOURCES layout. */
    assert(g_capture_ring[0] == (1u | (RDNA3_MES_SCH_API_SET_HW_RESOURCES << 4) | (64u << 12)));
    assert(g_capture_ring[26] == 0x2000 && g_capture_ring[34] == 0x100 && g_capture_ring[42] == 0x500);
    {
        uint64_t qf = mes.mes_ring_iova + mes.mes_ring_size + RDNA3_MES_WB_RING_FENCE_OFF;
        uint64_t pkt_qf = (uint64_t)g_capture_ring[24] | ((uint64_t)g_capture_ring[25] << 32);
        assert(pkt_qf == qf);
    }

    /* SET_HW_RESOURCES cannot be submitted when not booted/running. */
    {
        static rdna3_mes_t nr;
        nr = mes;
        nr.running = 0;
        assert(rdna3_mes_set_hw_resources(&c, &nr) == RDNA3_E_NOTREADY);
        nr = mes;
        nr.booted = 0;
        nr.running = 0;
        assert(rdna3_mes_set_hw_resources(&c, &nr) == RDNA3_E_NOTREADY);
    }

    /* Queue parameters come from user space: MQD / wptr / page table must be real DMA slots. */
    uint32_t mqd_slot, wptr_slot;
    uint64_t mqd_iova, wptr_iova;
    assert(rdna3_dma_alloc(&c, 4096, &mqd_slot, &mqd_iova) == RDNA3_OK);
    assert(rdna3_dma_alloc(&c, 4096, &wptr_slot, &wptr_iova) == RDNA3_OK);

    /* Registered GMC GPUVM context (VMID 4): page_table_iova must be this VM's root. */
    static rdna3_gmc_t gmc;
    memset(&gmc, 0, sizeof(gmc));
    gmc.ready = 1;
    assert(rdna3_vm_pt_init(&c, &gmc.vm[3]) == RDNA3_OK); /* VMID 4 */
    uint64_t pt_iova = gmc.vm[3].tables[0].iova;
    assert(pt_iova != 0);

    rdna3_mes_queue_t uq = {
        .queue_type = RDNA3_MES_QUEUE_COMPUTE,
        .pipe_id = 2, .queue_id = 3, .doorbell_index = 0x1238,
        .mqd_iova = mqd_iova, .wptr_iova = wptr_iova + 8,
        .page_table_iova = pt_iova, .vmid = 4
    };
    rdna3_mes_queue_t bad;

    /* GMC context must be ready and the VMID must be a registered GPUVM context. */
    {
        static rdna3_gmc_t not_ready;
        memset(&not_ready, 0, sizeof(not_ready));
        assert(rdna3_mes_add_queue(&c, &mes, &not_ready, &uq) == RDNA3_E_NOTREADY);
    }
    bad = uq; bad.vmid = 0;                                  assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.vmid = 16;                                 assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.vmid = 2;                                  /* valid range but not registered */
    assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);

    /* page_table_iova must match the registered VM root (foreign slot is rejected). */
    {
        uint32_t foreign_slot; uint64_t foreign_iova;
        assert(rdna3_dma_alloc(&c, 4096, &foreign_slot, &foreign_iova) == RDNA3_OK);
        bad = uq; bad.page_table_iova = foreign_iova;       /* valid DMA slot, wrong VM root */
        assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
        assert(rdna3_dma_free(&c, foreign_slot) == RDNA3_OK);
    }
    {
        /* Another VM's registered root is also foreign for this VMID. */
        assert(rdna3_vm_pt_init(&c, &gmc.vm[0]) == RDNA3_OK); /* VMID 1 */
        bad = uq; bad.page_table_iova = gmc.vm[0].tables[0].iova;
        assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    }

    /* arbitrary addresses that are not inside any allocation */
    bad = uq; bad.mqd_iova = 0x400000000ULL;                 assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.wptr_iova = 0x500000008ULL;                assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.page_table_iova = 0x600001000ULL;          assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    /* wrap-around */
    bad = uq; bad.mqd_iova = 0xFFFFFFFFFFFFFFFCULL;          assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    /* range runs past the end of its slot */
    bad = uq; bad.mqd_iova = mqd_iova + 8;                   assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    /* the driver's own MES ring is off limits */
    bad = uq; bad.wptr_iova = mes.mes_ring_iova + 16;        assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.mqd_iova = mes.mes_fw_iova;                assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    /* the three objects must not overlap */
    bad = uq; bad.wptr_iova = mqd_iova + 8;                  assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    {
        /* page table overlap check uses a valid owned slot so the root-identity check passes. */
        uint32_t pt2_slot; uint64_t pt2_iova;
        assert(rdna3_dma_alloc(&c, 4096, &pt2_slot, &pt2_iova) == RDNA3_OK);
        gmc.vm[3].tables[0].iova = mqd_iova;                 /* force overlap case */
        bad = uq; bad.page_table_iova = mqd_iova;
        assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
        gmc.vm[3].tables[0].iova = pt_iova;
        assert(rdna3_dma_free(&c, pt2_slot) == RDNA3_OK);
    }
    /* pipe/queue out of range, bad type */
    bad = uq; bad.pipe_id = RDNA3_MES_MAX_PIPES;             assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.queue_type = RDNA3_MES_QUEUE_GFX; bad.pipe_id = 2;
                                                            assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.queue_type = RDNA3_MES_QUEUE_GFX; bad.queue_id = 2;
                                                            assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.queue_id = RDNA3_MES_MAX_HW_QUEUES;        assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.queue_type = (rdna3_mes_queue_type_t)99;   assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    /* doorbell: aligned, inside the BAR, not the MES ring's */
    bad = uq; bad.doorbell_index = 0x1234;                   assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.doorbell_index = 2u << 20;                 assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.doorbell_index = 0xFFFFFFF8u;              assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
    bad = uq; bad.doorbell_index = RDNA3_MES_DOORBELL_OFFSET; assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_REJECT);
    assert(mes.compute_mapped == 0);                          /* nothing leaked through */

    assert(rdna3_mes_add_queue(&c, &mes, &gmc, &uq) == RDNA3_OK);
    assert(rdna3_dma_free(&c, mqd_slot) == RDNA3_E_REJECT);
    assert(rdna3_dma_free(&c, wptr_slot) == RDNA3_E_REJECT);
    /* The page-table root is owned by the GMC VM context, not a user DMA slot: it is never
     * reachable through FreeDMA and is authenticated by identity (vm->tables[0].iova). */
    assert(g_db_bar == 2 && g_db_off == RDNA3_MES_DOORBELL_OFFSET);
    assert(mes.compute_mapped == 1);
    assert(mes.queues[0].vmid == 4);
    assert(mes.queues[0].page_table_iova == pt_iova);
    assert(rdna3_mes_add_queue(&c, &mes, &gmc, &uq) == RDNA3_E_REJECT); /* duplicate queue */
    bad = uq; bad.pipe_id = 1;                               /* second queue, same doorbell */
    assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_REJECT); /* double-map doorbell */
    assert(rdna3_mes_remove_queue(&c, &mes, RDNA3_MES_QUEUE_COMPUTE, 9, 9) == RDNA3_E_NOENT); /* remove non-existent */
    assert(rdna3_mes_remove_queue(&c, &mes, RDNA3_MES_QUEUE_COMPUTE, 2, 3) == RDNA3_OK);
    assert(mes.compute_mapped == 0);
    assert(rdna3_dma_free(&c, mqd_slot) == RDNA3_OK);
    assert(rdna3_dma_free(&c, wptr_slot) == RDNA3_OK);

    /* GFX queue uses the same registered VM context (type-specific packet field). */
    {
        rdna3_mes_queue_t gq = {
            .queue_type = RDNA3_MES_QUEUE_GFX,
            .pipe_id = 0, .queue_id = 1, .doorbell_index = 0x1240,
            .mqd_iova = mqd_iova, .wptr_iova = wptr_iova + 8,
            .page_table_iova = pt_iova, .vmid = 4
        };
        /* Re-alloc slots consumed by the previous case. */
        assert(rdna3_dma_alloc(&c, 4096, &mqd_slot, &mqd_iova) == RDNA3_OK);
        assert(rdna3_dma_alloc(&c, 4096, &wptr_slot, &wptr_iova) == RDNA3_OK);
        gq.mqd_iova = mqd_iova; gq.wptr_iova = wptr_iova + 8;
        /* rebuild VM root to a fresh DMA slot */
        rdna3_vm_pt_fini(&c, &gmc.vm[3]);
        assert(rdna3_vm_pt_init(&c, &gmc.vm[3]) == RDNA3_OK);
        gq.page_table_iova = gmc.vm[3].tables[0].iova;
        assert(rdna3_mes_add_queue(&c, &mes, &gmc, &gq) == RDNA3_OK);
        assert(mes.gfx_mapped == 1);
        assert(mes.queues[0].vmid == 4);
        assert(mes.queues[0].type == RDNA3_MES_QUEUE_GFX);
        assert(rdna3_mes_remove_queue(&c, &mes, RDNA3_MES_QUEUE_GFX, 0, 1) == RDNA3_OK);
        assert(mes.gfx_mapped == 0);
        /* remove non-existent after removal */
        assert(rdna3_mes_remove_queue(&c, &mes, RDNA3_MES_QUEUE_GFX, 0, 1) == RDNA3_E_NOENT);
        assert(rdna3_dma_free(&c, mqd_slot) == RDNA3_OK);
        assert(rdna3_dma_free(&c, wptr_slot) == RDNA3_OK);
    }


    /* ---- new features: VMID masks, scheduler MQD, log buffer, scheduling config, hw_resources_1, KIQ ---- */

    /* VMID mask programming from GMC. */
    static rdna3_mes_t mes2;
    assert(rdna3_mes_probe(&c, &mes2) == RDNA3_OK);
    /* simulate loaded fw state for builder-only tests */
    mes2.ready = 1;
    mes2.mes_ring_slot = mes.mes_ring_slot; /* reuse not needed; will init own ring */
    mes2.mes_ring_slot = 0xFFFFFFFFu;
    assert(rdna3_mes_configure_vmid_masks(&mes2, &gmc) == RDNA3_OK);
    assert(mes2.vmid_mask_gfxhub == ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7)));
    assert(mes2.vmid_mask_mmhub == mes2.vmid_mask_gfxhub);
    assert(mes2.paging_vmid == 0);

    /* Fresh MES instance for end-to-end new-feature tests. */
    static rdna3_mes_t mes3;
    assert(rdna3_mes_probe(&c, &mes3) == RDNA3_OK);
    uint32_t fw_slot2; uint64_t fw_iova2;
    assert(rdna3_dma_alloc(&c, 4096, &fw_slot2, &fw_iova2) == RDNA3_OK);
    void* fw2_opaque = NULL;
    assert(rdna3_dma_get(&c, fw_slot2, &fw2_opaque) == RDNA3_OK);
    uint8_t* fw2 = (uint8_t*)dc(NULL, fw2_opaque);
    put32(fw2, 104); put32(fw2 + 4, 72); put32(fw2 + 8, 1);
    put32(fw2 + 32, 0x1234); put32(fw2 + 36, 16); put32(fw2 + 40, 72);
    put32(fw2 + 44, 0x5678); put32(fw2 + 48, 16); put32(fw2 + 52, 88);
    put32(fw2 + 56, 0x3000); put32(fw2 + 64, 0x4000);
    memcpy(fw2 + 72, "abcdefghijklmnop", 16);
    memcpy(fw2 + 88, "ponmlkjihgfedcba", 16);
    assert(rdna3_mes_load_fw(&c, &mes3, fw_slot2, 104) == RDNA3_OK);
    assert(rdna3_mes_init_ring(&c, &mes3, 4096) == RDNA3_OK);
    assert(rdna3_mes_init_kiq_ring(&c, &mes3, 4096) == RDNA3_OK);
    assert(mes3.kiq_ready == 1);
    assert(mes3.kiq_ring_slot != 0xFFFFFFFFu);
    assert(mes3.kiq_sch_ctx_iova == mes3.kiq_ring_iova + mes3.kiq_ring_size + RDNA3_MES_WB_SIZE);
    assert(rdna3_mes_set_doorbell(&mes3, 2, RDNA3_MES_DOORBELL_OFFSET) == RDNA3_OK);
    assert(rdna3_mes_set_kiq_doorbell(&mes3, 2, RDNA3_MES_KIQ_DOORBELL_OFFSET) == RDNA3_OK);

    /* Scheduler MQD and log buffer. */
    assert(rdna3_mes_init_scheduler_mqd(&c, &mes3) == RDNA3_OK);
    assert(mes3.schq_initialized && mes3.schq_mqd_iova && mes3.schq_mqd_size == RDNA3_MES_SCHQ_MQD_SIZE);
    assert(rdna3_mes_init_log_buffer(&c, &mes3, RDNA3_MES_LOG_DEFAULT_SIZE) == RDNA3_OK);
    assert(mes3.log_iova && mes3.log_size == RDNA3_MES_LOG_DEFAULT_SIZE);

    /* Configure VMID masks from GMC before start. */
    assert(rdna3_mes_configure_vmid_masks(&mes3, &gmc) == RDNA3_OK);

    /* SET_HW_RESOURCES packet should carry masks now. */
    memset(packet, 0, sizeof(packet));
    assert(rdna3_mes_build_set_hw_resources(&c, &mes3, packet) == RDNA3_OK);
    assert(packet[1] == mes3.vmid_mask_mmhub);
    assert(packet[2] == mes3.vmid_mask_gfxhub);
    assert(packet[4] == 0); /* paging_vmid */

    /* Boot (pipe 0 + pipe 1). */
    g_mes_started = 0;
    g_db_writes = 0;
    g_first_ring_opcode = 0xFFFFFFFFu;
    g_first_db_value = 0;
    g_first_wb_wptr_at_doorbell = 0;
    assert(rdna3_mes_start(&c, &mes3) == RDNA3_OK);
    assert(mes3.booted && mes3.running);
    assert(mes3.kiq_booted && mes3.kiq_running);
    assert(mes3.hw_resources_set);

    /* SET_SCHEDULING_CONFIG */
    memset(packet, 0, sizeof(packet));
    assert(rdna3_mes_build_set_scheduling_config(&mes3, packet) == RDNA3_OK);
    assert(packet[0] == (1u | (RDNA3_MES_SCH_API_SET_SCHEDULING_CONFIG << 4) | (64u << 12)));
    assert(packet[31] == 10u);
    assert(rdna3_mes_set_scheduling_config(&c, &mes3) == RDNA3_OK);
    assert(mes3.scheduling_config_set == 1);

    /* SET_HW_RESOURCES_1 */
    memset(packet, 0, sizeof(packet));
    assert(rdna3_mes_build_set_hw_resources_1(&c, &mes3, packet) == RDNA3_OK);
    assert(packet[0] == (1u | (RDNA3_MES_SCH_API_SET_HW_RESOURCES_1 << 4) | (64u << 12)));
    assert(packet[7] == 1u);
    assert(packet[10] == RDNA3_MES_SCHQ_MQD_SIZE);
    {
        uint64_t addr = (uint64_t)packet[8] | ((uint64_t)packet[9] << 32);
        assert(addr == mes3.schq_mqd_iova);
    }
    assert(rdna3_mes_set_hw_resources_1(&c, &mes3) == RDNA3_OK);
    assert(mes3.hw_resources_1_set == 1);

    /* SET_LOG_BUFFER + readback */
    memset(packet, 0, sizeof(packet));
    assert(rdna3_mes_build_set_log_buffer(&mes3, packet) == RDNA3_OK);
    assert(packet[0] == (1u | (RDNA3_MES_SCH_API_SET_LOG_BUFFER << 4) | (64u << 12)));
    {
        uint64_t addr = (uint64_t)packet[2] | ((uint64_t)packet[3] << 32);
        assert(addr == mes3.log_iova);
        assert(packet[4] > 0);
    }
    assert(rdna3_mes_set_log_buffer(&c, &mes3) == RDNA3_OK);
    assert(mes3.log_enabled == 1);
    {
        uint8_t buf[64] = {0};
        uint32_t got = 0;
        assert(rdna3_mes_read_log(&c, &mes3, buf, sizeof(buf), &got) == RDNA3_OK);
        assert(got == sizeof(buf));
    }

    /* Per-process queue management: remove_queues_for_vmid + queue_count. */
    {
        uint32_t qslot_mqd, qslot_wptr; uint64_t qmqd_iova, qwptr_iova;
        assert(rdna3_dma_alloc(&c, 4096, &qslot_mqd, &qmqd_iova) == RDNA3_OK);
        assert(rdna3_dma_alloc(&c, 4096, &qslot_wptr, &qwptr_iova) == RDNA3_OK);
        rdna3_mes_queue_t q1 = {
            .queue_type = RDNA3_MES_QUEUE_GFX,
            .pipe_id = 0, .queue_id = 0, .doorbell_index = 0x200,
            .mqd_iova = qmqd_iova, .wptr_iova = qwptr_iova + 8,
            .page_table_iova = gmc.vm[0].tables[0].iova, .vmid = 1
        };
        rdna3_mes_queue_t q2 = q1;
        q2.queue_id = 1; q2.doorbell_index = 0x208;
        /* make q2 use different wptr slot to avoid overlap? wptr is in same slot but different offset is fine if non-overlapping with mqd; easier use other offsets */
        q2.wptr_iova = qwptr_iova + 16;
        assert(rdna3_mes_add_queue(&c, &mes3, &gmc, &q1) == RDNA3_OK);
        assert(rdna3_mes_add_queue(&c, &mes3, &gmc, &q2) == RDNA3_OK);
        uint32_t qcount = 0;
        assert(rdna3_mes_queue_count(&mes3, &qcount) == RDNA3_OK);
        assert(qcount == 2);
        assert(rdna3_mes_remove_queues_for_vmid(&c, &mes3, 1) == RDNA3_OK);
        assert(rdna3_mes_queue_count(&mes3, &qcount) == RDNA3_OK);
        assert(qcount == 0);
        assert(rdna3_mes_remove_queues_for_vmid(&c, &mes3, 1) == RDNA3_E_NOENT);
        assert(rdna3_dma_free(&c, qslot_mqd) == RDNA3_OK);
        assert(rdna3_dma_free(&c, qslot_wptr) == RDNA3_OK);
    }

    assert(rdna3_mes_stop(&c, &mes3) == RDNA3_OK);

    rdna3_vm_pt_fini(&c, &gmc.vm[0]);
    rdna3_vm_pt_fini(&c, &gmc.vm[3]);
    assert(rdna3_mes_stop(&c, &mes) == RDNA3_OK);
    rdna3_core_shutdown(&c);
    puts("mes: OK");
    return 0;
}
