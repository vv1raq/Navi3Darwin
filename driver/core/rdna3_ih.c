#include "rdna3_ih.h"
#include "rdna3_discovery.h"
#include "rdna3_ring.h"

#include <string.h>

static uint32_t rd32(const uint8_t* p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

int rdna3_ih_decode(const uint8_t* data, uint32_t size, RDNA3IHEntry* out)
{
    if (!data || !out) return RDNA3_E_INVAL;
    if (size < RDNA3_IH_ENTRY_SIZE) return RDNA3_E_DATA;

    uint32_t dword[RDNA3_IH_ENTRY_DWORDS];
    for (uint32_t i = 0; i < RDNA3_IH_ENTRY_DWORDS; i++)
        dword[i] = rd32(data + i * 4u);

    memset(out, 0, sizeof(*out));
    out->client_id = (uint8_t)(dword[0] & 0xFFu);
    out->source_id = (uint8_t)((dword[0] >> 8) & 0xFFu);
    out->ring_id = (uint8_t)((dword[0] >> 16) & 0xFFu);
    out->vmid = (uint8_t)((dword[0] >> 24) & 0x0Fu);
    out->vmid_type = (uint8_t)((dword[0] >> 31) & 1u);
    out->timestamp = (uint64_t)dword[1] | ((uint64_t)(dword[2] & 0xFFFFu) << 32);
    out->timestamp_type = (uint8_t)(dword[2] >> 31);
    out->pasid = (uint16_t)(dword[3] & 0xFFFFu);
    out->node_id = (uint8_t)((dword[3] >> 16) & 0xFFu);
    for (uint32_t i = 0; i < 4; i++)
        out->context[i] = dword[4 + i];
    return RDNA3_OK;
}

/* ---- registers --------------------------------------------------------------------------
 * OSSSYS (osssys_6_0_0_offset.h / _sh_mask.h), dword offsets from the OSSSYS base. */
#define IH_RB_CNTL             0x0080u
#define IH_RB_BASE             0x0081u
#define IH_RB_BASE_HI          0x0082u
#define IH_RB_RPTR             0x0083u
#define IH_RB_WPTR             0x0084u
#define IH_RB_WPTR_ADDR_HI     0x0085u
#define IH_RB_WPTR_ADDR_LO     0x0086u
#define IH_DOORBELL_RPTR       0x0087u
/* Ring 1 (retry page faults). */
#define IH_RB_CNTL_RING1       0x00c0u
#define IH_RB_BASE_RING1       0x00c1u
#define IH_RB_BASE_HI_RING1    0x00c2u
#define IH_RB_RPTR_RING1       0x00c3u
#define IH_RB_WPTR_RING1       0x00c4u
#define IH_RB_WPTR_ADDR_HI_RING1 0x00c5u
#define IH_RB_WPTR_ADDR_LO_RING1 0x00c6u
#define IH_DOORBELL_RPTR_RING1 0x00c7u
#define IH_CHICKEN             0x018du

#define DOORBELL_RPTR_ENABLE   (1u << 28)
#define DOORBELL_RPTR_OFFSET_MASK 0x03FFFFFFu

#define CNTL_RB_ENABLE          (1u << 0)
#define CNTL_RB_SIZE_SHIFT      1u
#define CNTL_RB_SIZE_MASK       0x0000003Eu
#define CNTL_WPTR_WRITEBACK     (1u << 8)
#define CNTL_WPTR_OVERFLOW_ENA  (1u << 16)
#define CNTL_ENABLE_INTR        (1u << 17)
#define CNTL_MC_SNOOP           (1u << 20)
#define CNTL_RPTR_REARM         (1u << 21)
#define CNTL_MC_RO              (1u << 22)
#define CNTL_MC_VMID_MASK       0x0F000000u
#define CNTL_MC_SPACE_SHIFT     28u
#define CNTL_MC_SPACE_MASK      0x70000000u
#define CNTL_WPTR_OVERFLOW_CLR  (1u << 31)

#define MC_SPACE_BUS            2u   /* system memory, bus address */
#define MC_SPACE_GPU            4u   /* GPU virtual address (VMID 0 / GART) */

#define WPTR_RB_OVERFLOW        (1u << 0)

#define CHICKEN_MC_SPACE_GPA    (1u << 4)

/* VM_L2_PROTECTION_FAULT_STATUS (per hub) - dword offsets in the hub's VM block.
 * GFXHUB: GC (mmVM_L2_PROTECTION_FAULT_STATUS) in GC base.
 * MMHUB:  MMHUB (mmMMVM_L2_PROTECTION_FAULT_STATUS) in MMHUB base.
 * Offsets follow soc21/gfx11 register layout; read/clear is best-effort W1C. */
#define GC_VM_L2_PROTECTION_FAULT_STATUS     0x00066Cu
#define MMHUB_VM_L2_PROTECTION_FAULT_STATUS  0x00066Cu
#define VM_L2_PROTECTION_FAULT_STATUS_W1C    0xFFFFFFFFu

/* NBIF (nbio_4_3_0): BIF_BX0 registers use register base index 2. */
#define BIF_BX0_INTERRUPT_CNTL  0x00f1u
#define BIF_BX0_INTERRUPT_CNTL2 0x00f2u
#define NBIF_BASE_IDX           2u
#define INTCNTL_DUMMY_RD_OVERRIDE (1u << 0)
#define INTCNTL_REQ_NONSNOOP_EN   (1u << 3)

static uint32_t ih_reg(const rdna3_ih_ring_t* ih, uint32_t off)
{
    return (ih->osssys_base + off) * 4u;
}

static int ih_rd(rdna3_core_t* c, const rdna3_ih_ring_t* ih, uint32_t off, uint32_t* v)
{
    return rdna3_reg_read(c, ih_reg(ih, off), v) ? RDNA3_E_IO : RDNA3_OK;
}

static int ih_wr(rdna3_core_t* c, const rdna3_ih_ring_t* ih, uint32_t off, uint32_t v)
{
    return rdna3_reg_write(c, ih_reg(ih, off), v) ? RDNA3_E_IO : RDNA3_OK;
}

#define TRY(x) do { int rc_ = (x); if (rc_) return rc_; } while (0)

static int is_pow2(uint32_t v) { return v && !(v & (v - 1u)); }

/* ---- lifecycle -------------------------------------------------------------------------- */

static int ih_alloc_ring_buf(rdna3_core_t* c, uint32_t ring_size, uint32_t* slot_out,
                             uint64_t* iova_out, uint8_t** cpu_out)
{
    uint32_t ring_slot = 0;
    uint64_t ring_iova = 0;
    int rc = rdna3_dma_alloc(c, RDNA3_IH_TOTAL_SIZE(ring_size), &ring_slot, &ring_iova);
    if (rc) return rc;
    void* op = NULL;
    uint8_t* cpu = NULL;
    if (rdna3_dma_get(c, ring_slot, &op) == RDNA3_OK)
        cpu = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, op);
    if (!cpu) { rdna3_dma_free(c, ring_slot); return RDNA3_E_UNSUPP; }
    memset(cpu, 0, (size_t)RDNA3_IH_TOTAL_SIZE(ring_size));
    if (rdna3_dma_pin(c, ring_slot)) { rdna3_dma_free(c, ring_slot); return RDNA3_E_NOSPC; }
    *slot_out = ring_slot;
    *iova_out = ring_iova;
    *cpu_out = cpu;
    return RDNA3_OK;
}

