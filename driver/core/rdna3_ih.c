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
    if (cntl == 0xffffffffu) return RDNA3_E_NODEV;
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
    /* Flush posted writes before touching pointers or releasing DMA pages. */
    uint32_t actual = 0;
    TRY(ih_rd(c, ih, rr->cntl, &actual));
    if (actual == 0xffffffffu) return RDNA3_E_NODEV;
    if ((actual ^ cntl) & (CNTL_RB_ENABLE | CNTL_ENABLE_INTR)) return RDNA3_E_IO;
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

static int ih_ring_doorbell(rdna3_core_t* c, uint32_t doorbell_index, uint32_t rptr)
{
    if (!c || !doorbell_index) return RDNA3_E_INVAL;
    /* Write RPTR to BAR2 doorbell slot (byte offset = index*4).
     * MMIO RPTR is always published by the caller as the safe fallback path. */
    uint8_t bar = 0;
    if (rdna3_ring_find_doorbell_bar(c, &bar) != RDNA3_OK) return RDNA3_E_NOENT;
    /* Validate mapping plausibly points at a doorbell BAR. */
    if (c->doorbell_bar == 0xFF || c->doorbell_bar_size == 0) return RDNA3_E_NOENT;
    if (c->doorbell_bar != bar) return RDNA3_E_DATA;
    uint64_t off = (uint64_t)doorbell_index * 4u;
    if (c->doorbell_bar_size && (off + 4u) > c->doorbell_bar_size)
        return RDNA3_E_NOSPC;
    /* RPTR doorbell write (32-bit value). MMIO RPTR register remains the fallback. */
    return rdna3_bar_write64(c, bar, (uint32_t)off, (uint64_t)rptr);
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

static void ih_probe_doorbell(rdna3_core_t* c, rdna3_ih_ring_t* ih);

int rdna3_ih_enable(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih || !ih->valid) return RDNA3_E_INVAL;
    /* IH_CHICKEN is shared. Never switch to bus addressing for a second
     * ring whose GART mapping failed while the first uses GPU addresses. */
    if (ih->ring1_valid && (!ih->ring_gpu != !ih->ring1_gpu)) return RDNA3_E_INVAL;

    ih_probe_doorbell(c, ih);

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
    ih_probe_doorbell(c, ih);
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

static uint32_t ih_fault_status_reg(uint8_t hub, uint32_t* off_out)
{
    if (!off_out) return 0;
    *off_out = (hub == 1) ? MMHUB_VM_L2_PROTECTION_FAULT_STATUS : GC_VM_L2_PROTECTION_FAULT_STATUS;
    return 1;
}

uint32_t rdna3_ih_read_l2_fault_status(rdna3_core_t* c, uint8_t hub)
{
    /* Best-effort: read/clear VM_L2_PROTECTION_FAULT_STATUS for the selected hub.
     * hub 0 = GFXHUB (GC base), hub 1 = MMHUB (MMHUB base). */
    if (!c) return 0;
    const RDNA3IPEntry* ip = NULL;
    uint32_t reg_off = 0;
    if (!ih_fault_status_reg(hub, &reg_off)) return 0;
    if (hub == 0) {
        if (rdna3_ip_find(c, RDNA3_HWID_GC, 0, &ip) != RDNA3_OK || !ip || ip->numBase == 0)
            return 0;
    } else {
        if (rdna3_ip_find(c, RDNA3_HWID_MMHUB, 0, &ip) != RDNA3_OK || !ip || ip->numBase == 0)
            return 0;
    }
    uint32_t off = (ip->base[0] + reg_off) * 4u;
    uint32_t st = 0;
    if (rdna3_reg_read(c, off, &st) != RDNA3_OK) return 0;
    if (st) (void)rdna3_reg_write(c, off, st); /* W1C */
    return st;
}

uint32_t rdna3_ih_read_clear_both_fault_status(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    /* Read/clear MMHUB and GFXHUB fault status. Either may latch independently. */
    uint32_t gfx = rdna3_ih_read_l2_fault_status(c, 0);
    uint32_t mm  = rdna3_ih_read_l2_fault_status(c, 1);
    if (ih) {
        if (gfx) ih->stats.last_gfxhub_fault_status = gfx;
        if (mm)  ih->stats.last_mmhub_fault_status  = mm;
    }
    return (gfx ? 1u : 0u) | (mm ? 2u : 0u);
}

static uint64_t ih_fault_addr(const RDNA3IHEntry* e)
{
    if (!e) return 0;
    return ((uint64_t)e->context[0] << 12) | (((uint64_t)e->context[1] & 0xFu) << 44);
}

static int ih_retry_cam_match(const rdna3_ih_retry_cam_t* cam,
                              uint8_t hub, uint16_t pasid, uint8_t vmid,
                              uint8_t node_id, uint64_t addr)
{
    if (!cam || !cam->valid) return 0;
    return cam->hub == hub && cam->pasid == pasid && cam->vmid == vmid &&
           cam->node_id == node_id && cam->addr == addr;
}

static uint32_t ih_retry_cam_index_from_newest(const rdna3_ih_ring_t* ih, uint32_t newest_index,
                                               int* ok_out)
{
    if (ok_out) *ok_out = 0;
    if (!ih) return 0;
    uint32_t seen = 0;
    for (uint32_t i = 0; i < RDNA3_IH_RETRY_CAM_MAX; i++) {
        uint32_t idx = (ih->retry_cam_head + RDNA3_IH_RETRY_CAM_MAX - 1u - i) % RDNA3_IH_RETRY_CAM_MAX;
        const rdna3_ih_retry_cam_t* e = &ih->retry_cam[idx];
        if (!e->valid) continue;
        if (seen == newest_index) {
            if (ok_out) *ok_out = 1;
            return idx;
        }
        seen++;
    }
    return 0;
}

static void ih_retry_cam_push(rdna3_ih_ring_t* ih, const rdna3_ih_retry_cam_t* cam)
{
    if (!ih || !cam) return;
    rdna3_ih_retry_cam_t* slot = &ih->retry_cam[ih->retry_cam_head % RDNA3_IH_RETRY_CAM_MAX];
    *slot = *cam;
    slot->valid = 1;
    ih->retry_cam_head = (ih->retry_cam_head + 1u) % RDNA3_IH_RETRY_CAM_MAX;
}

uint32_t rdna3_ih_retry_cam_pending(const rdna3_ih_ring_t* ih)
{
    if (!ih) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < RDNA3_IH_RETRY_CAM_MAX; i++) {
        const rdna3_ih_retry_cam_t* e = &ih->retry_cam[i];
        if (e->valid && !e->replayed) n++;
    }
    return n;
}

