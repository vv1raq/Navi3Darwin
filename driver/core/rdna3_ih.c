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
#define IH_CHICKEN             0x018du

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

int rdna3_ih_init(rdna3_core_t* c, rdna3_ih_ring_t* ih,
                  uint32_t ring_size, uint32_t doorbell_index)
{
    const RDNA3IPEntry* oss = NULL;
    const RDNA3IPEntry* nbif = NULL;
    if (!c || !ih) return RDNA3_E_INVAL;
    memset(ih, 0, sizeof(*ih));
    ih->ring_slot = 0xFFFFFFFFu;
    ih->dummy_slot = 0xFFFFFFFFu;

    /* The doorbell path needs the NBIF doorbell range programmed, which is not done. */
    if (doorbell_index) return RDNA3_E_INVAL;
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
    rc = rdna3_dma_alloc(c, RDNA3_IH_TOTAL_SIZE(ring_size), &ring_slot, &ring_iova);
    if (rc) return rc;
    rc = rdna3_dma_alloc(c, 4096, &dummy_slot, &dummy_iova);
    if (rc) { rdna3_dma_free(c, ring_slot); return rc; }

    void* op = NULL;
    void* dop = NULL;
    uint8_t* cpu = NULL;
    uint8_t* dcpu = NULL;
    if (rdna3_dma_get(c, ring_slot, &op) == RDNA3_OK)
        cpu = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, op);
    if (rdna3_dma_get(c, dummy_slot, &dop) == RDNA3_OK)
        dcpu = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, dop);
    if (!cpu || !dcpu) {
        rdna3_dma_free(c, dummy_slot);
        rdna3_dma_free(c, ring_slot);
        return RDNA3_E_UNSUPP;
    }
    /* Never let the IH (or us) see stale data. */
    memset(cpu, 0, (size_t)RDNA3_IH_TOTAL_SIZE(ring_size));
    memset(dcpu, 0, 4096);

    ih->osssys_base = oss->base[0];
    ih->nbif_base = nbif->base[NBIF_BASE_IDX];
    if (rdna3_dma_pin(c, ring_slot) || rdna3_dma_pin(c, dummy_slot)) {
        if (c->dma[ring_slot].pins) (void)rdna3_dma_unpin(c, ring_slot);
        rdna3_dma_free(c, dummy_slot); rdna3_dma_free(c, ring_slot); return RDNA3_E_NOSPC;
    }
    ih->ring_slot = ring_slot;
    ih->ring_size = ring_size;
    ih->ring_iova = ring_iova;
    ih->wptr_iova = ring_iova + ring_size + RDNA3_IH_WB_WPTR_OFF;
    ih->dummy_slot = dummy_slot;
    ih->dummy_iova = dummy_iova;
    ih->ptr_mask = ring_size - 1u;
    ih->ring_cpu = cpu;
    ih->wptr_cpu = (volatile uint32_t*)(void*)(cpu + ring_size + RDNA3_IH_WB_WPTR_OFF);
    ih->valid = 1;
    return RDNA3_OK;
}

uint64_t rdna3_ih_ring_addr(const rdna3_ih_ring_t* ih)
{
    if (!ih) return 0;
    return ih->ring_gpu ? ih->ring_gpu : ih->ring_iova;
}

/* RB_SIZE is log2 of the ring size in dwords (order_base_2(ring_size / 4) in amdgpu). */
static uint32_t rb_bufsz(uint32_t ring_size)
{
    uint32_t n = 0;
    for (uint32_t v = ring_size / 4u; v > 1u; v >>= 1) n++;
    return n;
}

