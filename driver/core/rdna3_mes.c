#include "rdna3_mes.h"
#include "rdna3_discovery.h"
#include "rdna3_fw.h"
#include "rdna3_ring.h"

#include <string.h>

/* MES v11 API header bit layout from mes_v11_api_def.h. */
#define MES_API_TYPE_SCHEDULER 1u
#define MES_SCH_API_SET_HW_RESOURCES RDNA3_MES_SCH_API_SET_HW_RESOURCES
#define MES_SCH_API_SET_SCHEDULING_CONFIG RDNA3_MES_SCH_API_SET_SCHEDULING_CONFIG
#define MES_SCH_API_ADD_QUEUE        RDNA3_MES_SCH_API_ADD_QUEUE
#define MES_SCH_API_REMOVE_QUEUE     RDNA3_MES_SCH_API_REMOVE_QUEUE
#define MES_SCH_API_SET_LOG_BUFFER   RDNA3_MES_SCH_API_SET_LOG_BUFFER
#define MES_SCH_API_QUERY_SCHEDULER_STATUS RDNA3_MES_SCH_API_QUERY_SCHEDULER_STATUS
#define MES_SCH_API_SET_HW_RESOURCES_1 RDNA3_MES_SCH_API_SET_HW_RESOURCES_1
#define MES_API_FRAME_SIZE_IN_DWORDS 64u
#define MES_HEADER(op) (MES_API_TYPE_SCHEDULER | ((uint32_t)(op) << 4) | \
                        (MES_API_FRAME_SIZE_IN_DWORDS << 12))

#define MES_RING_TIMEOUT_MS RDNA3_MES_DEFAULT_TIMEOUT_MS

/*
 * GC 11.0 register offsets, address block base index 1, from
 * gc_11_0_0_offset.h. The discovered IP base[1] is added before converting
 * the dword register address to a byte MMIO offset.
 */
#define MES_REG_GRBM_GFX_CNTL          0x0900u
#define MES_REG_CP_MES_PRGRM_CNTR_START 0x2800u
#define MES_REG_CP_MES_PRGRM_CNTR_START_HI 0x289Du
#define MES_REG_CP_MES_CNTL            0x2807u
#define MES_REG_CP_MES_IC_OP_CNTL      0x2820u
#define MES_REG_CP_MES_MINSTRET_LO     0x282Au
#define MES_REG_CP_MES_IC_BASE_LO      0x5850u
#define MES_REG_CP_MES_IC_BASE_HI      0x5851u
#define MES_REG_CP_MES_IC_BASE_CNTL    0x5852u
#define MES_REG_CP_MES_MDBASE_LO       0x5854u
#define MES_REG_CP_MES_MDBASE_HI       0x5855u
#define MES_REG_CP_MES_MIBOUND_LO      0x585Bu
#define MES_REG_CP_MES_MDBOUND_LO      0x585Du

/* CP_MES_CNTL field encodings from GC 11.0 register definitions. */
#define MES_CNTL_PIPE0_RESET           (1u << 0)
#define MES_CNTL_PIPE1_RESET           (1u << 1)
#define MES_CNTL_PIPE0_ACTIVE          (1u << 2)
#define MES_CNTL_PIPE1_ACTIVE          (1u << 3)
#define MES_CNTL_INVALIDATE_ICACHE     (1u << 4)
#define MES_CNTL_HALT                  (1u << 5)

/* CP_MES_IC_OP_CNTL fields. */
#define MES_IC_OP_INVALIDATE_CACHE     (1u << 0)
#define MES_IC_OP_PRIME_ICACHE         (1u << 4)

#define MES_BOOT_TIMEOUT_MS            100u
#define RDNA3_NBIO_SDMA_DOORBELL       0x200u  /* RDNA3_SDMA_DOORBELL_INDEX0 */
#define MES_AGG_DOORBELL               0x400u  /* dword index, unused by other rings */
#define MES_MIBOUND_BYTES              0x200000u
#define MES_MDBOUND_BYTES              0x80000u
#define MES_DATA_ALIGN                 0x10000u
/* Defaults of mes_userq_map(), 100 ns units. */
#define MES_PROCESS_QUANTUM            100000u
#define MES_GANG_QUANTUM               10000u

enum { PG_RING, PG_WB, PG_SCH_CTX, PG_MQD, PG_EOP,
       PG_KIQ_RING, PG_KIQ_WB, PG_KIQ_MQD, PG_KIQ_EOP, PG_CLEANER,
       PG_PROC_CTX,                                   /* one per VMID */
       PG_GANG_CTX = PG_PROC_CTX + RDNA3_VMID_COUNT,  /* one per queue slot */
       PG_COUNT = PG_GANG_CTX + RDNA3_MES_MAX_QUEUES };

static void put64(uint32_t* p, uint32_t dword, uint64_t value)
{
    p[dword] = (uint32_t)value;
    p[dword + 1] = (uint32_t)(value >> 32);
}

static uint32_t get_le32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void mes_log_reset_cursors(rdna3_mes_t* mes);
static int mes_queue_owned_by(const rdna3_mes_t* mes, int idx, uint64_t owner);

static int mes_ring_cpu_for(rdna3_core_t* c, uint32_t slot, uint32_t ring_size,
                             uint8_t** ring, uint8_t** wb)
{
    void* opaque = NULL;
    int rc;
    if (!c || !ring || !wb || slot >= RDNA3_MAX_DMA)
        return RDNA3_E_NOENT;
    rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) return rc;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    *ring = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!*ring) return RDNA3_E_UNSUPP;
    *wb = *ring + ring_size;
    return RDNA3_OK;
}

int rdna3_mes_probe(rdna3_core_t* c, rdna3_mes_t* mes)
{
    const RDNA3IPEntry* gc = NULL;
    if (!c || !mes) return RDNA3_E_INVAL;
    memset(mes, 0, sizeof(*mes));
    mes->fw[0].slot = mes->fw[0].data_slot = 0xFFFFFFFFu;
    mes->fw[1].slot = mes->fw[1].data_slot = 0xFFFFFFFFu;
    mes->mes_ring_slot = 0xFFFFFFFFu;
    mes->schq_mqd_slot = 0xFFFFFFFFu;
    mes->log_slot = 0xFFFFFFFFu;
    int rc = rdna3_ip_find(c, RDNA3_HWID_GC, 0, &gc);
    if (rc) return rc;
    if (!gc->numBase) return RDNA3_E_DATA;
    if (gc->major != 11) return RDNA3_E_UNSUPP;
    /* MES registers live in the GC 11.0 register aperture at BASE_IDX=1. */
    if (gc->numBase < 2u) return RDNA3_E_UNSUPP;
    mes->gc_base1 = gc->base[1];
    return RDNA3_OK;
}

static void mes_free_slot(rdna3_core_t* c, uint32_t* slot)
{
    if (*slot < RDNA3_MAX_DMA) {
        (void)rdna3_dma_unpin(c, *slot);
        rdna3_dma_free(c, *slot);
    }
    *slot = 0xFFFFFFFFu;
}

static void mes_release_fw(rdna3_core_t* c, rdna3_mes_t* mes, uint32_t pipe)
{
    mes_free_slot(c, &mes->fw[pipe].slot);
    mes_free_slot(c, &mes->fw[pipe].data_slot);
    memset(&mes->fw[pipe], 0, sizeof(mes->fw[pipe]));
    mes->fw[pipe].slot = mes->fw[pipe].data_slot = 0xFFFFFFFFu;
}

int rdna3_mes_load_fw(rdna3_core_t* c, rdna3_mes_t* mes, uint32_t pipe,
                      uint32_t dma_slot, uint32_t blob_size)
{
    /* mes_firmware_header_v1_0 from amdgpu_ucode.h (72 bytes).  MES has
     * separate instruction and data payloads; common_firmware_header's
     * ucode_array_offset is not the MES instruction offset. */
    enum { MES_FW_HEADER_SIZE = 72u, MES_DATA_DRAM_SIZE = 0x80000u };
    if (!c || !mes || pipe > RDNA3_MES_PIPE_KIQ || dma_slot >= RDNA3_MAX_DMA)
        return RDNA3_E_INVAL;
    if (mes->booted || mes->running || mes->fw[0].pages || mes->fw[1].pages)
        return RDNA3_E_REJECT;
    if (!c->dma[dma_slot].used) return RDNA3_E_NOENT;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, dma_slot, &opaque);
    if (rc) return rc;
    const uint8_t* data = (const uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!data || blob_size > c->dma[dma_slot].size || blob_size < MES_FW_HEADER_SIZE)
        return RDNA3_E_DATA;

    uint32_t file_size = get_le32(data + 0);
    uint32_t header_size = get_le32(data + 4);
    uint16_t header_major = (uint16_t)(data[8] | ((uint16_t)data[9] << 8));
    uint16_t header_minor = (uint16_t)(data[10] | ((uint16_t)data[11] << 8));
    if (file_size < MES_FW_HEADER_SIZE || file_size > blob_size ||
        header_size < MES_FW_HEADER_SIZE || header_size > file_size ||
        header_major != 1u || header_minor != 0u)
        return RDNA3_E_DATA;

    uint32_t ucode_version = get_le32(data + 32);
    uint32_t ucode_size = get_le32(data + 36);
    uint32_t ucode_offset = get_le32(data + 40);
    uint32_t data_version = get_le32(data + 44);
    uint32_t data_size = get_le32(data + 48);
    uint32_t data_offset = get_le32(data + 52);
    uint64_t uc_start = (uint64_t)get_le32(data + 56) |
                        ((uint64_t)get_le32(data + 60) << 32);
    uint64_t data_start = (uint64_t)get_le32(data + 64) |
                          ((uint64_t)get_le32(data + 68) << 32);

    if (!ucode_size || !data_size || (ucode_size & 3u) || (data_size & 3u) ||
        ucode_offset < header_size || data_offset < header_size ||
        ucode_offset > file_size || ucode_size > file_size - ucode_offset ||
        data_offset > file_size || data_size > file_size - data_offset ||
        data_size > MES_DATA_DRAM_SIZE || (uc_start & 3u) || (data_start & 3u))
        return RDNA3_E_DATA;

    uint32_t code_slot = 0, data_slot = 0;
    uint64_t code_iova = 0, data_iova = 0;
    rc = rdna3_dma_alloc(c, ucode_size, &code_slot, &code_iova);
    if (rc) return rc;
    /* Room to move the data to a 64 KB aligned GPU address after mapping. */
    rc = rdna3_dma_alloc(c, MES_DATA_DRAM_SIZE + MES_DATA_ALIGN, &data_slot, &data_iova);
    if (rc) { rdna3_dma_free(c, code_slot); return rc; }
    if ((code_iova & 0xFFFu) || (data_iova & 0xFFFu)) {
        rdna3_dma_free(c, data_slot);
        rdna3_dma_free(c, code_slot);
        return RDNA3_E_INVAL;
    }

    void *code_opaque = NULL, *data_opaque = NULL;
    rc = rdna3_dma_get(c, code_slot, &code_opaque);
    if (!rc) rc = rdna3_dma_get(c, data_slot, &data_opaque);
    uint8_t* code_cpu = (!rc) ? (uint8_t*)c->hal.dma_cpu(c->hal.ctx, code_opaque) : NULL;
    uint8_t* data_cpu = (!rc) ? (uint8_t*)c->hal.dma_cpu(c->hal.ctx, data_opaque) : NULL;
    if (rc || !code_cpu || !data_cpu) {
        rdna3_dma_free(c, data_slot);
        rdna3_dma_free(c, code_slot);
        return rc ? rc : RDNA3_E_UNSUPP;
    }
    memcpy(code_cpu, data + ucode_offset, ucode_size);
    memset(data_cpu, 0, MES_DATA_DRAM_SIZE + MES_DATA_ALIGN);
    memcpy(data_cpu, data + data_offset, data_size);

    if (rdna3_dma_pin(c, code_slot)) {
        rdna3_dma_free(c, data_slot); rdna3_dma_free(c, code_slot); return RDNA3_E_NOSPC;
    }
    if (rdna3_dma_pin(c, data_slot)) {
        (void)rdna3_dma_unpin(c, code_slot);
        rdna3_dma_free(c, data_slot); rdna3_dma_free(c, code_slot); return RDNA3_E_NOSPC;
    }
    /* Replace a previously staged image only after the new one is complete. */
    mes_release_fw(c, mes, pipe);
    mes->fw[pipe].slot = code_slot;
    mes->fw[pipe].iova = code_iova;
    mes->fw[pipe].size = ucode_size;
    mes->fw[pipe].data_slot = data_slot;
    mes->fw[pipe].data_iova = data_iova;
    mes->fw[pipe].data_size = data_size;
    mes->fw[pipe].uc_start = uc_start;
    mes->fw[pipe].data_start = data_start;
    mes->fw[pipe].version = ucode_version;
    mes->fw[pipe].data_version = data_version;
    if (pipe == RDNA3_MES_PIPE_SCH) mes->ready = 1;
    return RDNA3_OK;
}

static uint32_t mes_reg_byte_off(const rdna3_mes_t* mes, uint32_t reg)
{
    return (mes->gc_base1 + reg) * 4u;
}

static int mes_reg_read(rdna3_core_t* c, const rdna3_mes_t* mes,
                        uint32_t reg, uint32_t* value)
{
    if (!c || !mes || !value) return RDNA3_E_INVAL;
    if (!c->hal.mmio_read32) return RDNA3_E_UNSUPP;
    if (rdna3_reg_read(c, mes_reg_byte_off(mes, reg), value))
        return RDNA3_E_IO;
    if (*value == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    return RDNA3_OK;
}

static int mes_reg_write(rdna3_core_t* c, const rdna3_mes_t* mes,
                         uint32_t reg, uint32_t value)
{
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!c->hal.mmio_write32) return RDNA3_E_UNSUPP;
    return rdna3_reg_write(c, mes_reg_byte_off(mes, reg), value) ?
           RDNA3_E_IO : RDNA3_OK;
}

static int mes_select_pipe(rdna3_core_t* c, const rdna3_mes_t* mes, uint32_t pipe)
{
    /* soc21_grbm_select(adev, me=3, pipe, queue=0, vmid=0): PIPEID[1:0], MEID[3:2]=3 */
    if (pipe > 1u) return RDNA3_E_INVAL;
    return mes_reg_write(c, mes, MES_REG_GRBM_GFX_CNTL, (3u << 2) | (pipe & 3u));
}

static int mes_select_scheduler_pipe(rdna3_core_t* c, const rdna3_mes_t* mes)
{
    return mes_select_pipe(c, mes, RDNA3_MES_PIPE_SCH);
}

static int mes_restore_grbm_selection(rdna3_core_t* c, const rdna3_mes_t* mes)
{
    return mes_reg_write(c, mes, MES_REG_GRBM_GFX_CNTL, 0u);
}

static int mes_disable_engine(rdna3_core_t* c, const rdna3_mes_t* mes)
{
    uint32_t v = 0;
    int rc = mes_reg_read(c, mes, MES_REG_CP_MES_CNTL, &v);
    if (rc) return rc;
    v &= ~(MES_CNTL_PIPE0_ACTIVE | MES_CNTL_PIPE1_ACTIVE);
    v |= MES_CNTL_INVALIDATE_ICACHE | MES_CNTL_PIPE0_RESET | MES_CNTL_PIPE1_RESET | MES_CNTL_HALT;
    return mes_reg_write(c, mes, MES_REG_CP_MES_CNTL, v);
}

/* mes_v11_0_load_microcode(); the engine must already be disabled. */
static int mes_program_pipe(rdna3_core_t* c, const rdna3_mes_t* mes, uint32_t pipe, int prime)
{
    uint32_t ic = 0;
    int rc = mes_select_pipe(c, mes, pipe);
    if (rc) return rc;
#define MES_W(reg, value) do { rc = mes_reg_write(c, mes, (reg), (value)); if (rc) return rc; } while (0)
#define MES_R(reg, value) do { rc = mes_reg_read(c, mes, (reg), &(value)); if (rc) return rc; } while (0)
    MES_W(MES_REG_CP_MES_IC_BASE_CNTL, 0u);
    MES_W(MES_REG_CP_MES_IC_BASE_LO, (uint32_t)mes->fw[pipe].gpu);
    MES_W(MES_REG_CP_MES_IC_BASE_HI, (uint32_t)(mes->fw[pipe].gpu >> 32));
    MES_W(MES_REG_CP_MES_MIBOUND_LO, MES_MIBOUND_BYTES - 1u);
    MES_W(MES_REG_CP_MES_MDBASE_LO, (uint32_t)mes->fw[pipe].data_gpu);
    MES_W(MES_REG_CP_MES_MDBASE_HI, (uint32_t)(mes->fw[pipe].data_gpu >> 32));
    MES_W(MES_REG_CP_MES_MDBOUND_LO, MES_MDBOUND_BYTES - 1u);
    if (prime) {
        MES_R(MES_REG_CP_MES_IC_OP_CNTL, ic);
        ic &= ~MES_IC_OP_PRIME_ICACHE;
        ic |= MES_IC_OP_INVALIDATE_CACHE;
        MES_W(MES_REG_CP_MES_IC_OP_CNTL, ic);
        MES_R(MES_REG_CP_MES_IC_OP_CNTL, ic);
        ic |= MES_IC_OP_PRIME_ICACHE;
        MES_W(MES_REG_CP_MES_IC_OP_CNTL, ic);
    }
#undef MES_W
#undef MES_R
    return RDNA3_OK;
}