uint32_t rdna3_ih_retry_cam_snapshot(const rdna3_ih_ring_t* ih,
                                     rdna3_ih_retry_cam_t* out, uint32_t max_out)
{
    if (!ih || !out || !max_out) return 0;
    uint32_t copied = 0;
    /* Walk from newest to oldest. */
    for (uint32_t i = 0; i < RDNA3_IH_RETRY_CAM_MAX && copied < max_out; i++) {
        uint32_t idx = (ih->retry_cam_head + RDNA3_IH_RETRY_CAM_MAX - 1u - i) % RDNA3_IH_RETRY_CAM_MAX;
        const rdna3_ih_retry_cam_t* e = &ih->retry_cam[idx];
        if (!e->valid) continue;
        out[copied++] = *e;
    }
    return copied;
}

uint32_t rdna3_ih_retry_cam_replay_one(rdna3_ih_ring_t* ih, uint32_t newest_index)
{
    if (!ih) return 0;
    int ok = 0;
    uint32_t idx = ih_retry_cam_index_from_newest(ih, newest_index, &ok);
    if (!ok) return 0;
    rdna3_ih_retry_cam_t* e = &ih->retry_cam[idx];
    if (!e->valid || e->replayed) return 0;
    e->replayed = 1;
    ih->stats.retry_cam_serviced++;
    ih->stats.retry_cam_pending = rdna3_ih_retry_cam_pending(ih);
    return 1;
}

uint32_t rdna3_ih_retry_cam_replay_all(rdna3_ih_ring_t* ih)
{
    if (!ih) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < RDNA3_IH_RETRY_CAM_MAX; i++) {
        rdna3_ih_retry_cam_t* e = &ih->retry_cam[i];
        if (e->valid && !e->replayed) {
            /* Software replay bookkeeping: the mapping must have been serviced by the
             * VM/fault handler before calling this. We mark the CAM entry replayed. */
            e->replayed = 1;
            n++;
        }
    }
    if (n) {
        ih->stats.retry_cam_serviced += n;
        ih->stats.retry_cam_pending = rdna3_ih_retry_cam_pending(ih);
    }
    return n;
}