/* ih_v6_0_toggle_ring_interrupts() for ring 0. */
static int ih_toggle(rdna3_core_t* c, rdna3_ih_ring_t* ih, int enable)
{
    uint32_t cntl = 0;
    TRY(ih_rd(c, ih, IH_RB_CNTL, &cntl));
    cntl = enable ? (cntl | CNTL_RB_ENABLE) : (cntl & ~CNTL_RB_ENABLE);
    if (enable) {
        /* Pulse WPTR_OVERFLOW_CLEAR 0 -> 1 -> 0 so a stale overflow flag is dropped and new
         * overflows are detected again. */
        cntl &= ~CNTL_WPTR_OVERFLOW_CLR;
        TRY(ih_wr(c, ih, IH_RB_CNTL, cntl));
        cntl |= CNTL_WPTR_OVERFLOW_CLR;
        TRY(ih_wr(c, ih, IH_RB_CNTL, cntl));
        cntl &= ~CNTL_WPTR_OVERFLOW_CLR;
    }
    cntl = enable ? (cntl | CNTL_ENABLE_INTR) : (cntl & ~CNTL_ENABLE_INTR);
    TRY(ih_wr(c, ih, IH_RB_CNTL, cntl));
    if (!enable) {
        TRY(ih_wr(c, ih, IH_RB_RPTR, 0));
        TRY(ih_wr(c, ih, IH_RB_WPTR, 0));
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

int rdna3_ih_disable(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih || !ih->valid) return RDNA3_E_INVAL;
    int rc = ih_toggle(c, ih, 0);
    if (rc) return rc;
    ih->enabled = 0;
    ih->rptr = 0;
    return RDNA3_OK;
}

int rdna3_ih_enable(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih || !ih->valid) return RDNA3_E_INVAL;

    uint64_t addr = rdna3_ih_ring_addr(ih);
    uint64_t wptr_addr = addr + ih->ring_size + RDNA3_IH_WB_WPTR_OFF;
    int gpu_va = ih->ring_gpu != 0;
    if ((addr & 0xFFu) || (addr >> 48) || (wptr_addr >> 48)) return RDNA3_E_INVAL;

    /* Start from a known state: interrupts off, pointers zero, ring memory clean. */
    ih->programmed = 1;             /* from the first register write on, stop() must disable */
    TRY(ih_toggle(c, ih, 0));
    ih->enabled = 0;
    ih->rptr = 0;
    memset(ih->ring_cpu, 0, ih->ring_size);
    *ih->wptr_cpu = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);

    TRY(nbif_ih_control(c, ih));

    if (!gpu_va) {
        uint32_t chicken = 0;
        TRY(ih_rd(c, ih, IH_CHICKEN, &chicken));
        TRY(ih_wr(c, ih, IH_CHICKEN, chicken | CHICKEN_MC_SPACE_GPA));
    }

    /* ih_v6_0_enable_ring(): [39:8] and [47:40] of the ring address. */
    TRY(ih_wr(c, ih, IH_RB_BASE, (uint32_t)(addr >> 8)));
    TRY(ih_wr(c, ih, IH_RB_BASE_HI, (uint32_t)(addr >> 40) & 0xFFu));

    uint32_t cntl = 0;
    TRY(ih_rd(c, ih, IH_RB_CNTL, &cntl));
    cntl &= ~(CNTL_MC_SPACE_MASK | CNTL_RB_SIZE_MASK | CNTL_MC_VMID_MASK | CNTL_MC_RO);
    cntl |= (gpu_va ? MC_SPACE_GPU : MC_SPACE_BUS) << CNTL_MC_SPACE_SHIFT;
    cntl |= CNTL_WPTR_OVERFLOW_CLR | CNTL_WPTR_OVERFLOW_ENA;
    cntl |= (rb_bufsz(ih->ring_size) << CNTL_RB_SIZE_SHIFT) & CNTL_RB_SIZE_MASK;
    cntl |= CNTL_WPTR_WRITEBACK | CNTL_MC_SNOOP;
    cntl |= CNTL_RPTR_REARM;            /* MSI: a new message only after the rptr was written */
    TRY(ih_wr(c, ih, IH_RB_CNTL, cntl));

    TRY(ih_wr(c, ih, IH_RB_WPTR_ADDR_LO, (uint32_t)wptr_addr));
    TRY(ih_wr(c, ih, IH_RB_WPTR_ADDR_HI, (uint32_t)(wptr_addr >> 32) & 0xFFFFu));
    TRY(ih_wr(c, ih, IH_RB_WPTR, 0));
    TRY(ih_wr(c, ih, IH_RB_RPTR, 0));
    TRY(ih_wr(c, ih, IH_DOORBELL_RPTR, 0));        /* doorbell disabled */

    /* A failure from here on leaves a half-programmed ring: make sure it stays off. */
    int rc = ih_toggle(c, ih, 1);
    if (rc) { (void)ih_toggle(c, ih, 0); return rc; }
    ih->enabled = 1;
    return RDNA3_OK;
}

int rdna3_ih_stop(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih) return RDNA3_E_INVAL;
    if (!ih->valid) return RDNA3_OK;

    /* Disable the hardware first. If that fails the IH may still write to the ring, so the
     * memory is kept and the caller can try again (same policy as rdna3_gmc_fini). */
    if (ih->programmed) {
        int rc = rdna3_ih_disable(c, ih);
        if (rc) return RDNA3_E_IO;
        ih->programmed = 0;
    }
    if (ih->ring_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, ih->ring_slot); rdna3_dma_free(c, ih->ring_slot); }
    if (ih->dummy_slot < RDNA3_MAX_DMA) { (void)rdna3_dma_unpin(c, ih->dummy_slot); rdna3_dma_free(c, ih->dummy_slot); }
    memset(ih, 0, sizeof(*ih));
    ih->ring_slot = 0xFFFFFFFFu;
    ih->dummy_slot = 0xFFFFFFFFu;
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