int rdna3_ih_init(rdna3_core_t* c, rdna3_ih_ring_t* ih,
                  uint32_t ring_size, uint32_t doorbell_index)
{
    const RDNA3IPEntry* oss = NULL;
    const RDNA3IPEntry* nbif = NULL;
    if (!c || !ih) return RDNA3_E_INVAL;
    memset(ih, 0, sizeof(*ih));
    ih->ring_slot = 0xFFFFFFFFu;
    ih->dummy_slot = 0xFFFFFFFFu;
    ih->ring1_slot = 0xFFFFFFFFu;

    if (!is_pow2(ring_size) || ring_size < 4096u || ring_size > RDNA3_DMA_MAX_SIZE - RDNA3_IH_WB_SIZE)
        return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    int rc = rdna3_ip_find(c, RDNA3_HWID_OSSSYS, 0, &oss);
    if (rc) return rc;
    if (!oss->numBase) return RDNA3_E_DATA;
    rc = rdna3_ip_find(c, RDNA3_HWID_NBIF, 0, &nbif);
    if (rc) return rc;
    if (nbif->numBase <= NBIF_BASE_IDX || NBIF_BASE_IDX >= RDNA3_IP_MAX_BASES) return RDNA3_E_DATA;

    uint32_t ring_slot = 0, dummy_slot = 0;
    uint64_t ring_iova = 0, dummy_iova = 0;
    uint8_t* cpu = NULL;
    rc = ih_alloc_ring_buf(c, ring_size, &ring_slot, &ring_iova, &cpu);
    if (rc) return rc;
    rc = rdna3_dma_alloc(c, 4096, &dummy_slot, &dummy_iova);
    if (rc) { (void)rdna3_dma_unpin(c, ring_slot); rdna3_dma_free(c, ring_slot); return rc; }

    void* dop = NULL;
    uint8_t* dcpu = NULL;
    if (rdna3_dma_get(c, dummy_slot, &dop) == RDNA3_OK)
        dcpu = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, dop);
    if (!dcpu) {
        (void)rdna3_dma_unpin(c, ring_slot);
        rdna3_dma_free(c, dummy_slot);
        rdna3_dma_free(c, ring_slot);
        return RDNA3_E_UNSUPP;
    }
    memset(dcpu, 0, 4096);
    if (rdna3_dma_pin(c, dummy_slot)) {
        (void)rdna3_dma_unpin(c, ring_slot);
        rdna3_dma_free(c, dummy_slot); rdna3_dma_free(c, ring_slot); return RDNA3_E_NOSPC;
    }

    ih->osssys_base = oss->base[0];
    ih->nbif_base = nbif->base[NBIF_BASE_IDX];
    ih->ring_slot = ring_slot;
    ih->ring_size = ring_size;
    ih->ring_iova = ring_iova;
    ih->wptr_iova = ring_iova + ring_size + RDNA3_IH_WB_WPTR_OFF;
    ih->ring_gpu = 0;
    ih->dummy_slot = dummy_slot;
    ih->dummy_iova = dummy_iova;
    ih->doorbell_index = doorbell_index;
    ih->ptr_mask = ring_size - 1u;
    ih->ring_cpu = cpu;
    ih->wptr_cpu = (volatile uint32_t*)(void*)(cpu + ring_size + RDNA3_IH_WB_WPTR_OFF);
    ih->valid = 1;
    return RDNA3_OK;
}