uint32_t rdna3_ih_retry_cam_clear_one(rdna3_ih_ring_t* ih, uint32_t newest_index)
{
    if (!ih) return 0;
    int ok = 0;
    uint32_t idx = ih_retry_cam_index_from_newest(ih, newest_index, &ok);
    if (!ok) return 0;
    rdna3_ih_retry_cam_t* e = &ih->retry_cam[idx];
    if (!e->valid) return 0;
    memset(e, 0, sizeof(*e));
    ih->stats.retry_cam_pending = rdna3_ih_retry_cam_pending(ih);
    return 1;
}

void rdna3_ih_retry_cam_clear_all(rdna3_ih_ring_t* ih)
{
    if (!ih) return;
    memset(ih->retry_cam, 0, sizeof(ih->retry_cam));
    ih->retry_cam_head = 0;
    ih->stats.retry_cam_pending = 0;
}

void rdna3_ih_ack_retry_fault(rdna3_core_t* c, rdna3_ih_ring_t* ih, const RDNA3IHEntry* e)
{
    /* Retry CAM ack / replay bookkeeping.
     *
     * Hardware model (RDNA3/gfx11 MMHUB/GFXHUB): retry page faults are delivered on ring1.
     * The hub latches fault information and expects software to service the mapping and then
     * clear/replay the fault so translation can be retried. The exact CAM index registers are
     * ASIC-specific; we implement a safe software path that:
     *  - snapshots and W1C-clears VM_L2_PROTECTION_FAULT_STATUS for the reporting hub
     *  - also reads/clears the peer hub (MMHUB/GFXHUB both covered)
     *  - records the fault in a software CAM ring (addr/vmid/pasid/client/node/timestamp)
     *    as valid+acked, deduped to protect against repeated processing
     *  - leaves replay to an explicit replay call after mapping/service is complete
     *
     * If a future HW-validated CAM register map is available, this function is the single
     * place to add CAM-index read + per-entry replay programming. */
    if (!c || !e) return;
    uint8_t hub = (e->client_id == RDNA3_IH_CLIENT_VMC) ? 1u : 0u;
    uint32_t st = rdna3_ih_read_l2_fault_status(c, hub);
    /* Also clear/read the peer hub so MMHUB/GFXHUB status is not left latched. */
    uint32_t peer = rdna3_ih_read_l2_fault_status(c, hub ? 0u : 1u);
    if (ih) {
        if (hub == 0) {
            if (st) ih->stats.last_gfxhub_fault_status = st;
            if (peer) ih->stats.last_mmhub_fault_status = peer;
        } else {
            if (st) ih->stats.last_mmhub_fault_status = st;
            if (peer) ih->stats.last_gfxhub_fault_status = peer;
        }

        const uint64_t addr = ih_fault_addr(e);
        /* Dedupe: repeated delivery of the same pending fault must not create duplicate CAM work. */
        for (uint32_t i = 0; i < RDNA3_IH_RETRY_CAM_MAX; i++) {
            rdna3_ih_retry_cam_t* ex = &ih->retry_cam[i];
            if (ih_retry_cam_match(ex, hub, e->pasid, e->vmid, e->node_id, addr) && !ex->replayed) {
                ex->acked = 1;
                if (st) ex->status = st;
                ex->timestamp = e->timestamp;
                for (uint32_t k = 0; k < 4; k++) ex->context[k] = e->context[k];
                ih->stats.retry_cam_pending = rdna3_ih_retry_cam_pending(ih);
                return;
            }
        }

        rdna3_ih_retry_cam_t cam;
        memset(&cam, 0, sizeof(cam));
        cam.valid = 1;
        cam.acked = 1;
        cam.replayed = 0;
        cam.hub = hub;
        cam.vmid = e->vmid;
        cam.pasid = e->pasid;
        cam.client_id = e->client_id;
        cam.source_id = e->source_id;
        cam.node_id = e->node_id;
        cam.addr = addr;
        cam.status = st;
        for (uint32_t i = 0; i < 4; i++) cam.context[i] = e->context[i];
        cam.timestamp = e->timestamp;
        ih_retry_cam_push(ih, &cam);
        ih->stats.retry_cam_pending = rdna3_ih_retry_cam_pending(ih);
    }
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
    const int retry = (e->ring_id == 1 || e->vmid_type == 1);
    if (retry) {
        /* Retry faults: ack() snapshots/clears both hub statuses and records CAM (deduped). */
        ih->stats.vm_fault_retries++;
        rdna3_ih_ack_retry_fault(c, ih, e);
    } else {
        /* Non-retry: read/clear both GFXHUB and MMHUB fault status to avoid leaving
         * either hub latched; record reporting hub status as last fault status. */
        uint32_t gfx = rdna3_ih_read_l2_fault_status(c, 0);
        uint32_t mm  = rdna3_ih_read_l2_fault_status(c, 1);
        if (gfx) ih->stats.last_gfxhub_fault_status = gfx;
        if (mm)  ih->stats.last_mmhub_fault_status  = mm;
        if (ih->stats.last_vm_fault_hub == 0) {
            if (gfx) ih->stats.last_vm_fault_status = gfx;
        } else {
            if (mm) ih->stats.last_vm_fault_status = mm;
        }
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
    rdna3_ih_ring_t* ih = (rdna3_ih_ring_t*)ctx;
    if (!ih) return;
    ih->stats.mes_irqs++;
    if (e) ih->stats.last_mes_source = e->source_id;
    /* Non-blocking log drain; does not call back into IH. */
    if (ih->mes && ih->mes_drain)
        ih->mes_drain(c, ih->mes);
}

void rdna3_ih_set_mes(rdna3_ih_ring_t* ih, void* mes,
                     void (*drain)(rdna3_core_t* c, void* mes))
{
    if (!ih) return;
    ih->mes = mes;
    ih->mes_drain = drain;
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
                          uint32_t doorbell_index, uint8_t* doorbell_use_mmio,
                          uint32_t* done_io)
{
    uint32_t wptr = 0;
    TRY(ih_get_wptr_ring(c, ih, rr, wptr_cpu, ptr_mask, rptr_io, &wptr));
    for (;;) {
        while (*rptr_io != wptr && *done_io < RDNA3_IH_MAX_BATCH) {
            RDNA3IHEntry e;
            if (rdna3_ih_decode(ring_cpu + *rptr_io, RDNA3_IH_ENTRY_SIZE, &e) == RDNA3_OK) {
                if (e.timestamp > ih->stats.last_timestamp)
                    ih->stats.last_timestamp = e.timestamp;
                ih_dispatch(c, ih, &e);
            }
            *rptr_io = (*rptr_io + RDNA3_IH_ENTRY_SIZE) & ptr_mask;
            (*done_io)++;
        }
        /* Publishing the rptr also re-arms the MSI (RPTR_REARM). */
        TRY(ih_wr(c, ih, rr->rptr, *rptr_io));
        if (doorbell_index) {
            int drc = ih_ring_doorbell(c, doorbell_index, *rptr_io);
            if (drc != RDNA3_OK && doorbell_use_mmio)
                *doorbell_use_mmio = 1;
        }
        if (*done_io >= RDNA3_IH_MAX_BATCH) break;
        TRY(ih_get_wptr_ring(c, ih, rr, wptr_cpu, ptr_mask, rptr_io, &wptr));
        if (wptr == *rptr_io) break;
    }
    return RDNA3_OK;
}

static void ih_probe_doorbell(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih) return;
    if (ih->doorbell_index) {
        uint8_t bar = 0;
        if (rdna3_ring_find_doorbell_bar(c, &bar) != RDNA3_OK || c->doorbell_bar == 0xFF || c->doorbell_bar_size == 0)
            ih->doorbell_use_mmio = 1;
        else if (c->doorbell_bar_size && (uint64_t)(ih->doorbell_index * 4u + 8u) > c->doorbell_bar_size)
            ih->doorbell_use_mmio = 1;
    }
    if (ih->ring1_doorbell_index) {
        uint8_t bar = 0;
        if (rdna3_ring_find_doorbell_bar(c, &bar) != RDNA3_OK || c->doorbell_bar == 0xFF || c->doorbell_bar_size == 0)
            ih->ring1_doorbell_use_mmio = 1;
        else if (c->doorbell_bar_size && (uint64_t)(ih->ring1_doorbell_index * 4u + 8u) > c->doorbell_bar_size)
            ih->ring1_doorbell_use_mmio = 1;
    }
    ih->stats.doorbell_mode = ih->doorbell_index ? 1u : 0u;
    ih->stats.doorbell_fallback = ih->doorbell_use_mmio ? 1u : 0u;
    ih->stats.ring1_doorbell_mode = ih->ring1_doorbell_index ? 1u : 0u;
    ih->stats.ring1_doorbell_fallback = ih->ring1_doorbell_use_mmio ? 1u : 0u;
}