static int mes_build_set_hw_resources_for_ring(rdna3_core_t* c,
                                                const rdna3_mes_t* mes,
                                                uint64_t sch_ctx_iova,
                                                uint64_t ring_iova,
                                                uint32_t ring_size,
                                                uint32_t packet[RDNA3_MES_API_FRAME_DWORDS]);

/* mes_v11_0_enable(true) for both pipes. Each pipe must retire instructions.
 * Disables the engine again on failure. */
static int mes_enable_pipes(rdna3_core_t* c, rdna3_mes_t* mes,
                            uint64_t sch_start, uint64_t kiq_start)
{
    const uint64_t pc[2] = { sch_start >> 2, kiq_start >> 2 };
    uint32_t before[2] = { 0, 0 }, now = 0, cntl = 0;
    int rc;
#define TRY(x) do { rc = (x); if (rc) goto fail; } while (0)
    TRY(mes_reg_read(c, mes, MES_REG_CP_MES_CNTL, &cntl));
    TRY(mes_reg_write(c, mes, MES_REG_CP_MES_CNTL,
                      cntl | MES_CNTL_PIPE0_RESET | MES_CNTL_PIPE1_RESET));
    for (uint32_t pipe = 0; pipe < 2u; pipe++) {
        TRY(mes_select_pipe(c, mes, pipe));
        TRY(mes_reg_write(c, mes, MES_REG_CP_MES_PRGRM_CNTR_START, (uint32_t)pc[pipe]));
        TRY(mes_reg_write(c, mes, MES_REG_CP_MES_PRGRM_CNTR_START_HI, (uint32_t)(pc[pipe] >> 32)));
        TRY(mes_reg_read(c, mes, MES_REG_CP_MES_MINSTRET_LO, &before[pipe]));
    }
    TRY(mes_restore_grbm_selection(c, mes));
    TRY(mes_reg_write(c, mes, MES_REG_CP_MES_CNTL, MES_CNTL_PIPE0_ACTIVE | MES_CNTL_PIPE1_ACTIVE));
    for (uint32_t pipe = 0; pipe < 2u; pipe++) {
        TRY(mes_select_pipe(c, mes, pipe));
        rc = RDNA3_E_TIMEDOUT;
        for (uint32_t i = 0; i < MES_BOOT_TIMEOUT_MS; i++) {
            if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1u);
            TRY(mes_reg_read(c, mes, MES_REG_CP_MES_MINSTRET_LO, &now));
            rc = RDNA3_E_TIMEDOUT;
            if (now != before[pipe] && now != 0xFFFFFFFFu) { rc = RDNA3_OK; break; }
        }
        if (rc) goto fail;
    }
    TRY(mes_restore_grbm_selection(c, mes));
#undef TRY
    mes->booted = mes->kiq_booted = 1; /* not "running": no command queue is mapped */
    return RDNA3_OK;
fail:
    (void)mes_restore_grbm_selection(c, mes);
    (void)mes_disable_engine(c, mes);
    return rc;
}

int rdna3_mes_boot_psp(rdna3_core_t* c, rdna3_mes_t* mes, uint64_t sch_start, uint64_t kiq_start)
{
    if (!c || !mes || !sch_start || !kiq_start || ((sch_start | kiq_start) & 3u)) return RDNA3_E_INVAL;
    if (mes->running || mes->booted) return RDNA3_E_REJECT;
    if (!c->hal.mmio_read32 || !c->hal.mmio_write32) return RDNA3_E_UNSUPP;
    /* The PSP owns the instruction and data windows. */
    int rc = mes_disable_engine(c, mes);
    if (rc) return rc;
    return mes_enable_pipes(c, mes, sch_start, kiq_start);
}

static int mes_map_image(rdna3_mes_t* mes, uint64_t iova, uint64_t bytes,
                         uint64_t* gpu, uint32_t* pages)
{
    const uint32_t n = (uint32_t)((bytes + 4095u) / 4096u);
    int rc = mes->mapper.map(mes->mapper.ctx, iova, n, gpu);
    if (!rc) *pages = n;
    return rc;
}

/* Map one staged image; the data segment is moved to a 64 KB aligned GPU address. */
static int mes_map_fw(rdna3_core_t* c, rdna3_mes_t* mes, uint32_t pipe)
{
    int rc = mes_map_image(mes, mes->fw[pipe].iova, mes->fw[pipe].size,
                           &mes->fw[pipe].gpu, &mes->fw[pipe].pages);
    if (!rc)
        rc = mes_map_image(mes, mes->fw[pipe].data_iova, MES_MDBOUND_BYTES + MES_DATA_ALIGN,
                           &mes->fw[pipe].data_map, &mes->fw[pipe].data_pages);
    if (rc) return rc;
    mes->fw[pipe].data_gpu = (mes->fw[pipe].data_map + MES_DATA_ALIGN - 1u) &
                             ~(uint64_t)(MES_DATA_ALIGN - 1u);
    void* opaque = NULL;
    if ((rc = rdna3_dma_get(c, mes->fw[pipe].data_slot, &opaque))) return rc;
    uint8_t* cpu = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) return RDNA3_E_UNSUPP;
    memmove(cpu + (mes->fw[pipe].data_gpu - mes->fw[pipe].data_map), cpu, MES_MDBOUND_BYTES);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    return RDNA3_OK;
}

int rdna3_mes_start(rdna3_core_t* c, rdna3_mes_t* mes, const rdna3_gfx_mapper_t* mapper)
{
    if (!c || !mes || !mapper || !mapper->map || !mapper->unmap) return RDNA3_E_INVAL;
    if (mes->running || mes->booted || mes->fw[0].pages || mes->fw[1].pages)
        return RDNA3_E_REJECT;
    for (uint32_t pipe = 0; pipe < 2u; pipe++) {
        if (mes->fw[pipe].slot >= RDNA3_MAX_DMA || mes->fw[pipe].data_slot >= RDNA3_MAX_DMA)
            return RDNA3_E_NOTREADY;
        if (mes->fw[pipe].size > MES_MIBOUND_BYTES || !mes->fw[pipe].uc_start)
            return RDNA3_E_DATA;
    }
    if (!c->hal.mmio_read32 || !c->hal.mmio_write32 || !c->hal.dma_cpu || c->doorbell_bar == 0xFF)
        return RDNA3_E_UNSUPP;

    mes->mapper = *mapper;
    int rc = mes_map_fw(c, mes, RDNA3_MES_PIPE_SCH);
    if (!rc) rc = mes_map_fw(c, mes, RDNA3_MES_PIPE_KIQ);
    if (!rc) rc = mes_disable_engine(c, mes);
    /* Only the second load primes the instruction cache (mes_v11_0_kiq_hw_init). */
    if (!rc) rc = mes_program_pipe(c, mes, RDNA3_MES_PIPE_SCH, 0);
    if (!rc) rc = mes_program_pipe(c, mes, RDNA3_MES_PIPE_KIQ, 1);
    if (!rc) rc = mes_restore_grbm_selection(c, mes);
    if (!rc) rc = mes_enable_pipes(c, mes, mes->fw[0].uc_start, mes->fw[1].uc_start);
    if (!rc) rc = rdna3_mes_hw_init(c, mes, mapper);
    if (rc) {
        (void)mes_restore_grbm_selection(c, mes);
        /* Make stop() halt the engine before it unmaps anything. */
        mes->booted = 1;
        (void)rdna3_mes_stop(c, mes);
    }
    return rc;
}

int rdna3_mes_hw_stop(rdna3_core_t* c, rdna3_mes_t* mes)
{
    int rc;
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->booted && !mes->running && !mes->kiq_booted)
        return RDNA3_OK;
    rc = mes_disable_engine(c, mes);
    if (!rc) {
        mes->booted = 0;
        mes->running = 0;
        mes->kiq_booted = 0;
    }
    return rc;
}

int rdna3_mes_set_running(rdna3_mes_t* mes, int running)
{
    if (!mes) return RDNA3_E_INVAL;
    if (running && !mes->booted) return RDNA3_E_NOTREADY;
    if (!running && mes->booted) return RDNA3_E_REJECT;
    mes->running = running ? 1u : 0u;
    return RDNA3_OK;
}

static int mes_submit_wait(rdna3_core_t* c, rdna3_mes_t* mes,
                           uint32_t packet[RDNA3_MES_API_FRAME_DWORDS],
                           uint32_t status_dword);

static void mes_copy_ip_bases(rdna3_core_t* c, uint32_t hwid,
                              uint32_t out[8])
{
    const RDNA3IPEntry* ip = NULL;
    memset(out, 0, 8 * sizeof(*out));
    if (!c || rdna3_ip_find(c, (uint16_t)hwid, 0, &ip) || !ip) return;
    for (uint32_t i = 0; i < ip->numBase && i < 8u; i++)
        out[i] = ip->base[i];
}

int rdna3_mes_configure_vmid_masks(rdna3_mes_t* mes, const rdna3_gmc_t* gmc)
{
    if (!mes) return RDNA3_E_INVAL;
    if (gmc) mes->gmc = (rdna3_gmc_t*)gmc;
    if (!gmc || !gmc->ready) {
        mes->vmid_mask_gfxhub = 0;
        mes->vmid_mask_mmhub = 0;
        mes->paging_vmid = 0;
        return RDNA3_OK;
    }
    /* Program VMID masks for driver-managed VMIDs (1..7) and VMID0.
     * This tells MES which VMIDs are reserved/usable for scheduling/GART context. */
    uint32_t mask = 1u; /* VMID 0 */
    for (uint32_t i = 0; i < RDNA3_VMID_COUNT; i++) {
        uint32_t vmid = RDNA3_VMID_FIRST + i;
        /* Expose all usable VMIDs; in-use ones are included as well. */
        if (vmid < 32u) mask |= (1u << vmid);
    }
    mes->vmid_mask_gfxhub = mask;
    mes->vmid_mask_mmhub = mask;
    mes->paging_vmid = 0;
    mes->gds_size = 0;
    return RDNA3_OK;
}

int rdna3_mes_init_scheduler_mqd(rdna3_core_t* c, rdna3_mes_t* mes)
{
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->ready) return RDNA3_E_NOTREADY;
    if (!mes->mapper.map || !mes->mapper.unmap) return RDNA3_E_NOTREADY;
    if (mes->schq_mqd_gpu && mes->schq_mqd_size && mes->mapper.unmap)
        mes->mapper.unmap(mes->mapper.ctx, mes->schq_mqd_gpu, (mes->schq_mqd_size + 4095u) / 4096u);
    if (mes->schq_mqd_slot < RDNA3_MAX_DMA) {
        (void)rdna3_dma_unpin(c, mes->schq_mqd_slot);
        rdna3_dma_free(c, mes->schq_mqd_slot);
    }
    mes->schq_mqd_slot = 0xFFFFFFFFu;
    mes->schq_mqd_iova = 0;
    mes->schq_mqd_gpu = 0;
    mes->schq_mqd_size = 0;
    mes->schq_initialized = 0;

    uint32_t slot = 0;
    uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, RDNA3_MES_SCHQ_MQD_SIZE, &slot, &iova);
    if (rc) return rc;
    void* opaque = NULL;
    rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) { rdna3_dma_free(c, slot); return rc; }
    uint8_t* cpu = c->hal.dma_cpu ? (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque) : NULL;
    if (!cpu) { rdna3_dma_free(c, slot); return RDNA3_E_UNSUPP; }
    memset(cpu, 0, RDNA3_MES_SCHQ_MQD_SIZE);

    if (rdna3_dma_pin(c, slot)) { rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }
    
    /* Map the scheduler MQD into GART so MES sees a GPU address. */
    uint64_t gart_base = 0;
    uint32_t gart_pages = 0;
    rc = mes_map_image(mes, iova, RDNA3_MES_SCHQ_MQD_SIZE, &gart_base, &gart_pages);
    if (rc) {
        (void)rdna3_dma_unpin(c, slot);
        rdna3_dma_free(c, slot);
        return rc;
    }

    mes->schq_mqd_slot = slot;
    mes->schq_mqd_iova = iova;
    mes->schq_mqd_gpu = gart_base; /* GART address for MES firmware */
    mes->schq_mqd_size = RDNA3_MES_SCHQ_MQD_SIZE;
    mes->schq_initialized = 1;
    return RDNA3_OK;
}

int rdna3_mes_init_log_buffer(rdna3_core_t* c, rdna3_mes_t* mes, uint32_t size)
{
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->mapper.map || !mes->mapper.unmap) return RDNA3_E_NOTREADY;
    if (size < 4096u) size = RDNA3_MES_LOG_DEFAULT_SIZE;
    if (size > RDNA3_DMA_MAX_SIZE) return RDNA3_E_INVAL;
    if (mes->log_slot < RDNA3_MAX_DMA) {
        (void)rdna3_dma_unpin(c, mes->log_slot);
        if (mes->log_gpu)
            mes->mapper.unmap(mes->mapper.ctx, mes->log_gpu, (mes->log_size + 4095u) / 4096u);
        rdna3_dma_free(c, mes->log_slot);
    }
    mes->log_slot = 0xFFFFFFFFu;
    mes->log_iova = 0;
    mes->log_gpu = 0;
    mes->log_size = 0;
    mes->log_enabled = 0;
    mes_log_reset_cursors(mes);

    uint32_t slot = 0;
    uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, size, &slot, &iova);
    if (rc) return rc;
    void* opaque = NULL;
    rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) { rdna3_dma_free(c, slot); return rc; }
    uint8_t* cpu = c->hal.dma_cpu ? (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque) : NULL;
    if (!cpu) { rdna3_dma_free(c, slot); return RDNA3_E_UNSUPP; }
    memset(cpu, 0, size);
    if (rdna3_dma_pin(c, slot)) { rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }

    /* Map the log buffer into GART so MES sees a GPU address. */
    uint64_t gart_base = 0;
    uint32_t gart_pages = 0;
    rc = mes_map_image(mes, iova, size, &gart_base, &gart_pages);
    if (rc) {
        (void)rdna3_dma_unpin(c, slot);
        rdna3_dma_free(c, slot);
        return rc;
    }

    mes->log_slot = slot;
    mes->log_iova = iova;
    mes->log_gpu = gart_base; /* GART address for MES firmware */
    mes->log_size = size;
    return RDNA3_OK;
}

int rdna3_mes_read_log(const rdna3_core_t* c, const rdna3_mes_t* mes,
                       void* dst, uint32_t dst_size, uint32_t* out_size)
{
    if (out_size) *out_size = 0;
    if (!c || !mes || (!dst && dst_size)) return RDNA3_E_INVAL;
    if (mes->log_slot >= RDNA3_MAX_DMA || !mes->log_iova || !mes->log_size)
        return RDNA3_E_NOTREADY;
    void* opaque = NULL;
    int rc = rdna3_dma_get((rdna3_core_t*)c, mes->log_slot, &opaque);
    if (rc) return rc;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    uint8_t* cpu = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) return RDNA3_E_UNSUPP;
    uint32_t n = mes->log_size < dst_size ? mes->log_size : dst_size;
    if (dst && n) memcpy(dst, cpu, n);
    if (out_size) *out_size = n;
    return RDNA3_OK;
}

/* MES log buffer layout (defensive, MES v11 compatible):
 *   header (32B): u32 first_free_entry_index, u32 wraparound_count,
 *                 u64 reserved0, u64 reserved1, u64 reserved2
 *   entries (32B each): u32 gpu_id/seq, u32 op, u64 timestamp, u64 context, u64 reserved
 * Firmware may use slightly different field names; we parse conservatively. */
typedef struct {
    uint32_t first_free_entry_index;
    uint32_t wraparound_count;
    uint64_t rsv[3];
} rdna3_mes_log_header_t;

typedef struct {
    uint32_t seqnum;
    uint32_t operation;
    uint64_t timestamp;
    uint64_t context;
    uint32_t result;
    uint32_t reserved;
} rdna3_mes_log_entry_raw_t;

static void mes_log_evt_push(rdna3_mes_t* mes, const rdna3_mes_log_event_t* ev)
{
    if (!mes || !ev) return;
    if (mes->log_evt_count >= RDNA3_MES_LOG_EVENT_CAP) {
        /* Drop oldest event to keep newest; overflow is reported by counters/tests. */
        mes->log_evt_head = (mes->log_evt_head + 1u) % RDNA3_MES_LOG_EVENT_CAP;
        mes->log_evt_count--;
    }
    mes->log_evt[mes->log_evt_tail] = *ev;
    mes->log_evt_tail = (mes->log_evt_tail + 1u) % RDNA3_MES_LOG_EVENT_CAP;
    mes->log_evt_count++;
}