int rdna3_ih_init_ring1(rdna3_core_t* c, rdna3_ih_ring_t* ih,
                        uint32_t ring_size, uint32_t doorbell_index)
{
    if (!c || !ih || !ih->valid) return RDNA3_E_INVAL;
    if (ih->ring1_valid) return RDNA3_E_INVAL;
    if (!is_pow2(ring_size) || ring_size < 4096u || ring_size > RDNA3_DMA_MAX_SIZE - RDNA3_IH_WB_SIZE)
        return RDNA3_E_INVAL;
    uint32_t ring_slot = 0; uint64_t ring_iova = 0; uint8_t* cpu = NULL;
    int rc = ih_alloc_ring_buf(c, ring_size, &ring_slot, &ring_iova, &cpu);
    if (rc) return rc;
    ih->ring1_slot = ring_slot;
    ih->ring1_size = ring_size;
    ih->ring1_iova = ring_iova;
    ih->ring1_wptr_iova = ring_iova + ring_size + RDNA3_IH_WB_WPTR_OFF;
    ih->ring1_gpu = 0;
    ih->ring1_doorbell_index = doorbell_index;
    ih->ring1_rptr = 0;
    ih->ring1_ptr_mask = ring_size - 1u;
    ih->ring1_cpu = cpu;
    ih->ring1_wptr_cpu = (volatile uint32_t*)(void*)(cpu + ring_size + RDNA3_IH_WB_WPTR_OFF);
    ih->ring1_valid = 1;
    ih->ring1_programmed = 0;
    ih->ring1_enabled = 0;
    return RDNA3_OK;
}

uint64_t rdna3_ih_ring_addr(const rdna3_ih_ring_t* ih)
{
    if (!ih) return 0;
    return ih->ring_gpu ? ih->ring_gpu : ih->ring_iova;
}

uint64_t rdna3_ih_ring1_addr(const rdna3_ih_ring_t* ih)
{
    if (!ih) return 0;
    return ih->ring1_gpu ? ih->ring1_gpu : ih->ring1_iova;
}

/* RB_SIZE is log2 of the ring size in dwords (order_base_2(ring_size / 4) in amdgpu). */
static uint32_t rb_bufsz(uint32_t ring_size)
{
    uint32_t n = 0;
    for (uint32_t v = ring_size / 4u; v > 1u; v >>= 1) n++;
    return n;
}

typedef struct {
    uint32_t cntl, base, base_hi, rptr, wptr, wptr_addr_hi, wptr_addr_lo, doorbell;
} ih_ring_regs_t;

