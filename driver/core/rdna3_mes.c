#include "rdna3_mes.h"
#include "rdna3_discovery.h"
#include "rdna3_fw.h"
#include "rdna3_ring.h"

#include <string.h>

/* MES v11 API header bit layout from mes_v11_api_def.h. */
#define MES_API_TYPE_SCHEDULER 1u
#define MES_SCH_API_SET_HW_RESOURCES RDNA3_MES_SCH_API_SET_HW_RESOURCES
#define MES_SCH_API_ADD_QUEUE        RDNA3_MES_SCH_API_ADD_QUEUE
#define MES_SCH_API_REMOVE_QUEUE     RDNA3_MES_SCH_API_REMOVE_QUEUE
#define MES_SCH_API_QUERY_SCHEDULER_STATUS RDNA3_MES_SCH_API_QUERY_SCHEDULER_STATUS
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
#define MES_MIBOUND_BYTES              0x200000u
#define MES_MDBOUND_BYTES              0x80000u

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

static int mes_ring_cpu(rdna3_core_t* c, rdna3_mes_t* mes,
                        uint8_t** ring, uint8_t** wb)
{
    void* opaque = NULL;
    int rc;
    if (!c || !mes || !ring || !wb || mes->mes_ring_slot >= RDNA3_MAX_DMA)
        return RDNA3_E_NOENT;
    rc = rdna3_dma_get(c, mes->mes_ring_slot, &opaque);
    if (rc) return rc;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    *ring = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!*ring) return RDNA3_E_UNSUPP;
    *wb = *ring + mes->mes_ring_size;
    return RDNA3_OK;
}

int rdna3_mes_probe(rdna3_core_t* c, rdna3_mes_t* mes)
{
    const RDNA3IPEntry* gc = NULL;
    if (!c || !mes) return RDNA3_E_INVAL;
    memset(mes, 0, sizeof(*mes));
    mes->mes_fw_slot = 0xFFFFFFFFu;
    mes->mes_data_slot = 0xFFFFFFFFu;
    mes->mes_ring_slot = 0xFFFFFFFFu;
    int rc = rdna3_ip_find(c, RDNA3_HWID_GC, 0, &gc);
    if (rc) return rc;
    if (!gc->numBase) return RDNA3_E_DATA;
    if (gc->major != 11) return RDNA3_E_UNSUPP;
    /* MES registers live in the GC 11.0 register aperture at BASE_IDX=1. */
    if (gc->numBase < 2u) return RDNA3_E_UNSUPP;
    mes->gc_base1 = gc->base[1];
    return RDNA3_OK;
}

int rdna3_mes_load_fw(rdna3_core_t* c, rdna3_mes_t* mes,
                      uint32_t dma_slot, uint32_t blob_size)
{
    /* mes_firmware_header_v1_0 from amdgpu_ucode.h (72 bytes).  MES has
     * separate instruction and data payloads; common_firmware_header's
     * ucode_array_offset is not the MES instruction offset. */
    enum { MES_FW_HEADER_SIZE = 72u, MES_DATA_DRAM_SIZE = 0x80000u };
    if (!c || !mes || dma_slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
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
    rc = rdna3_dma_alloc(c, MES_DATA_DRAM_SIZE, &data_slot, &data_iova);
    if (rc) { rdna3_dma_free(c, code_slot); return rc; }
    if ((code_iova & 0xFFFu) || (data_iova & 0xFFFFu)) {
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
    memset(data_cpu, 0, MES_DATA_DRAM_SIZE);
    memcpy(data_cpu, data + data_offset, data_size);

    /* Replace any previously staged image only after the new image is complete. */
    if (mes->mes_fw_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, mes->mes_fw_slot); rdna3_dma_free(c, mes->mes_fw_slot); }
    if (mes->mes_data_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, mes->mes_data_slot); rdna3_dma_free(c, mes->mes_data_slot); }
    /* The old image is gone: never leave handles to freed slots on an error path. */
    mes->mes_fw_slot = 0xFFFFFFFFu;
    mes->mes_data_slot = 0xFFFFFFFFu;
    mes->mes_fw_iova = mes->mes_data_iova = 0;
    mes->mes_fw_size = mes->mes_data_size = 0;
    mes->ready = 0;
    if (rdna3_dma_pin(c, code_slot) || rdna3_dma_pin(c, data_slot)) {
        if (c->dma[code_slot].pins) (void)rdna3_dma_unpin(c, code_slot);
        rdna3_dma_free(c, data_slot); rdna3_dma_free(c, code_slot); return RDNA3_E_NOSPC;
    }
    mes->mes_fw_slot = code_slot;
    mes->mes_fw_iova = code_iova;
    mes->mes_fw_size = ucode_size;
    mes->mes_data_slot = data_slot;
    mes->mes_data_iova = data_iova;
    mes->mes_data_size = data_size;
    mes->mes_uc_start_addr = uc_start;
    mes->mes_data_start_addr = data_start;
    mes->mes_ucode_version = ucode_version;
    mes->mes_data_version = data_version;
    mes->ready = 1;
    mes->booted = 0;
    mes->running = 0;
    mes->hw_resources_set = 0;
    return RDNA3_OK;
}