static uint32_t mes_log_evt_pop(rdna3_mes_t* mes, rdna3_mes_log_event_t* out, uint32_t max_events)
{
    uint32_t n = 0;
    if (!mes || !out) return 0;
    while (n < max_events && mes->log_evt_count > 0) {
        out[n++] = mes->log_evt[mes->log_evt_head];
        mes->log_evt_head = (mes->log_evt_head + 1u) % RDNA3_MES_LOG_EVENT_CAP;
        mes->log_evt_count--;
    }
    return n;
}

static void mes_log_reset_cursors(rdna3_mes_t* mes)
{
    if (!mes) return;
    mes->log_seqnum = 0;
    mes->log_rptr = 0;
    mes->log_wraparound_seen = 0;
    mes->log_evt_head = 0;
    mes->log_evt_tail = 0;
    mes->log_evt_count = 0;
    memset(mes->log_evt, 0, sizeof(mes->log_evt));
}

int rdna3_mes_log_drain(rdna3_core_t* c, rdna3_mes_t* mes,
                        rdna3_mes_log_event_t* out, uint32_t max_events,
                        uint32_t* out_count)
{
    uint32_t copied = 0;
    if (out_count) *out_count = 0;
    if (!c || !mes) return RDNA3_E_INVAL;
    if (max_events && !out) return RDNA3_E_INVAL;
    if (mes->log_slot >= RDNA3_MAX_DMA || !mes->log_iova || !mes->log_size)
        return RDNA3_E_NOTREADY;
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, mes->log_slot, &opaque);
    if (rc) return rc;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    const uint8_t* cpu = (const uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) return RDNA3_E_UNSUPP;
    if (mes->log_size < sizeof(rdna3_mes_log_header_t) + sizeof(rdna3_mes_log_entry_raw_t))
        return RDNA3_E_DATA;

    const rdna3_mes_log_header_t* hdr = (const rdna3_mes_log_header_t*)cpu;
    uint32_t entry_bytes = sizeof(rdna3_mes_log_entry_raw_t);
    uint32_t avail_bytes = mes->log_size - (uint32_t)sizeof(*hdr);
    uint32_t capacity = avail_bytes / entry_bytes;
    if (!capacity) {
        if (out_count) *out_count = mes_log_evt_pop(mes, out, max_events);
        return RDNA3_OK;
    }

    uint32_t write_idx = hdr->first_free_entry_index;
    /* Some firmware reports byte offset; handle both. */
    if (write_idx >= capacity && (write_idx % entry_bytes) == 0) {
        uint32_t as_entry = (write_idx - (uint32_t)sizeof(*hdr)) / entry_bytes;
        if (as_entry < capacity) write_idx = as_entry;
    }
    if (write_idx > capacity) write_idx %= capacity;

    /* Wraparound detected: do a full-ring scan once to avoid missing events. */
    if (hdr->wraparound_count != mes->log_wraparound_seen) {
        mes->log_wraparound_seen = hdr->wraparound_count;
        mes->log_rptr = write_idx % capacity;
        for (uint32_t i = 0; i < capacity; i++) {
            uint32_t idx = (write_idx + i) % capacity; /* oldest-to-newest heuristic */
            const rdna3_mes_log_entry_raw_t* e =
                (const rdna3_mes_log_entry_raw_t*)(cpu + sizeof(*hdr) + (size_t)idx * entry_bytes);
            int nonzero = e->seqnum || e->operation || e->timestamp || e->context || e->result;
            if (!nonzero) continue;
            rdna3_mes_log_event_t ev = { e->seqnum, e->operation, e->result, e->timestamp, e->context };
            mes_log_evt_push(mes, &ev);
        }
        mes->log_seqnum = hdr->first_free_entry_index;
        copied = mes_log_evt_pop(mes, out, max_events);
        if (out_count) *out_count = copied;
        return RDNA3_OK;
    }

    uint32_t rptr = mes->log_rptr % capacity;
    /* Drain at most one full ring worth to avoid infinite loops on corrupt data. */
    for (uint32_t n = 0; n < capacity; n++) {
        if (rptr == (write_idx % capacity)) break;
        const rdna3_mes_log_entry_raw_t* e =
            (const rdna3_mes_log_entry_raw_t*)(cpu + sizeof(*hdr) + (size_t)rptr * entry_bytes);
        int nonzero = e->seqnum || e->operation || e->timestamp || e->context || e->result;
        if (nonzero) {
            rdna3_mes_log_event_t ev;
            ev.seqnum = e->seqnum;
            ev.operation = e->operation;
            ev.result = e->result;
            ev.timestamp = e->timestamp;
            ev.context = e->context;
            mes_log_evt_push(mes, &ev);
        }
        rptr = (rptr + 1u) % capacity;
        mes->log_rptr = rptr;
    }
    mes->log_seqnum = hdr->first_free_entry_index;

    copied = mes_log_evt_pop(mes, out, max_events);
    if (out_count) *out_count = copied;
    return RDNA3_OK;
}

int rdna3_mes_irq_handle(rdna3_core_t* c, rdna3_mes_t* mes)
{
    /* Async/interrupt-driven hook: best-effort drain to advance software cursor and
     * queue parsed events. Non-blocking; no output buffer required. */
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->log_enabled || mes->log_slot >= RDNA3_MAX_DMA)
        return RDNA3_E_NOTREADY;
    return rdna3_mes_log_drain(c, mes, NULL, 0, NULL);
}

int rdna3_mes_build_set_log_buffer(const rdna3_mes_t* mes,
                                   uint32_t packet[RDNA3_MES_API_FRAME_DWORDS])
{
    if (!mes || !packet) return RDNA3_E_INVAL;
    if (!mes->ready || mes->log_slot >= RDNA3_MAX_DMA || !mes->log_gpu || !mes->log_size)
        return RDNA3_E_NOTREADY;
    memset(packet, 0, RDNA3_MES_API_FRAME_DWORDS * sizeof(*packet));
    packet[0] = MES_HEADER(MES_SCH_API_SET_LOG_BUFFER);
    /* MESAPI__SET_LOGGING_BUFFER: header(1), log_type(1), logging_buffer_addr(2), number_of_entries(1), interrupt_entry(1), api_status(4) */
    packet[1] = 0; /* log_type: GFX queue type as conservative default */
    put64(packet, 2, mes->log_gpu); /* GART address; mapped by init_log_buffer */
    /* number of entries: derive from buffer size minus header, entry size is 32 bytes. */
    {
        uint32_t header_bytes = 32u; /* MES_LOG_ENTRY_HEADER is 32 bytes (4+4+8+8+8) */
        uint32_t entry_bytes = 32u;  /* MES_LOG_ENTRY_DATA is 32 bytes */
        uint32_t entries = (mes->log_size > header_bytes) ? ((mes->log_size - header_bytes) / entry_bytes) : 0u;
        packet[4] = entries;
        packet[5] = 0; /* interrupt_entry */
    }
    /* api_status at dword 6..9 filled by submit */
    return RDNA3_OK;
}

int rdna3_mes_set_log_buffer(rdna3_core_t* c, rdna3_mes_t* mes)
{
    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->booted || !mes->running) return RDNA3_E_NOTREADY;
    int rc = rdna3_mes_build_set_log_buffer(mes, packet);
    if (rc) return rc;
    rc = mes_submit_wait(c, mes, packet, 6u); /* api_status starts at dword 6 */
    if (rc) return rc;
    mes->log_enabled = 1;
    return RDNA3_OK;
}

int rdna3_mes_build_set_scheduling_config(const rdna3_mes_t* mes,
                                          uint32_t packet[RDNA3_MES_API_FRAME_DWORDS])
{
    if (!mes || !packet) return RDNA3_E_INVAL;
    if (!mes->ready) return RDNA3_E_NOTREADY;
    memset(packet, 0, RDNA3_MES_API_FRAME_DWORDS * sizeof(*packet));
    packet[0] = MES_HEADER(MES_SCH_API_SET_SCHEDULING_CONFIG);
    /* MESAPI__SET_SCHEDULING_CONFIG layout:
     * dword 0: header
     * dwords 1..10: grace_period_other_levels[5] (u64)
     * dwords 11..20: process_quantum_for_level[5] (u64)
     * dwords 21..30: process_grace_period_same_level[5] (u64)
     * dword 31: normal_yield_percent
     * dwords 32..35: api_status
     */
    for (uint32_t i = 0; i < 5u; i++) {
        put64(packet, 1u + i * 2u, 0u);           /* grace_period_other_levels */
        put64(packet, 11u + i * 2u, 1000000ull);   /* process_quantum_for_level (ns-ish units, conservative) */
        put64(packet, 21u + i * 2u, 1000000ull);   /* process_grace_period_same_level */
    }
    packet[31] = 10u; /* normal_yield_percent */
    return RDNA3_OK;
}

int rdna3_mes_set_scheduling_config(rdna3_core_t* c, rdna3_mes_t* mes)
{
    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->booted || !mes->running) return RDNA3_E_NOTREADY;
    int rc = rdna3_mes_build_set_scheduling_config(mes, packet);
    if (rc) return rc;
    rc = mes_submit_wait(c, mes, packet, 32u); /* api_status starts at dword 32 */
    if (rc) return rc;
    mes->scheduling_config_set = 1;
    return RDNA3_OK;
}

/* MES firmware version threshold for SET_HW_RESOURCES_1 support.
 * From amdgpu: GC 11.0.x MES v11 requires ucode version >= 0x52 (82) for
 * the SET_HW_RESOURCES_1 packet (opcode 19) with enable_mes_info_ctx.
 * The version is read from CP_MES_GP3_LO at hw_init time. */
#define MES_VERSION_HW_RESOURCES_1  0x52u

int rdna3_mes_hw_resources_1_supported(const rdna3_mes_t* mes)
{
    if (!mes || !mes->ready) return 0;
    /* MES v11 (GC 11.x) exposes SET_HW_RESOURCES_1 (opcode 19). Gate on the
     * scheduler firmware version read from CP_MES_GP3_LO (stored in sched_version).
     * Versions < 0x52 do not support the enable_mes_info_ctx field. */
    if (mes->sched_version < MES_VERSION_HW_RESOURCES_1) return 0;
    /* Require the scheduler context (used by enable_mes_info_ctx) to be initialized
     * for a meaningful submission. The scheduler MQD must be GART-mapped. */
    if (!mes->schq_initialized || !mes->schq_mqd_gpu) return 0;
    return 1;
}

int rdna3_mes_build_set_hw_resources_1(rdna3_core_t* c,
                                       const rdna3_mes_t* mes,
                                       uint32_t packet[RDNA3_MES_API_FRAME_DWORDS])
{
    if (!c || !mes || !packet) return RDNA3_E_INVAL;
    if (!mes->ready || mes->mes_ring_slot >= RDNA3_MAX_DMA ||
        !mes->doorbell_configured)
        return RDNA3_E_NOTREADY;
    if (!rdna3_mes_hw_resources_1_supported(mes))
        return RDNA3_E_UNSUPP;
    memset(packet, 0, RDNA3_MES_API_FRAME_DWORDS * sizeof(*packet));
    packet[0] = MES_HEADER(MES_SCH_API_SET_HW_RESOURCES_1);
    /* MESAPI_SET_HW_RESOURCES_1 layout:
     * dword 0: header
     * dwords 1..4: api_status
     * dwords 5..6: timestamp
     * dword 7: enable_mes_info_ctx/reserved
     * dwords 8..9: mes_info_ctx_mc_addr
     * dword 10: mes_info_ctx_size
     * dword 11: mes_kiq_unmap_timeout
     * dwords 12..13: cleaner_shader_fence_mc_addr (optional, zeroed)
     */
    /* api_status filled by submit at dword 1 */
    packet[5] = 0; packet[6] = 0; /* timestamp */
    if (mes->schq_mqd_gpu && mes->schq_mqd_size) {
        packet[7] = 1u; /* enable_mes_info_ctx */
        put64(packet, 8, mes->schq_mqd_gpu); /* GART address; mapped by init_scheduler_mqd */
        packet[10] = mes->schq_mqd_size;
        packet[11] = 100u; /* mes_kiq_unmap_timeout ms, conservative default */
    } else {
        packet[7] = 0;
    }
    return RDNA3_OK;
}

int rdna3_mes_set_hw_resources_1(rdna3_core_t* c, rdna3_mes_t* mes)
{
    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->booted || !mes->running) return RDNA3_E_NOTREADY;
    if (mes->hw_resources_1_set) return RDNA3_OK;
    if (!rdna3_mes_hw_resources_1_supported(mes)) return RDNA3_E_UNSUPP;
    int rc = rdna3_mes_build_set_hw_resources_1(c, mes, packet);
    if (rc) return rc;
    rc = mes_submit_wait(c, mes, packet, 1u); /* api_status starts at dword 1 */
    if (rc) return rc;
    mes->hw_resources_1_set = 1;
    return RDNA3_OK;
}

static int mes_build_set_hw_resources_for_ring(rdna3_core_t* c,
                                                const rdna3_mes_t* mes,
                                                uint64_t sch_ctx_iova,
                                                uint64_t ring_iova,
                                                uint32_t ring_size,
                                                uint32_t packet[RDNA3_MES_API_FRAME_DWORDS])
{
    if (!c || !mes || !packet) return RDNA3_E_INVAL;
    if ((!mes->ready && !mes->booted) || !sch_ctx_iova || !ring_iova || !ring_size)
        return RDNA3_E_NOTREADY;
    if ((ring_iova & 0xFFFu) || (sch_ctx_iova & 0xFFFu))
        return RDNA3_E_INVAL;

    memset(packet, 0, RDNA3_MES_API_FRAME_DWORDS * sizeof(*packet));
    packet[0] = MES_HEADER(MES_SCH_API_SET_HW_RESOURCES);
    /* VMID masks / paging_vmid are programmed from configured state (GMC-derived or zero). */
    packet[1] = mes->vmid_mask_mmhub;
    packet[2] = mes->vmid_mask_gfxhub;
    packet[3] = mes->gds_size;
    packet[4] = mes->paging_vmid;

    /* HQDs the firmware may use (amdgpu_mes_init): gfx queue 0 and compute queues 0-1
     * stay with the driver. */
    for (uint32_t i = 0; i < 4u; i++) packet[5 + i] = 0xCu;      /* compute_hqd_mask */
    packet[13] = 0x2u;                                           /* gfx_hqd_mask */
    packet[15] = packet[16] = 0xFCu;                             /* sdma_hqd_mask */
    for (uint32_t i = 0; i < 5u; i++) packet[17 + i] = MES_AGG_DOORBELL + 2u * i;

    /* Driver-owned DMA addresses only (ring/WB/scheduler context). */
    put64(packet, 22, sch_ctx_iova);
    put64(packet, 24, ring_iova + ring_size + RDNA3_MES_WB_RING_FENCE_OFF);

    /* HW register bases from IP discovery (verified driver data). */
    uint32_t bases[8];
    mes_copy_ip_bases(c, RDNA3_HWID_GC, bases);
    for (uint32_t i = 0; i < 8; i++) packet[26 + i] = bases[i];
    mes_copy_ip_bases(c, RDNA3_HWID_MMHUB, bases);
    for (uint32_t i = 0; i < 8; i++) packet[34 + i] = bases[i];
    mes_copy_ip_bases(c, RDNA3_HWID_OSSSYS, bases);
    for (uint32_t i = 0; i < 8; i++) packet[42 + i] = bases[i];

    /* api_status (dwords 50..53) is filled by mes_submit_wait(). */

    /* Conservative bring-up flags (MES v11 SET_HW_RESOURCES). */
    uint32_t flags = 0;
    flags |= (1u << 0);  /* disable_reset */
    flags |= (1u << 1);  /* use_different_vmid_compute */
    if (!mes->log_enabled)
        flags |= (1u << 2);  /* disable_mes_log */
    flags |= (1u << 6);  /* enable_level_process_quantum_check */
    flags |= (1u << 10); /* enable_reg_active_poll */
    packet[54] = flags;
    packet[55] = 50u; /* oversubscription_timer */
    if (mes->log_gpu) {
        /* event_intr_history_gpu_mc_ptr (dwords 58..59) points to log buffer when available. */
        put64(packet, 58, mes->log_gpu);
    }
    return RDNA3_OK;
}

int rdna3_mes_build_set_hw_resources(rdna3_core_t* c,
                                     const rdna3_mes_t* mes,
                                     uint32_t packet[RDNA3_MES_API_FRAME_DWORDS])
{
    if (!c || !mes || !packet) return RDNA3_E_INVAL;
    if (mes->mes_ring_slot >= RDNA3_MAX_DMA || !mes->doorbell_configured)
        return RDNA3_E_NOTREADY;
    /* The scheduler context follows the writeback page. */
    if (!mes->mes_ring_gpu) return RDNA3_E_NOTREADY;
    const uint64_t gpu = mes->mes_ring_gpu;
    return mes_build_set_hw_resources_for_ring(c, mes,
                                               gpu + mes->mes_ring_size + RDNA3_MES_WB_SIZE,
                                               gpu,
                                               mes->mes_ring_size,
                                               packet);
}

int rdna3_mes_set_hw_resources(rdna3_core_t* c, rdna3_mes_t* mes)
{
    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->booted || !mes->running) return RDNA3_E_NOTREADY;

    int rc = rdna3_mes_build_set_hw_resources(c, mes, packet);
    if (rc) return rc;
    /* SET_HW_RESOURCES api_status starts at dword 50 (MES v11, pack(4)). */
    rc = mes_submit_wait(c, mes, packet, 50u);
    if (rc) return rc;
    mes->hw_resources_set = 1;
    return RDNA3_OK;
}