static const ih_ring_regs_t k_ring0_regs = {
    IH_RB_CNTL, IH_RB_BASE, IH_RB_BASE_HI, IH_RB_RPTR, IH_RB_WPTR,
    IH_RB_WPTR_ADDR_HI, IH_RB_WPTR_ADDR_LO, IH_DOORBELL_RPTR
};
static const ih_ring_regs_t k_ring1_regs = {
    IH_RB_CNTL_RING1, IH_RB_BASE_RING1, IH_RB_BASE_HI_RING1, IH_RB_RPTR_RING1, IH_RB_WPTR_RING1,
    IH_RB_WPTR_ADDR_HI_RING1, IH_RB_WPTR_ADDR_LO_RING1, IH_DOORBELL_RPTR_RING1
};

static int ih_toggle_reg(rdna3_core_t* c, rdna3_ih_ring_t* ih, const ih_ring_regs_t* rr, int enable)
{
    uint32_t cntl = 0;
    TRY(ih_rd(c, ih, rr->cntl, &cntl));
    cntl = enable ? (cntl | CNTL_RB_ENABLE) : (cntl & ~CNTL_RB_ENABLE);
    if (enable) {
        cntl &= ~CNTL_WPTR_OVERFLOW_CLR;
        TRY(ih_wr(c, ih, rr->cntl, cntl));
        cntl |= CNTL_WPTR_OVERFLOW_CLR;
        TRY(ih_wr(c, ih, rr->cntl, cntl));
        cntl &= ~CNTL_WPTR_OVERFLOW_CLR;
    }
    cntl = enable ? (cntl | CNTL_ENABLE_INTR) : (cntl & ~CNTL_ENABLE_INTR);
    TRY(ih_wr(c, ih, rr->cntl, cntl));
    if (!enable) {
        TRY(ih_wr(c, ih, rr->rptr, 0));
        TRY(ih_wr(c, ih, rr->wptr, 0));
    }
    return RDNA3_OK;
}

/* nbio_v4_3_ih_control(): dummy-read page, no forced dummy read with MSI, snooped requests. */
static int nbif_ih_control(rdna3_core_t* c, const rdna3_ih_ring_t* ih)
{
    uint32_t v = 0;
    TRY(rdna3_reg_write(c, (ih->nbif_base + BIF_BX0_INTERRUPT_CNTL2) * 4u,
                        (uint32_t)(ih->dummy_iova >> 8)) ? RDNA3_E_IO : RDNA3_OK);
    TRY(rdna3_reg_read(c, (ih->nbif_base + BIF_BX0_INTERRUPT_CNTL) * 4u, &v) ? RDNA3_E_IO : RDNA3_OK);
    v &= ~(INTCNTL_DUMMY_RD_OVERRIDE | INTCNTL_REQ_NONSNOOP_EN);
    TRY(rdna3_reg_write(c, (ih->nbif_base + BIF_BX0_INTERRUPT_CNTL) * 4u, v) ? RDNA3_E_IO : RDNA3_OK);
    return RDNA3_OK;
}

static void ih_ring_doorbell(rdna3_core_t* c, uint32_t doorbell_index, uint32_t rptr)
{
    if (!c || !doorbell_index) return;
    /* Best-effort: write RPTR to BAR2 doorbell slot (byte offset = index*4).
     * MMIO RPTR is always published by the caller as the safe fallback path. */
    uint8_t bar = 0;
    if (rdna3_ring_find_doorbell_bar(c, &bar) != RDNA3_OK) return;
    /* Validate mapping plausibly points at a doorbell BAR. */
    if (c->doorbell_bar == 0xFF || c->doorbell_bar_size == 0) return;
    if (c->doorbell_bar_size && (uint64_t)(doorbell_index * 4u + 8u) > c->doorbell_bar_size) return;
    (void)rdna3_bar_write64(c, bar, doorbell_index * 4u, (uint64_t)rptr);
}

