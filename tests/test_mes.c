#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "rdna3_mes.h"
#include "rdna3_discovery.h"
#include "rdna3_gmc_regs.h"

static uint64_t g_next_iova = 0x2000000;
static int g_mes_started;
static int g_tlb_ack_mode; /* when set, mmio reads return 1 to satisfy TLB SEM/ACK polls */

static int cfg_r(void* c, uint16_t o, uint16_t* v) { (void)c; if (o == 0) *v = 0x1002; else if (o == 2) *v = 0x747E; else *v = 0; return 0; }
static int cfg_w(void* c, uint16_t o, uint16_t v) { (void)c; (void)o; (void)v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) { (void)c; if (i == 5) { *idx = 5; *sz = 512u << 10; *t = 0; return 0; } if (i == 2) { *idx = 2; *sz = 2u << 20; *t = 0; return 0; } if (i == 0) { *idx = 0; *sz = 16ull << 30; *t = 0; return 0; } return -1; }
static struct { uint8_t* cpu; uint64_t iova, size; } g_dma[64];
static int da(void* c, uint64_t s, void** op, uint64_t* iova) {
    (void)c; *op = calloc(1, s); *iova = g_next_iova; g_next_iova += (s + 0xFFFFu) & ~0xFFFFull;
    for (int i = 0; *op && i < 64; i++)
        if (!g_dma[i].cpu) { g_dma[i].cpu = *op; g_dma[i].iova = *iova; g_dma[i].size = s; break; }
    return *op ? 0 : RDNA3_E_NOMEM;
}
static void df(void* c, void* op) {
    (void)c;
    for (int i = 0; i < 64; i++) if (g_dma[i].cpu == op) g_dma[i].cpu = NULL;
    free(op);
}
static void* dc(void* c, void* op) { (void)c; return op; }
static void put32(uint8_t* p, uint32_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24); }

/* ---- firmware model: sees only GPU addresses, through a mock GART ---- */
#define GPU_BIAS 0x7000000000ull
/* Deliberately not 64 KB aligned, to exercise the data alignment. */
#define GPU_STRIDE 0x1001000ull
static struct { uint8_t* cpu; uint64_t gpu; uint32_t pages; } g_gart[32];
static struct { uint32_t maps, unmaps, next; int kiq_dead, fail_map_at;
                uint32_t scratch, version, ops[64], nops; uint64_t done, queue_gpu;
                uint64_t ic[2], md[2], pc[2]; uint32_t pipe, primed[2];
                uint32_t last[64]; } fwm; /* last: newest non-QUERY frame */