int rdna3_mes_build_add_queue(rdna3_mes_t* mes,
                              const rdna3_mes_queue_t* q,
                              const rdna3_mes_queue_hw_t* hw,
                              uint32_t packet[RDNA3_MES_API_FRAME_DWORDS])
{
    if (!mes || !q || !hw || !packet) return RDNA3_E_INVAL;
    if (!mes->ready && !mes->booted) return RDNA3_E_NOTREADY;
    if ((unsigned)q->queue_type > RDNA3_MES_QUEUE_SDMA || (q->doorbell_index & 3u) ||
        !hw->mqd_gpu || !hw->wptr_gpu || !hw->page_table_base ||
        !hw->process_ctx_gpu || !hw->gang_ctx_gpu || (hw->mqd_gpu & 3u) || (hw->wptr_gpu & 7u) ||
        (hw->process_ctx_gpu & 0xFFFu) || (hw->gang_ctx_gpu & 0xFFFu))
        return RDNA3_E_INVAL;

    /* union MESAPI__ADD_QUEUE (mes_v11_api_def.h, pack(4)), as filled by
     * mes_userq_map(). MES picks the VMID itself from the masks in SET_HW_RESOURCES. */
    memset(packet, 0, RDNA3_MES_API_FRAME_DWORDS * sizeof(*packet));
    packet[0] = MES_HEADER(MES_SCH_API_ADD_QUEUE);
    packet[1] = q->pasid;                           /* process_id (PASID), 0 for kernel/internal */
    put64(packet, 2, hw->page_table_base);
    put64(packet, 6, hw->va_end);                   /* process_va_start stays 0 */
    put64(packet, 8, MES_PROCESS_QUANTUM);
    put64(packet, 10, hw->process_ctx_gpu);
    put64(packet, 12, MES_GANG_QUANTUM);
    put64(packet, 14, hw->gang_ctx_gpu);
    packet[16] = 1;                                 /* inprocess_gang_priority: normal */
    packet[17] = 1;                                 /* global priority: normal */
    packet[18] = q->doorbell_index >> 2;            /* dword index */
    put64(packet, 19, hw->mqd_gpu);
    put64(packet, 21, hw->wptr_gpu);
    packet[27] = (uint32_t)q->queue_type;
    packet[35] = hw->vm_context_cntl;
    return RDNA3_OK;
}

static int mes_find_queue(const rdna3_mes_t* mes, rdna3_mes_queue_type_t type,
                          uint32_t pipe, uint32_t queue)
{
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++)
        if (mes->queues[i].used && mes->queues[i].type == type &&
            mes->queues[i].pipe == pipe && mes->queues[i].queue == queue)
            return (int)i;
    return -1;
}

static int mes_find_slot_any(const rdna3_mes_t* mes, rdna3_mes_queue_type_t type,
                             uint32_t pipe, uint32_t queue)
{
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++)
        if (mes->queues[i].state != RDNA3_MES_QSTATE_FREE &&
            mes->queues[i].type == type && mes->queues[i].pipe == pipe && mes->queues[i].queue == queue)
            return (int)i;
    return -1;
}

static int mes_submit_wait(rdna3_core_t* c, rdna3_mes_t* mes,
                           uint32_t packet[RDNA3_MES_API_FRAME_DWORDS],
                           uint32_t status_dword)
{
    if (!mes) return RDNA3_E_INVAL;
    const uint32_t ring_size = mes->mes_ring_size;
    const uint64_t ring_iova = mes->mes_ring_gpu;
    uint64_t* wptr = &mes->mes_wptr;
    uint64_t* next_fence = &mes->next_fence;
    uint8_t *ring = NULL, *wb = NULL;
    int rc = mes_ring_cpu_for(c, mes->mes_ring_slot, ring_size, &ring, &wb);
    if (rc) return rc;
    if (!mes->running || !mes->doorbell_configured || !ring_iova)
        return RDNA3_E_NOTREADY;

    const uint32_t frame_dwords = RDNA3_MES_API_FRAME_DWORDS;
    const uint32_t ring_dwords = ring_size / sizeof(uint32_t);
    /* MES v11 ring pointers are 64-bit dword counters (see amdgpu MES ring funcs). */
    /* The HQD runs with NO_UPDATE_RPTR, so space is tracked by completed fences. */
    uint64_t rptr = __atomic_load_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_RETIRED_OFF),
                                    __ATOMIC_ACQUIRE);
    if (*wptr < rptr || *wptr - rptr + frame_dwords * 2u > ring_dwords)
        return RDNA3_E_NOSPC;

    uint64_t api_fence_addr = ring_iova + ring_size + RDNA3_MES_WB_API_FENCE_OFF;
    uint64_t ring_fence_addr = ring_iova + ring_size + RDNA3_MES_WB_RING_FENCE_OFF;
    uint64_t fence = ++(*next_fence);
    if (!fence) fence = ++(*next_fence);
    __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_API_FENCE_OFF), 0,
                     __ATOMIC_RELEASE);
    __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_RING_FENCE_OFF), 0,
                     __ATOMIC_RELEASE);

    /* MES_API_STATUS is { u64 completion_fence_addr; u64 completion_fence_value; }. */
    put64(packet, status_dword, api_fence_addr);
    put64(packet, status_dword + 2u, fence);

    uint32_t first = (uint32_t)(*wptr % ring_dwords);
    memcpy(ring + (size_t)first * sizeof(uint32_t), packet,
           frame_dwords * sizeof(uint32_t));
    *wptr += frame_dwords;

    /* Query-scheduler-status is the ring retirement fence used by upstream amdgpu.
     * It must follow the API packet in the same ring submission. */
    uint32_t query[RDNA3_MES_API_FRAME_DWORDS] = {0};
    query[0] = MES_HEADER(MES_SCH_API_QUERY_SCHEDULER_STATUS);
    put64(query, 2u, ring_fence_addr);   /* dword 1 is mes_healthy */
    put64(query, 4u, fence);
    uint32_t second = (uint32_t)(*wptr % ring_dwords);
    memcpy(ring + (size_t)second * sizeof(uint32_t), query,
           frame_dwords * sizeof(uint32_t));
    *wptr += frame_dwords;

    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_WPTR_OFF),
                     *wptr, __ATOMIC_RELEASE);
    rc = rdna3_bar_write64(c, mes->doorbell_bar, mes->doorbell_offset, *wptr);
    if (rc) {
        /* Doorbell write failed: rollback software pointers so ring stays consistent. */
        *wptr -= frame_dwords * 2u;
        (*next_fence)--;
        __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_WPTR_OFF),
                         *wptr, __ATOMIC_RELEASE);
        return rc;
    }

    for (uint32_t elapsed = 0; elapsed <= MES_RING_TIMEOUT_MS; elapsed++) {
        uint64_t api_done = __atomic_load_n(
            (volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_API_FENCE_OFF), __ATOMIC_ACQUIRE);
        uint64_t ring_done = __atomic_load_n(
            (volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_RING_FENCE_OFF), __ATOMIC_ACQUIRE);
        if (api_done == fence && ring_done == fence) {
            __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_RETIRED_OFF),
                             *wptr, __ATOMIC_RELEASE);
            return RDNA3_OK;
        }
        if (elapsed == MES_RING_TIMEOUT_MS) break;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

/* ---- untrusted queue parameters (they come from user space through MesMapQueue) ----
 * The MQD, the wptr writeback, and the page-table root are GPU addresses the MES firmware
 * will read and write. They must therefore point into DMA slots this driver allocated,
 * never into the driver's own MES/ring buffers, and must not overlap each other. */

static int mes_slot_is_internal(const rdna3_core_t* c, const rdna3_mes_t* mes, uint32_t idx)
{
    if (idx == mes->fw[0].slot || idx == mes->fw[0].data_slot ||
        idx == mes->fw[1].slot || idx == mes->fw[1].data_slot ||
        idx == mes->mes_ring_slot || idx == mes->schq_mqd_slot || idx == mes->log_slot)
        return 1;
    for (uint32_t i = 0; i < RDNA3_MAX_RINGS; i++)
        if (c->rings[i].used && c->rings[i].slot == idx)
            return 1;
    return 0;
}

/* [addr, addr+len) must lie wholly inside one user-visible DMA slot. */
static int mes_user_dma_slot(const rdna3_core_t* c, const rdna3_mes_t* mes,
                             uint64_t addr, uint64_t len)
{
    uint64_t end = addr + len;
    if (len == 0 || end < addr) return -1;          /* empty or wrapped */
    for (uint32_t i = 0; i < RDNA3_MAX_DMA; i++) {
        const rdna3_dma_slot_t* d = &c->dma[i];
        if (!d->used || !d->size) continue;
        uint64_t dend = d->iova + d->size;
        if (dend < d->iova) continue;
        if (addr >= d->iova && end <= dend)
            return !mes_slot_is_internal(c, mes, i) ? (int)i : -1;
    }
    return -1;
}

static int mes_ranges_overlap(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen)
{
    return a < b + blen && b < a + alen;
}

static int mes_validate_queue(rdna3_core_t* c, const rdna3_mes_t* mes,
                              const rdna3_gmc_t* gmc,
                              const rdna3_mes_queue_t* q)
{
    uint8_t bar_idx, bar_type;
    uint64_t bar_size = 0;

    if ((unsigned)q->queue_type > RDNA3_MES_QUEUE_SDMA) return RDNA3_E_INVAL;
    if (q->pipe_id >= RDNA3_MES_MAX_PIPES || q->queue_id >= RDNA3_MES_MAX_HW_QUEUES)
        return RDNA3_E_INVAL;
    /* amdgpu's GFX11 topology has two graphics pipes with two queues each.
     * Compute MEC topology is four pipes/eight queues per pipe. */
    if (q->queue_type == RDNA3_MES_QUEUE_GFX &&
        (q->pipe_id >= 2u || q->queue_id >= 2u))
        return RDNA3_E_INVAL;

    /* The queue runs in a registered GMC GPUVM context: VMID 0 is the kernel/GART
     * context, and only driver-allocated VMIDs (1..7) have a page-table root. */
    if (!gmc || !gmc->ready) return RDNA3_E_NOTREADY;
    if (q->vmid < RDNA3_VMID_FIRST || q->vmid >= RDNA3_VMID_FIRST + RDNA3_VMID_COUNT)
        return RDNA3_E_INVAL;
    {
        const rdna3_vm_t* vm = &gmc->vm[q->vmid - RDNA3_VMID_FIRST];
        if (!vm->used || !vm->tables[0].cpu) return RDNA3_E_INVAL;
        /* The page-table root must be the one registered for this VMID (not a
         * foreign/forged slot). */
        if (q->page_table_iova != vm->tables[0].iova) return RDNA3_E_INVAL;
    }

    /* 64-bit doorbell slot inside the doorbell BAR; never the MES ring's own doorbell,
     * never one that a mapped queue already uses. */
    if (!mes->doorbell_configured || !c->hal.bar_info) return RDNA3_E_NOTREADY;
    if (q->doorbell_index & 7u) return RDNA3_E_INVAL;
    if (c->hal.bar_info(c->hal.ctx, mes->doorbell_bar, &bar_idx, &bar_size, &bar_type))
        return RDNA3_E_IO;
    if ((uint64_t)q->doorbell_index + 8u > bar_size) return RDNA3_E_INVAL;
    if (q->doorbell_index == mes->doorbell_offset ||
        q->doorbell_index == RDNA3_MES_KIQ_DOORBELL_OFFSET) return RDNA3_E_REJECT;
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++)
        if (mes->queues[i].used && mes->queues[i].doorbell_offset == q->doorbell_index)
            return RDNA3_E_REJECT;

    /* MQD and wptr are user DMA objects. The page-table root is NOT: it belongs to the GMC VM
     * context (allocated by rdna3_vm_pt_init, not a user-visible DMA slot), so it is authenticated
     * above by matching the VMID's registered root instead. */
    if (mes_user_dma_slot(c, mes, q->mqd_iova, RDNA3_MES_MQD_SIZE) < 0 ||
        mes_user_dma_slot(c, mes, q->wptr_iova, 8u) < 0)
        return RDNA3_E_INVAL;
    if (mes_ranges_overlap(q->mqd_iova, RDNA3_MES_MQD_SIZE, q->wptr_iova, 8u) ||
        mes_ranges_overlap(q->mqd_iova, RDNA3_MES_MQD_SIZE, q->page_table_iova, RDNA3_MES_PT_SIZE) ||
        mes_ranges_overlap(q->wptr_iova, 8u, q->page_table_iova, RDNA3_MES_PT_SIZE))
        return RDNA3_E_INVAL;
    return RDNA3_OK;
}

static int mes_flush_vmid_tlb(rdna3_core_t* c, rdna3_mes_t* mes, uint32_t vmid)
{
    uint32_t hw_vmid;
    if (!c || !mes || !mes->gmc || !mes->gmc->ready) return RDNA3_OK;
    if (vmid < RDNA3_VMID_FIRST || vmid >= RDNA3_VMID_FIRST + RDNA3_VMID_COUNT)
        return RDNA3_OK;
    /* Guard: mock/partial GMC setups may not have hub register tables. */
    if (!mes->gmc->hub[RDNA3_HUB_GFX].regs || !mes->gmc->hub[RDNA3_HUB_MM].regs)
        return RDNA3_OK;
    hw_vmid = 8u + (vmid - 1u);
    return rdna3_gmc_flush_tlb(c, mes->gmc, hw_vmid);
}

/* GART-map the pages covering [iova, iova+len). */
static int mes_gart_map(rdna3_mes_t* mes, uint64_t iova, uint64_t len,
                        uint64_t* base, uint32_t* pages, uint64_t* gpu)
{
    const uint64_t first = iova & ~0xFFFull;
    int rc = mes_map_image(mes, first, iova + len - first, base, pages);
    if (!rc) *gpu = *base + (iova - first);
    return rc;
}

/* Drop the GART mappings and DMA pins of a queue record. */
static void mes_queue_release(rdna3_core_t* c, rdna3_mes_t* mes, uint32_t i)
{
    if (!c || !mes || i >= RDNA3_MES_MAX_QUEUES) return;
    if (mes->queues[i].mqd_pages && mes->mapper.unmap)
        mes->mapper.unmap(mes->mapper.ctx, mes->queues[i].mqd_gart, mes->queues[i].mqd_pages);
    if (mes->queues[i].wptr_pages && mes->mapper.unmap)
        mes->mapper.unmap(mes->mapper.ctx, mes->queues[i].wptr_gart, mes->queues[i].wptr_pages);
    mes->queues[i].mqd_pages = mes->queues[i].wptr_pages = 0;
    mes->queues[i].mqd_gart = mes->queues[i].wptr_gart = 0;
    (void)rdna3_dma_unpin(c, mes->queues[i].mqd_slot);
    (void)rdna3_dma_unpin(c, mes->queues[i].wptr_slot);
}

/* GART address of a page inside the block rdna3_mes_hw_init() mapped. */
static uint64_t mes_ctx_gpu(const rdna3_mes_t* mes, uint32_t page)
{
    return mes->mes_ring_gpu + (uint64_t)page * 4096u;
}