/* enable one ring; gpu_va selects MC_SPACE. */
static int ih_program_one(rdna3_core_t* c, rdna3_ih_ring_t* ih, const ih_ring_regs_t* rr,
                          uint32_t ring_size, uint64_t addr, int gpu_va,
                          uint32_t doorbell_index,
                          uint8_t* enabled, uint32_t* rptr_out,
                          uint8_t* ring_cpu, volatile uint32_t* wptr_cpu)
{
    uint64_t wptr_addr = addr + ring_size + RDNA3_IH_WB_WPTR_OFF;
    if ((addr & 0xFFu) || (addr >> 48) || (wptr_addr >> 48)) return RDNA3_E_INVAL;

    TRY(ih_toggle_reg(c, ih, rr, 0));
    *enabled = 0;
    *rptr_out = 0;
    memset(ring_cpu, 0, ring_size);
    *wptr_cpu = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);

    if (!gpu_va) {
        uint32_t chicken = 0;
        TRY(ih_rd(c, ih, IH_CHICKEN, &chicken));
        TRY(ih_wr(c, ih, IH_CHICKEN, chicken | CHICKEN_MC_SPACE_GPA));
    }

    TRY(ih_wr(c, ih, rr->base, (uint32_t)(addr >> 8)));
    TRY(ih_wr(c, ih, rr->base_hi, (uint32_t)(addr >> 40) & 0xFFu));

    uint32_t cntl = 0;
    TRY(ih_rd(c, ih, rr->cntl, &cntl));
    cntl &= ~(CNTL_MC_SPACE_MASK | CNTL_RB_SIZE_MASK | CNTL_MC_VMID_MASK | CNTL_MC_RO);
    cntl |= (gpu_va ? MC_SPACE_GPU : MC_SPACE_BUS) << CNTL_MC_SPACE_SHIFT;
    cntl |= CNTL_WPTR_OVERFLOW_CLR | CNTL_WPTR_OVERFLOW_ENA;
    cntl |= (rb_bufsz(ring_size) << CNTL_RB_SIZE_SHIFT) & CNTL_RB_SIZE_MASK;
    cntl |= CNTL_WPTR_WRITEBACK | CNTL_MC_SNOOP;
    cntl |= CNTL_RPTR_REARM;
    TRY(ih_wr(c, ih, rr->cntl, cntl));

    TRY(ih_wr(c, ih, rr->wptr_addr_lo, (uint32_t)wptr_addr));
    TRY(ih_wr(c, ih, rr->wptr_addr_hi, (uint32_t)(wptr_addr >> 32) & 0xFFFFu));
    TRY(ih_wr(c, ih, rr->wptr, 0));
    TRY(ih_wr(c, ih, rr->rptr, 0));
    if (doorbell_index)
        TRY(ih_wr(c, ih, rr->doorbell, (doorbell_index & DOORBELL_RPTR_OFFSET_MASK) | DOORBELL_RPTR_ENABLE));
    else
        TRY(ih_wr(c, ih, rr->doorbell, 0));

    int rc = ih_toggle_reg(c, ih, rr, 1);
    if (rc) { (void)ih_toggle_reg(c, ih, rr, 0); return rc; }
    *enabled = 1;
    return RDNA3_OK;
}

static int ih_disable_one(rdna3_core_t* c, rdna3_ih_ring_t* ih, const ih_ring_regs_t* rr,
                          uint8_t* enabled, uint32_t* rptr_out)
{
    int rc = ih_toggle_reg(c, ih, rr, 0);
    if (rc) return rc;
    *enabled = 0;
    *rptr_out = 0;
    return RDNA3_OK;
}

int rdna3_ih_disable(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih || !ih->valid) return RDNA3_E_INVAL;
    int rc = ih_disable_one(c, ih, &k_ring0_regs, &ih->enabled, &ih->rptr);
    if (rc) return rc;
    if (ih->ring1_valid && ih->ring1_programmed) {
        rc = ih_disable_one(c, ih, &k_ring1_regs, &ih->ring1_enabled, &ih->ring1_rptr);
        if (rc) return rc;
    }
    return RDNA3_OK;
}

int rdna3_ih_enable(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih || !ih->valid) return RDNA3_E_INVAL;

    uint64_t addr = rdna3_ih_ring_addr(ih);
    int gpu_va = ih->ring_gpu != 0;
    ih->programmed = 1;
    TRY(nbif_ih_control(c, ih));
    int rc = ih_program_one(c, ih, &k_ring0_regs, ih->ring_size, addr, gpu_va,
                            ih->doorbell_index, &ih->enabled, &ih->rptr,
                            ih->ring_cpu, ih->wptr_cpu);
    if (rc) return rc;

    if (ih->ring1_valid) {
        uint64_t a1 = rdna3_ih_ring1_addr(ih);
        int gv1 = ih->ring1_gpu != 0;
        ih->ring1_programmed = 1;
        rc = ih_program_one(c, ih, &k_ring1_regs, ih->ring1_size, a1, gv1,
                            ih->ring1_doorbell_index, &ih->ring1_enabled, &ih->ring1_rptr,
                            ih->ring1_cpu, ih->ring1_wptr_cpu);
        if (rc) {
            (void)ih_disable_one(c, ih, &k_ring0_regs, &ih->enabled, &ih->rptr);
            return rc;
        }
    }
    return RDNA3_OK;
}