int rdna3_ih_selftest(rdna3_core_t* c, rdna3_ih_ring_t* ih,
                      uint32_t* ring0_cntl, uint32_t* ring1_cntl,
                      uint32_t* ring0_status, uint32_t* ring1_status)
{
    if (ring0_cntl) *ring0_cntl = 0;
    if (ring1_cntl) *ring1_cntl = 0;
    if (ring0_status) *ring0_status = 0;
    if (ring1_status) *ring1_status = 0;
    if (!c || !ih || !ih->valid) return RDNA3_E_INVAL;

    uint32_t cntl0 = 0, cntl1 = 0;
    int rc = ih_rd(c, ih, IH_RB_CNTL, &cntl0);
    if (rc) return rc;
    if (ring0_cntl) *ring0_cntl = cntl0;
    if (ring0_status) {
        uint32_t rptr = 0, wptr = 0;
        (void)ih_rd(c, ih, IH_RB_RPTR, &rptr);
        (void)ih_rd(c, ih, IH_RB_WPTR, &wptr);
        /* status: bit0 enabled, bit1 wptr_overflow bit seen in WB, bit2 doorbell mode, bit3 fallback */
        uint32_t st = 0;
        if (ih->enabled) st |= 1u << 0;
        if (ih->wptr_cpu && (__atomic_load_n(ih->wptr_cpu, __ATOMIC_ACQUIRE) & WPTR_RB_OVERFLOW)) st |= 1u << 1;
        if (ih->doorbell_index) st |= 1u << 2;
        if (ih->doorbell_use_mmio) st |= 1u << 3;
        (void)rptr; (void)wptr;
        *ring0_status = st;
    }

    if (ih->ring1_valid) {
        rc = ih_rd(c, ih, IH_RB_CNTL_RING1, &cntl1);
        if (rc == RDNA3_OK && ring1_cntl) *ring1_cntl = cntl1;
        if (ring1_status) {
            uint32_t st = 0;
            if (ih->ring1_enabled) st |= 1u << 0;
            if (ih->ring1_wptr_cpu && (__atomic_load_n(ih->ring1_wptr_cpu, __ATOMIC_ACQUIRE) & WPTR_RB_OVERFLOW)) st |= 1u << 1;
            if (ih->ring1_doorbell_index) st |= 1u << 2;
            if (ih->ring1_doorbell_use_mmio) st |= 1u << 3;
            *ring1_status = st;
        }
    }
    return RDNA3_OK;
}