int rdna3_mes_init_ring(rdna3_core_t* c, rdna3_mes_t* mes,
                        uint32_t ring_size)
{
    if (!c || !mes || ring_size < 4096u || ring_size > RDNA3_DMA_MAX_SIZE ||
        (ring_size % (RDNA3_MES_API_FRAME_DWORDS * sizeof(uint32_t))))
        return RDNA3_E_INVAL;
    if (!mes->ready) return RDNA3_E_NOTREADY;
    if (mes->mes_ring_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, mes->mes_ring_slot); rdna3_dma_free(c, mes->mes_ring_slot); }
    /* The old ring is gone: clear its handle before any fallible step. */
    mes->mes_ring_slot = 0xFFFFFFFFu;
    mes->mes_ring_iova = 0;
    mes->mes_ring_size = 0;
    mes->mes_sch_ctx_iova = 0;
    mes->mes_wptr = 0;
    mes->next_fence = 0;
    mes->running = 0;
    mes->hw_resources_set = 0;

    /* Layout: [ring][writeback page][scheduler context page]. */
    uint64_t alloc_size = (uint64_t)ring_size + RDNA3_MES_WB_SIZE + 4096u;
    uint32_t slot = 0;
    uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, alloc_size, &slot, &iova);
    if (rc) return rc;
    void* opaque = NULL;
    rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) { rdna3_dma_free(c, slot); return rc; }
    uint8_t* cpu = c->hal.dma_cpu ? (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque) : NULL;
    if (!cpu) { rdna3_dma_free(c, slot); return RDNA3_E_UNSUPP; }
    memset(cpu, 0, (size_t)alloc_size);

    if (rdna3_dma_pin(c, slot)) { rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }
    mes->mes_ring_slot = slot;
    mes->mes_ring_iova = iova;
    mes->mes_ring_size = ring_size;
    mes->mes_sch_ctx_iova = iova + (uint64_t)ring_size + RDNA3_MES_WB_SIZE;
    mes->mes_wptr = 0;
    mes->next_fence = 0;
    mes->running = 0;
    mes->hw_resources_set = 0;
    return RDNA3_OK;
}