int rdna3_ih_stop(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih) return RDNA3_E_INVAL;
    if (!ih->valid && !ih->ring1_valid) return RDNA3_OK;

    if (ih->programmed || ih->ring1_programmed) {
        int rc = rdna3_ih_disable(c, ih);
        if (rc) return RDNA3_E_IO;
        ih->programmed = 0;
        ih->ring1_programmed = 0;
    }
    if (ih->ring1_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, ih->ring1_slot); rdna3_dma_free(c, ih->ring1_slot); }
    if (ih->ring_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, ih->ring_slot); rdna3_dma_free(c, ih->ring_slot); }
    if (ih->dummy_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, ih->dummy_slot); rdna3_dma_free(c, ih->dummy_slot); }
    memset(ih, 0, sizeof(*ih));
    ih->ring_slot = 0xFFFFFFFFu;
    ih->dummy_slot = 0xFFFFFFFFu;
    ih->ring1_slot = 0xFFFFFFFFu;
    return RDNA3_OK;
}

/* ---- handlers --------------------------------------------------------------------------- */

int rdna3_ih_register(rdna3_ih_ring_t* ih, uint8_t client, uint16_t source,
                      rdna3_ih_handler_fn fn, void* ctx)
{
    if (!ih || !fn) return RDNA3_E_INVAL;
    if (source != RDNA3_IH_SRC_ANY && source > 0xFFu) return RDNA3_E_INVAL;
    for (uint32_t i = 0; i < ih->nhandlers; i++)
        if (ih->handlers[i].client == client && ih->handlers[i].source == source)
            return RDNA3_E_INVAL;
    if (ih->nhandlers >= RDNA3_IH_MAX_HANDLERS) return RDNA3_E_NOSPC;
    rdna3_ih_handler_t* h = &ih->handlers[ih->nhandlers++];
    h->client = client;
    h->source = source;
    h->fn = fn;
    h->ctx = ctx;
    return RDNA3_OK;
}

/* CP end of pipe. ring_id: [1:0] pipe, [3:2] ME, [6:4] queue (gfx_v11_0_eop_irq). ME 0 is
 * the graphics ring, ME 3 the MES pipe. Only the graphics ring exists as a direct ring, so
 * only ME 0 marks it; the others are counted. */
static void ih_cp_eop(rdna3_core_t* c, void* ctx, const RDNA3IHEntry* e)
{
    rdna3_ih_ring_t* ih = (rdna3_ih_ring_t*)ctx;
    ih->stats.cp_eop++;
    if (((e->ring_id & 0x0Cu) >> 2) == 0)
        (void)rdna3_ring_flag_hw(c, RDNA3_RING_HW_GC, kRDNA3RingFlagIrq);
}

/* Bad opcode / privileged register / privileged instruction: the CP stops processing the
 * packet stream, so the graphics ring is marked hung (amdgpu calls drm_sched_fault()). */
static void ih_cp_fault(rdna3_core_t* c, void* ctx, const RDNA3IHEntry* e)
{
    rdna3_ih_ring_t* ih = (rdna3_ih_ring_t*)ctx;
    ih->stats.cp_faults++;
    ih->stats.last_cp_fault_source = e->source_id;
    (void)rdna3_ring_flag_hw(c, RDNA3_RING_HW_GC,
                             kRDNA3RingFlagIrq | kRDNA3RingFlagHung);
}

uint32_t rdna3_ih_read_l2_fault_status(rdna3_core_t* c, uint8_t hub)
{
    /* Best-effort: read/clear VM_L2_PROTECTION_FAULT_STATUS for the reporting hub.
     * hub 0 = GFXHUB (GC base), hub 1 = MMHUB (MMHUB base). */
    if (!c) return 0;
    const RDNA3IPEntry* ip = NULL;
    uint32_t reg_off = 0;
    if (hub == 0) {
        if (rdna3_ip_find(c, RDNA3_HWID_GC, 0, &ip) != RDNA3_OK || !ip || ip->numBase == 0)
            return 0;
        reg_off = GC_VM_L2_PROTECTION_FAULT_STATUS;
    } else {
        if (rdna3_ip_find(c, RDNA3_HWID_MMHUB, 0, &ip) != RDNA3_OK || !ip || ip->numBase == 0)
            return 0;
        reg_off = MMHUB_VM_L2_PROTECTION_FAULT_STATUS;
    }
    uint32_t off = (ip->base[0] + reg_off) * 4u;
    uint32_t st = 0;
    if (rdna3_reg_read(c, off, &st) != RDNA3_OK) return 0;
    if (st) (void)rdna3_reg_write(c, off, st); /* W1C */
    return st;
}