int rdna3_ih_process(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih || !ih->valid || !ih->enabled) return RDNA3_E_INVAL;

    uint32_t done = 0;
    const uint64_t ovf_before = ih->stats.overflows;
    int rc = ih_process_one(c, ih, &k_ring0_regs, ih->ring_cpu, ih->wptr_cpu,
                            ih->ptr_mask, &ih->rptr, ih->doorbell_index,
                            &ih->doorbell_use_mmio, &done);
    if (rc) return rc;

    const uint32_t ring0_done = done;
    const uint64_t ovf_after_ring0 = ih->stats.overflows;

    if (ih->ring1_valid && ih->ring1_enabled && done < RDNA3_IH_MAX_BATCH) {
        rc = ih_process_one(c, ih, &k_ring1_regs, ih->ring1_cpu, ih->ring1_wptr_cpu,
                            ih->ring1_ptr_mask, &ih->ring1_rptr, ih->ring1_doorbell_index,
                            &ih->ring1_doorbell_use_mmio, &done);
        if (rc) return rc;
    }

    const uint32_t ring1_done = done - ring0_done;
    const uint64_t ovf_after = ih->stats.overflows;
    if (ring1_done) {
        ih->stats.ring1_entries += ring1_done;
        /* Attribute overflow delta that happened during ring1 drain to ring1. */
        uint64_t ring0_ovf = ovf_after_ring0 - ovf_before;
        uint64_t total_ovf = ovf_after - ovf_before;
        if (total_ovf > ring0_ovf)
            ih->stats.ring1_overflows += (total_ovf - ring0_ovf);
    } else {
        (void)ovf_after_ring0;
    }

    /* Doorbell diagnostics snapshot. */
    ih->stats.doorbell_mode = ih->doorbell_index ? 1u : 0u;
    ih->stats.doorbell_fallback = ih->doorbell_use_mmio ? 1u : 0u;
    ih->stats.ring1_doorbell_mode = ih->ring1_doorbell_index ? 1u : 0u;
    ih->stats.ring1_doorbell_fallback = ih->ring1_doorbell_use_mmio ? 1u : 0u;
    ih->stats.retry_cam_pending = rdna3_ih_retry_cam_pending(ih);

    if (done) {
        ih->stats.batches++;
        ih->stats.entries += done;
        if (done >= RDNA3_IH_STORM_THRESHOLD) ih->stats.storms++;
    }
    return (int)done;
}