static int mes_add_queue_into_slot(rdna3_core_t* c, rdna3_mes_t* mes,
                                   const rdna3_gmc_t* gmc,
                                   const rdna3_mes_queue_t* q,
                                   int slot_idx, uint64_t owner, uint32_t pasid)
{
    if (!c || !mes || !q || !gmc) return RDNA3_E_INVAL;
    if (slot_idx < 0 || slot_idx >= (int)RDNA3_MES_MAX_QUEUES) return RDNA3_E_INVAL;
    if (!mes->running || !mes->mapped_pages) return RDNA3_E_NOTREADY;
    if (gmc) mes->gmc = (rdna3_gmc_t*)gmc;

    int rc = mes_validate_queue(c, mes, gmc, q);
    if (rc) return rc;

    /* Slot must be free or a reserved CREATED slot for this same queue. */
    if (mes->queues[slot_idx].state == RDNA3_MES_QSTATE_MAPPED ||
        mes->queues[slot_idx].state == RDNA3_MES_QSTATE_SUSPENDED)
        return RDNA3_E_REJECT;
    if (mes->queues[slot_idx].state == RDNA3_MES_QSTATE_CREATED) {
        if (mes->queues[slot_idx].type != q->queue_type ||
            mes->queues[slot_idx].pipe != q->pipe_id ||
            mes->queues[slot_idx].queue != q->queue_id ||
            mes->queues[slot_idx].vmid != q->vmid)
            return RDNA3_E_REJECT;
        if (!mes_queue_owned_by(mes, slot_idx, owner)) return RDNA3_E_REJECT;
    } else if (mes->queues[slot_idx].state != RDNA3_MES_QSTATE_FREE) {
        return RDNA3_E_REJECT;
    }

    /* Reject duplicates in any other slot. */
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++) {
        if ((int)i == slot_idx) continue;
        if (mes->queues[i].state == RDNA3_MES_QSTATE_FREE) continue;
        if (mes->queues[i].type == q->queue_type &&
            mes->queues[i].pipe == q->pipe_id &&
            mes->queues[i].queue == q->queue_id)
            return RDNA3_E_REJECT;
    }

    int mqd_slot = mes_user_dma_slot(c, mes, q->mqd_iova, RDNA3_MES_MQD_SIZE);
    int wptr_slot = mes_user_dma_slot(c, mes, q->wptr_iova, 8u);
    if (mqd_slot < 0 || wptr_slot < 0) return RDNA3_E_INVAL;

    /* Pin before MES sees the addresses, so FreeDMA cannot race the hardware map. */
    if ((rc = rdna3_dma_pin(c, (uint32_t)mqd_slot))) return rc;
    if ((rc = rdna3_dma_pin(c, (uint32_t)wptr_slot))) {
        (void)rdna3_dma_unpin(c, (uint32_t)mqd_slot); return rc;
    }
    /* A CREATED record does not count: the process context is in use only once mapped. */
    int process_live = 0;
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++)
        if ((int)i != slot_idx && mes->queues[i].used && mes->queues[i].vmid == q->vmid) process_live = 1;

    rdna3_mes_queue_hw_t hw = {0};
    uint64_t mqd_gart = 0, wptr_gart = 0;
    uint32_t mqd_pages = 0, wptr_pages = 0;
    const uint32_t proc_page = PG_PROC_CTX + (q->vmid - RDNA3_VMID_FIRST);
    const uint32_t gang_page = PG_GANG_CTX + (uint32_t)slot_idx;
    rc = mes_gart_map(mes, q->mqd_iova, RDNA3_MES_MQD_SIZE, &mqd_gart, &mqd_pages, &hw.mqd_gpu);
    if (!rc) rc = mes_gart_map(mes, q->wptr_iova, 8u, &wptr_gart, &wptr_pages, &hw.wptr_gpu);
    if (!rc) {
        void* opaque = NULL;
        rc = rdna3_dma_get(c, mes->mes_ring_slot, &opaque);
        uint8_t* cpu = rc ? NULL : (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
        if (!rc && !cpu) rc = RDNA3_E_UNSUPP;
        if (!rc) {
            memset(cpu + (size_t)gang_page * 4096u, 0, 4096u);
            if (!process_live) memset(cpu + (size_t)proc_page * 4096u, 0, 4096u);
            __atomic_thread_fence(__ATOMIC_RELEASE);
        }
    }
    hw.page_table_base = q->page_table_iova |
                         RDNA3_PTE_VALID | RDNA3_PTE_SYSTEM | RDNA3_PTE_SNOOPED;
    hw.process_ctx_gpu = mes_ctx_gpu(mes, proc_page);
    hw.gang_ctx_gpu = mes_ctx_gpu(mes, gang_page);
    hw.va_end = RDNA3_VM_PAGES - 1u;
    hw.vm_context_cntl = gmc->vm_context_cntl;

    rdna3_mes_queue_t q2 = *q;
    q2.pasid = pasid;
    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    if (!rc) rc = rdna3_mes_build_add_queue(mes, &q2, &hw, packet);
    if (!rc) rc = mes_submit_wait(c, mes, packet, 37u); /* api_status starts at dword 37 */
    if (rc) {
        if (mqd_pages) mes->mapper.unmap(mes->mapper.ctx, mqd_gart, mqd_pages);
        if (wptr_pages) mes->mapper.unmap(mes->mapper.ctx, wptr_gart, wptr_pages);
        (void)rdna3_dma_unpin(c, (uint32_t)wptr_slot);
        (void)rdna3_dma_unpin(c, (uint32_t)mqd_slot);
        return rc;
    }

    /* Commit slot (preserve reserved slot identity). */
    memset(&mes->queues[slot_idx], 0, sizeof(mes->queues[slot_idx]));
    mes->queues[slot_idx].mqd_gart = mqd_gart;
    mes->queues[slot_idx].mqd_pages = mqd_pages;
    mes->queues[slot_idx].wptr_gart = wptr_gart;
    mes->queues[slot_idx].wptr_pages = wptr_pages;
    mes->queues[slot_idx].used = 1;
    mes->queues[slot_idx].state = RDNA3_MES_QSTATE_MAPPED;
    mes->queues[slot_idx].mqd_slot = (uint32_t)mqd_slot;
    mes->queues[slot_idx].wptr_slot = (uint32_t)wptr_slot;
    mes->queues[slot_idx].type = q->queue_type;
    mes->queues[slot_idx].pipe = q->pipe_id;
    mes->queues[slot_idx].queue = q->queue_id;
    mes->queues[slot_idx].vmid = q->vmid;
    mes->queues[slot_idx].owner = owner;
    mes->queues[slot_idx].pasid = pasid;
    mes->queues[slot_idx].doorbell_offset = q->doorbell_index;
    mes->queues[slot_idx].page_table_iova = q->page_table_iova;
    mes->queues[slot_idx].mqd_iova = q->mqd_iova;
    mes->queues[slot_idx].wptr_iova = q->wptr_iova;
    mes->queues[slot_idx].gang_id = (uint32_t)slot_idx;
    if (q->queue_type == RDNA3_MES_QUEUE_GFX) mes->gfx_mapped++;
    else if (q->queue_type == RDNA3_MES_QUEUE_COMPUTE) mes->compute_mapped++;
    else mes->sdma_mapped++;
    return RDNA3_OK;
}

int rdna3_mes_add_queue(rdna3_core_t* c, rdna3_mes_t* mes,
                        const rdna3_gmc_t* gmc,
                        const rdna3_mes_queue_t* q)
{
    if (!c || !mes || !q) return RDNA3_E_INVAL;
    if (!mes->running || !mes->mapped_pages) return RDNA3_E_NOTREADY;
    if (mes_find_queue(mes, q->queue_type, q->pipe_id, q->queue_id) >= 0)
        return RDNA3_E_REJECT;
    /* Also reject if a lifecycle-reserved (CREATED) slot exists. */
    if (mes_find_slot_any(mes, q->queue_type, q->pipe_id, q->queue_id) >= 0)
        return RDNA3_E_REJECT;
    int free_slot = -1;
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++)
        if (mes->queues[i].state == RDNA3_MES_QSTATE_FREE) { free_slot = (int)i; break; }
    if (free_slot < 0) return RDNA3_E_NOSPC;
    /* Legacy/kernel path: owner 0. */
    return mes_add_queue_into_slot(c, mes, gmc, q, free_slot, 0, q->pasid);
}

int rdna3_mes_remove_queue(rdna3_core_t* c, rdna3_mes_t* mes,
                           rdna3_mes_queue_type_t type,
                           uint32_t pipe, uint32_t queue);

static int mes_queue_owned_by(const rdna3_mes_t* mes, int idx, uint64_t owner)
{
    if (idx < 0 || idx >= (int)RDNA3_MES_MAX_QUEUES) return 0;
    /* Kernel/internal caller (owner==0) may operate only on kernel-owned queues.
     * User callers must match the queue owner exactly. */
    if (owner == 0) return mes->queues[idx].owner == 0;
    return mes->queues[idx].owner == owner;
}

int rdna3_mes_queue_lookup(const rdna3_mes_t* mes,
                           rdna3_mes_queue_type_t type,
                           uint32_t pipe_id, uint32_t queue_id,
                           uint32_t* out_vmid, uint64_t* out_owner,
                           uint32_t* out_state)
{
    if (out_vmid) *out_vmid = 0;
    if (out_owner) *out_owner = 0;
    if (out_state) *out_state = RDNA3_MES_QSTATE_FREE;
    if (!mes) return RDNA3_E_INVAL;
    int idx = mes_find_queue(mes, type, pipe_id, queue_id);
    if (idx < 0) {
        /* Also look for created-but-not-mapped slots. */
        for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++) {
            if (mes->queues[i].state != RDNA3_MES_QSTATE_FREE &&
                mes->queues[i].type == type && mes->queues[i].pipe == pipe_id &&
                mes->queues[i].queue == queue_id) { idx = (int)i; break; }
        }
    }
    if (idx < 0) return RDNA3_E_NOENT;
    if (out_vmid) *out_vmid = mes->queues[idx].vmid;
    if (out_owner) *out_owner = mes->queues[idx].owner;
    if (out_state) *out_state = mes->queues[idx].state;
    return RDNA3_OK;
}

int rdna3_mes_queue_create(rdna3_mes_t* mes, rdna3_mes_queue_type_t type,
                           uint32_t pipe_id, uint32_t queue_id,
                           uint32_t vmid, uint64_t owner)
{
    if (!mes) return RDNA3_E_INVAL;
    if ((unsigned)type > RDNA3_MES_QUEUE_SDMA) return RDNA3_E_INVAL;
    if (pipe_id >= RDNA3_MES_MAX_PIPES || queue_id >= RDNA3_MES_MAX_HW_QUEUES)
        return RDNA3_E_INVAL;
    if (vmid < RDNA3_VMID_FIRST || vmid >= RDNA3_VMID_FIRST + RDNA3_VMID_COUNT)
        return RDNA3_E_INVAL;
    if (mes_find_queue(mes, type, pipe_id, queue_id) >= 0)
        return RDNA3_E_REJECT;
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++) {
        if (mes->queues[i].state != RDNA3_MES_QSTATE_FREE &&
            mes->queues[i].type == type && mes->queues[i].pipe == pipe_id &&
            mes->queues[i].queue == queue_id)
            return RDNA3_E_REJECT;
    }
    int free_slot = -1;
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++)
        if (mes->queues[i].state == RDNA3_MES_QSTATE_FREE) { free_slot = (int)i; break; }
    if (free_slot < 0) return RDNA3_E_NOSPC;
    memset(&mes->queues[free_slot], 0, sizeof(mes->queues[free_slot]));
    mes->queues[free_slot].state = RDNA3_MES_QSTATE_CREATED;
    mes->queues[free_slot].used = 0;
    mes->queues[free_slot].type = type;
    mes->queues[free_slot].pipe = pipe_id;
    mes->queues[free_slot].queue = queue_id;
    mes->queues[free_slot].vmid = vmid;
    mes->queues[free_slot].owner = owner;
    return RDNA3_OK;
}

int rdna3_mes_queue_map(rdna3_core_t* c, rdna3_mes_t* mes,
                        const rdna3_gmc_t* gmc,
                        const rdna3_mes_queue_t* q, uint64_t owner)
{
    if (!c || !mes || !q) return RDNA3_E_INVAL;
    if (!gmc) return RDNA3_E_INVAL;
    mes->gmc = (rdna3_gmc_t*)gmc;
    int idx = mes_find_slot_any(mes, q->queue_type, q->pipe_id, q->queue_id);
    if (idx >= 0) {
        if (!mes_queue_owned_by(mes, idx, owner)) return RDNA3_E_REJECT;
        if (mes->queues[idx].vmid != q->vmid) return RDNA3_E_REJECT;
        if (mes->queues[idx].state == RDNA3_MES_QSTATE_MAPPED ||
            mes->queues[idx].state == RDNA3_MES_QSTATE_SUSPENDED)
            return RDNA3_E_REJECT;
        /* CREATED slot: map into the same reserved slot. */
    } else {
        /* Implicit create for compatibility with simple callers. */
        int rc = rdna3_mes_queue_create(mes, q->queue_type, q->pipe_id, q->queue_id, q->vmid, owner);
        if (rc) return rc;
        idx = mes_find_slot_any(mes, q->queue_type, q->pipe_id, q->queue_id);
        if (idx < 0) return RDNA3_E_NOSPC;
    }
    return mes_add_queue_into_slot(c, mes, gmc, q, idx, owner, q->pasid);
}

int rdna3_mes_queue_unmap(rdna3_core_t* c, rdna3_mes_t* mes,
                          rdna3_mes_queue_type_t type,
                          uint32_t pipe_id, uint32_t queue_id,
                          uint64_t owner)
{
    if (!c || !mes) return RDNA3_E_INVAL;
    int idx = mes_find_slot_any(mes, type, pipe_id, queue_id);
    if (idx < 0) return RDNA3_E_NOENT;
    if (!mes_queue_owned_by(mes, idx, owner)) return RDNA3_E_REJECT;
    if (mes->queues[idx].state == RDNA3_MES_QSTATE_CREATED) return RDNA3_E_NOTREADY;
    if (mes->queues[idx].state != RDNA3_MES_QSTATE_MAPPED &&
        mes->queues[idx].state != RDNA3_MES_QSTATE_SUSPENDED)
        return RDNA3_E_NOTREADY;

    uint32_t vmid = mes->queues[idx].vmid;
    uint64_t own = mes->queues[idx].owner;
    uint32_t pasid = mes->queues[idx].pasid;
    int rc = rdna3_mes_remove_queue(c, mes, type, pipe_id, queue_id);
    if (rc) return rc;
    /* remove_queue cleared the slot; restore as CREATED for possible remap/destroy. */
    int slot = mes_find_slot_any(mes, type, pipe_id, queue_id);
    if (slot < 0) {
        for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++) {
            if (mes->queues[i].state == RDNA3_MES_QSTATE_FREE) { slot = (int)i; break; }
        }
    }
    if (slot >= 0) {
        memset(&mes->queues[slot], 0, sizeof(mes->queues[slot]));
        mes->queues[slot].state = RDNA3_MES_QSTATE_CREATED;
        mes->queues[slot].type = type;
        mes->queues[slot].pipe = pipe_id;
        mes->queues[slot].queue = queue_id;
        mes->queues[slot].vmid = vmid;
        mes->queues[slot].owner = own;
        mes->queues[slot].pasid = pasid;
    }
    return RDNA3_OK;
}

int rdna3_mes_queue_destroy(rdna3_core_t* c, rdna3_mes_t* mes,
                            rdna3_mes_queue_type_t type,
                            uint32_t pipe_id, uint32_t queue_id,
                            uint64_t owner)
{
    (void)c;
    if (!mes) return RDNA3_E_INVAL;
    int idx = mes_find_slot_any(mes, type, pipe_id, queue_id);
    if (idx < 0) return RDNA3_E_NOENT;
    if (!mes_queue_owned_by(mes, idx, owner)) return RDNA3_E_REJECT;
    if (mes->queues[idx].state == RDNA3_MES_QSTATE_MAPPED ||
        mes->queues[idx].state == RDNA3_MES_QSTATE_SUSPENDED)
        return RDNA3_E_REJECT; /* must unmap first */
    memset(&mes->queues[idx], 0, sizeof(mes->queues[idx]));
    return RDNA3_OK;
}

/* union MESAPI__SUSPEND / MESAPI__RESUME for one gang. */
static void mes_build_suspend_resume(const rdna3_mes_t* mes, uint32_t opcode, int idx,
                                     uint32_t packet[RDNA3_MES_API_FRAME_DWORDS])
{
    memset(packet, 0, RDNA3_MES_API_FRAME_DWORDS * sizeof(*packet));
    packet[0] = MES_HEADER(opcode);
    put64(packet, 2, mes_ctx_gpu(mes, PG_GANG_CTX + (uint32_t)idx));
    if (opcode == RDNA3_MES_SCH_API_SUSPEND) {
        put64(packet, 4, mes->mes_ring_gpu + mes->mes_ring_size + RDNA3_MES_WB_SUSPEND_FENCE_OFF);
        packet[6] = 1u;                                   /* suspend_fence_value */
        packet[11] = mes->queues[idx].doorbell_offset >> 2;
    } else {
        packet[8] = mes->queues[idx].doorbell_offset >> 2;
    }
}

int rdna3_mes_queue_suspend(rdna3_core_t* c, rdna3_mes_t* mes,
                            rdna3_mes_queue_type_t type,
                            uint32_t pipe_id, uint32_t queue_id,
                            uint64_t owner)
{
    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->running) return RDNA3_E_NOTREADY;
    int idx = mes_find_slot_any(mes, type, pipe_id, queue_id);
    if (idx < 0) return RDNA3_E_NOENT;
    if (!mes_queue_owned_by(mes, idx, owner)) return RDNA3_E_REJECT;
    if (mes->queues[idx].state != RDNA3_MES_QSTATE_MAPPED) return RDNA3_E_NOTREADY;
    mes_build_suspend_resume(mes, RDNA3_MES_SCH_API_SUSPEND, idx, packet);
    int rc = mes_submit_wait(c, mes, packet, 7u); /* api_status */
    if (rc) return rc;
    mes->queues[idx].state = RDNA3_MES_QSTATE_SUSPENDED;
    return RDNA3_OK;
}

int rdna3_mes_queue_resume(rdna3_core_t* c, rdna3_mes_t* mes,
                           rdna3_mes_queue_type_t type,
                           uint32_t pipe_id, uint32_t queue_id,
                           uint64_t owner)
{
    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->running) return RDNA3_E_NOTREADY;
    int idx = mes_find_slot_any(mes, type, pipe_id, queue_id);
    if (idx < 0) return RDNA3_E_NOENT;
    if (!mes_queue_owned_by(mes, idx, owner)) return RDNA3_E_REJECT;
    if (mes->queues[idx].state != RDNA3_MES_QSTATE_SUSPENDED) return RDNA3_E_NOTREADY;
    mes_build_suspend_resume(mes, RDNA3_MES_SCH_API_RESUME, idx, packet);
    int rc = mes_submit_wait(c, mes, packet, 4u); /* api_status */
    if (rc) return rc;
    mes->queues[idx].state = RDNA3_MES_QSTATE_MAPPED;
    return RDNA3_OK;
}