void rdna3_ih_ack_retry_fault(rdna3_core_t* c, const RDNA3IHEntry* e)
{
    /* Retry CAM ack: for retry page faults (ring1) the hub must be told the fault was
     * serviced so it can replay the translation. Full CAM entry read/writeback/replay is
     * hardware-specific (VM_L2_PROTECTION_FAULT_CNTL/CAM registers per hub/ASIC) and needs
     * HW validation. Minimal safe software action: clear the L2 fault status W1C for the
     * reporting hub (idempotent) and record the retry. */
    if (!c || !e) return;
    uint8_t hub = (e->client_id == RDNA3_IH_CLIENT_VMC) ? 1u : 0u;
    (void)rdna3_ih_read_l2_fault_status(c, hub);
    /* TODO(HW): read retry CAM index/address, service the faulting page mapping, then
     * write CAM ack/replay bits for the selected hub. */
}

static void ih_vm_fault(rdna3_core_t* c, void* ctx, const RDNA3IHEntry* e)
{
    rdna3_ih_ring_t* ih = (rdna3_ih_ring_t*)ctx;
    ih->stats.vm_faults++;
    ih->stats.last_vm_fault_addr =
        ((uint64_t)e->context[0] << 12) | (((uint64_t)e->context[1] & 0xFu) << 44);
    ih->stats.last_vm_fault_pasid = e->pasid;
    ih->stats.last_vm_fault_vmid = e->vmid;
    ih->stats.last_vm_fault_hub = (e->client_id == RDNA3_IH_CLIENT_VMC) ? 1u : 0u;
    uint32_t st = rdna3_ih_read_l2_fault_status(c, ih->stats.last_vm_fault_hub);
    if (st) ih->stats.last_vm_fault_status = st;
    /* Retry faults arrive on ring1 (vmid_type/source dependent); ack them. */
    if (e->ring_id == 1 || e->vmid_type == 1) {
        ih->stats.vm_fault_retries++;
        rdna3_ih_ack_retry_fault(c, e);
    }
}

static void ih_sdma(rdna3_core_t* c, void* ctx, const RDNA3IHEntry* e)
{
    (void)c;
    rdna3_ih_ring_t* ih = (rdna3_ih_ring_t*)ctx;
    ih->stats.sdma_irqs++;
    if (e) ih->stats.last_sdma_client = e->client_id;
    /* Queue-specific recovery is handled by the driver layer; core records the source. */
}

static void ih_mes(rdna3_core_t* c, void* ctx, const RDNA3IHEntry* e)
{
    (void)c;
    rdna3_ih_ring_t* ih = (rdna3_ih_ring_t*)ctx;
    ih->stats.mes_irqs++;
    if (e) ih->stats.last_mes_source = e->source_id;
    /* Queue-specific recovery is handled by the driver layer; core records the source. */
}

int rdna3_ih_install_default_handlers(rdna3_ih_ring_t* ih)
{
    if (!ih) return RDNA3_E_INVAL;
    static const struct { uint8_t client; uint16_t source; rdna3_ih_handler_fn fn; } k[] = {
        { RDNA3_IH_CLIENT_GRBM_CP, RDNA3_IH_SRC_CP_EOP,        ih_cp_eop   },
        { RDNA3_IH_CLIENT_GRBM_CP, RDNA3_IH_SRC_CP_BAD_OPCODE, ih_cp_fault },
        { RDNA3_IH_CLIENT_GRBM_CP, RDNA3_IH_SRC_CP_PRIV_REG,   ih_cp_fault },
        { RDNA3_IH_CLIENT_GRBM_CP, RDNA3_IH_SRC_CP_PRIV_INSTR, ih_cp_fault },
        { RDNA3_IH_CLIENT_VMC,     RDNA3_IH_SRC_VM_FAULT,      ih_vm_fault },
        { RDNA3_IH_CLIENT_GFX,     RDNA3_IH_SRC_VM_FAULT,      ih_vm_fault },
        { RDNA3_IH_CLIENT_SDMA0,   RDNA3_IH_SRC_ANY,           ih_sdma     },
        { RDNA3_IH_CLIENT_SDMA1,   RDNA3_IH_SRC_ANY,           ih_sdma     },
        { RDNA3_IH_CLIENT_SDMA2,   RDNA3_IH_SRC_ANY,           ih_sdma     },
        { RDNA3_IH_CLIENT_SDMA3,   RDNA3_IH_SRC_ANY,           ih_sdma     },
        { RDNA3_IH_CLIENT_MES,     RDNA3_IH_SRC_ANY,           ih_mes      },
    };
    for (uint32_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        int rc = rdna3_ih_register(ih, k[i].client, k[i].source, k[i].fn, ih);
        if (rc) return rc;
    }
    return RDNA3_OK;
}