/* ============================================================================
 * Hardware Retry CAM Implementation (RDNA3 / GFX11)
 * ============================================================================ */

/* Get hub register base address from IP discovery */
static uint32_t ih_get_hub_base(rdna3_core_t* c, uint8_t hub)
{
    const RDNA3IPEntry* ip = NULL;
    uint16_t hw_id = hub ? RDNA3_HWID_MMHUB : RDNA3_HWID_GC;
    if (rdna3_ip_find(c, hw_id, 0, &ip) != RDNA3_OK || !ip->numBase)
        return 0;
    return ip->base[0];
}

/* Read hub register */
static int ih_hub_reg_read(rdna3_core_t* c, uint8_t hub, uint32_t reg_off, uint32_t* value)
{
    uint32_t base = ih_get_hub_base(c, hub);
    if (!base) return RDNA3_E_NOENT;
    uint32_t byte_off = (base + reg_off) * 4u;
    return rdna3_reg_read(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

/* Write hub register */
static int ih_hub_reg_write(rdna3_core_t* c, uint8_t hub, uint32_t reg_off, uint32_t value)
{
    uint32_t base = ih_get_hub_base(c, hub);
    if (!base) return RDNA3_E_NOENT;
    uint32_t byte_off = (base + reg_off) * 4u;
    return rdna3_reg_write(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

/* Initialize hardware retry CAM for a hub */
int rdna3_ih_hw_cam_init(rdna3_core_t* c, uint8_t hub)
{
    if (!c || hub > 1) return RDNA3_E_INVAL;
    
    int rc = RDNA3_OK;
    
    /* Disable CAM first */
    rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_CNTL, 0);
    if (rc) return rc;
    
    /* Flush CAM */
    rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_CNTL, RDNA3_IH_HW_CAM_CNTL_FLUSH);
    if (rc) return rc;
    
    /* Wait for flush to complete */
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    
    /* Enable CAM with auto-replay disabled (software controls replay) */
    rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_CNTL, RDNA3_IH_HW_CAM_CNTL_EN);
    if (rc) return rc;
    
    return RDNA3_OK;
}

/* Add or update a hardware CAM entry */
int rdna3_ih_hw_cam_add(rdna3_core_t* c, uint8_t hub,
                        const rdna3_ih_hw_cam_entry_t* entry,
                        uint32_t* out_index)
{
    if (!c || !entry || hub > 1) return RDNA3_E_INVAL;
    
    int rc = RDNA3_OK;
    uint32_t cam_index = 0xFFFFFFFF;
    
    /* Find free CAM slot */
    for (uint32_t i = 0; i < RDNA3_IH_HW_CAM_MAX_ENTRIES; i++) {
        int rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_INDEX, &cam_index);
        if (rc) return rc;
        
        /* Write index to read entry */
        rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_INDEX, i);
        if (rc) return rc;
        
        uint32_t cntl = 0;
        rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_CNTL, &cntl);
        if (rc) return rc;
        
        if (!(cntl & (1u << 31))) {  /* valid bit at bit 31 */
            cam_index = i;
            break;
        }
    }
    
    if (cam_index == 0xFFFFFFFF) return RDNA3_E_NOSPC;
    
    /* Write CAM entry */
    rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_INDEX, cam_index);
    if (rc) return rc;
    
    rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_ADDR_LO, (uint32_t)entry->addr);
    if (rc) return rc;
    rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_ADDR_HI, (uint32_t)(entry->addr >> 32));
    if (rc) return rc;
    rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_VMID_PASID,
                           (entry->vmid & 0x3F) | ((entry->pasid & 0xFFFFF) << 6));
    if (rc) return rc;
    rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_NODE_CLIENT,
                           (entry->node_id & 0xFFFF) | ((entry->client_id & 0xFF) << 16) |
                           ((entry->source_id & 0xFF) << 24));
    if (rc) return rc;
    rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_STATUS, entry->status);
    if (rc) return rc;
    
    /* Mark as valid */
    uint32_t cntl = 0;
    rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_CNTL, &cntl);
    if (rc) return rc;
    cntl |= (1u << 31);  /* valid bit */
    rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_CNTL, cntl);
    if (rc) return rc;
    
    if (out_index) *out_index = cam_index;
    return RDNA3_OK;
}