int rdna3_mes_remove_queues_for_owner(rdna3_core_t* c, rdna3_mes_t* mes, uint64_t owner)
{
    if (!c || !mes) return RDNA3_E_INVAL;
    if (owner == 0) return RDNA3_E_INVAL;
    int found = 0;
    for (;;) {
        int idx = -1;
        for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++) {
            if (mes->queues[i].state == RDNA3_MES_QSTATE_FREE) continue;
            if (mes->queues[i].owner != owner) continue;
            idx = (int)i;
            break;
        }
        if (idx < 0) break;
        found = 1;
        rdna3_mes_queue_type_t type = mes->queues[idx].type;
        uint32_t pipe = mes->queues[idx].pipe;
        uint32_t queue = mes->queues[idx].queue;
        uint32_t vmid = mes->queues[idx].vmid;
        if (mes->queues[idx].state == RDNA3_MES_QSTATE_MAPPED ||
            mes->queues[idx].state == RDNA3_MES_QSTATE_SUSPENDED) {
            if (mes->running) {
                int rc = rdna3_mes_queue_unmap(c, mes, type, pipe, queue, owner);
                if (rc) {
                    /* MES unusable: force local cleanup to avoid leaks/UAF. */
                    (void)mes_flush_vmid_tlb(c, mes, vmid);
                    mes_queue_release(c, mes, (uint32_t)idx);
                    if (type == RDNA3_MES_QUEUE_GFX && mes->gfx_mapped) mes->gfx_mapped--;
                    else if (type == RDNA3_MES_QUEUE_COMPUTE && mes->compute_mapped) mes->compute_mapped--;
                    else if (type == RDNA3_MES_QUEUE_SDMA && mes->sdma_mapped) mes->sdma_mapped--;
                    memset(&mes->queues[idx], 0, sizeof(mes->queues[idx]));
                }
                /* queue_unmap restores CREATED; destroy below. */
            } else {
                /* MES stopped: hardware queue is gone; drop local bookkeeping. */
                (void)mes_flush_vmid_tlb(c, mes, vmid);
                mes_queue_release(c, mes, (uint32_t)idx);
                if (type == RDNA3_MES_QUEUE_GFX && mes->gfx_mapped) mes->gfx_mapped--;
                else if (type == RDNA3_MES_QUEUE_COMPUTE && mes->compute_mapped) mes->compute_mapped--;
                else if (type == RDNA3_MES_QUEUE_SDMA && mes->sdma_mapped) mes->sdma_mapped--;
                memset(&mes->queues[idx], 0, sizeof(mes->queues[idx]));
                continue;
            }
        }
        /* CREATED or restored-after-unmap */
        idx = mes_find_slot_any(mes, type, pipe, queue);
        if (idx < 0) continue;
        if (mes->queues[idx].owner != owner) continue;
        if (mes->queues[idx].state == RDNA3_MES_QSTATE_MAPPED ||
            mes->queues[idx].state == RDNA3_MES_QSTATE_SUSPENDED) {
            /* Unexpected; force-clear. */
            (void)mes_flush_vmid_tlb(c, mes, mes->queues[idx].vmid);
            mes_queue_release(c, mes, (uint32_t)idx);
            memset(&mes->queues[idx], 0, sizeof(mes->queues[idx]));
            continue;
        }
        (void)rdna3_mes_queue_destroy(c, mes, type, pipe, queue, owner);
        idx = mes_find_slot_any(mes, type, pipe, queue);
        if (idx >= 0 && mes->queues[idx].owner == owner)
            memset(&mes->queues[idx], 0, sizeof(mes->queues[idx]));
    }
    return found ? RDNA3_OK : RDNA3_E_NOENT;
}

int rdna3_mes_remove_queues_for_vmid(rdna3_core_t* c, rdna3_mes_t* mes, uint32_t vmid)
{
    if (!c || !mes) return RDNA3_E_INVAL;
    if (vmid < RDNA3_VMID_FIRST || vmid >= RDNA3_VMID_FIRST + RDNA3_VMID_COUNT)
        return RDNA3_E_INVAL;
    int found = 0;
    for (;;) {
        int idx = -1;
        for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++) {
            if (mes->queues[i].state == RDNA3_MES_QSTATE_FREE || mes->queues[i].vmid != vmid)
                continue;
            idx = (int)i;
            break;
        }
        if (idx < 0) break;
        found = 1;
        uint64_t owner = mes->queues[idx].owner;
        rdna3_mes_queue_type_t type = mes->queues[idx].type;
        uint32_t pipe = mes->queues[idx].pipe;
        uint32_t queue = mes->queues[idx].queue;
        if (mes->queues[idx].state == RDNA3_MES_QSTATE_MAPPED ||
            mes->queues[idx].state == RDNA3_MES_QSTATE_SUSPENDED) {
            if (mes->running) {
                int rc = rdna3_mes_queue_unmap(c, mes, type, pipe, queue, owner);
                if (rc) {
                    (void)mes_flush_vmid_tlb(c, mes, vmid);
                    mes_queue_release(c, mes, (uint32_t)idx);
                    if (type == RDNA3_MES_QUEUE_GFX && mes->gfx_mapped) mes->gfx_mapped--;
                    else if (type == RDNA3_MES_QUEUE_COMPUTE && mes->compute_mapped) mes->compute_mapped--;
                    else if (type == RDNA3_MES_QUEUE_SDMA && mes->sdma_mapped) mes->sdma_mapped--;
                    memset(&mes->queues[idx], 0, sizeof(mes->queues[idx]));
                    continue;
                }
            } else {
                (void)mes_flush_vmid_tlb(c, mes, vmid);
                mes_queue_release(c, mes, (uint32_t)idx);
                if (type == RDNA3_MES_QUEUE_GFX && mes->gfx_mapped) mes->gfx_mapped--;
                else if (type == RDNA3_MES_QUEUE_COMPUTE && mes->compute_mapped) mes->compute_mapped--;
                else if (type == RDNA3_MES_QUEUE_SDMA && mes->sdma_mapped) mes->sdma_mapped--;
                memset(&mes->queues[idx], 0, sizeof(mes->queues[idx]));
                continue;
            }
        }
        idx = mes_find_slot_any(mes, type, pipe, queue);
        if (idx < 0) continue;
        if (mes->queues[idx].vmid != vmid) continue;
        if (mes->queues[idx].state == RDNA3_MES_QSTATE_MAPPED ||
            mes->queues[idx].state == RDNA3_MES_QSTATE_SUSPENDED) {
            (void)mes_flush_vmid_tlb(c, mes, vmid);
            mes_queue_release(c, mes, (uint32_t)idx);
            memset(&mes->queues[idx], 0, sizeof(mes->queues[idx]));
            continue;
        }
        (void)rdna3_mes_queue_destroy(c, mes, type, pipe, queue, mes->queues[idx].owner);
        idx = mes_find_slot_any(mes, type, pipe, queue);
        if (idx >= 0 && mes->queues[idx].state != RDNA3_MES_QSTATE_FREE && mes->queues[idx].vmid == vmid)
            memset(&mes->queues[idx], 0, sizeof(mes->queues[idx]));
    }
    return found ? RDNA3_OK : RDNA3_E_NOENT;
}

int rdna3_mes_queue_count(const rdna3_mes_t* mes, uint32_t* out)
{
    if (!mes || !out) return RDNA3_E_INVAL;
    uint32_t n = 0;
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++)
        if (mes->queues[i].state != RDNA3_MES_QSTATE_FREE) n++;
    *out = n;
    return RDNA3_OK;
}

int rdna3_mes_remove_queue(rdna3_core_t* c, rdna3_mes_t* mes,
                           rdna3_mes_queue_type_t type,
                           uint32_t pipe, uint32_t queue)
{
    if (!c || !mes) return RDNA3_E_INVAL;
    if ((unsigned)type > RDNA3_MES_QUEUE_SDMA) return RDNA3_E_INVAL;
    if (!mes->running) return RDNA3_E_NOTREADY;
    int idx = mes_find_queue(mes, type, pipe, queue);
    if (idx < 0) return RDNA3_E_NOENT;

    uint32_t vmid = mes->queues[idx].vmid;
    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS] = {0};
    packet[0] = MES_HEADER(MES_SCH_API_REMOVE_QUEUE);
    packet[1] = mes->queues[idx].doorbell_offset >> 2;
    put64(packet, 2, mes_ctx_gpu(mes, PG_GANG_CTX + (uint32_t)idx));
    packet[4] = 0;                         /* unmap flags */
    packet[9] = pipe;
    packet[10] = queue;
    packet[14] = (uint32_t)type;
    int rc = mes_submit_wait(c, mes, packet, 5u); /* api_status starts at dword 5 */
    if (rc) return rc;
    /* Invalidate MES VMID TLB before releasing/unmapping queue memory. */
    (void)mes_flush_vmid_tlb(c, mes, vmid);
    mes_queue_release(c, mes, (uint32_t)idx);
    if (type == RDNA3_MES_QUEUE_GFX && mes->gfx_mapped) mes->gfx_mapped--;
    else if (type == RDNA3_MES_QUEUE_COMPUTE && mes->compute_mapped) mes->compute_mapped--;
    else if (type == RDNA3_MES_QUEUE_SDMA && mes->sdma_mapped) mes->sdma_mapped--;
    memset(&mes->queues[idx], 0, sizeof(mes->queues[idx]));
    return RDNA3_OK;
}

int rdna3_mes_hw_status(rdna3_core_t* c, const rdna3_mes_t* mes,
                        uint32_t* cntl_out, uint32_t* minstret_out)
{
    if (cntl_out) *cntl_out = 0;
    if (minstret_out) *minstret_out = 0;
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->ready && !mes->booted) return RDNA3_E_NOTREADY;
    int rc = mes_select_scheduler_pipe(c, mes);
    if (rc) return rc;
    uint32_t cntl = 0, minstret = 0;
    rc = mes_reg_read(c, mes, MES_REG_CP_MES_CNTL, &cntl);
    if (!rc) rc = mes_reg_read(c, mes, MES_REG_CP_MES_MINSTRET_LO, &minstret);
    (void)mes_restore_grbm_selection(c, mes);
    if (rc) return rc;
    if (cntl_out) *cntl_out = cntl;
    if (minstret_out) *minstret_out = minstret;
    return RDNA3_OK;
}

static int mes_hqd_disable(rdna3_core_t* c, const rdna3_mes_t* mes);

int rdna3_mes_stop(rdna3_core_t* c, rdna3_mes_t* mes)
{
    if (!c || !mes) return RDNA3_E_INVAL;
    int stop_rc = rdna3_mes_hw_stop(c, mes);
    if (stop_rc) return stop_rc; /* keep every DMA pin if firmware may still be fetching */
    if (mes->mapped_pages) {
        stop_rc = mes_hqd_disable(c, mes);
        if (stop_rc) return stop_rc;
        if (mes->mapper.unmap)
            mes->mapper.unmap(mes->mapper.ctx, mes->mes_ring_gpu, mes->mapped_pages);
        mes->mapped_pages = 0;
        mes->mes_ring_gpu = 0;
    }
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++) {
        if (mes->queues[i].state != RDNA3_MES_QSTATE_FREE || mes->queues[i].used) {
            /* Best-effort TLB invalidation for MES VMIDs; ignore failures during teardown. */
            (void)mes_flush_vmid_tlb(c, mes, mes->queues[i].vmid);
            mes_queue_release(c, mes, i);
            memset(&mes->queues[i], 0, sizeof(mes->queues[i]));
        }
    }
    for (uint32_t pipe = 0; pipe < 2u; pipe++) {
        if (mes->fw[pipe].pages && mes->mapper.unmap)
            mes->mapper.unmap(mes->mapper.ctx, mes->fw[pipe].gpu, mes->fw[pipe].pages);
        if (mes->fw[pipe].data_pages && mes->mapper.unmap)
            mes->mapper.unmap(mes->mapper.ctx, mes->fw[pipe].data_map, mes->fw[pipe].data_pages);
        mes_release_fw(c, mes, pipe);
    }
    /* Unmap scheduler MQD and log buffer GART mappings. */
    if (mes->schq_mqd_gpu && mes->schq_mqd_size && mes->mapper.unmap)
        mes->mapper.unmap(mes->mapper.ctx, mes->schq_mqd_gpu, (mes->schq_mqd_size + 4095u) / 4096u);
    if (mes->log_gpu && mes->log_size && mes->mapper.unmap)
        mes->mapper.unmap(mes->mapper.ctx, mes->log_gpu, (mes->log_size + 4095u) / 4096u);

    mes->running = 0;
    mes->booted = 0;
    mes->kiq_booted = 0;
    mes->hw_resources_set = 0;
    mes->hw_resources_1_set = 0;
    mes->scheduling_config_set = 0;
    mes->log_enabled = 0;
    mes_free_slot(c, &mes->mes_ring_slot);
    if (mes->schq_mqd_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, mes->schq_mqd_slot); rdna3_dma_free(c, mes->schq_mqd_slot); }
    if (mes->log_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, mes->log_slot); rdna3_dma_free(c, mes->log_slot); }
    mes->schq_mqd_slot = 0xFFFFFFFFu;
    mes->log_slot = 0xFFFFFFFFu;
    mes->mes_ring_iova = 0;
    mes->mes_ring_size = 0;
    mes->mes_sch_ctx_iova = 0;
    mes->mes_wptr = 0;
    mes->next_fence = 0;
    mes->schq_mqd_iova = 0;
    mes->schq_mqd_gpu = 0;
    mes->schq_mqd_size = 0;
    mes->schq_initialized = 0;
    mes->log_iova = 0;
    mes->log_gpu = 0;
    mes->log_size = 0;
    mes_log_reset_cursors(mes);
    mes->ready = 0;
    mes->doorbell_configured = 0;
    mes->gfx_mapped = mes->compute_mapped = mes->sdma_mapped = 0;
    memset(mes->queues, 0, sizeof(mes->queues));
    return RDNA3_OK;
}

/* ---- command queues, both load paths (mes_v11_0_hw_init) --------------------------------- */

/* GC register base index 0 (CP_HQD_*, doorbell ranges). */
#define MES_HQD_MQD_BASE_ADDR          0x1fa9u
#define MES_HQD_ACTIVE                 0x1fabu
#define MES_HQD_VMID                   0x1facu
#define MES_HQD_PERSISTENT_STATE       0x1fadu
#define MES_HQD_PQ_BASE                0x1fb1u
#define MES_HQD_PQ_RPTR_REPORT_ADDR    0x1fb4u
#define MES_HQD_PQ_WPTR_POLL_ADDR      0x1fb6u
#define MES_HQD_PQ_DOORBELL_CONTROL    0x1fb8u
#define MES_HQD_PQ_CONTROL             0x1fbau
#define MES_HQD_MQD_CONTROL            0x1fcbu
#define MES_MEC_DOORBELL_RANGE_LOWER   0x1dfcu
#define MES_MEC_DOORBELL_RANGE_UPPER   0x1dfdu
/* GC register base index 1. */
#define MES_REG_RLC_CP_SCHEDULERS      0x098au
#define MES_REG_SCRATCH_REG0           0x2040u
#define MES_REG_CP_MES_GP3_LO          0x2849u


static int gc0_write(rdna3_core_t* c, uint32_t base0, uint32_t reg, uint32_t v)
{
    return rdna3_reg_write(c, (base0 + reg) * 4u, v) ? RDNA3_E_IO : RDNA3_OK;
}

static int mes_gc_base0(rdna3_core_t* c, uint32_t* base0)
{
    const RDNA3IPEntry* gc = NULL;
    if (rdna3_ip_find(c, RDNA3_HWID_GC, 0, &gc) || !gc) return RDNA3_E_NOENT;
    *base0 = gc->base[0];
    return RDNA3_OK;
}

static int mes_hqd_disable(rdna3_core_t* c, const rdna3_mes_t* mes)
{
    uint32_t base0 = 0;
    int rc = mes_gc_base0(c, &base0);
    for (uint32_t pipe = 0; !rc && pipe < 2u; pipe++) {
        rc = mes_select_pipe(c, mes, pipe);
        if (!rc) rc = gc0_write(c, base0, MES_HQD_PQ_DOORBELL_CONTROL, 0);
        if (!rc) rc = gc0_write(c, base0, MES_HQD_ACTIVE, 0);
    }
    (void)mes_restore_grbm_selection(c, mes);
    return rc;
}