int rdna3_mes_set_doorbell(rdna3_mes_t* mes, uint8_t bar, uint32_t byte_offset)
{
    if (!mes || (byte_offset & 7u)) return RDNA3_E_INVAL;
    mes->doorbell_bar = bar;
    mes->doorbell_offset = byte_offset;
    mes->doorbell_configured = 1;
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

static int mes_select_scheduler_pipe(rdna3_core_t* c, const rdna3_mes_t* mes)
{
    /* soc21_grbm_select(adev, me=3, pipe=0, queue=0, vmid=0). */
    return mes_reg_write(c, mes, MES_REG_GRBM_GFX_CNTL, 3u);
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
    v |= MES_CNTL_INVALIDATE_ICACHE | MES_CNTL_PIPE0_RESET | MES_CNTL_HALT;
    v &= ~MES_CNTL_PIPE1_RESET; /* this driver does not boot the KIQ pipe */
    return mes_reg_write(c, mes, MES_REG_CP_MES_CNTL, v);
}

int rdna3_mes_start(rdna3_core_t* c, rdna3_mes_t* mes)
{
    uint32_t cntl = 0, ic = 0, minstret_before = 0, minstret_after = 0;
    uint64_t pc;
    int rc, selected = 0;

    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->ready || mes->mes_fw_slot >= RDNA3_MAX_DMA ||
        mes->mes_data_slot >= RDNA3_MAX_DMA ||
        mes->mes_ring_slot >= RDNA3_MAX_DMA ||
        !mes->doorbell_configured)
        return RDNA3_E_NOTREADY;
    if (mes->running || mes->booted) return RDNA3_E_REJECT;
    if (!c->hal.mmio_read32 || !c->hal.mmio_write32)
        return RDNA3_E_UNSUPP;
    if (!mes->mes_fw_iova || !mes->mes_data_iova ||
        (mes->mes_fw_iova & 0xFFFu) || (mes->mes_data_iova & 0xFFFFu) ||
        (mes->mes_uc_start_addr & 3u) ||
        mes->mes_fw_size > MES_MIBOUND_BYTES ||
        mes->mes_data_size > MES_MDBOUND_BYTES)
        return RDNA3_E_INVAL;

    pc = mes->mes_uc_start_addr >> 2;
    if (pc > 0xFFFFFFFFFFFFull) return RDNA3_E_INVAL;

    /* Stop/reset pipe 0 before changing its instruction/data windows. */
    rc = mes_disable_engine(c, mes);
    if (rc) return rc;

    rc = mes_select_scheduler_pipe(c, mes);
    if (rc) return rc;
    selected = 1;

    /* Match amdgpu mes_v11_0_load_microcode(): disable IC base control,
     * program PC, instruction/data GPU addresses and cache boundaries. */
#define MES_W(reg, value) do { rc = mes_reg_write(c, mes, (reg), (value)); \
                               if (rc) goto out; } while (0)
#define MES_R(reg, value) do { rc = mes_reg_read(c, mes, (reg), &(value)); \
                               if (rc) goto out; } while (0)
    MES_W(MES_REG_CP_MES_IC_BASE_CNTL, 0u);
    MES_W(MES_REG_CP_MES_PRGRM_CNTR_START, (uint32_t)pc);
    /* The HI register is adjacent to PRGRM_CNTR_START in the GC 11.0 block. */
    MES_W(MES_REG_CP_MES_PRGRM_CNTR_START_HI, (uint32_t)(pc >> 32));
    MES_W(MES_REG_CP_MES_IC_BASE_LO, (uint32_t)mes->mes_fw_iova);
    MES_W(MES_REG_CP_MES_IC_BASE_HI, (uint32_t)(mes->mes_fw_iova >> 32));
    MES_W(MES_REG_CP_MES_MIBOUND_LO, MES_MIBOUND_BYTES - 1u);
    MES_W(MES_REG_CP_MES_MDBASE_LO, (uint32_t)mes->mes_data_iova);
    MES_W(MES_REG_CP_MES_MDBASE_HI, (uint32_t)(mes->mes_data_iova >> 32));
    MES_W(MES_REG_CP_MES_MDBOUND_LO, MES_MDBOUND_BYTES - 1u);

    /* Invalidate, then prime instruction cache, exactly as amdgpu does. */
    MES_R(MES_REG_CP_MES_IC_OP_CNTL, ic);
    ic &= ~MES_IC_OP_PRIME_ICACHE;
    ic |= MES_IC_OP_INVALIDATE_CACHE;
    MES_W(MES_REG_CP_MES_IC_OP_CNTL, ic);
    MES_R(MES_REG_CP_MES_IC_OP_CNTL, ic);
    ic |= MES_IC_OP_PRIME_ICACHE;
    MES_W(MES_REG_CP_MES_IC_OP_CNTL, ic);

    /* Capture the retired-instruction baseline while ME=3/pipe=0 is selected. */
    MES_R(MES_REG_CP_MES_MINSTRET_LO, minstret_before);

    /* Restore default selection before changing global CP_MES_CNTL. */
    rc = mes_restore_grbm_selection(c, mes);
    selected = 0;
    if (rc) goto out;

    /* Keep pipe 0 in reset while latching its program counter, then release it. */
    MES_R(MES_REG_CP_MES_CNTL, cntl);
    cntl |= MES_CNTL_PIPE0_RESET;
    cntl &= ~(MES_CNTL_PIPE0_ACTIVE | MES_CNTL_PIPE1_ACTIVE | MES_CNTL_HALT);
    MES_W(MES_REG_CP_MES_CNTL, cntl);
    MES_W(MES_REG_CP_MES_CNTL, MES_CNTL_PIPE0_ACTIVE);

    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1u);

    /* Read MINSTRET in the selected MES context, not the default ME=0 context. */
    rc = mes_select_scheduler_pipe(c, mes);
    if (rc) goto out;
    selected = 1;
    /* Register-write acceptance alone is not evidence that MES is executing. */
    for (uint32_t elapsed = 0; elapsed < MES_BOOT_TIMEOUT_MS; ++elapsed) {
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1u);
        MES_R(MES_REG_CP_MES_MINSTRET_LO, minstret_after);
        if (minstret_after != minstret_before) {
            rc = mes_restore_grbm_selection(c, mes);
            selected = 0;
            if (rc) goto out;
            /* MES executes; now initialize scheduler HW resources (pipe 0 only). */
            mes->booted = 1;
            mes->running = 1;
            rc = rdna3_mes_set_hw_resources(c, mes);
            if (rc) {
                (void)mes_disable_engine(c, mes);
                mes->booted = 0;
                mes->running = 0;
                mes->hw_resources_set = 0;
                return rc;
            }
            return RDNA3_OK;
        }
    }
    rc = RDNA3_E_TIMEDOUT;
    (void)mes_disable_engine(c, mes);