/* Replay a specific hardware CAM entry */
int rdna3_ih_hw_cam_replay(rdna3_core_t* c, uint8_t hub, uint32_t cam_index)
{
    if (!c || hub > 1 || cam_index >= RDNA3_IH_HW_CAM_MAX_ENTRIES)
        return RDNA3_E_INVAL;
    
    int rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_REPLAY,
                              RDNA3_IH_HW_CAM_REPLAY_VALID | (cam_index & RDNA3_IH_HW_CAM_REPLAY_INDEX_MASK));
    if (rc) return rc;
    
    /* Wait for replay to complete */
    for (uint32_t i = 0; i < 1000; i++) {
        uint32_t replay = 0;
        int rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_REPLAY, &replay);
        if (rc) return rc;
        if ((replay & RDNA3_IH_HW_CAM_REPLAY_VALID) == 0) break;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    
    return RDNA3_OK;
}

/* Clear a specific hardware CAM entry */
int rdna3_ih_hw_cam_clear(rdna3_core_t* c, uint8_t hub, uint32_t cam_index)
{
    if (!c || hub > 1 || cam_index >= RDNA3_IH_HW_CAM_MAX_ENTRIES)
        return RDNA3_E_INVAL;
    
    int rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_INDEX, cam_index);
    if (rc) return rc;
    
    /* Clear valid bit */
    uint32_t cntl = 0;
    rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_CNTL, &cntl);
    if (rc) return rc;
    cntl &= ~(1u << 31);
    rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_CNTL, cntl);
    if (rc) return rc;
    
    return RDNA3_OK;
}

/* Clear all hardware CAM entries for a hub */
uint32_t rdna3_ih_hw_cam_clear_all(rdna3_core_t* c, uint8_t hub)
{
    if (!c || hub > 1) return 0;
    
    uint32_t cleared = 0;
    for (uint32_t i = 0; i < RDNA3_IH_HW_CAM_MAX_ENTRIES; i++) {
        int rc = rdna3_ih_hw_cam_clear(c, hub, i);
        if (rc == RDNA3_OK) cleared++;
    }
    return cleared;
}

/* Get hardware CAM status */
int rdna3_ih_hw_cam_get_status(rdna3_core_t* c, uint8_t hub,
                               uint32_t* pending, uint32_t* valid)
{
    if (!c || hub > 1) return RDNA3_E_INVAL;
    
    uint32_t v = 0, p = 0;
    
    for (uint32_t i = 0; i < RDNA3_IH_HW_CAM_MAX_ENTRIES; i++) {
        uint32_t cntl = 0;
        int rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_INDEX, i);
        if (rc) continue;
        rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_CNTL, &cntl);
        if (rc) continue;
        
        if (cntl & (1u << 31)) v++;
        if ((cntl & (1u << 30)) && !(cntl & (1u << 29))) p++;  /* acked && !replayed */
    }
    
    if (pending) *pending = p;
    if (valid) *valid = v;
    return RDNA3_OK;
}