/* mes_v11_0_mqd_init(): struct v11_compute_mqd, by dword index. */
static void mes_fill_mqd(uint32_t* mqd, uint64_t mqd_gpu, uint64_t ring_gpu, uint64_t wb_gpu,
                         uint64_t eop_gpu, uint32_t doorbell_index)
{
    memset(mqd, 0, 4096u);
    mqd[0] = 0xC0310800u;
    mqd[11] = 1u;                                   /* compute_pipelinestat_enable */
    mqd[23] = mqd[24] = mqd[26] = mqd[27] = 0xFFFFFFFFu;
    mqd[32] = 7u;                                   /* compute_misc_reserved */
    put64(mqd, 128, mqd_gpu);
    mqd[130] = 1u;                                  /* cp_hqd_active */
    mqd[132] = 0x0be05501u;                         /* persistent_state, PRELOAD_SIZE 0x55 */
    put64(mqd, 136, ring_gpu >> 8);
    put64(mqd, 139, wb_gpu + RDNA3_MES_WB_RPTR_OFF);
    put64(mqd, 141, wb_gpu + RDNA3_MES_WB_WPTR_OFF);
    mqd[143] = (doorbell_index << 2) | (1u << 30);  /* DOORBELL_OFFSET, DOORBELL_EN */
    /* 4 KB queue; NO_UPDATE_RPTR, UNORD_DISPATCH, PRIV_STATE, KMD_QUEUE */
    mqd[145] = 0xD8308009u;
    mqd[149] = 0x00300000u;                         /* cp_hqd_ib_control */
    mqd[162] = 0x00000100u;                         /* cp_mqd_control, VMID 0 */
    put64(mqd, 165, eop_gpu >> 8);
    mqd[167] = 8u;                                  /* 2 KB EOP buffer */
}

/* mes_v11_0_queue_init_register() for the KIQ (ME 3, pipe 1). */
static int mes_kiq_queue_load(rdna3_core_t* c, const rdna3_mes_t* mes, uint32_t base0,
                              const uint32_t* mqd)
{
    int rc = mes_select_pipe(c, mes, RDNA3_MES_PIPE_KIQ);
#define W(reg, v) do { if (!rc) rc = gc0_write(c, base0, (reg), (v)); } while (0)
    W(MES_HQD_VMID, 0);
    W(MES_HQD_PQ_DOORBELL_CONTROL, 0);
    W(MES_HQD_MQD_BASE_ADDR, mqd[128]);
    W(MES_HQD_MQD_BASE_ADDR + 1u, mqd[129]);
    W(MES_HQD_MQD_CONTROL, 0);
    W(MES_HQD_PQ_BASE, mqd[136]);
    W(MES_HQD_PQ_BASE + 1u, mqd[137]);
    W(MES_HQD_PQ_RPTR_REPORT_ADDR, mqd[139]);
    W(MES_HQD_PQ_RPTR_REPORT_ADDR + 1u, mqd[140]);
    W(MES_HQD_PQ_CONTROL, mqd[145]);
    W(MES_HQD_PQ_WPTR_POLL_ADDR, mqd[141]);
    W(MES_HQD_PQ_WPTR_POLL_ADDR + 1u, mqd[142]);
    W(MES_HQD_PQ_DOORBELL_CONTROL, mqd[143]);
    W(MES_HQD_PERSISTENT_STATE, mqd[132]);
    W(MES_HQD_ACTIVE, 1u);
#undef W
    int rc2 = mes_restore_grbm_selection(c, mes);
    return rc ? rc : rc2;
}

/* PM4 on the KIQ: MAP_QUEUES for the scheduler queue (gfx11_kiq_map_queues), then a scratch
 * register write as proof that the packets were executed. */
static int mes_kiq_map_scheduler(rdna3_core_t* c, const rdna3_mes_t* mes, uint8_t* kiq_ring,
                                 uint8_t* kiq_wb, uint64_t mqd_gpu, uint64_t wptr_gpu)
{
    const uint32_t scratch = mes->gc_base1 + MES_REG_SCRATCH_REG0;
    if (scratch < 0xC000u) return RDNA3_E_DATA;   /* not in the UCONFIG range */
    uint32_t* r = (uint32_t*)(void*)kiq_ring;
    for (uint32_t i = 0; i < 256u; i++) r[i] = 0xFFFF1000u;   /* PM4 NOP */
    r[0] = 0xC005A200u;                                       /* MAP_QUEUES */
    r[1] = (2u << 18) | (5u << 26) | (1u << 29);              /* ME 2, engine MES, 1 queue */
    r[2] = RDNA3_MES_DOORBELL_INDEX << 2;
    put64(r, 3, mqd_gpu);
    put64(r, 5, wptr_gpu);
    r[7] = 0xC0017900u;                                       /* SET_UCONFIG_REG */
    r[8] = scratch - 0xC000u;
    r[9] = 0xDEADBEEFu;

    int rc = mes_reg_write(c, mes, MES_REG_SCRATCH_REG0, 0xCAFEDEADu);
    if (rc) return rc;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n((volatile uint64_t*)(void*)(kiq_wb + RDNA3_MES_WB_WPTR_OFF), 256u,
                     __ATOMIC_RELEASE);
    rc = rdna3_bar_write64(c, c->doorbell_bar, RDNA3_MES_KIQ_DOORBELL_OFFSET, 256u);
    for (uint32_t i = 0; !rc && i < MES_RING_TIMEOUT_MS; i++) {
        uint32_t v = 0;
        rc = mes_reg_read(c, mes, MES_REG_SCRATCH_REG0, &v);
        if (!rc && v == 0xDEADBEEFu) return RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1u);
    }
    return rc ? rc : RDNA3_E_TIMEDOUT;
}

int rdna3_mes_hw_init(rdna3_core_t* c, rdna3_mes_t* mes, const rdna3_gfx_mapper_t* mapper)
{
    if (!c || !mes || !mapper || !mapper->map || !mapper->unmap) return RDNA3_E_INVAL;
    if (!mes->booted || !mes->kiq_booted) return RDNA3_E_NOTREADY;
    if (mes->running || mes->mapped_pages) return RDNA3_E_REJECT;
    if (c->doorbell_bar == 0xFF || !c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    uint32_t base0 = 0, slot = 0, version = 0;
    uint64_t iova = 0, gpu = 0;
    void* opaque = NULL;
    int rc = mes_gc_base0(c, &base0);
    if (rc) return rc;
    rc = rdna3_dma_alloc(c, PG_COUNT * 4096u, &slot, &iova);
    if (rc) return rc;
    if ((rc = rdna3_dma_get(c, slot, &opaque))) { rdna3_dma_free(c, slot); return rc; }
    uint8_t* cpu = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) { rdna3_dma_free(c, slot); return RDNA3_E_UNSUPP; }
    memset(cpu, 0, PG_COUNT * 4096u);
    if (rdna3_dma_pin(c, slot)) { rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }
    if ((rc = mapper->map(mapper->ctx, iova, PG_COUNT, &gpu))) {
        (void)rdna3_dma_unpin(c, slot);
        rdna3_dma_free(c, slot);
        return rc;
    }

    /* From here rdna3_mes_stop() owns the block. */
    mes->mapper = *mapper;
    mes->mapped_pages = PG_COUNT;
    mes->mes_ring_slot = slot;
    mes->mes_ring_iova = iova;
    mes->mes_ring_gpu = gpu;
    mes->mes_ring_size = 4096u;
    mes->mes_sch_ctx_iova = iova + PG_SCH_CTX * 4096u;
    mes->mes_wptr = 0;
    mes->next_fence = 0;
    mes->doorbell_bar = c->doorbell_bar;
    mes->doorbell_offset = RDNA3_MES_DOORBELL_OFFSET;
    mes->doorbell_configured = 1;

#define PG_GPU(p) (gpu + (uint64_t)(p) * 4096u)
#define PG_CPU(p) (cpu + (size_t)(p) * 4096u)
#define TRY(x) do { rc = (x); if (rc) goto fail; } while (0)
    mes_fill_mqd((uint32_t*)(void*)PG_CPU(PG_MQD), PG_GPU(PG_MQD), PG_GPU(PG_RING),
                 PG_GPU(PG_WB), PG_GPU(PG_EOP), RDNA3_MES_DOORBELL_INDEX);
    mes_fill_mqd((uint32_t*)(void*)PG_CPU(PG_KIQ_MQD), PG_GPU(PG_KIQ_MQD), PG_GPU(PG_KIQ_RING),
                 PG_GPU(PG_KIQ_WB), PG_GPU(PG_KIQ_EOP), RDNA3_MES_KIQ_DOORBELL_INDEX);
    __atomic_thread_fence(__ATOMIC_RELEASE);

    TRY(mes_select_pipe(c, mes, RDNA3_MES_PIPE_SCH));
    TRY(mes_reg_read(c, mes, MES_REG_CP_MES_GP3_LO, &version));
    TRY(mes_restore_grbm_selection(c, mes));
    mes->sched_version = version;

    /* CP doorbell window: KIQ .. last user queue (amdgpu navi10 doorbell layout). */
    TRY(gc0_write(c, base0, MES_MEC_DOORBELL_RANGE_LOWER, 0));
    TRY(gc0_write(c, base0, MES_MEC_DOORBELL_RANGE_UPPER, (0x8Au * 2u) << 2));
    /* Tell the RLC which queue is the KIQ: ME 3, pipe 1, queue 0. */
    {
        uint32_t v = 0;
        TRY(mes_reg_read(c, mes, MES_REG_RLC_CP_SCHEDULERS, &v));
        v = (v & 0xFFFFFF00u) | (3u << 5) | (1u << 3) | 0x80u;
        TRY(mes_reg_write(c, mes, MES_REG_RLC_CP_SCHEDULERS, v));
    }
    TRY(mes_kiq_queue_load(c, mes, base0, (const uint32_t*)(void*)PG_CPU(PG_KIQ_MQD)));
    TRY(mes_kiq_map_scheduler(c, mes, PG_CPU(PG_KIQ_RING), PG_CPU(PG_KIQ_WB),
                              PG_GPU(PG_MQD), PG_GPU(PG_WB) + RDNA3_MES_WB_WPTR_OFF));
    mes->running = 1;

    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    mes->vmid_mask_mmhub = mes->vmid_mask_gfxhub = 0xFF00u; /* VMIDs 1..7 stay with the driver */
    TRY(mes_build_set_hw_resources_for_ring(c, mes, PG_GPU(PG_SCH_CTX), PG_GPU(PG_RING),
                                            4096u, packet));
    TRY(mes_submit_wait(c, mes, packet, 50u));
    mes->hw_resources_set = 1;
    if ((version & 0xFFFu) >= 0x52u) {
        memset(packet, 0, sizeof(packet));
        packet[0] = MES_HEADER(MES_SCH_API_SET_HW_RESOURCES_1);
        packet[7] = 1u;                              /* enable_mes_info_ctx */
        put64(packet, 13, PG_GPU(PG_CLEANER));       /* cleaner_shader_fence_mc_addr */
        TRY(mes_submit_wait(c, mes, packet, 1u));
        mes->hw_resources_1_set = 1;
    }
    memset(packet, 0, sizeof(packet));
    packet[0] = MES_HEADER(MES_SCH_API_QUERY_SCHEDULER_STATUS);
    TRY(mes_submit_wait(c, mes, packet, 2u));
    return RDNA3_OK;
fail:
    (void)mes_restore_grbm_selection(c, mes);
    (void)rdna3_mes_stop(c, mes);
    return rc;
#undef TRY
#undef PG_CPU
#undef PG_GPU
}

/* ---- compute queues (MQD + ring + WB + doorbell) ----------------------------------------- */

static void mes_computeq_zero(rdna3_mes_computeq_t* q)
{
    if (!q) return;
    memset(q, 0, sizeof(*q));
    q->ring_slot = q->mqd_slot = q->wb_slot = 0xFFFFFFFFu;
}

static int mes_computeq_unmap_gart(rdna3_mes_t* mes, uint64_t gpu, uint32_t bytes)
{
    if (!mes || !mes->mapper.unmap || !gpu || !bytes) return RDNA3_OK;
    uint32_t pages = (bytes + 4095u) / 4096u;
    mes->mapper.unmap(mes->mapper.ctx, gpu, pages);
    return RDNA3_OK;
}

static void mes_fill_compute_mqd(uint32_t* mqd, uint64_t mqd_gpu, uint64_t ring_gpu, uint64_t wb_gpu,
                                 uint64_t eop_gpu, uint32_t doorbell_index, uint32_t ring_size_bytes)
{
    /* Same v11 compute MQD layout used by mes_fill_mqd(); ring size is log2(size/8). */
    uint32_t bufsz = 0;
    while ((8u << bufsz) < ring_size_bytes && bufsz < 31u) bufsz++;
    memset(mqd, 0, RDNA3_MES_MQD_SIZE);
    mqd[0] = 0xC0310800u;
    mqd[11] = 1u;
    mqd[23] = mqd[24] = mqd[26] = mqd[27] = 0xFFFFFFFFu;
    mqd[32] = 7u;
    put64(mqd, 128, mqd_gpu);
    mqd[130] = 1u; /* active */
    mqd[132] = 0x0be05501u;
    put64(mqd, 136, ring_gpu >> 8);
    put64(mqd, 139, wb_gpu + RDNA3_MES_COMPUTE_WB_RPTR_OFF);
    put64(mqd, 141, wb_gpu + RDNA3_MES_COMPUTE_WB_WPTR_OFF);
    mqd[143] = (doorbell_index << 2) | (1u << 30); /* DOORBELL_OFFSET, DOORBELL_EN */
    /* RPTR_BLOCK_SIZE/BUF/BLK/priv/kmd queue; keep format compatible with MES/KIQ MQD. */
    mqd[145] = (0xD8300000u) | ((bufsz & 0x3Fu) << 0) | (((bufsz > 2u ? bufsz - 2u : 0u) & 0x3Fu) << 8) | 0x9u;
    mqd[149] = 0x00300000u;
    mqd[162] = 0x00000100u; /* cp_mqd_control (VMID programmed by MES/HQD setup) */
    put64(mqd, 165, eop_gpu >> 8);
    mqd[167] = 8u;
}

int rdna3_mes_computeq_init(rdna3_core_t* c, rdna3_mes_t* mes,
                            const rdna3_gfx_mapper_t* mapper,
                            uint32_t pipe, uint32_t queue, uint32_t vmid, uint64_t owner,
                            uint32_t doorbell_offset, uint32_t ring_dw,
                            rdna3_mes_computeq_t* q)
{
    if (!c || !mes || !mapper || !mapper->map || !mapper->unmap || !q) return RDNA3_E_INVAL;
    if ((doorbell_offset & 3u) != 0) return RDNA3_E_INVAL;
    if (pipe >= RDNA3_MES_MAX_PIPES || queue >= RDNA3_MES_MAX_HW_QUEUES) return RDNA3_E_INVAL;
    if (vmid < RDNA3_VMID_FIRST || vmid >= RDNA3_VMID_FIRST + RDNA3_VMID_COUNT) return RDNA3_E_INVAL;
    if (ring_dw == 0) ring_dw = RDNA3_MES_COMPUTE_RING_DEFAULT_DW;
    if (ring_dw < 256u) ring_dw = 256u;
    /* power-of-two dwords for MQD sizing convenience */
    {
        uint32_t p = 1u;
        while (p < ring_dw && p) p <<= 1u;
        ring_dw = p;
    }
    uint32_t ring_size = ring_dw * 4u;
    if (ring_size > RDNA3_DMA_MAX_SIZE) return RDNA3_E_INVAL;

    mes_computeq_zero(q);
    q->pipe = pipe;
    q->queue = queue;
    q->vmid = vmid;
    q->owner = owner;
    q->doorbell_offset = doorbell_offset;
    q->ring_size = ring_size;

    void *op_ring = NULL, *op_mqd = NULL, *op_wb = NULL;
    int rc = rdna3_dma_alloc(c, ring_size, &q->ring_slot, &q->ring_iova);
    if (rc) goto fail;
    rc = rdna3_dma_alloc(c, RDNA3_MES_MQD_SIZE, &q->mqd_slot, &q->mqd_iova);
    if (rc) goto fail;
    rc = rdna3_dma_alloc(c, RDNA3_MES_COMPUTE_WB_SIZE, &q->wb_slot, &q->wb_iova);
    if (rc) goto fail;
    rc = rdna3_dma_get(c, q->ring_slot, &op_ring);
    if (!rc) rc = rdna3_dma_get(c, q->mqd_slot, &op_mqd);
    if (!rc) rc = rdna3_dma_get(c, q->wb_slot, &op_wb);
    if (rc) goto fail;
    if (!c->hal.dma_cpu) { rc = RDNA3_E_UNSUPP; goto fail; }
    memset(c->hal.dma_cpu(c->hal.ctx, op_ring), 0, ring_size);
    memset(c->hal.dma_cpu(c->hal.ctx, op_mqd), 0, RDNA3_MES_MQD_SIZE);
    memset(c->hal.dma_cpu(c->hal.ctx, op_wb), 0, RDNA3_MES_COMPUTE_WB_SIZE);

    if ((rc = rdna3_dma_pin(c, q->ring_slot))) goto fail;
    if ((rc = rdna3_dma_pin(c, q->mqd_slot))) goto fail;
    if ((rc = rdna3_dma_pin(c, q->wb_slot))) goto fail;

    uint64_t ring_base = 0, mqd_base = 0, wb_base = 0;
    uint32_t ring_pages = (ring_size + 4095u) / 4096u;
    uint32_t mqd_pages = (RDNA3_MES_MQD_SIZE + 4095u) / 4096u;
    uint32_t wb_pages = (RDNA3_MES_COMPUTE_WB_SIZE + 4095u) / 4096u;
    /* Ensure MES has a mapper for later add_queue/unmap helpers. */
    if (!mes->mapper.map) mes->mapper = *mapper;
    rc = mapper->map(mapper->ctx, q->ring_iova & ~0xFFFull, ring_pages, &ring_base);
    if (rc) goto fail;
    q->ring_gpu = ring_base + (q->ring_iova & 0xFFFu);
    rc = mapper->map(mapper->ctx, q->mqd_iova & ~0xFFFull, mqd_pages, &mqd_base);
    if (rc) goto fail_unmap_ring;
    q->mqd_gpu = mqd_base + (q->mqd_iova & 0xFFFu);
    rc = mapper->map(mapper->ctx, q->wb_iova & ~0xFFFull, wb_pages, &wb_base);
    if (rc) goto fail_unmap_mqd;
    q->wb_gpu = wb_base + (q->wb_iova & 0xFFFu);
    q->rptr_gpu = q->wb_gpu + RDNA3_MES_COMPUTE_WB_RPTR_OFF;
    q->wptr_gpu = q->wb_gpu + RDNA3_MES_COMPUTE_WB_WPTR_OFF;

    mes_fill_compute_mqd((uint32_t*)c->hal.dma_cpu(c->hal.ctx, op_mqd),
                         q->mqd_gpu, q->ring_gpu, q->wb_gpu,
                         q->wb_gpu + RDNA3_MES_COMPUTE_EOP_OFF,
                         doorbell_offset >> 2, ring_size);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    q->initialized = 1;
    q->wptr = 0;
    return RDNA3_OK;

fail_unmap_mqd:
    mes_computeq_unmap_gart(mes, q->mqd_gpu, RDNA3_MES_MQD_SIZE);
    q->mqd_gpu = 0;
fail_unmap_ring:
    mes_computeq_unmap_gart(mes, q->ring_gpu, ring_size);
    q->ring_gpu = 0;
fail:
    if (q->wb_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, q->wb_slot); rdna3_dma_free(c, q->wb_slot); }
    if (q->mqd_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, q->mqd_slot); rdna3_dma_free(c, q->mqd_slot); }
    if (q->ring_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, q->ring_slot); rdna3_dma_free(c, q->ring_slot); }
    mes_computeq_zero(q);
    return rc ? rc : RDNA3_E_IO;
}