static int fwm_map(void* x, uint64_t iova, uint32_t n, uint64_t* gpu)
{
    (void)x;
    if (fwm.fail_map_at && (int)fwm.maps + 1 == fwm.fail_map_at) return RDNA3_E_NOSPC;
    for (int i = 0; i < 32; i++) {
        if (g_gart[i].cpu) continue;
        for (int j = 0; j < 64; j++)
            if (g_dma[j].cpu && g_dma[j].iova == iova && g_dma[j].size >= n * 4096ull) {
                g_gart[i].cpu = g_dma[j].cpu; g_gart[i].pages = n;
                g_gart[i].gpu = *gpu = GPU_BIAS + fwm.next++ * GPU_STRIDE;
                fwm.maps++;
                return 0;
            }
    }
    return RDNA3_E_NOENT;
}
static void fwm_unmap(void* x, uint64_t gpu, uint32_t n)
{
    (void)x;
    for (int i = 0; i < 32; i++)
        if (g_gart[i].cpu && g_gart[i].gpu == gpu && g_gart[i].pages == n) {
            g_gart[i].cpu = NULL; fwm.unmaps++; return;
        }
    assert(!"unmap of an unknown range");
}
static void* at(uint64_t gpu)
{
    for (int i = 0; i < 32; i++)
        if (g_gart[i].cpu && gpu >= g_gart[i].gpu && gpu < g_gart[i].gpu + g_gart[i].pages * 4096ull)
            return g_gart[i].cpu + (gpu - g_gart[i].gpu);
    assert(!"unmapped GPU address");
    return NULL;
}
static uint64_t u64at(const uint32_t* p) { return p[0] | ((uint64_t)p[1] << 32); }
static int fwm_read(void* x, uint8_t b, uint32_t o, uint32_t* v)
{
    (void)x; (void)b; *v = 0;
    if (o == (0xA000u + 0x282Au) * 4u) *v = g_mes_started ? 2u : 1u;
    if (o == (0xA000u + 0x2040u) * 4u) *v = fwm.scratch;
    if (o == (0xA000u + 0x2849u) * 4u) *v = fwm.version;
    if (g_tlb_ack_mode) *v = 0x00FFFFFFu; /* non-0xFFFFFFFF value with ACK/SEM bits set */
    return 0;
}
static void lo(uint64_t* r, uint32_t v) { *r = (*r & ~0xFFFFFFFFull) | v; }
static void hi(uint64_t* r, uint32_t v) { *r = (*r & 0xFFFFFFFFull) | ((uint64_t)v << 32); }
static int fwm_write(void* x, uint8_t b, uint32_t o, uint32_t v)
{
    (void)x; (void)b;
    const uint32_t reg = o / 4u - 0xA000u;
    if (reg == 0x0900u) fwm.pipe = v & 1u;
    if (reg == 0x2807u && (v & (1u << 2))) g_mes_started = 1;
    if (reg == 0x2040u) fwm.scratch = v;
    if (reg == 0x5850u) lo(&fwm.ic[fwm.pipe], v);
    if (reg == 0x5851u) hi(&fwm.ic[fwm.pipe], v);
    if (reg == 0x5854u) lo(&fwm.md[fwm.pipe], v);
    if (reg == 0x5855u) hi(&fwm.md[fwm.pipe], v);
    if (reg == 0x2800u) lo(&fwm.pc[fwm.pipe], v);
    if (reg == 0x2820u && (v & (1u << 4))) fwm.primed[fwm.pipe] = 1;
    return 0;
}
static int fwm_doorbell(void* x, uint8_t b, uint32_t o, uint64_t wptr)
{
    (void)x; (void)b;
    if (o == RDNA3_MES_KIQ_DOORBELL_OFFSET) {
        /* The queue block is the newest mapping; its KIQ ring is page 5. */
        const uint32_t* r = at(fwm.queue_gpu = GPU_BIAS + (fwm.next - 1u) * GPU_STRIDE);
        r += 5u * 1024u;
        const uint32_t* mqd = at(u64at(r + 3));
        if (fwm.kiq_dead) return 0;
        assert(wptr == 256 && r[0] == 0xC005A200u && r[2] == RDNA3_MES_DOORBELL_INDEX << 2);
        assert(mqd[0] == 0xC0310800u && u64at(mqd + 136) << 8 == fwm.queue_gpu);
        assert(r[7] == 0xC0017900u && r[8] == 0xC040u - 0xC000u);
        fwm.scratch = r[9];
        fwm.done = 0;
    } else if (o == RDNA3_MES_DOORBELL_OFFSET) {
        const uint32_t* ring = at(fwm.queue_gpu);
        for (; fwm.done < wptr; fwm.done += 64) {
            const uint32_t* f = ring + fwm.done % 1024;
            uint32_t op = (f[0] >> 4) & 0xFF;
            uint32_t st = 37;
            if (op == RDNA3_MES_SCH_API_SET_HW_RESOURCES) st = 50;
            else if (op == RDNA3_MES_SCH_API_SET_HW_RESOURCES_1) st = 1;
            else if (op == RDNA3_MES_SCH_API_QUERY_SCHEDULER_STATUS) st = 2;
            else if (op == RDNA3_MES_SCH_API_REMOVE_QUEUE) st = 5;
            else if (op == RDNA3_MES_SCH_API_SET_SCHEDULING_CONFIG) st = 32;
            else if (op == RDNA3_MES_SCH_API_SET_LOG_BUFFER) st = 6;
            else if (op == RDNA3_MES_SCH_API_SUSPEND) st = 7;
            else if (op == RDNA3_MES_SCH_API_RESUME) st = 4;
            if (op != RDNA3_MES_SCH_API_QUERY_SCHEDULER_STATUS) memcpy(fwm.last, f, sizeof(fwm.last));
            if (op == 0) { /* offsets as in union MESAPI_SET_HW_RESOURCES */
                assert(f[1] == 0xFF00 && f[5] == 0xC && f[13] == 2 && f[15] == 0xFC);
                assert(u64at(f + 22) == fwm.queue_gpu + 2 * 4096);
            }
            if (fwm.nops < 64) fwm.ops[fwm.nops++] = op;
            *(uint64_t*)at(u64at(f + st)) = u64at(f + st + 2);
        }
    }
    return 0;
}

static void fwm_reset(void)
{
    memset(&fwm, 0, sizeof(fwm));
    fwm.version = 0x70;
    g_mes_started = 0;
}