/* Read a specific hardware CAM entry */
int rdna3_ih_hw_cam_read_entry(rdna3_core_t* c, uint8_t hub,
                               uint32_t index, rdna3_ih_hw_cam_entry_t* out)
{
    if (!c || !out || hub > 1 || index >= RDNA3_IH_HW_CAM_MAX_ENTRIES)
        return RDNA3_E_INVAL;
    
    int rc = ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_INDEX, index);
    if (rc) return rc;
    
    uint32_t cntl = 0;
    rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_CNTL, &cntl);
    if (rc) return rc;
    if (!(cntl & (1u << 31))) return RDNA3_E_NOENT;
    
    rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_ADDR_LO, (uint32_t*)&out->addr);
    if (rc) return rc;
    uint32_t hi = 0;
    rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_ADDR_HI, &hi);
    if (rc) return rc;
    out->addr |= ((uint64_t)hi << 32);
    
    uint32_t vmid_pasid = 0;
    rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_VMID_PASID, &vmid_pasid);
    if (rc) return rc;
    out->vmid = vmid_pasid & 0x3F;
    out->pasid = (vmid_pasid >> 6) & 0xFFFFF;
    
    uint32_t node_client = 0;
    rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_NODE_CLIENT, &node_client);
    if (rc) return rc;
    out->node_id = node_client & 0xFFFF;
    out->client_id = (node_client >> 16) & 0xFF;
    out->source_id = (node_client >> 24) & 0xFF;
    
    rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_STATUS, &out->status);
    if (rc) return rc;
    
    uint32_t cntl2 = 0;
    rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_CNTL, &cntl2);
    if (rc) return rc;
    out->valid = (cntl2 >> 31) & 1;
    out->acked = (cntl2 >> 30) & 1;
    out->replayed = (cntl2 >> 29) & 1;
    out->hub = 0;  /* would need separate tracking */
    
    return RDNA3_OK;
}

/* Migrate software CAM entries to hardware CAM */
uint32_t rdna3_ih_migrate_sw_to_hw_cam(rdna3_core_t* c, rdna3_ih_ring_t* ih, uint8_t hub)
{
    if (!c || !ih || hub > 1) return 0;
    
    uint32_t migrated = 0;
    
    for (uint32_t i = 0; i < RDNA3_IH_RETRY_CAM_MAX; i++) {
        const rdna3_ih_retry_cam_t* sw = &ih->retry_cam[i];
        if (!sw->valid || sw->replayed) continue;
        
        rdna3_ih_hw_cam_entry_t hw = {0};
        hw.addr = sw->addr;
        hw.vmid = sw->vmid;
        hw.pasid = sw->pasid;
        hw.node_id = sw->node_id;
        hw.client_id = sw->client_id;
        hw.source_id = sw->source_id;
        hw.status = sw->status;
        hw.valid = sw->valid;
        hw.acked = sw->acked;
        hw.replayed = sw->replayed;
        hw.hub = sw->hub;
        
        uint32_t hw_index = 0;
        int rc = rdna3_ih_hw_cam_add(c, hub, &hw, &hw_index);
        if (rc == RDNA3_OK) {
            migrated++;
        }
    }
    
    return migrated;
}

/* Enable/disable hardware CAM */
int rdna3_ih_hw_cam_enable(rdna3_core_t* c, uint8_t hub, uint8_t enable)
{
    if (!c || hub > 1) return RDNA3_E_INVAL;
    
    uint32_t cntl = 0;
    int rc = ih_hub_reg_read(c, hub, RDNA3_IH_HW_CAM_CNTL, &cntl);
    if (rc) return rc;
    
    if (enable) cntl |= RDNA3_IH_HW_CAM_CNTL_EN;
    else cntl &= ~RDNA3_IH_HW_CAM_CNTL_EN;
    
    return ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_CNTL, cntl);
}

/* Flush hardware CAM (wait for pending replays) */
int rdna3_ih_hw_cam_flush(rdna3_core_t* c, uint8_t hub)
{
    if (!c || hub > 1) return RDNA3_E_INVAL;
    
    return ih_hub_reg_write(c, hub, RDNA3_IH_HW_CAM_CNTL, RDNA3_IH_HW_CAM_CNTL_FLUSH);
}