/* GPUVM page fault (gmc_v11_0_process_interrupt): the address is in the vector,
 * src_data[0] = address[43:12], src_data[1][3:0] = address[47:44]. The L2 fault status
 * register is not read or cleared here (that needs the GMC hub tables). */
static void ih_vm_fault(rdna3_core_t* c, void* ctx, const RDNA3IHEntry* e)
{
    (void)c;
    rdna3_ih_ring_t* ih = (rdna3_ih_ring_t*)ctx;
    ih->stats.vm_faults++;
    ih->stats.last_vm_fault_addr =
        ((uint64_t)e->context[0] << 12) | (((uint64_t)e->context[1] & 0xFu) << 44);
    ih->stats.last_vm_fault_pasid = e->pasid;
    ih->stats.last_vm_fault_vmid = e->vmid;
    ih->stats.last_vm_fault_hub = (e->client_id == RDNA3_IH_CLIENT_VMC) ? 1u : 0u;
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
    };
    for (uint32_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        int rc = rdna3_ih_register(ih, k[i].client, k[i].source, k[i].fn, ih);
        if (rc) return rc;
    }
    return RDNA3_OK;
}

/* ---- processing ------------------------------------------------------------------------- */

/* ih_v6_0_get_wptr(): the writeback copy is the fast path; only when its overflow flag is
 * set is the register consulted. On overflow the oldest surviving vector is the one after
 * the write pointer, so reading restarts there, and the flag is cleared with a pulse on
 * WPTR_OVERFLOW_CLEAR. */
static int ih_get_wptr(rdna3_core_t* c, rdna3_ih_ring_t* ih, uint32_t* out)
{
    uint32_t wptr = __atomic_load_n(ih->wptr_cpu, __ATOMIC_ACQUIRE);

    if (wptr & WPTR_RB_OVERFLOW) {
        TRY(ih_rd(c, ih, IH_RB_WPTR, &wptr));
        if (wptr & WPTR_RB_OVERFLOW) {
            wptr &= ~WPTR_RB_OVERFLOW;
            ih->rptr = (wptr + RDNA3_IH_ENTRY_SIZE) & ih->ptr_mask & ~(RDNA3_IH_ENTRY_SIZE - 1u);
            ih->stats.overflows++;

            uint32_t cntl = 0;
            TRY(ih_rd(c, ih, IH_RB_CNTL, &cntl));
            cntl |= CNTL_WPTR_OVERFLOW_CLR;
            TRY(ih_wr(c, ih, IH_RB_CNTL, cntl));
            cntl &= ~CNTL_WPTR_OVERFLOW_CLR;
            TRY(ih_wr(c, ih, IH_RB_CNTL, cntl));
        }
    }
    /* Vectors are 32 bytes; anything else would be a corrupt pointer. */
    *out = wptr & ih->ptr_mask & ~(RDNA3_IH_ENTRY_SIZE - 1u);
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

int rdna3_ih_process(rdna3_core_t* c, rdna3_ih_ring_t* ih)
{
    if (!c || !ih || !ih->valid || !ih->enabled) return RDNA3_E_INVAL;

    uint32_t done = 0;
    uint32_t wptr = 0;
    TRY(ih_get_wptr(c, ih, &wptr));

    for (;;) {
        while (ih->rptr != wptr && done < RDNA3_IH_MAX_BATCH) {
            RDNA3IHEntry e;
            if (rdna3_ih_decode(ih->ring_cpu + ih->rptr, RDNA3_IH_ENTRY_SIZE, &e) == RDNA3_OK)
                ih_dispatch(c, ih, &e);
            ih->rptr = (ih->rptr + RDNA3_IH_ENTRY_SIZE) & ih->ptr_mask;
            done++;
        }
        /* Publishing the rptr also re-arms the MSI (RPTR_REARM). */
        TRY(ih_wr(c, ih, IH_RB_RPTR, ih->rptr));
        if (done >= RDNA3_IH_MAX_BATCH) break;

        /* More vectors may have landed while the handlers ran. */
        TRY(ih_get_wptr(c, ih, &wptr));
        if (wptr == ih->rptr) break;
    }

    if (done) {
        ih->stats.batches++;
        ih->stats.entries += done;
    }
    return (int)done;
}