int rdna3_mes_computeq_unmap(rdna3_core_t* c, rdna3_mes_t* mes, rdna3_mes_computeq_t* q)
{
    if (!c || !mes || !q) return RDNA3_E_INVAL;
    if (!q->mapped) return RDNA3_OK;
    int rc = rdna3_mes_queue_unmap(c, mes, RDNA3_MES_QUEUE_COMPUTE, q->pipe, q->queue, q->owner);
    if (rc) {
        /* Legacy fallback for kernel-owned queues. */
        rc = rdna3_mes_remove_queue(c, mes, RDNA3_MES_QUEUE_COMPUTE, q->pipe, q->queue);
    }
    if (rc) return rc;
    /* Destroy created slot left by unmap (best-effort). */
    (void)rdna3_mes_queue_destroy(c, mes, RDNA3_MES_QUEUE_COMPUTE, q->pipe, q->queue, q->owner);
    q->mapped = 0;
    return RDNA3_OK;
}

int rdna3_mes_computeq_fini(rdna3_core_t* c, rdna3_mes_t* mes, rdna3_mes_computeq_t* q)
{
    if (!c || !q) return RDNA3_E_INVAL;
    if (q->mapped) {
        int rc = rdna3_mes_computeq_unmap(c, mes, q);
        if (rc) return rc;
    }
    if (mes && mes->mapper.unmap) {
        if (q->wb_gpu) mes_computeq_unmap_gart(mes, q->wb_gpu, RDNA3_MES_COMPUTE_WB_SIZE);
        if (q->mqd_gpu) mes_computeq_unmap_gart(mes, q->mqd_gpu, RDNA3_MES_MQD_SIZE);
        if (q->ring_gpu) mes_computeq_unmap_gart(mes, q->ring_gpu, q->ring_size);
    }
    if (q->wb_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, q->wb_slot); rdna3_dma_free(c, q->wb_slot); }
    if (q->mqd_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, q->mqd_slot); rdna3_dma_free(c, q->mqd_slot); }
    if (q->ring_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, q->ring_slot); rdna3_dma_free(c, q->ring_slot); }
    mes_computeq_zero(q);
    return RDNA3_OK;
}

int rdna3_mes_computeq_map(rdna3_core_t* c, rdna3_mes_t* mes,
                           const rdna3_gmc_t* gmc, rdna3_mes_computeq_t* q)
{
    if (!c || !mes || !gmc || !q) return RDNA3_E_INVAL;
    if (!q->initialized) return RDNA3_E_NOTREADY;
    if (q->mapped) return RDNA3_E_REJECT;
    if (!mes->running || !mes->hw_resources_set) return RDNA3_E_NOTREADY;

    rdna3_mes_queue_t mq = {0};
    mq.queue_type = RDNA3_MES_QUEUE_COMPUTE;
    mq.pipe_id = q->pipe;
    mq.queue_id = q->queue;
    mq.doorbell_index = q->doorbell_offset;
    mq.mqd_iova = q->mqd_iova;
    mq.wptr_iova = q->wptr_gpu ? q->wb_iova + RDNA3_MES_COMPUTE_WB_WPTR_OFF : 0;
    mq.page_table_iova = gmc->vm[q->vmid - RDNA3_VMID_FIRST].tables[0].iova;
    mq.vmid = q->vmid;
    mq.pasid = (uint32_t)q->owner;

    /* Create+map with owner when not already reserved. */
    int idx = mes_find_slot_any(mes, RDNA3_MES_QUEUE_COMPUTE, q->pipe, q->queue);
    if (idx < 0) {
        int rc = rdna3_mes_queue_create(mes, RDNA3_MES_QUEUE_COMPUTE, q->pipe, q->queue, q->vmid, q->owner);
        if (rc && rc != RDNA3_E_REJECT) return rc;
        /* if already exists, fall through to map which will validate owner/state */
    }
    int rc = rdna3_mes_queue_map(c, mes, gmc, &mq, q->owner);
    if (rc) return rc;
    q->mapped = 1;
    return RDNA3_OK;
}

static int mes_computeq_ring_cpu(rdna3_core_t* c, rdna3_mes_computeq_t* q, uint32_t** ring_out, uint8_t** wb_out)
{
    void *op_ring = NULL, *op_wb = NULL;
    int rc = rdna3_dma_get(c, q->ring_slot, &op_ring);
    if (!rc) rc = rdna3_dma_get(c, q->wb_slot, &op_wb);
    if (rc) return rc;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    *ring_out = (uint32_t*)c->hal.dma_cpu(c->hal.ctx, op_ring);
    *wb_out = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, op_wb);
    if (!*ring_out || !*wb_out) return RDNA3_E_UNSUPP;
    return RDNA3_OK;
}

int rdna3_mes_computeq_emit(rdna3_core_t* c, rdna3_mes_computeq_t* q,
                            const uint32_t* dw, uint32_t ndw)
{
    if (!c || !q || (!dw && ndw)) return RDNA3_E_INVAL;
    if (!q->initialized) return RDNA3_E_NOTREADY;
    if (ndw == 0) return RDNA3_OK;
    uint32_t *ring = NULL; uint8_t *wb = NULL;
    int rc = mes_computeq_ring_cpu(c, q, &ring, &wb);
    if (rc) return rc;
    uint32_t ring_dw = q->ring_size / 4u;
    if (ndw > ring_dw) return RDNA3_E_INVAL;

    /* Linear space check against reported rptr (best-effort). */
    uint64_t rptr = __atomic_load_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_RPTR_OFF), __ATOMIC_ACQUIRE);
    if ((uint32_t)rptr == q->wptr && q->wptr != 0) {
        /* Ring fully consumed: reset to start to avoid artificial exhaustion. */
        q->wptr = 0;
        __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_WPTR_OFF), 0, __ATOMIC_RELEASE);
        __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_RPTR_OFF), 0, __ATOMIC_RELEASE);
        rptr = 0;
    }
    if (q->wptr < (uint32_t)rptr) rptr = q->wptr;
    uint32_t used = q->wptr - (uint32_t)rptr;
    if (used + ndw > ring_dw) {
        /* If CP never reports rptr but ring is logically idle (fence completed by caller),
         * allow wrap/reset when no outstanding work is tracked by software. */
        if ((uint32_t)rptr == 0 && ndw <= ring_dw) {
            q->wptr = 0;
            __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_WPTR_OFF), 0, __ATOMIC_RELEASE);
        } else {
            return RDNA3_E_NOSPC;
        }
    }

    uint32_t start = q->wptr % ring_dw;
    for (uint32_t i = 0; i < ndw; i++)
        ring[(start + i) % ring_dw] = dw[i];
    q->wptr += ndw;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_WPTR_OFF), (uint64_t)q->wptr, __ATOMIC_RELEASE);

    uint8_t bar = 0;
    rc = rdna3_ring_find_doorbell_bar(c, &bar);
    if (rc) return rc;
        return rdna3_bar_write64(c, bar, q->doorbell_offset, (uint64_t)q->wptr);
}

int rdna3_mes_computeq_emit_adapter(void* ctx, const uint32_t* dw, uint32_t ndw)
{
    rdna3_mes_computeq_emit_ctx_t* e = (rdna3_mes_computeq_emit_ctx_t*)ctx;
    if (!e || !e->core || !e->q) return RDNA3_E_INVAL;
    return rdna3_mes_computeq_emit(e->core, e->q, dw, ndw);
}

int rdna3_mes_computeq_read_fence(rdna3_core_t* c, rdna3_mes_computeq_t* q, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !q) return RDNA3_E_INVAL;
    void* op_wb = NULL;
    int rc = rdna3_dma_get(c, q->wb_slot, &op_wb);
    if (rc) return rc;
    uint8_t* wb = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, op_wb);
    if (!wb) return RDNA3_E_UNSUPP;
    if (fence_out) *fence_out = __atomic_load_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_FENCE_OFF), __ATOMIC_ACQUIRE);
    return RDNA3_OK;
}

int rdna3_mes_computeq_wait_fence(rdna3_core_t* c, rdna3_mes_computeq_t* q,
                                  uint64_t value, uint32_t timeout_ms)
{
    if (!c || !q) return RDNA3_E_INVAL;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;
    for (uint32_t i = 0; i <= timeout_ms; i++) {
        uint64_t v = 0;
        int rc = rdna3_mes_computeq_read_fence(c, q, &v);
        if (rc) return rc;
        if (v >= value && value != 0) {
            /* Software retirement hint: mark consumed when fence completed. */
            void* op_wb = NULL;
            if (rdna3_dma_get(c, q->wb_slot, &op_wb) == RDNA3_OK && c->hal.dma_cpu) {
                uint8_t* wb = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, op_wb);
                if (wb) {
                    __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_RPTR_OFF),
                                     (uint64_t)q->wptr, __ATOMIC_RELEASE);
                }
            }
            return RDNA3_OK;
        }
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

int rdna3_mes_computeq_submit_ib(rdna3_core_t* c, rdna3_mes_computeq_t* q,
                                 uint64_t ib_gpu, uint32_t ib_dw,
                                 uint32_t timeout_ms, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !q) return RDNA3_E_INVAL;
    if (!q->initialized || !q->mapped) return RDNA3_E_NOTREADY;
    if ((ib_gpu & 3u) != 0 || ib_dw == 0) return RDNA3_E_INVAL;

    uint32_t *ring = NULL; uint8_t *wb = NULL;
    int rc = mes_computeq_ring_cpu(c, q, &ring, &wb);
    if (rc) return rc;

    volatile uint64_t* fence = (volatile uint64_t*)(void*)(wb + RDNA3_MES_COMPUTE_WB_FENCE_OFF);
    uint64_t seq = *fence + 1u;
    if (seq == 0) seq = 1;
    *fence = 0;
    __atomic_thread_fence(__ATOMIC_RELEASE);

    uint32_t pm4[32];
    uint32_t n = 0;
    pm4[n++] = 0xC0001000u; /* NOP packet (PM4 NOP, count-2 encoding minimal) */
    pm4[n++] = 0;
    /* INDIRECT_BUFFER: PM4 header (3<<30) | (opcode 0x3F << 8) | (count-2=2<<16) => 0xC0023F00 */
    pm4[n++] = 0xC0023F00u;
    pm4[n++] = (uint32_t)ib_gpu;
    pm4[n++] = (uint32_t)(ib_gpu >> 32);
    pm4[n++] = (ib_dw & 0xFFFFFu) | ((q->vmid & 0xFu) << 24);
    /* RELEASE_MEM fence: opcode 0x49, count 6 => header 0xC0064900 */
    pm4[n++] = 0xC0064900u;
    pm4[n++] = (0u << 0) | (3u << 2) | (5u << 9); /* event_index + mem_event_type + int/data sel (simple) */
    pm4[n++] = 0; /* sel/dst bits */
    pm4[n++] = (uint32_t)(q->wb_gpu + RDNA3_MES_COMPUTE_WB_FENCE_OFF);
    pm4[n++] = (uint32_t)((q->wb_gpu + RDNA3_MES_COMPUTE_WB_FENCE_OFF) >> 32);
    pm4[n++] = (uint32_t)seq;
    pm4[n++] = (uint32_t)(seq >> 32);
    pm4[n++] = 0; /* int_id */
    while ((n & 7u) != 0) { pm4[n++] = 0x80000000u; /* NOP */ }

    rc = rdna3_mes_computeq_emit(c, q, pm4, n);
    if (rc) return rc;
    rc = rdna3_mes_computeq_wait_fence(c, q, seq, timeout_ms);
    if (rc) return rc;
    if (fence_out) *fence_out = seq;
    return RDNA3_OK;
}

int rdna3_mes_reset(rdna3_core_t* c, rdna3_mes_t* mes)
{
    if (!c || !mes) return RDNA3_E_INVAL;
    /* Recovery path: do not submit REMOVE_QUEUE packets to a potentially dead MES.
     * Stop HW and clear tracked queue state so no dangling queues remain. */
    int rc = rdna3_mes_stop(c, mes);
    if (rc) return rc;
    mes->gfx_mapped = mes->compute_mapped = mes->sdma_mapped = 0;
    memset(mes->queues, 0, sizeof(mes->queues));
    return RDNA3_OK;
}

/* ---- NBIO 4.3 doorbells ------------------------------------------------------------------ */

/* NBIO registers above the 512 KB BAR are reached through the RSMU index/data pair. */
static int nbio_rw(rdna3_core_t* c, const RDNA3IPEntry* nbio, uint32_t reg, uint32_t* v, int write)
{
    const uint32_t index = nbio->base[1] * 4u, data = (nbio->base[1] + 1u) * 4u;
    uint32_t tmp = 0;
    if (rdna3_reg_write(c, index, reg * 4u) || rdna3_reg_read(c, index, &tmp)) return RDNA3_E_IO;
    if (write) return rdna3_reg_write(c, data, *v) ? RDNA3_E_IO : RDNA3_OK;
    return rdna3_reg_read(c, data, v) ? RDNA3_E_IO : RDNA3_OK;
}

int rdna3_nbio_doorbell_init(rdna3_core_t* c)
{
    const RDNA3IPEntry* n = NULL;
    if (!c) return RDNA3_E_INVAL;
    if (rdna3_ip_find(c, RDNA3_HWID_NBIF, 0, &n) || !n) return RDNA3_E_NOENT;
    if (n->major != 4 || n->minor != 3 || n->numBase < 4u) return RDNA3_E_UNSUPP;

    const uint32_t aper = n->base[2] + 0x00c0u;   /* RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN */
    const uint32_t s2a0 = n->base[3] + 0x4f7640u; /* S2A_DOORBELL_ENTRY_0_CTRL */
    uint32_t v = 0;
    int rc = nbio_rw(c, n, aper, &v, 0);
    if (rc) return rc;
    if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    v |= 1u;
    if ((rc = nbio_rw(c, n, aper, &v, 1))) return rc;
    v = 0x30000007u;                                      /* GC (nbio_v4_3_gc_doorbell_init) */
    if ((rc = nbio_rw(c, n, s2a0, &v, 1))) return rc;
    v = 0x3000000du;
    if ((rc = nbio_rw(c, n, s2a0 + 3u, &v, 1))) return rc;
    /* SDMA: enable, AWID 0xe, window at dword 0x200, 20 entries per instance. */
    if ((rc = nbio_rw(c, n, s2a0 + 2u, &v, 0))) return rc;
    v &= ~((0x1Fu << 1) | 1u | (0x3FFu << 7) | (0xFFu << 17) | (0xFu << 28));
    v |= 1u | (0xEu << 1) | (RDNA3_NBIO_SDMA_DOORBELL << 7) | (40u << 17) | (0x3u << 28);
    return nbio_rw(c, n, s2a0 + 2u, &v, 1);
}