/* Upload a MES v1.0 image and stage it for one pipe. */
static void stage_fw(rdna3_core_t* c, rdna3_mes_t* m, uint32_t pipe)
{
    uint32_t slot; uint64_t iova; void* op = NULL;
    assert(rdna3_dma_alloc(c, 4096, &slot, &iova) == RDNA3_OK);
    assert(rdna3_dma_get(c, slot, &op) == RDNA3_OK);
    uint8_t* fw = op;
    put32(fw, 104); put32(fw + 4, 72); put32(fw + 8, 1);
    put32(fw + 32, 0x1234); put32(fw + 36, 16); put32(fw + 40, 72);
    put32(fw + 44, 0x5678); put32(fw + 48, 16); put32(fw + 52, 88);
    put32(fw + 56, pipe ? 0x5000 : 0x3000); put32(fw + 64, 0x4000);
    memcpy(fw + 72, pipe ? "KIQKIQKIQKIQKIQ!" : "abcdefghijklmnop", 16);
    memcpy(fw + 88, pipe ? "kiqkiqkiqkiqkiq!" : "ponmlkjihgfedcba", 16);
    assert(rdna3_mes_load_fw(c, m, pipe, slot, 104) == RDNA3_OK);
    assert(rdna3_dma_free(c, slot) == RDNA3_OK);
}

static void test_direct_start(rdna3_core_t* c)
{
    const rdna3_gfx_mapper_t map = { NULL, fwm_map, fwm_unmap };
    rdna3_mes_t m;
    assert(rdna3_mes_probe(c, &m) == RDNA3_OK);
    fwm_reset();
    stage_fw(c, &m, RDNA3_MES_PIPE_SCH);
    assert(rdna3_mes_start(c, &m, &map) == RDNA3_E_NOTREADY); /* no KIQ image */
    stage_fw(c, &m, RDNA3_MES_PIPE_KIQ);
    assert(rdna3_mes_start(c, &m, &map) == RDNA3_OK);
    assert(m.booted && m.running && m.hw_resources_set && m.hw_resources_1_set);
    /* Each pipe got its own image and start address; only the second load primes. */
    for (uint32_t p = 0; p < 2; p++) {
        assert(fwm.ic[p] == m.fw[p].gpu && fwm.md[p] == m.fw[p].data_gpu);
        assert(!(fwm.md[p] & 0xFFFFu));
        assert(!memcmp(at(fwm.ic[p]), p ? "KIQKIQKIQKIQKIQ!" : "abcdefghijklmnop", 16));
        assert(!memcmp(at(fwm.md[p]), p ? "kiqkiqkiqkiqkiq!" : "ponmlkjihgfedcba", 16));
    }
    assert(fwm.pc[0] == 0x3000 >> 2 && fwm.pc[1] == 0x5000 >> 2);
    assert(!fwm.primed[0] && fwm.primed[1]);
    assert(rdna3_mes_start(c, &m, &map) == RDNA3_E_REJECT);
    assert(rdna3_mes_load_fw(c, &m, 0, 0, 104) == RDNA3_E_REJECT);
    assert(rdna3_mes_stop(c, &m) == RDNA3_OK);
    assert(fwm.maps == 5 && fwm.unmaps == 5);

    /* Silent KIQ, and a GART failure on each mapping: nothing stays allocated or mapped. */
    for (int fail = 0; fail <= 5; fail++) {
        assert(rdna3_mes_probe(c, &m) == RDNA3_OK);
        fwm_reset(); fwm.kiq_dead = !fail; fwm.fail_map_at = fail;
        stage_fw(c, &m, 0); stage_fw(c, &m, 1);
        assert(rdna3_mes_start(c, &m, &map) == (fail ? RDNA3_E_NOSPC : RDNA3_E_TIMEDOUT));
        assert(!m.running && !m.booted && !m.ready && fwm.maps == fwm.unmaps);
    }
}

static void test_psp_hw_init(rdna3_core_t* c)
{
    rdna3_gfx_mapper_t map = { NULL, fwm_map, fwm_unmap };
    rdna3_mes_t m;
    assert(rdna3_mes_probe(c, &m) == RDNA3_OK);
    fwm_reset();
    assert(rdna3_mes_hw_init(c, &m, &map) == RDNA3_E_NOTREADY);
    assert(rdna3_mes_boot_psp(c, &m, 0x3000, 0x5000) == RDNA3_OK);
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
    fwm_reset(); fwm.kiq_dead = 1;
    assert(rdna3_mes_boot_psp(c, &m, 0x3000, 0x5000) == RDNA3_OK);
    assert(rdna3_mes_hw_init(c, &m, &map) == RDNA3_E_TIMEDOUT);
    assert(!m.running && !m.booted && fwm.unmaps == 1);
}