out:
    if (selected) (void)mes_restore_grbm_selection(c, mes);
#undef MES_W
#undef MES_R
    mes->booted = 0;
    mes->running = 0;
    mes->hw_resources_set = 0;
    return rc;
}

int rdna3_mes_hw_stop(rdna3_core_t* c, rdna3_mes_t* mes)
{
    int rc;
    if (!c || !mes) return RDNA3_E_INVAL;
    if (!mes->booted && !mes->running) return RDNA3_OK;
    rc = mes_disable_engine(c, mes);
    if (!rc) {
        mes->booted = 0;
        mes->running = 0;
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
    if (!c || rdna3_ip_find(c, hwid, 0, &ip) || !ip) return;
    for (uint32_t i = 0; i < ip->numBase && i < 8u; i++)
        out[i] = ip->base[i];
}

int rdna3_mes_build_set_hw_resources(rdna3_core_t* c,
                                     const rdna3_mes_t* mes,
                                     uint32_t packet[RDNA3_MES_API_FRAME_DWORDS])
{
    if (!c || !mes || !packet) return RDNA3_E_INVAL;
    if (!mes->ready || mes->mes_ring_slot >= RDNA3_MAX_DMA ||
        !mes->doorbell_configured || !mes->mes_sch_ctx_iova)
        return RDNA3_E_NOTREADY;
    if ((mes->mes_ring_iova & 0xFFFu) || (mes->mes_sch_ctx_iova & 0xFFFu))
        return RDNA3_E_INVAL;

    memset(packet, 0, RDNA3_MES_API_FRAME_DWORDS * sizeof(*packet));
    packet[0] = MES_HEADER(MES_SCH_API_SET_HW_RESOURCES);
    /* vmid_mask_mmhub/gfxhub, gds_size, paging_vmid: 0 (bring-up, no user VMIDs). */
    /* compute/gfx/sdma HQD masks and aggregated doorbells: 0 (no reserved queues). */

    /* Driver-owned DMA addresses only (ring/WB/scheduler context). */
    put64(packet, 22, mes->mes_sch_ctx_iova);
    put64(packet, 24, mes->mes_ring_iova + mes->mes_ring_size + RDNA3_MES_WB_RING_FENCE_OFF);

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
    flags |= (1u << 2);  /* disable_mes_log */
    flags |= (1u << 6);  /* enable_level_process_quantum_check */
    flags |= (1u << 10); /* enable_reg_active_poll */
    packet[54] = flags;
    packet[55] = 50u; /* oversubscription_timer */
    /* doorbell_info/event_intr_history/timestamp/os_tdr_timeout left 0. */
    return RDNA3_OK;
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
                              uint32_t packet[RDNA3_MES_API_FRAME_DWORDS])
{
    if (!mes || !q || !packet) return RDNA3_E_INVAL;
    if (!mes->ready) return RDNA3_E_NOTREADY;
    if ((unsigned)q->queue_type > RDNA3_MES_QUEUE_SDMA || q->vmid > 15u ||
        !q->mqd_iova || !q->wptr_iova || !q->page_table_iova ||
        (q->mqd_iova & 3u) || (q->wptr_iova & 7u) || (q->page_table_iova & 0xFFFu) ||
        q->pipe_id > 0xFFFFu || q->queue_id > 0xFFFFu)
        return RDNA3_E_INVAL;

    /* Exact MES v11 union layout (64 dwords); all multi-dword addresses are LE. */
    memset(packet, 0, RDNA3_MES_API_FRAME_DWORDS * sizeof(*packet));
    packet[0] = MES_HEADER(MES_SCH_API_ADD_QUEUE);
    packet[1] = 0;                         /* process_id (kernel queues use 0) */
    put64(packet, 2, q->page_table_iova);
    packet[16] = 0;                        /* inprocess_gang_priority */
    packet[17] = 1;                        /* AMD_PRIORITY_LEVEL_NORMAL */
    packet[18] = q->doorbell_index;
    put64(packet, 19, q->mqd_iova);
    put64(packet, 21, q->wptr_iova);
    packet[27] = (uint32_t)q->queue_type;
    /* VMID is a validated GMC GPUVM context (not a debug-only tag): it selects the
     * queue's address space; page_table_base_addr points at that VMID's root. */
    packet[36] = q->vmid << 1;
    packet[48] = q->pipe_id;
    packet[49] = q->queue_id;
    return RDNA3_OK;
}

static int mes_find_queue(rdna3_mes_t* mes, rdna3_mes_queue_type_t type,
                          uint32_t pipe, uint32_t queue)
{
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++)
        if (mes->queues[i].used && mes->queues[i].type == type &&
            mes->queues[i].pipe == pipe && mes->queues[i].queue == queue)
            return (int)i;
    return -1;
}