/* ---- processing ------------------------------------------------------------------------- */

static int ih_get_wptr_ring(rdna3_core_t* c, rdna3_ih_ring_t* ih,
                            const ih_ring_regs_t* rr,
                            volatile uint32_t* wptr_cpu, uint32_t ptr_mask,
                            uint32_t* rptr_io, uint32_t* out)
{
    uint32_t wptr = __atomic_load_n(wptr_cpu, __ATOMIC_ACQUIRE);

    if (wptr & WPTR_RB_OVERFLOW) {
        TRY(ih_rd(c, ih, rr->wptr, &wptr));
        if (wptr & WPTR_RB_OVERFLOW) {
            wptr &= ~WPTR_RB_OVERFLOW;
            *rptr_io = (wptr + RDNA3_IH_ENTRY_SIZE) & ptr_mask & ~(RDNA3_IH_ENTRY_SIZE - 1u);
            ih->stats.overflows++;

            uint32_t cntl = 0;
            TRY(ih_rd(c, ih, rr->cntl, &cntl));
            cntl |= CNTL_WPTR_OVERFLOW_CLR;
            TRY(ih_wr(c, ih, rr->cntl, cntl));
            cntl &= ~CNTL_WPTR_OVERFLOW_CLR;
            TRY(ih_wr(c, ih, rr->cntl, cntl));
        }
    }
    *out = wptr & ptr_mask & ~(RDNA3_IH_ENTRY_SIZE - 1u);
    return RDNA3_OK;
}

static void ih_dispatch(rdna3_core_t* c, rdna3_ih_ring_t* ih, const RDNA3IHEntry* e)
{
    uint32_t hit = 0;
    for (uint32_t i = 0; i < ih->nhandlers; i++) {
        const rdna3_ih_handler_t* h = &ih->handlers[i];
        if (h->client != e->client_id) continue;
        if (h->source != RDNA3_IH_SRC_ANY && h->source != e->source_id) continue;
        h->fn(c, h->ctx, e);
        hit++;
    }
    if (!hit) ih->stats.unhandled++;
}

static int ih_process_one(rdna3_core_t* c, rdna3_ih_ring_t* ih,
                          const ih_ring_regs_t* rr,
                          uint8_t* ring_cpu, volatile uint32_t* wptr_cpu,
                          uint32_t ptr_mask, uint32_t* rptr_io,
                          uint32_t doorbell_index, uint32_t* done_io)
{
    uint32_t wptr = 0;
    TRY(ih_get_wptr_ring(c, ih, rr, wptr_cpu, ptr_mask, rptr_io, &wptr));
    for (;;) {
        while (*rptr_io != wptr && *done_io < RDNA3_IH_MAX_BATCH) {
            RDNA3IHEntry e;
            if (rdna3_ih_decode(ring_cpu + *rptr_io, RDNA3_IH_ENTRY_SIZE, &e) == RDNA3_OK)
                ih_dispatch(c, ih, &e);
            *rptr_io = (*rptr_io + RDNA3_IH_ENTRY_SIZE) & ptr_mask;
            (*done_io)++;
        }
        /* Publishing the rptr also re-arms the MSI (RPTR_REARM). */
        TRY(ih_wr(c, ih, rr->rptr, *rptr_io));
        if (doorbell_index) ih_ring_doorbell(c, doorbell_index, *rptr_io);
        if (*done_io >= RDNA3_IH_MAX_BATCH) break;
        TRY(ih_get_wptr_ring(c, ih, rr, wptr_cpu, ptr_mask, rptr_io, &wptr));
        if (wptr == *rptr_io) break;
    }
    return RDNA3_OK;
}

int rdna3_ih_process(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih || !ih->valid || !ih->enabled) return RDNA3_E_INVAL;

    uint32_t done = 0;
    int rc = ih_process_one(c, ih, &k_ring0_regs, ih->ring_cpu, ih->wptr_cpu,
                            ih->ptr_mask, &ih->rptr, ih->doorbell_index, &done);
    if (rc) return rc;

    if (ih->ring1_valid && ih->ring1_enabled && done < RDNA3_IH_MAX_BATCH) {
        rc = ih_process_one(c, ih, &k_ring1_regs, ih->ring1_cpu, ih->ring1_wptr_cpu,
                            ih->ring1_ptr_mask, &ih->ring1_rptr, ih->ring1_doorbell_index, &done);
        if (rc) return rc;
    }

    if (done) {
        ih->stats.batches++;
        ih->stats.entries += done;
        if (done >= RDNA3_IH_STORM_THRESHOLD) ih->stats.storms++;
    }
    return (int)done;
}