int main(void)
{
    rdna3_hal_t h = {
        .cfg_read16 = cfg_r, .cfg_write16 = cfg_w, .bar_info = bar,
        .mmio_read32 = fwm_read, .mmio_write32 = fwm_write, .mmio_write64 = fwm_doorbell,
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
    c.ip[0].base[1] = 0xA000; c.mmio_size = 512u << 10;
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

    test_psp_hw_init(&c);
    test_direct_start(&c);

    static rdna3_mes_t mes;
    const rdna3_gfx_mapper_t map = { NULL, fwm_map, fwm_unmap };
    assert(rdna3_mes_probe(&c, &mes) == RDNA3_OK);
    fwm_reset();
    stage_fw(&c, &mes, RDNA3_MES_PIPE_SCH);
    stage_fw(&c, &mes, RDNA3_MES_PIPE_KIQ);
    assert(mes.fw[0].size == 16 && mes.fw[0].data_size == 16);
    assert(mes.fw[0].uc_start == 0x3000 && mes.fw[0].data_start == 0x4000);
    assert(mes.fw[1].uc_start == 0x5000);

    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    rdna3_mes_queue_t q = {
        .queue_type = RDNA3_MES_QUEUE_COMPUTE,
        .pipe_id = 2, .queue_id = 3, .doorbell_index = 0x1238,
        .mqd_iova = 0x400000000ULL, .wptr_iova = 0x500000008ULL,
        .page_table_iova = 0x600001000ULL, .vmid = 4
    };
    const rdna3_mes_queue_hw_t hw = {
        .mqd_gpu = 0x400000000ULL, .wptr_gpu = 0x500000008ULL,
        .page_table_base = 0x600001007ULL, .process_ctx_gpu = 0x700002000ULL,
        .gang_ctx_gpu = 0x800003000ULL, .va_end = 0xFFFFFFFFFULL, .vm_context_cntl = 0xABCD
    };
    assert(rdna3_mes_build_add_queue(&mes, &q, &hw, packet) == RDNA3_OK);
    assert(packet[0] == (1u | (2u << 4) | (64u << 12)));
    /* union MESAPI__ADD_QUEUE offsets */
    assert(u64at(packet + 2) == 0x600001007ULL);
    assert(u64at(packet + 4) == 0 && u64at(packet + 6) == 0xFFFFFFFFFULL);
    assert(u64at(packet + 8) == 100000 && u64at(packet + 12) == 10000);
    assert(u64at(packet + 10) == 0x700002000ULL && u64at(packet + 14) == 0x800003000ULL);
    assert(packet[16] == 1 && packet[17] == 1 && packet[18] == 0x1238 / 4);
    assert(u64at(packet + 19) == 0x400000000ULL && u64at(packet + 21) == 0x500000008ULL);
    assert(packet[27] == RDNA3_MES_QUEUE_COMPUTE);
    assert(packet[35] == 0xABCD && packet[36] == 0);
    assert(rdna3_mes_build_add_queue(&mes, &q, &(rdna3_mes_queue_hw_t){0}, packet) == RDNA3_E_INVAL);

    /* SET_HW_RESOURCES must fail on incomplete initialization. */
    {
        static rdna3_mes_t bad;
        memset(&bad, 0, sizeof(bad));
        bad.mes_ring_slot = 0xFFFFFFFFu;
        assert(rdna3_mes_set_hw_resources(&c, &bad) == RDNA3_E_NOTREADY);
        assert(rdna3_mes_build_set_hw_resources(&c, &bad, packet) == RDNA3_E_NOTREADY);
    }
    assert(rdna3_mes_add_queue(&c, &mes, NULL, &q) == RDNA3_E_NOTREADY);
    assert(rdna3_mes_start(&c, &mes, &map) == RDNA3_OK);

    /* SET_HW_RESOURCES packet layout; every address is a GART address. */
    memset(packet, 0xAA, sizeof(packet));
    assert(rdna3_mes_build_set_hw_resources(&c, &mes, packet) == RDNA3_OK);
    assert(packet[0] == (1u | (RDNA3_MES_SCH_API_SET_HW_RESOURCES << 4) | (64u << 12)));
    assert(packet[1] == 0xFF00 && packet[2] == 0xFF00 && packet[3] == 0 && packet[4] == 0);
    assert(u64at(packet + 22) == mes.mes_ring_gpu + mes.mes_ring_size + RDNA3_MES_WB_SIZE);
    assert(u64at(packet + 24) == mes.mes_ring_gpu + mes.mes_ring_size + RDNA3_MES_WB_RING_FENCE_OFF);
    /* GC/MMHUB/OSSSYS bases copied from IP discovery. */
    assert(packet[26] == 0x2000 && packet[27] == 0xA000);
    assert(packet[34] == 0x100 && packet[35] == 0x200);
    assert(packet[42] == 0x500 && packet[43] == 0x600);
    assert(packet[50] == 0 && packet[51] == 0 && packet[52] == 0 && packet[53] == 0);
    assert(packet[54] == ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 6) | (1u << 10)));
    assert(packet[55] == 50u);

    /* SET_HW_RESOURCES cannot be submitted when not booted/running. */
    {
        static rdna3_mes_t nr;
        nr = mes;
        nr.running = 0;
        assert(rdna3_mes_set_hw_resources(&c, &nr) == RDNA3_E_NOTREADY);
        nr.booted = 0;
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
    gmc.vm_context_cntl = 0x00BEEF07u;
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
    bad = uq; bad.mqd_iova = mes.fw[0].iova;                assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_INVAL);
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
    bad = uq; bad.doorbell_index = RDNA3_MES_KIQ_DOORBELL_OFFSET; assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_REJECT);
    assert(mes.compute_mapped == 0);                          /* nothing leaked through */

    const uint32_t maps_before = fwm.maps, unmaps_before = fwm.unmaps;
    assert(rdna3_mes_add_queue(&c, &mes, &gmc, &uq) == RDNA3_OK);
    assert(fwm.maps == maps_before + 2);
    /* MES sees GART addresses of the user's pages and the flagged physical VM root. */
    {
        void *mqd_cpu = NULL, *wptr_cpu = NULL;
        assert(rdna3_dma_get(&c, mqd_slot, &mqd_cpu) == RDNA3_OK);
        assert(rdna3_dma_get(&c, wptr_slot, &wptr_cpu) == RDNA3_OK);
        assert(at(u64at(fwm.last + 19)) == mqd_cpu);
        assert(at(u64at(fwm.last + 21)) == (uint8_t*)wptr_cpu + 8);
        assert(u64at(fwm.last + 19) != uq.mqd_iova);
        assert(u64at(fwm.last + 2) ==
               (pt_iova | RDNA3_PTE_VALID | RDNA3_PTE_SYSTEM | RDNA3_PTE_SNOOPED));
        assert(u64at(fwm.last + 10) == mes.mes_ring_gpu + (10 + 3) * 4096ull); /* VMID 4 */
        assert(u64at(fwm.last + 14) == mes.mes_ring_gpu + (10 + 7) * 4096ull); /* slot 0 */
        assert(fwm.last[18] == 0x1238 / 4 && fwm.last[35] == 0x00BEEF07u);
    }
    const uint64_t gang = u64at(fwm.last + 14);
    assert(rdna3_mes_queue_suspend(&c, &mes, RDNA3_MES_QUEUE_COMPUTE, 2, 3, 0) == RDNA3_OK);
    assert(u64at(fwm.last + 2) == gang && fwm.last[11] == 0x1238 / 4 && fwm.last[6] == 1);
    assert(rdna3_mes_queue_resume(&c, &mes, RDNA3_MES_QUEUE_COMPUTE, 2, 3, 0) == RDNA3_OK);
    assert(u64at(fwm.last + 2) == gang && fwm.last[8] == 0x1238 / 4);
    assert(rdna3_dma_free(&c, mqd_slot) == RDNA3_E_REJECT);
    assert(rdna3_dma_free(&c, wptr_slot) == RDNA3_E_REJECT);
    /* The page-table root is owned by the GMC VM context, not a user DMA slot: it is never
     * reachable through FreeDMA and is authenticated by identity (vm->tables[0].iova). */
    assert(mes.compute_mapped == 1);
    assert(mes.queues[0].vmid == 4);
    assert(mes.queues[0].page_table_iova == pt_iova);
    assert(rdna3_mes_add_queue(&c, &mes, &gmc, &uq) == RDNA3_E_REJECT); /* duplicate queue */
    bad = uq; bad.pipe_id = 1;                               /* second queue, same doorbell */
    assert(rdna3_mes_add_queue(&c, &mes, &gmc, &bad) == RDNA3_E_REJECT); /* double-map doorbell */
    assert(rdna3_mes_remove_queue(&c, &mes, RDNA3_MES_QUEUE_COMPUTE, 9, 9) == RDNA3_E_NOENT); /* remove non-existent */
    assert(rdna3_mes_remove_queue(&c, &mes, RDNA3_MES_QUEUE_COMPUTE, 2, 3) == RDNA3_OK);
    assert(u64at(fwm.last + 2) == gang && fwm.last[1] == 0x1238 / 4);
    assert(fwm.unmaps == unmaps_before + 2);
    assert(mes.compute_mapped == 0);

    /* A failed second mapping leaves no mapping or pin behind. */
    fwm.fail_map_at = (int)fwm.maps + 2;
    assert(rdna3_mes_add_queue(&c, &mes, &gmc, &uq) == RDNA3_E_NOSPC);
    assert(fwm.maps - maps_before == fwm.unmaps - unmaps_before);
    fwm.fail_map_at = 0;

    /* A reserved (CREATED) record is not overwritten by another queue. */
    assert(rdna3_mes_queue_create(&mes, RDNA3_MES_QUEUE_COMPUTE, 1, 1, 4, 0) == RDNA3_OK);
    assert(rdna3_mes_add_queue(&c, &mes, &gmc, &uq) == RDNA3_OK);
    assert(mes.queues[0].state == RDNA3_MES_QSTATE_CREATED && mes.queues[1].used);
    assert(rdna3_mes_remove_queue(&c, &mes, RDNA3_MES_QUEUE_COMPUTE, 2, 3) == RDNA3_OK);
    assert(rdna3_mes_queue_destroy(&c, &mes, RDNA3_MES_QUEUE_COMPUTE, 1, 1, 0) == RDNA3_OK);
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

    assert(rdna3_mes_stop(&c, &mes) == RDNA3_OK);

    /* VMID mask programming from GMC. */
    static rdna3_mes_t mes2;
    assert(rdna3_mes_probe(&c, &mes2) == RDNA3_OK);
    assert(rdna3_mes_configure_vmid_masks(&mes2, &gmc) == RDNA3_OK);
    assert(mes2.vmid_mask_gfxhub == 0xFFu);
    assert(mes2.vmid_mask_mmhub == mes2.vmid_mask_gfxhub);
    assert(mes2.paging_vmid == 0);

    /* HW_RESOURCES_1 version gating test. */
    {
        static rdna3_mes_t mes_ver;
        assert(rdna3_mes_probe(&c, &mes_ver) == RDNA3_OK);
        /* Not ready -> unsupported */
        assert(rdna3_mes_hw_resources_1_supported(&mes_ver) == 0);
        mes_ver.ready = 1;
        mes_ver.schq_initialized = 1;
        mes_ver.schq_mqd_gpu = 0x1000;
        mes_ver.schq_mqd_size = RDNA3_MES_SCHQ_MQD_SIZE;
        /* Version < 0x52 -> unsupported */
        mes_ver.sched_version = 0x51;
        assert(rdna3_mes_hw_resources_1_supported(&mes_ver) == 0);
        /* Version >= 0x52 -> supported */
        mes_ver.sched_version = 0x52;
        assert(rdna3_mes_hw_resources_1_supported(&mes_ver) == 1);
        mes_ver.sched_version = 0x70;
        assert(rdna3_mes_hw_resources_1_supported(&mes_ver) == 1);
        /* Missing schq_mqd_gpu -> unsupported */
        mes_ver.schq_mqd_gpu = 0;
        assert(rdna3_mes_hw_resources_1_supported(&mes_ver) == 0);
    }

    /* Fresh MES instance for the optional API commands. */
    static rdna3_mes_t mes3;
    assert(rdna3_mes_probe(&c, &mes3) == RDNA3_OK);
    fwm_reset();
    stage_fw(&c, &mes3, RDNA3_MES_PIPE_SCH);
    stage_fw(&c, &mes3, RDNA3_MES_PIPE_KIQ);
    assert(rdna3_mes_start(&c, &mes3, &map) == RDNA3_OK);

    /* Scheduler MQD and log buffer. */
    assert(rdna3_mes_init_scheduler_mqd(&c, &mes3) == RDNA3_OK);
    assert(mes3.schq_initialized && mes3.schq_mqd_iova && mes3.schq_mqd_gpu && mes3.schq_mqd_size == RDNA3_MES_SCHQ_MQD_SIZE);
    assert(mes3.schq_mqd_gpu != mes3.schq_mqd_iova); /* GART mapping must be different from IOVA */
    assert(rdna3_mes_init_log_buffer(&c, &mes3, RDNA3_MES_LOG_DEFAULT_SIZE) == RDNA3_OK);
    assert(mes3.log_iova && mes3.log_gpu && mes3.log_size == RDNA3_MES_LOG_DEFAULT_SIZE);
    assert(mes3.log_gpu != mes3.log_iova); /* GART mapping must be different from IOVA */

    assert(rdna3_mes_configure_vmid_masks(&mes3, &gmc) == RDNA3_OK);
    memset(packet, 0, sizeof(packet));
    assert(rdna3_mes_build_set_hw_resources(&c, &mes3, packet) == RDNA3_OK);
    assert(packet[1] == mes3.vmid_mask_mmhub);
    assert(packet[2] == mes3.vmid_mask_gfxhub);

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
        assert(addr == mes3.schq_mqd_gpu); /* GART address, not IOVA */
        assert(addr != mes3.schq_mqd_iova);
    }
    assert(mes3.hw_resources_1_set == 1);

    /* SET_LOG_BUFFER + readback */
    memset(packet, 0, sizeof(packet));
    assert(rdna3_mes_build_set_log_buffer(&mes3, packet) == RDNA3_OK);
    assert(packet[0] == (1u | (RDNA3_MES_SCH_API_SET_LOG_BUFFER << 4) | (64u << 12)));
    {
        uint64_t addr = (uint64_t)packet[2] | ((uint64_t)packet[3] << 32);
        assert(addr == mes3.log_gpu); /* GART address, not IOVA */
        assert(addr != mes3.log_iova);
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
        assert(rdna3_mes_add_queue(&c, &mes3, &gmc, &q1) == RDNA3_OK);
        assert(rdna3_mes_stop(&c, &mes3) == RDNA3_OK);
        assert(fwm.maps == fwm.unmaps);
        assert(rdna3_dma_free(&c, qslot_mqd) == RDNA3_OK);
        assert(rdna3_dma_free(&c, qslot_wptr) == RDNA3_OK);
    }

    assert(rdna3_mes_stop(&c, &mes3) == RDNA3_OK);

    /* ---- lifecycle/ownership/TLB/log negative cases ---- */
    {
        static rdna3_mes_t lm;
        rdna3_gmc_t lgmc;
        memset(&lgmc, 0, sizeof(lgmc));
        lgmc.ready = 1;
        lgmc.vm_context_cntl = 0x1234;
        assert(rdna3_vm_pt_init(&c, &lgmc.vm[0]) == RDNA3_OK); /* VMID 1 */
        assert(rdna3_mes_probe(&c, &lm) == RDNA3_OK);
        fwm_reset();
        stage_fw(&c, &lm, RDNA3_MES_PIPE_SCH);
        stage_fw(&c, &lm, RDNA3_MES_PIPE_KIQ);
        assert(rdna3_mes_start(&c, &lm, &map) == RDNA3_OK);
        (void)rdna3_mes_configure_vmid_masks(&lm, &lgmc);

        uint32_t mqd_slot2=0,wptr_slot2=0; uint64_t mqd2=0,wptr2=0;
        assert(rdna3_dma_alloc(&c, 4096, &mqd_slot2, &mqd2) == RDNA3_OK);
        assert(rdna3_dma_alloc(&c, 4096, &wptr_slot2, &wptr2) == RDNA3_OK);
        rdna3_mes_queue_t ql = {
            .queue_type = RDNA3_MES_QUEUE_COMPUTE,
            .pipe_id = 0, .queue_id = 1, .doorbell_index = 0x300,
            .mqd_iova = mqd2, .wptr_iova = wptr2 + 8,
            .page_table_iova = lgmc.vm[0].tables[0].iova, .vmid = 1,
            .pasid = 42
        };

        /* create/map/submit(unmap)/destroy */
        assert(rdna3_mes_queue_create(&lm, RDNA3_MES_QUEUE_COMPUTE, 0, 1, 1, 42) == RDNA3_OK);
        assert(rdna3_mes_queue_map(&c, &lm, &lgmc, &ql, 42) == RDNA3_OK);
        /* wrong owner */
        assert(rdna3_mes_queue_suspend(&c, &lm, RDNA3_MES_QUEUE_COMPUTE, 0, 1, 99) == RDNA3_E_REJECT);
        assert(rdna3_mes_queue_resume(&c, &lm, RDNA3_MES_QUEUE_COMPUTE, 0, 1, 99) == RDNA3_E_REJECT);
        assert(rdna3_mes_queue_unmap(&c, &lm, RDNA3_MES_QUEUE_COMPUTE, 0, 1, 99) == RDNA3_E_REJECT);
        /* suspend/resume ok */
        assert(rdna3_mes_queue_suspend(&c, &lm, RDNA3_MES_QUEUE_COMPUTE, 0, 1, 42) == RDNA3_OK);
        assert(rdna3_mes_queue_resume(&c, &lm, RDNA3_MES_QUEUE_COMPUTE, 0, 1, 42) == RDNA3_OK);
        assert(rdna3_mes_queue_unmap(&c, &lm, RDNA3_MES_QUEUE_COMPUTE, 0, 1, 42) == RDNA3_OK);
        /* double unmap / use-after-destroy */
        assert(rdna3_mes_queue_unmap(&c, &lm, RDNA3_MES_QUEUE_COMPUTE, 0, 1, 42) == RDNA3_E_NOTREADY);
        assert(rdna3_mes_queue_destroy(&c, &lm, RDNA3_MES_QUEUE_COMPUTE, 0, 1, 42) == RDNA3_OK);
        assert(rdna3_mes_queue_destroy(&c, &lm, RDNA3_MES_QUEUE_COMPUTE, 0, 1, 42) == RDNA3_E_NOENT);
        assert(rdna3_mes_queue_suspend(&c, &lm, RDNA3_MES_QUEUE_COMPUTE, 0, 1, 42) == RDNA3_E_NOENT);

        /* TLB invalidation for MES VMID (VMID 1 -> HW VMID 8). */
        lgmc.hub[RDNA3_HUB_GFX].regs = rdna3_regs_gc_11_0_0;
        lgmc.hub[RDNA3_HUB_MM].regs  = rdna3_regs_mmhub_3_0_0;
        lgmc.hub[RDNA3_HUB_GFX].base[0] = 0x1000;
        lgmc.hub[RDNA3_HUB_MM].base[0]  = 0x2000;
        lm.gmc = &lgmc;
        g_tlb_ack_mode = 1;
        assert(rdna3_mes_queue_create(&lm, RDNA3_MES_QUEUE_COMPUTE, 0, 2, 1, 77) == RDNA3_OK);
        ql.queue_id = 2; ql.doorbell_index = 0x308; ql.pasid = 77;
        assert(rdna3_mes_queue_map(&c, &lm, &lgmc, &ql, 77) == RDNA3_OK);
        assert(rdna3_mes_queue_unmap(&c, &lm, RDNA3_MES_QUEUE_COMPUTE, 0, 2, 77) == RDNA3_OK); /* triggers TLB flush */
        assert(rdna3_mes_queue_destroy(&c, &lm, RDNA3_MES_QUEUE_COMPUTE, 0, 2, 77) == RDNA3_OK);
        g_tlb_ack_mode = 0;

        /* close/owner cleanup */
        assert(rdna3_mes_queue_create(&lm, RDNA3_MES_QUEUE_COMPUTE, 0, 3, 1, 88) == RDNA3_OK);
        ql.queue_id = 3; ql.doorbell_index = 0x310; ql.pasid = 88;
        assert(rdna3_mes_queue_map(&c, &lm, &lgmc, &ql, 88) == RDNA3_OK);
        assert(rdna3_mes_remove_queues_for_owner(&c, &lm, 88) == RDNA3_OK);
        assert(rdna3_mes_queue_count(&lm, &(uint32_t){0}) == RDNA3_OK);

        /* log drain / IRQ / overflow / partial / wrap */
        assert(rdna3_mes_init_log_buffer(&c, &lm, RDNA3_MES_LOG_DEFAULT_SIZE) == RDNA3_OK);
        /* fabricate log header+entries in DMA slot */
        {
            void* op = NULL;
            assert(rdna3_dma_get(&c, lm.log_slot, &op) == RDNA3_OK);
            uint8_t* cpu = (uint8_t*)c.hal.dma_cpu(c.hal.ctx, op);
            memset(cpu, 0, lm.log_size);
            /* header: first_free_entry_index=2, wraparound_count=1 */
            put32(cpu + 0, 2); /* first_free_entry_index */
            put32(cpu + 4, 1); /* wraparound_count */
            /* entry 0 valid */
            put32(cpu + 32 + 0, 1);  /* seq */
            put32(cpu + 32 + 4, 2);  /* op */
            /* entry 1 partial/zero-ish but with seq -> treated as valid */
            put32(cpu + 32 + 32 + 0, 2);
            put32(cpu + 32 + 32 + 4, 3);
            lm.log_enabled = 1;
            assert(rdna3_mes_irq_handle(&c, &lm) == RDNA3_OK);
            rdna3_mes_log_event_t ev[4] = {0};
            uint32_t got = 0;
            assert(rdna3_mes_log_drain(&c, &lm, ev, 4, &got) == RDNA3_OK);
            assert(got >= 1);
            assert(ev[0].seqnum == 1);
        }

        assert(rdna3_mes_stop(&c, &lm) == RDNA3_OK);
        rdna3_vm_pt_fini(&c, &lgmc.vm[0]);
        assert(rdna3_dma_free(&c, mqd_slot2) == RDNA3_OK);
        assert(rdna3_dma_free(&c, wptr_slot2) == RDNA3_OK);
    }

    rdna3_vm_pt_fini(&c, &gmc.vm[0]);
    rdna3_vm_pt_fini(&c, &gmc.vm[3]);
    rdna3_core_shutdown(&c);
    puts("mes: OK");
    return 0;
}