static int mes_submit_wait(rdna3_core_t* c, rdna3_mes_t* mes,
                           uint32_t packet[RDNA3_MES_API_FRAME_DWORDS],
                           uint32_t status_dword)
{
    uint8_t *ring = NULL, *wb = NULL;
    int rc = mes_ring_cpu(c, mes, &ring, &wb);
    if (rc) return rc;
    if (!mes->running || !mes->doorbell_configured)
        return RDNA3_E_NOTREADY;

    const uint32_t frame_dwords = RDNA3_MES_API_FRAME_DWORDS;
    const uint32_t ring_dwords = mes->mes_ring_size / sizeof(uint32_t);
    /* MES v11 ring pointers are 64-bit dword counters (see amdgpu MES ring funcs). */
    uint64_t rptr = __atomic_load_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_RPTR_OFF),
                                    __ATOMIC_ACQUIRE);
    if (mes->mes_wptr < rptr || mes->mes_wptr - rptr + frame_dwords * 2u > ring_dwords)
        return RDNA3_E_NOSPC;

    uint64_t api_fence_addr = mes->mes_ring_iova + mes->mes_ring_size + RDNA3_MES_WB_API_FENCE_OFF;
    uint64_t ring_fence_addr = mes->mes_ring_iova + mes->mes_ring_size + RDNA3_MES_WB_RING_FENCE_OFF;
    uint64_t fence = ++mes->next_fence;
    if (!fence) fence = ++mes->next_fence;
    __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_API_FENCE_OFF), 0,
                     __ATOMIC_RELEASE);
    __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_RING_FENCE_OFF), 0,
                     __ATOMIC_RELEASE);

    /* MES_API_STATUS is { u64 completion_fence_addr; u64 completion_fence_value; }. */
    put64(packet, status_dword, api_fence_addr);
    put64(packet, status_dword + 2u, fence);

    uint32_t first = (uint32_t)(mes->mes_wptr % ring_dwords);
    memcpy(ring + (size_t)first * sizeof(uint32_t), packet,
           frame_dwords * sizeof(uint32_t));
    mes->mes_wptr += frame_dwords;

    /* Query-scheduler-status is the ring retirement fence used by upstream amdgpu.
     * It must follow the API packet in the same ring submission. */
    uint32_t query[RDNA3_MES_API_FRAME_DWORDS] = {0};
    query[0] = MES_HEADER(MES_SCH_API_QUERY_SCHEDULER_STATUS);
    put64(query, 1u, ring_fence_addr);
    put64(query, 3u, fence);
    uint32_t second = (uint32_t)(mes->mes_wptr % ring_dwords);
    memcpy(ring + (size_t)second * sizeof(uint32_t), query,
           frame_dwords * sizeof(uint32_t));
    mes->mes_wptr += frame_dwords;

    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n((volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_WPTR_OFF),
                     mes->mes_wptr, __ATOMIC_RELEASE);
    rc = rdna3_bar_write64(c, mes->doorbell_bar, mes->doorbell_offset, mes->mes_wptr);
    if (rc) return rc;

    for (uint32_t elapsed = 0; elapsed <= MES_RING_TIMEOUT_MS; elapsed++) {
        uint64_t api_done = __atomic_load_n(
            (volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_API_FENCE_OFF), __ATOMIC_ACQUIRE);
        uint64_t ring_done = __atomic_load_n(
            (volatile uint64_t*)(void*)(wb + RDNA3_MES_WB_RING_FENCE_OFF), __ATOMIC_ACQUIRE);
        if (api_done == fence && ring_done == fence)
            return RDNA3_OK;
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
    if (idx == mes->mes_fw_slot || idx == mes->mes_data_slot || idx == mes->mes_ring_slot)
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
    if (q->doorbell_index == mes->doorbell_offset) return RDNA3_E_REJECT;
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++)
        if (mes->queues[i].used && mes->queues[i].doorbell_offset == q->doorbell_index)
            return RDNA3_E_REJECT;

    if (mes_user_dma_slot(c, mes, q->mqd_iova, RDNA3_MES_MQD_SIZE) < 0 ||
        mes_user_dma_slot(c, mes, q->wptr_iova, 8u) < 0 ||
        mes_user_dma_slot(c, mes, q->page_table_iova, RDNA3_MES_PT_SIZE) < 0)
        return RDNA3_E_INVAL;
    if (mes_ranges_overlap(q->mqd_iova, RDNA3_MES_MQD_SIZE, q->wptr_iova, 8u) ||
        mes_ranges_overlap(q->mqd_iova, RDNA3_MES_MQD_SIZE, q->page_table_iova, RDNA3_MES_PT_SIZE) ||
        mes_ranges_overlap(q->wptr_iova, 8u, q->page_table_iova, RDNA3_MES_PT_SIZE))
        return RDNA3_E_INVAL;
    return RDNA3_OK;
}

int rdna3_mes_add_queue(rdna3_core_t* c, rdna3_mes_t* mes,
                        const rdna3_gmc_t* gmc,
                        const rdna3_mes_queue_t* q)
{
    if (!c || !mes || !q) return RDNA3_E_INVAL;
    if (!mes->running) return RDNA3_E_NOTREADY;
    if (mes_find_queue(mes, q->queue_type, q->pipe_id, q->queue_id) >= 0)
        return RDNA3_E_REJECT;
    int free_slot = -1;
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++)
        if (!mes->queues[i].used) { free_slot = (int)i; break; }
    if (free_slot < 0) return RDNA3_E_NOSPC;

    int rc = mes_validate_queue(c, mes, gmc, q);
    if (rc) return rc;

    int mqd_slot = mes_user_dma_slot(c, mes, q->mqd_iova, RDNA3_MES_MQD_SIZE);
    int wptr_slot = mes_user_dma_slot(c, mes, q->wptr_iova, 8u);
    int pt_slot = mes_user_dma_slot(c, mes, q->page_table_iova, RDNA3_MES_PT_SIZE);
    /* Pin before MES sees the addresses, so FreeDMA cannot race the hardware map. */
    if ((rc = rdna3_dma_pin(c, (uint32_t)mqd_slot))) return rc;
    if ((rc = rdna3_dma_pin(c, (uint32_t)wptr_slot))) {
        (void)rdna3_dma_unpin(c, (uint32_t)mqd_slot); return rc;
    }
    if ((rc = rdna3_dma_pin(c, (uint32_t)pt_slot))) {
        (void)rdna3_dma_unpin(c, (uint32_t)wptr_slot);
        (void)rdna3_dma_unpin(c, (uint32_t)mqd_slot); return rc;
    }
    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS];
    rc = rdna3_mes_build_add_queue(mes, q, packet);
    if (!rc) rc = mes_submit_wait(c, mes, packet, 37u); /* api_status starts at dword 37 */
    if (rc) {
        (void)rdna3_dma_unpin(c, (uint32_t)pt_slot);
        (void)rdna3_dma_unpin(c, (uint32_t)wptr_slot);
        (void)rdna3_dma_unpin(c, (uint32_t)mqd_slot);
        return rc;
    }
    mes->queues[free_slot].used = 1;
    mes->queues[free_slot].mqd_slot = (uint32_t)mqd_slot;
    mes->queues[free_slot].wptr_slot = (uint32_t)wptr_slot;
    mes->queues[free_slot].page_table_slot = (uint32_t)pt_slot;
    mes->queues[free_slot].type = q->queue_type;
    mes->queues[free_slot].pipe = q->pipe_id;
    mes->queues[free_slot].queue = q->queue_id;
    mes->queues[free_slot].vmid = q->vmid;
    mes->queues[free_slot].doorbell_offset = q->doorbell_index;
    mes->queues[free_slot].page_table_iova = q->page_table_iova;
    if (q->queue_type == RDNA3_MES_QUEUE_GFX) mes->gfx_mapped++;
    else if (q->queue_type == RDNA3_MES_QUEUE_COMPUTE) mes->compute_mapped++;
    else mes->sdma_mapped++;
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

    uint32_t packet[RDNA3_MES_API_FRAME_DWORDS] = {0};
    packet[0] = MES_HEADER(MES_SCH_API_REMOVE_QUEUE);
    packet[1] = mes->queues[idx].doorbell_offset;
    packet[4] = 0;                         /* unmap flags */
    packet[9] = pipe;
    packet[10] = queue;
    packet[14] = (uint32_t)type;
    int rc = mes_submit_wait(c, mes, packet, 5u); /* api_status starts at dword 5 */
    if (rc) return rc;
    (void)rdna3_dma_unpin(c, mes->queues[idx].mqd_slot);
    (void)rdna3_dma_unpin(c, mes->queues[idx].wptr_slot);
    (void)rdna3_dma_unpin(c, mes->queues[idx].page_table_slot);
    memset(&mes->queues[idx], 0, sizeof(mes->queues[idx]));
    if (type == RDNA3_MES_QUEUE_GFX) mes->gfx_mapped--;
    else if (type == RDNA3_MES_QUEUE_COMPUTE) mes->compute_mapped--;
    else mes->sdma_mapped--;
    return RDNA3_OK;
}

int rdna3_mes_stop(rdna3_core_t* c, rdna3_mes_t* mes)
{
    if (!c || !mes) return RDNA3_E_INVAL;
    int stop_rc = rdna3_mes_hw_stop(c, mes);
    if (stop_rc) return stop_rc; /* keep every DMA pin if firmware may still be fetching */
    for (uint32_t i = 0; i < RDNA3_MES_MAX_QUEUES; i++) if (mes->queues[i].used) {
        (void)rdna3_dma_unpin(c, mes->queues[i].mqd_slot);
        (void)rdna3_dma_unpin(c, mes->queues[i].wptr_slot);
        (void)rdna3_dma_unpin(c, mes->queues[i].page_table_slot);
    }
    mes->running = 0;
    mes->booted = 0;
    mes->hw_resources_set = 0;
    if (mes->mes_ring_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, mes->mes_ring_slot); rdna3_dma_free(c, mes->mes_ring_slot); }
    if (mes->mes_fw_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, mes->mes_fw_slot); rdna3_dma_free(c, mes->mes_fw_slot); }
    if (mes->mes_data_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, mes->mes_data_slot); rdna3_dma_free(c, mes->mes_data_slot); }
    mes->mes_fw_slot = 0xFFFFFFFFu;
    mes->mes_data_slot = 0xFFFFFFFFu;
    mes->mes_fw_iova = mes->mes_data_iova = 0;
    mes->mes_fw_size = mes->mes_data_size = 0;
    mes->mes_ring_slot = 0xFFFFFFFFu;
    mes->mes_ring_iova = 0;
    mes->mes_ring_size = 0;
    mes->mes_sch_ctx_iova = 0;
    mes->mes_wptr = 0;
    mes->next_fence = 0;
    mes->ready = 0;
    mes->doorbell_configured = 0;
    mes->mes_uc_start_addr = mes->mes_data_start_addr = 0;
    mes->mes_ucode_version = mes->mes_data_version = 0;
    mes->gfx_mapped = mes->compute_mapped = mes->sdma_mapped = 0;
    memset(mes->queues, 0, sizeof(mes->queues));
    return RDNA3_OK;
}
