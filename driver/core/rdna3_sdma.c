#include "rdna3_sdma.h"
#include "rdna3_discovery.h"
#include "rdna3_ring.h"
#include "rdna3_fw.h"
#include <string.h>

#define GC_REG_DW(dw) ((uint32_t)(dw) * 4u)

/* GC/SDMA register dword offsets (gc_11_0_0_offset.h). */
#define SDMA0_CNTL                        0x001cu
#define SDMA0_SEM_WAIT_FAIL_TIMER_CNTL    0x0022u
#define SDMA0_STATUS_REG                  0x0025u
#define SDMA0_FREEZE                      0x002bu
#define SDMA0_WATCHDOG_CNTL               0x002eu
#define SDMA0_UTCL1_CNTL                  0x003cu
#define SDMA0_UTCL1_PAGE                  0x003fu
#define SDMA0_QUEUE0_RB_CNTL              0x0080u
#define SDMA0_QUEUE0_RB_BASE              0x0081u
#define SDMA0_QUEUE0_RB_BASE_HI           0x0082u
#define SDMA0_QUEUE0_RB_RPTR              0x0083u
#define SDMA0_QUEUE0_RB_RPTR_HI           0x0084u
#define SDMA0_QUEUE0_RB_WPTR              0x0085u
#define SDMA0_QUEUE0_RB_WPTR_HI           0x0086u
#define SDMA0_QUEUE0_RB_RPTR_ADDR_HI      0x0088u
#define SDMA0_QUEUE0_RB_RPTR_ADDR_LO      0x0089u
#define SDMA0_QUEUE0_IB_CNTL              0x008au
#define SDMA0_QUEUE0_DOORBELL             0x0092u
#define SDMA0_QUEUE0_DOORBELL_OFFSET      0x00abu
#define SDMA0_QUEUE0_PREEMPT              0x00b0u
#define SDMA0_QUEUE0_RB_WPTR_POLL_ADDR_HI 0x00b2u
#define SDMA0_QUEUE0_RB_WPTR_POLL_ADDR_LO 0x00b3u
#define SDMA0_QUEUE0_MINOR_PTR_UPDATE     0x00b5u
#define SDMA0_UCODE_ADDR                  0x5880u
#define SDMA0_UCODE_DATA                  0x5881u
#define SDMA0_BROADCAST_UCODE_ADDR        0x5886u
#define SDMA0_BROADCAST_UCODE_DATA        0x5887u
#define SDMA0_F32_CNTL                    0x589au

#define SDMA1_REG_OFFSET          0x600u
#define SDMA1_HYP_DEC_REG_OFFSET  0x20u
#define SDMA0_HYP_DEC_REG_START   0x5880u
#define SDMA0_HYP_DEC_REG_END     0x589au

/* Field masks/shifts (gc_11_0_0_sh_mask.h / sdma_v6_0). */
#define SDMA_RB_CNTL_RB_ENABLE_SHIFT          0u
#define SDMA_RB_CNTL_RB_SIZE_SHIFT            1u
#define SDMA_RB_CNTL_RB_SIZE_MASK             0x0000003Eu
#define SDMA_RB_CNTL_WPTR_POLL_ENABLE_SHIFT   8u
#define SDMA_RB_CNTL_RB_SWAP_ENABLE_SHIFT     9u
#define SDMA_RB_CNTL_WPTR_POLL_SWAP_SHIFT     10u
#define SDMA_RB_CNTL_F32_WPTR_POLL_ENABLE_SHIFT 11u
#define SDMA_RB_CNTL_RPTR_WRITEBACK_ENABLE_SHIFT 12u
#define SDMA_RB_CNTL_RPTR_WRITEBACK_SWAP_SHIFT   13u
#define SDMA_RB_CNTL_RB_PRIV_SHIFT            23u

#define SDMA_DOORBELL_ENABLE_SHIFT            28u
#define SDMA_DOORBELL_OFFSET_OFFSET_SHIFT     2u
#define SDMA_DOORBELL_OFFSET_OFFSET_MASK      0x0FFFFFFCu

#define SDMA_IB_CNTL_IB_ENABLE_SHIFT          0u
#define SDMA_F32_CNTL_HALT_SHIFT              0u
#define SDMA_F32_CNTL_TH1_RESET_SHIFT         13u
#define SDMA_CNTL_CTXEMPTY_INT_ENABLE_SHIFT   28u
#define SDMA_FREEZE_FREEZE_MASK               0x00000010u
#define SDMA_WATCHDOG_CNTL_QUEUE_HANG_COUNT_SHIFT 0u
#define SDMA_UTCL1_CNTL_RESP_MODE_SHIFT       9u
#define SDMA_UTCL1_CNTL_REDO_DELAY_SHIFT      0u

#define SDMA_UTCL1_PAGE_RD_L2_POLICY_SHIFT    12u
#define SDMA_UTCL1_PAGE_WR_L2_POLICY_SHIFT    14u
#define SDMA_UTCL1_PAGE_LLC_NOALLOC_MASK      0x01000000u
#define CACHE_READ_POLICY_L2_DEFAULT          2u
#define CACHE_WRITE_POLICY_L2_DEFAULT         3u

#define GRBM_SOFT_RESET_DW 0x0da8u
#define GRBM_SOFT_RESET_SDMA0_MASK 0x00800000u
#define GRBM_SOFT_RESET_SDMA1_MASK 0x01000000u

/* SDMA packets (sdma_v6_0_0_pkt_open.h). */
#define SDMA_OP_NOP          0u
#define SDMA_OP_COPY         1u
#define SDMA_OP_WRITE        2u
#define SDMA_OP_INDIRECT     4u
#define SDMA_OP_FENCE        5u
#define SDMA_OP_TRAP         6u
#define SDMA_OP_POLL_REGMEM  8u
#define SDMA_OP_COND_EXE     9u
#define SDMA_OP_SRBM_WRITE   14u
#define SDMA_OP_GCR_REQ      17u
#define SDMA_SUBOP_COPY_LINEAR 0u
#define SDMA_SUBOP_WRITE_LINEAR 0u

static uint32_t sdma_reg_off(const rdna3_sdma_t* sdma, uint32_t instance, uint32_t internal_off)
{
    uint32_t base = sdma->gc_base;
    uint32_t off = internal_off;
    if (off >= SDMA0_HYP_DEC_REG_START && off <= SDMA0_HYP_DEC_REG_END) {
        base = sdma->gc_base1;
        if (instance != 0) off += SDMA1_HYP_DEC_REG_OFFSET;
    } else {
        if (instance == 1) off += SDMA1_REG_OFFSET;
    }
    return GC_REG_DW(base + off);
}

static int sdma_write_reg(rdna3_core_t* c, uint32_t reg, uint32_t v)
{
    return rdna3_reg_write(c, reg, v) ? RDNA3_E_IO : RDNA3_OK;
}
static int sdma_read_reg(rdna3_core_t* c, uint32_t reg, uint32_t* v)
{
    return rdna3_reg_read(c, reg, v) ? RDNA3_E_IO : RDNA3_OK;
}
static int sdma_rmw(rdna3_core_t* c, uint32_t reg, uint32_t clear, uint32_t set)
{
    uint32_t v = 0;
    int rc = sdma_read_reg(c, reg, &v);
    if (rc) return rc;
    if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    return sdma_write_reg(c, reg, (v & ~clear) | set);
}

static uint32_t order_base_2_u32(uint32_t v)
{
    uint32_t r = 0;
    if (!v) return 0;
    v--;
    while (v) { v >>= 1; r++; }
    return r;
}

static rdna3_sdma_ring_t* sdma_ring_mut(rdna3_sdma_t* s, uint32_t inst)
{
    if (!s || inst >= s->num_instances || inst >= 2u) return NULL;
    return &s->ring[inst];
}
static const rdna3_sdma_ring_t* sdma_ring_const(const rdna3_sdma_t* s, uint32_t inst)
{
    if (!s || inst >= s->num_instances || inst >= 2u) return NULL;
    return &s->ring[inst];
}

static int sdma_ring_cpu(rdna3_core_t* c, const rdna3_sdma_ring_t* r, uint8_t** ring_cpu, uint8_t** wb_cpu)
{
    if (!c || !r || r->ring_slot >= RDNA3_MAX_DMA) return RDNA3_E_NOENT;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, r->ring_slot, &opaque);
    if (rc) return rc;
    uint8_t* base = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!base) return RDNA3_E_UNSUPP;
    *ring_cpu = base;
    *wb_cpu = base + r->ring_size;
    return RDNA3_OK;
}

static void sdma_note_err(rdna3_sdma_t* s, int err)
{
    if (s) s->last_error = err;
}

int rdna3_sdma_probe(rdna3_core_t* c, rdna3_sdma_t* sdma)
{
    const RDNA3IPEntry* gc = NULL;
    const RDNA3IPEntry* sdma0 = NULL;
    const RDNA3IPEntry* sdma1 = NULL;
    if (!c || !sdma) return RDNA3_E_INVAL;
    memset(sdma, 0, sizeof(*sdma));
    for (unsigned i = 0; i < 2; i++) sdma->ring[i].ring_slot = 0xFFFFFFFFu;

    int rc = rdna3_ip_find(c, RDNA3_HWID_GC, 0, &gc);
    if (rc) return rc;
    if (gc->major != 11) return RDNA3_E_UNSUPP;
    if (gc->numBase < 2) return RDNA3_E_UNSUPP; /* need base0/base1 for SDMA queue/HYP regs */

    sdma->gc_base = gc->base[0];
    sdma->gc_base1 = gc->base[1];
    sdma->gc_num_base = gc->numBase;
    sdma->gc_major = gc->major;

    if (rdna3_ip_find(c, RDNA3_HWID_SDMA0, 0, &sdma0) == RDNA3_OK && sdma0->major == 6) {
        sdma->ring[0].hw_id = RDNA3_HWID_SDMA0;
        sdma->ring[0].instance = 0;
        sdma->ring[0].gc_base = sdma->gc_base;
        sdma->ring[0].gc_base1 = sdma->gc_base1;
        sdma->ring[0].ring_slot = 0xFFFFFFFFu;
        sdma->ring[0].doorbell_index = RDNA3_SDMA_DOORBELL_INDEX0;
        sdma->num_instances = 1;
    }
    if (sdma->num_instances && rdna3_ip_find(c, RDNA3_HWID_SDMA1, 0, &sdma1) == RDNA3_OK && sdma1->major == 6) {
        sdma->ring[1].hw_id = RDNA3_HWID_SDMA1;
        sdma->ring[1].instance = 1;
        sdma->ring[1].gc_base = sdma->gc_base;
        sdma->ring[1].gc_base1 = sdma->gc_base1;
        sdma->ring[1].ring_slot = 0xFFFFFFFFu;
        sdma->ring[1].doorbell_index = RDNA3_SDMA_DOORBELL_INDEX1;
        sdma->num_instances = 2;
    }

    if (sdma->num_instances == 0) return RDNA3_E_NOENT;
    return RDNA3_OK;
}

uint64_t rdna3_sdma_ring_addr(const rdna3_sdma_t* sdma, uint32_t instance)
{
    const rdna3_sdma_ring_t* r = sdma_ring_const(sdma, instance);
    if (!r) return 0;
    return r->ring_gpu ? r->ring_gpu : r->ring_iova;
}

uint64_t rdna3_sdma_wb_addr(const rdna3_sdma_t* sdma, uint32_t instance)
{
    const rdna3_sdma_ring_t* r = sdma_ring_const(sdma, instance);
    if (!r) return 0;
    return r->wb_gpu ? r->wb_gpu : r->wb_iova;
}

int rdna3_sdma_ring_init(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t ring_size)
{
    if (!c || !sdma || ring_size < 4096u || ring_size > 0x100000u || (ring_size & (ring_size - 1u)))
        return RDNA3_E_INVAL;
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, instance);
    if (!r) return RDNA3_E_NOENT;
    if (!c->hal.dma_alloc || !c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    uint32_t slot = 0;
    uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, (uint64_t)ring_size + RDNA3_SDMA_WB_SIZE, &slot, &iova);
    if (rc) return rc;
    void* opaque = NULL;
    uint8_t* cpu = NULL;
    if (rdna3_dma_get(c, slot, &opaque) == RDNA3_OK)
        cpu = (uint8_t*)c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) { rdna3_dma_free(c, slot); return RDNA3_E_UNSUPP; }
    memset(cpu, 0, (size_t)ring_size + RDNA3_SDMA_WB_SIZE);
    if (rdna3_dma_pin(c, slot)) { rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }

    r->ring_slot = slot;
    r->ring_size = ring_size;
    r->ring_iova = iova;
    r->wb_iova = iova + ring_size;
    r->ring_gpu = 0;
    r->wb_gpu = 0;
    r->wptr = 0;
    r->enabled = 0;

    uint8_t bar = 0;
    if (rdna3_ring_find_doorbell_bar(c, &bar) == RDNA3_OK) {
        r->doorbell_bar = bar;
        r->doorbell_bar_valid = 1;
    } else {
        r->doorbell_bar = 0;
        r->doorbell_bar_valid = 0;
    }
    return RDNA3_OK;
}

static int sdma_gfx_resume(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, int restore)
{
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, instance);
    if (!r) return RDNA3_E_NOENT;
    if (r->ring_slot >= RDNA3_MAX_DMA || r->ring_size < 4096u) return RDNA3_E_NOTREADY;

    uint64_t ring_gpu = rdna3_sdma_ring_addr(sdma, instance);
    uint64_t wb_gpu = rdna3_sdma_wb_addr(sdma, instance);
    if ((ring_gpu & 0xFFu) || (wb_gpu & 0x7u)) return RDNA3_E_INVAL;
    uint64_t rptr_gpu_addr = wb_gpu + RDNA3_SDMA_WB_RPTR_OFF;
    uint64_t wptr_gpu_addr = wb_gpu + RDNA3_SDMA_WB_WPTR_OFF;

    int rc;
    /* Bare-metal style: clear hang watchdog / freeze related timer. */
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_SEM_WAIT_FAIL_TIMER_CNTL), 0);
    if (rc) return rc;

    uint32_t rb_bufsz = order_base_2_u32(r->ring_size / 4u);
    uint32_t rb_cntl = 0;
    rc = sdma_read_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_CNTL), &rb_cntl);
    if (rc) return rc;
    rb_cntl &= ~SDMA_RB_CNTL_RB_SIZE_MASK;
    rb_cntl |= (rb_bufsz << SDMA_RB_CNTL_RB_SIZE_SHIFT) & SDMA_RB_CNTL_RB_SIZE_MASK;
    rb_cntl |= (1u << SDMA_RB_CNTL_RB_PRIV_SHIFT);
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_CNTL), rb_cntl);
    if (rc) return rc;

    /* Initialize ring buffer read/write pointers. */
    uint32_t wptr_shifted = r->wptr << 2;
    if (restore) {
        rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_RPTR), wptr_shifted); if (rc) return rc;
        rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_RPTR_HI), (uint32_t)((uint64_t)r->wptr >> 30)); if (rc) return rc;
        rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_WPTR), wptr_shifted); if (rc) return rc;
        rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_WPTR_HI), (uint32_t)((uint64_t)r->wptr >> 30)); if (rc) return rc;
    } else {
        rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_RPTR), 0); if (rc) return rc;
        rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_RPTR_HI), 0); if (rc) return rc;
        rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_WPTR), 0); if (rc) return rc;
        rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_WPTR_HI), 0); if (rc) return rc;
        r->wptr = 0;
    }

    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_WPTR_POLL_ADDR_LO), (uint32_t)wptr_gpu_addr); if (rc) return rc;
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_WPTR_POLL_ADDR_HI), (uint32_t)(wptr_gpu_addr >> 32)); if (rc) return rc;
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_RPTR_ADDR_HI), (uint32_t)(rptr_gpu_addr >> 32)); if (rc) return rc;
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_RPTR_ADDR_LO), (uint32_t)rptr_gpu_addr & 0xFFFFFFFCu); if (rc) return rc;

    rb_cntl |= (1u << SDMA_RB_CNTL_RPTR_WRITEBACK_ENABLE_SHIFT);
    rb_cntl &= ~(1u << SDMA_RB_CNTL_WPTR_POLL_ENABLE_SHIFT);
    rb_cntl |= (1u << SDMA_RB_CNTL_F32_WPTR_POLL_ENABLE_SHIFT);
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_CNTL), rb_cntl); if (rc) return rc;

    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_BASE), (uint32_t)(ring_gpu >> 8)); if (rc) return rc;
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_BASE_HI), (uint32_t)(ring_gpu >> 40)); if (rc) return rc;

    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_MINOR_PTR_UPDATE), 1); if (rc) return rc;
    /* Bare metal: write wptr registers as wptr<<2. */
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_WPTR), (uint32_t)(r->wptr << 2)); if (rc) return rc;
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_WPTR_HI), (uint32_t)(((uint64_t)r->wptr) >> 30)); if (rc) return rc;

    /* Doorbell. */
    uint32_t doorbell = 0, doorbell_offset = 0;
    rc = sdma_read_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_DOORBELL), &doorbell); if (rc) return rc;
    rc = sdma_read_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_DOORBELL_OFFSET), &doorbell_offset); if (rc) return rc;
    if (r->doorbell_bar_valid) {
        doorbell |= (1u << SDMA_DOORBELL_ENABLE_SHIFT);
        doorbell_offset &= ~SDMA_DOORBELL_OFFSET_OFFSET_MASK;
        doorbell_offset |= (r->doorbell_index << SDMA_DOORBELL_OFFSET_OFFSET_SHIFT) & SDMA_DOORBELL_OFFSET_OFFSET_MASK;
    } else {
        doorbell &= ~(1u << SDMA_DOORBELL_ENABLE_SHIFT);
    }
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_DOORBELL), doorbell); if (rc) return rc;
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_DOORBELL_OFFSET), doorbell_offset); if (rc) return rc;

    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_MINOR_PTR_UPDATE), 0); if (rc) return rc;

    /* Watchdog: 100ms units; default conservative 10 units (1s). */
    uint32_t wd = 0;
    rc = sdma_read_reg(c, sdma_reg_off(sdma, instance, SDMA0_WATCHDOG_CNTL), &wd); if (rc) return rc;
    wd &= ~0xFFu;
    wd |= 10u;
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_WATCHDOG_CNTL), wd); if (rc) return rc;

    /* UTCL1: RESP_MODE=3 REDO_DELAY=9 */
    uint32_t ut = 0;
    rc = sdma_read_reg(c, sdma_reg_off(sdma, instance, SDMA0_UTCL1_CNTL), &ut); if (rc) return rc;
    ut &= ~((0x3u << SDMA_UTCL1_CNTL_RESP_MODE_SHIFT) | 0x1Fu);
    ut |= (3u << SDMA_UTCL1_CNTL_RESP_MODE_SHIFT);
    ut |= (9u << SDMA_UTCL1_CNTL_REDO_DELAY_SHIFT);
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_UTCL1_CNTL), ut); if (rc) return rc;

    /* UTCL1_PAGE: default cache policy + LLC_NOALLOC. */
    uint32_t page = 0;
    rc = sdma_read_reg(c, sdma_reg_off(sdma, instance, SDMA0_UTCL1_PAGE), &page); if (rc) return rc;
    page &= 0xFF0FFFu;
    page |= (CACHE_READ_POLICY_L2_DEFAULT << SDMA_UTCL1_PAGE_RD_L2_POLICY_SHIFT);
    page |= (CACHE_WRITE_POLICY_L2_DEFAULT << SDMA_UTCL1_PAGE_WR_L2_POLICY_SHIFT);
    page |= SDMA_UTCL1_PAGE_LLC_NOALLOC_MASK;
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_UTCL1_PAGE), page); if (rc) return rc;

    /* Unhalt F32. */
    rc = sdma_rmw(c, sdma_reg_off(sdma, instance, SDMA0_F32_CNTL),
                  (1u << SDMA_F32_CNTL_HALT_SHIFT) | (1u << SDMA_F32_CNTL_TH1_RESET_SHIFT), 0);
    if (rc) return rc;

    /* Enable RB/IB. */
    rc = sdma_rmw(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_CNTL), 0, (1u << SDMA_RB_CNTL_RB_ENABLE_SHIFT)); if (rc) return rc;
    rc = sdma_rmw(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_IB_CNTL), 0, (1u << SDMA_IB_CNTL_IB_ENABLE_SHIFT)); if (rc) return rc;

    r->enabled = 1;
    return RDNA3_OK;
}

static int sdma_enable(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, int enable)
{
    if (!sdma) return RDNA3_E_INVAL;
    if (instance >= sdma->num_instances) return RDNA3_E_NOENT;
    if (!enable) {
        /* gfx_stop: disable RB/IB. */
        int rc;
        rc = sdma_rmw(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_CNTL), (1u << SDMA_RB_CNTL_RB_ENABLE_SHIFT), 0);
        if (rc) return rc;
        rc = sdma_rmw(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_IB_CNTL), (1u << SDMA_IB_CNTL_IB_ENABLE_SHIFT), 0);
        if (rc) return rc;
    }
    return sdma_rmw(c, sdma_reg_off(sdma, instance, SDMA0_F32_CNTL),
                    (1u << SDMA_F32_CNTL_HALT_SHIFT), enable ? 0 : (1u << SDMA_F32_CNTL_HALT_SHIFT));
}

static int sdma_ctxempty_int_enable(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, int enable)
{
    uint32_t clear = (1u << SDMA_CNTL_CTXEMPTY_INT_ENABLE_SHIFT);
    uint32_t set = enable ? clear : 0;
    return sdma_rmw(c, sdma_reg_off(sdma, instance, SDMA0_CNTL), clear, set);
}

int rdna3_sdma_start(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance)
{
    if (!c || !sdma) return RDNA3_E_INVAL;
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, instance);
    if (!r) return RDNA3_E_NOENT;
    if (r->ring_slot >= RDNA3_MAX_DMA) return RDNA3_E_NOTREADY;

    /* No firmware loading here (bring-up path loads FW separately if needed).
     * Sequence mirrors sdma_v6_0_start/gfx_resume for direct bare-metal resume. */
    int rc = sdma_enable(c, sdma, instance, 1);
    if (rc) { sdma_note_err(sdma, rc); return rc; }
    rc = sdma_ctxempty_int_enable(c, sdma, instance, 1);
    if (rc) { sdma_note_err(sdma, rc); return rc; }

    /* Clear WB before enabling so stale fence/scratch are not observed. */
    {
        uint8_t *ring_cpu = NULL, *wb_cpu = NULL;
        if (sdma_ring_cpu(c, r, &ring_cpu, &wb_cpu) == RDNA3_OK)
            memset(wb_cpu, 0, RDNA3_SDMA_WB_SIZE);
    }

    rc = sdma_gfx_resume(c, sdma, instance, 0);
    if (rc) { sdma_note_err(sdma, rc); return rc; }
    sdma->last_error = RDNA3_OK;
    return RDNA3_OK;
}

int rdna3_sdma_stop(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance)
{
    if (!c || !sdma) return RDNA3_E_INVAL;
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, instance);
    if (!r) return RDNA3_E_NOENT;
    int rc = sdma_enable(c, sdma, instance, 0);
    if (rc) return rc;
    r->enabled = 0;
    return RDNA3_OK;
}

int rdna3_sdma_soft_reset(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance)
{
    if (!c || !sdma) return RDNA3_E_INVAL;
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, instance);
    if (!r) return RDNA3_E_NOENT;

    int rc;
    /* Stop queues first. */
    (void)sdma_rmw(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_CNTL), (1u << SDMA_RB_CNTL_RB_ENABLE_SHIFT), 0);
    (void)sdma_rmw(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_IB_CNTL), (1u << SDMA_IB_CNTL_IB_ENABLE_SHIFT), 0);

    /* FREEZE/HALT/TH1_RESET. */
    rc = sdma_rmw(c, sdma_reg_off(sdma, instance, SDMA0_FREEZE), 0, SDMA_FREEZE_FREEZE_MASK); if (rc) return rc;
    rc = sdma_rmw(c, sdma_reg_off(sdma, instance, SDMA0_F32_CNTL), 0,
                  (1u << SDMA_F32_CNTL_HALT_SHIFT) | (1u << SDMA_F32_CNTL_TH1_RESET_SHIFT)); if (rc) return rc;
    rc = sdma_write_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_PREEMPT), 0); if (rc) return rc;
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);

    uint32_t mask = (instance == 0) ? GRBM_SOFT_RESET_SDMA0_MASK : GRBM_SOFT_RESET_SDMA1_MASK;
    uint32_t grbm = GC_REG_DW(sdma->gc_base + GRBM_SOFT_RESET_DW);
    rc = sdma_write_reg(c, grbm, mask); if (rc) return rc;
    (void)sdma_read_reg(c, grbm, &mask); /* post */
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    rc = sdma_write_reg(c, grbm, 0); if (rc) return rc;
    (void)sdma_read_reg(c, grbm, &mask);
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);

    r->enabled = 0;
    return RDNA3_OK;
}

int rdna3_sdma_get_status(rdna3_core_t* c, rdna3_sdma_t* sdma, rdna3_sdma_status_t* out)
{
    if (!out) return RDNA3_E_INVAL;
    memset(out, 0, sizeof(*out));
    if (!c || !sdma) return RDNA3_E_INVAL;
    out->num_instances = sdma->num_instances;
    out->error = sdma->last_error;
    for (uint32_t i = 0; i < sdma->num_instances && i < 2; i++) {
        (void)sdma_read_reg(c, sdma_reg_off(sdma, i, SDMA0_STATUS_REG), &out->status[i]);
        (void)sdma_read_reg(c, sdma_reg_off(sdma, i, SDMA0_QUEUE0_RB_CNTL), &out->rb_cntl[i]);
        (void)sdma_read_reg(c, sdma_reg_off(sdma, i, SDMA0_F32_CNTL), &out->f32_cntl[i]);
    }
    return RDNA3_OK;
}

int rdna3_sdma_emit_init(rdna3_sdma_emit_t* e, rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance)
{
    if (!e || !c || !sdma) return RDNA3_E_INVAL;
    if (instance >= sdma->num_instances) return RDNA3_E_NOENT;
    memset(e, 0, sizeof(*e));
    e->core = c;
    e->sdma = sdma;
    e->instance = instance;
    return RDNA3_OK;
}

void rdna3_sdma_emit_fini(rdna3_sdma_emit_t* e)
{
    if (e) memset(e, 0, sizeof(*e));
}

int rdna3_sdma_ring_active(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance)
{
    if (!c || !sdma) return RDNA3_E_INVAL;
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, instance);
    if (!r) return RDNA3_E_NOENT;
    if (!r->enabled || r->ring_slot >= RDNA3_MAX_DMA || r->ring_size < 16u) return RDNA3_E_NOTREADY;
    uint32_t rb_cntl = 0;
    int rc = sdma_read_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_CNTL), &rb_cntl);
    if (rc) return rc;
    if (rb_cntl == 0xFFFFFFFFu) return RDNA3_E_NODEV;
    if (!(rb_cntl & 1u)) return RDNA3_E_NOTREADY;
    return RDNA3_OK;
}

int rdna3_sdma_ring_emit(void* ctx, const uint32_t* dw, uint32_t ndw)
{
    rdna3_sdma_emit_t* e = (rdna3_sdma_emit_t*)ctx;
    if (!e || !e->core || !e->sdma || (!dw && ndw)) return RDNA3_E_INVAL;
    if (ndw == 0) return RDNA3_OK;
    rdna3_core_t* c = e->core;
    rdna3_sdma_t* sdma = e->sdma;
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, e->instance);
    if (!r) return RDNA3_E_NOENT;
    if (!r->enabled) return RDNA3_E_NOTREADY;
    if (r->ring_slot >= RDNA3_MAX_DMA || r->ring_size < 16u) return RDNA3_E_NOTREADY;
    if ((r->ring_size & 3u) != 0) return RDNA3_E_INVAL;
    if (!r->doorbell_bar_valid) return RDNA3_E_UNSUPP;

    int arc = rdna3_sdma_ring_active(c, sdma, e->instance);
    if (arc) return arc;

    const uint32_t ring_dw = r->ring_size / 4u;
    if (ndw > ring_dw - 2u) return RDNA3_E_NOSPC;

    uint8_t* ring_cpu = NULL;
    uint8_t* wb_cpu = NULL;
    int rc = sdma_ring_cpu(c, r, &ring_cpu, &wb_cpu);
    if (rc) return rc;

    /* rptr is a 64-bit byte counter in WB; dword rptr = value >> 2. */
    uint64_t rptr_bytes = *(volatile uint64_t*)(wb_cpu + RDNA3_SDMA_WB_RPTR_OFF);
    uint32_t rptr = (uint32_t)(rptr_bytes >> 2);
    uint32_t wptr = r->wptr;
    uint32_t used = wptr - rptr;
    if (used > ring_dw) return RDNA3_E_IO;
    uint32_t free_dw = ring_dw - used - 1u;
    if (ndw > free_dw) return RDNA3_E_NOSPC;

    uint32_t start = wptr % ring_dw;
    uint32_t first = ring_dw - start;
    if (first > ndw) first = ndw;
    memcpy(ring_cpu + (size_t)start * 4u, dw, (size_t)first * 4u);
    if (ndw > first)
        memcpy(ring_cpu, dw + first, (size_t)(ndw - first) * 4u);

    uint32_t new_wptr = wptr + ndw;
    __sync_synchronize();
    /* WB wptr shadow is wptr<<2 (byte offset style). */
    *(volatile uint64_t*)(wb_cpu + RDNA3_SDMA_WB_WPTR_OFF) = ((uint64_t)new_wptr) << 2;
    __sync_synchronize();

    rc = rdna3_bar_write64(c, r->doorbell_bar, r->doorbell_index * 4u, ((uint64_t)new_wptr) << 2);
    if (rc) return rc;
    r->wptr = new_wptr;
    return RDNA3_OK;
}

/* ---------- packet builders ---------- */

static uint32_t sdma_pkt_header(uint32_t op, uint32_t sub_op)
{
    return (op & 0xFFu) | ((sub_op & 0xFFu) << 8);
}

uint32_t* rdna3_sdma_pkt_nop(uint32_t* p, uint32_t count_dw)
{
    if (!p) return p;
    if (count_dw == 0) count_dw = 1;
    /* Encode as one NOP with count-1 when possible, else emit singles. */
    while (count_dw > 0) {
        uint32_t chunk = count_dw;
        if (chunk > 0x4000u) chunk = 0x4000u; /* count field is 14 bits, value = count-1 */
        *p++ = sdma_pkt_header(SDMA_OP_NOP, 0) | ((chunk - 1u) << 16);
        count_dw -= chunk;
        /* For a burst NOP the extra DWs are not written; hardware skips by count.
         * Our ring emit copies explicit DWs though, so emit explicit NOP DWs when count==1 style.
         * To keep it simple and safe for our ring copier, emit single-DWORD NOPs. */
        if (chunk > 1) {
            /* replace burst with explicit nops for simple ring copy */
            p--;
            for (uint32_t i = 0; i < chunk; i++) *p++ = sdma_pkt_header(SDMA_OP_NOP, 0);
        }
    }
    return p;
}

uint32_t* rdna3_sdma_pkt_pad8(uint32_t* p, uint32_t* start)
{
    if (!p || !start) return p;
    uint32_t used = (uint32_t)(p - start);
    uint32_t pad = (8u - (used & 7u)) & 7u;
    for (uint32_t i = 0; i < pad; i++) *p++ = sdma_pkt_header(SDMA_OP_NOP, 0);
    return p;
}

uint32_t* rdna3_sdma_pkt_copy_linear(uint32_t* p, uint64_t src, uint64_t dst, uint32_t bytes)
{
    if (!p || bytes == 0) return p;
    *p++ = sdma_pkt_header(SDMA_OP_COPY, SDMA_SUBOP_COPY_LINEAR);
    *p++ = (bytes - 1u) & 0x3FFFFFFFu;
    *p++ = 0; /* parameter: src/dst swap/cache */
    *p++ = (uint32_t)src;
    *p++ = (uint32_t)(src >> 32);
    *p++ = (uint32_t)dst;
    *p++ = (uint32_t)(dst >> 32);
    return p;
}

uint32_t* rdna3_sdma_pkt_write(uint32_t* p, uint64_t dst, uint32_t value)
{
    if (!p) return p;
    *p++ = sdma_pkt_header(SDMA_OP_WRITE, SDMA_SUBOP_WRITE_LINEAR);
    *p++ = (uint32_t)dst;
    *p++ = (uint32_t)(dst >> 32);
    *p++ = 0; /* count=0 (1 dword), sw=0, cache_policy=0 */
    *p++ = value;
    return p;
}

uint32_t* rdna3_sdma_pkt_fence(uint32_t* p, uint64_t addr, uint32_t value)
{
    if (!p) return p;
    *p++ = sdma_pkt_header(SDMA_OP_FENCE, 0) | (3u << 16); /* mtype UC */
    *p++ = (uint32_t)addr;
    *p++ = (uint32_t)(addr >> 32);
    *p++ = value;
    return p;
}

uint32_t* rdna3_sdma_pkt_fence64(uint32_t* p, uint64_t addr, uint64_t value)
{
    if (!p) return p;
    p = rdna3_sdma_pkt_fence(p, addr, (uint32_t)value);
    p = rdna3_sdma_pkt_fence(p, addr + 4u, (uint32_t)(value >> 32));
    return p;
}

uint32_t* rdna3_sdma_pkt_trap(uint32_t* p, uint32_t int_ctx)
{
    if (!p) return p;
    *p++ = sdma_pkt_header(SDMA_OP_TRAP, 0);
    *p++ = int_ctx & 0x0FFFFFFFu;
    return p;
}

uint32_t* rdna3_sdma_pkt_indirect(uint32_t* p, uint64_t ib_addr, uint32_t ib_dw, uint32_t vmid)
{
    if (!p) return p;
    *p++ = sdma_pkt_header(SDMA_OP_INDIRECT, 0) | ((vmid & 0xFu) << 16);
    *p++ = (uint32_t)ib_addr & 0xFFFFFFE0u;
    *p++ = (uint32_t)(ib_addr >> 32);
    *p++ = ib_dw & 0x000FFFFFu;
    *p++ = 0; /* csa lo */
    *p++ = 0; /* csa hi */
    return p;
}

uint32_t* rdna3_sdma_pkt_poll_regmem32(uint32_t* p, uint64_t addr, uint32_t value, uint32_t mask,
                                       uint32_t func, uint32_t mem_poll, uint32_t interval, uint32_t retry)
{
    if (!p) return p;
    uint32_t hdr = sdma_pkt_header(SDMA_OP_POLL_REGMEM, 0);
    hdr |= (func & 7u) << 28;
    hdr |= (mem_poll & 1u) << 31;
    /* hdp_flush/cpv left 0; cache_policy 0 */
    *p++ = hdr;
    *p++ = (uint32_t)addr;
    *p++ = (uint32_t)(addr >> 32);
    *p++ = value;
    *p++ = mask;
    *p++ = ((retry & 0xFFFu) << 16) | (interval & 0xFFFFu);
    return p;
}

uint32_t* rdna3_sdma_pkt_srbm_write(uint32_t* p, uint32_t reg, uint32_t value)
{
    if (!p) return p;
    *p++ = sdma_pkt_header(SDMA_OP_SRBM_WRITE, 0) | (0xFu << 28); /* byte_en */
    *p++ = reg & 0x0003FFFFu;
    *p++ = value;
    return p;
}

uint32_t* rdna3_sdma_pkt_gcr_req(uint32_t* p)
{
    if (!p) return p;
    /* GL2_INV|GL2_WB|GLM_INV|GL1_INV|GLV_INV|GLK_INV|GLI_INV(1) */
    uint32_t gcr_cntl = (1u << 15) | (1u << 14) | (1u << 9) | (1u << 8) | (1u << 7) | (1u << 5) | (1u << 0);
    *p++ = sdma_pkt_header(SDMA_OP_GCR_REQ, 0);
    *p++ = 0; /* base_va_31_7 */
    *p++ = (gcr_cntl & 0xFFFFu) << 16; /* gcr_control_15_0 | base_va_47_32 */
    *p++ = ((gcr_cntl >> 16) & 0x7u) | 0; /* limit_va_31_7=0 */
    *p++ = 0; /* vmid=0 */
    return p;
}

int rdna3_sdma_load_ucode(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                          const uint8_t* data, uint32_t len)
{
    if (!c || !sdma || !data) return RDNA3_E_INVAL;
    if (instance >= sdma->num_instances || instance >= 2u) return RDNA3_E_INVAL;
    if (!c->ip_valid || c->mmio_bar == 0xFF) return RDNA3_E_NOTREADY;

    rdna3_fw_info_t info;
    int rc = rdna3_fw_validate(RDNA3_FW_SDMA, data, len, &info);
    if (rc) return rc;
    if (info.ucode_size == 0 || info.ucode_offset > len || info.ucode_size > len - info.ucode_offset)
        return RDNA3_E_DATA;

    const uint8_t* ucode = data + info.ucode_offset;
    uint32_t dwords = info.ucode_size / 4u;
    if (dwords == 0) return RDNA3_E_DATA;

    /* Halt the microengine before programming. */
    uint32_t f32 = sdma_reg_off(sdma, instance, SDMA0_F32_CNTL);
    uint32_t uaddr = sdma_reg_off(sdma, instance, SDMA0_UCODE_ADDR);
    uint32_t udata = sdma_reg_off(sdma, instance, SDMA0_UCODE_DATA);

    rc = sdma_rmw(c, f32, 0, (1u << SDMA_F32_CNTL_HALT_SHIFT));
    if (rc) { sdma_note_err(sdma, rc); return rc; }

    rc = sdma_write_reg(c, uaddr, 0);
    if (rc) { sdma_note_err(sdma, rc); return rc; }

    for (uint32_t i = 0; i < dwords; i++) {
        uint32_t dw = (uint32_t)ucode[i * 4u + 0] |
                      ((uint32_t)ucode[i * 4u + 1] << 8) |
                      ((uint32_t)ucode[i * 4u + 2] << 16) |
                      ((uint32_t)ucode[i * 4u + 3] << 24);
        rc = sdma_write_reg(c, udata, dw);
        if (rc) { sdma_note_err(sdma, rc); return rc; }
    }

    /* Unhalt so the engine can execute after ring start. */
    rc = sdma_rmw(c, f32, (1u << SDMA_F32_CNTL_HALT_SHIFT), 0);
    if (rc) { sdma_note_err(sdma, rc); return rc; }

    sdma->last_error = RDNA3_OK;
    return RDNA3_OK;
}

int rdna3_sdma_load_ucode_slot(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                               uint32_t slot, uint32_t blob_size)
{
    if (!c || !sdma) return RDNA3_E_INVAL;
    if (slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (!c->dma[slot].used || c->dma[slot].size == 0) return RDNA3_E_NOENT;
    if (blob_size == 0 || blob_size > c->dma[slot].size) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    void* opaque = NULL;
    int rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) return rc;
    uint8_t* base = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!base) return RDNA3_E_NOMEM;
    return rdna3_sdma_load_ucode(c, sdma, instance, base, blob_size);
}

int rdna3_sdma_read_rptr(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t* rptr_out)
{
    if (rptr_out) *rptr_out = 0;
    if (!c || !sdma || !rptr_out) return RDNA3_E_INVAL;
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, instance);
    if (!r) return RDNA3_E_NOENT;
    uint8_t *ring_cpu = NULL, *wb_cpu = NULL;
    int rc = sdma_ring_cpu(c, r, &ring_cpu, &wb_cpu);
    if (rc) return rc;
    uint64_t rptr_bytes = *(volatile uint64_t*)(wb_cpu + RDNA3_SDMA_WB_RPTR_OFF);
    *rptr_out = (uint32_t)(rptr_bytes >> 2);
    return RDNA3_OK;
}

int rdna3_sdma_read_wptr(const rdna3_sdma_t* sdma, uint32_t instance, uint32_t* wptr_out)
{
    if (wptr_out) *wptr_out = 0;
    if (!sdma || !wptr_out) return RDNA3_E_INVAL;
    const rdna3_sdma_ring_t* r = sdma_ring_const(sdma, instance);
    if (!r) return RDNA3_E_NOENT;
    *wptr_out = r->wptr;
    return RDNA3_OK;
}

int rdna3_sdma_wait_fence(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                          uint64_t value, uint32_t timeout_ms)
{
    if (!c || !sdma) return RDNA3_E_INVAL;
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, instance);
    if (!r) return RDNA3_E_NOENT;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;
    uint8_t *ring_cpu = NULL, *wb_cpu = NULL;
    int rc = sdma_ring_cpu(c, r, &ring_cpu, &wb_cpu);
    if (rc) return rc;
    volatile uint64_t* fence = (volatile uint64_t*)(wb_cpu + RDNA3_SDMA_WB_FENCE_OFF);
    for (uint32_t i = 0; i <= timeout_ms; i++) {
        uint64_t v = *fence;
        if (v == value) return RDNA3_OK;
        c->hal.delay_ms(c->hal.ctx, 1);
    }
    /* Snapshot diagnostics on timeout. */
    sdma->last_error = RDNA3_E_TIMEDOUT;
    (void)sdma_read_reg(c, sdma_reg_off(sdma, instance, SDMA0_STATUS_REG), &sdma->last_status);
    (void)sdma_read_reg(c, sdma_reg_off(sdma, instance, SDMA0_QUEUE0_RB_CNTL), &sdma->last_rb_cntl);
    (void)sdma_read_reg(c, sdma_reg_off(sdma, instance, SDMA0_F32_CNTL), &sdma->last_f32_cntl);
    return RDNA3_E_TIMEDOUT;
}

int rdna3_sdma_wait_idle(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t timeout_ms)
{
    if (!c || !sdma) return RDNA3_E_INVAL;
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, instance);
    if (!r) return RDNA3_E_NOENT;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;
    for (uint32_t i = 0; i <= timeout_ms; i++) {
        uint32_t rptr = 0;
        int rc = rdna3_sdma_read_rptr(c, sdma, instance, &rptr);
        if (rc) return rc;
        if (rptr == r->wptr) return RDNA3_OK;
        c->hal.delay_ms(c->hal.ctx, 1);
    }
    sdma_note_err(sdma, RDNA3_E_TIMEDOUT);
    return RDNA3_E_TIMEDOUT;
}

int rdna3_sdma_irq_status(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance, uint32_t* status_out)
{
    if (status_out) *status_out = 0;
    if (!c || !sdma || !status_out) return RDNA3_E_INVAL;
    if (instance >= sdma->num_instances) return RDNA3_E_NOENT;
    uint32_t st = 0;
    int rc = sdma_read_reg(c, sdma_reg_off(sdma, instance, SDMA0_STATUS_REG), &st);
    if (rc) return rc;
    *status_out = st;
    sdma->last_status = st;
    return RDNA3_OK;
}

int rdna3_sdma_copy(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                    uint64_t src_gpu, uint64_t dst_gpu, uint32_t bytes,
                    uint32_t timeout_ms, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !sdma || !src_gpu || !dst_gpu || bytes == 0) return RDNA3_E_INVAL;
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, instance);
    if (!r) return RDNA3_E_NOENT;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;

    int rc = rdna3_sdma_ring_active(c, sdma, instance);
    if (rc) return rc;

    uint8_t *ring_cpu = NULL, *wb_cpu = NULL;
    rc = sdma_ring_cpu(c, r, &ring_cpu, &wb_cpu);
    if (rc) return rc;

    volatile uint64_t* fence = (volatile uint64_t*)(wb_cpu + RDNA3_SDMA_WB_FENCE_OFF);
    uint64_t seq = *fence + 1u;
    if (seq == 0) seq = 1;
    *fence = 0;
    __sync_synchronize();

    uint64_t wb_gpu = rdna3_sdma_wb_addr(sdma, instance);
    uint64_t fence_gpu = wb_gpu + RDNA3_SDMA_WB_FENCE_OFF;

    /* SDMA COPY supports up to 26-bit count-1 per packet; split large copies. */
    uint32_t remaining = bytes;
    uint64_t src = src_gpu;
    uint64_t dst = dst_gpu;
    while (remaining) {
        uint32_t chunk = remaining;
        const uint32_t max_chunk = 0x3FFFFFFFu; /* count-1 field */
        if (chunk > max_chunk) chunk = max_chunk;
        uint32_t pkt[16];
        uint32_t* p = pkt;
        p = rdna3_sdma_pkt_copy_linear(p, src, dst, chunk);
        uint32_t* start = pkt;
        p = rdna3_sdma_pkt_pad8(p, start);
        rdna3_sdma_emit_t emit;
        rc = rdna3_sdma_emit_init(&emit, c, sdma, instance);
        if (!rc) rc = rdna3_sdma_ring_emit(&emit, pkt, (uint32_t)(p - pkt));
        if (rc) { sdma_note_err(sdma, rc); return rc; }
        src += chunk;
        dst += chunk;
        remaining -= chunk;
    }

    /* Fence after copy. */
    {
        uint32_t pkt[16];
        uint32_t* p = pkt;
        p = rdna3_sdma_pkt_fence(p, fence_gpu, (uint32_t)seq);
        /* also write high dword */
        p = rdna3_sdma_pkt_fence(p, fence_gpu + 4u, (uint32_t)(seq >> 32));
        uint32_t* start = pkt;
        p = rdna3_sdma_pkt_pad8(p, start);
        rdna3_sdma_emit_t emit;
        rc = rdna3_sdma_emit_init(&emit, c, sdma, instance);
        if (!rc) rc = rdna3_sdma_ring_emit(&emit, pkt, (uint32_t)(p - pkt));
        if (rc) { sdma_note_err(sdma, rc); return rc; }
    }

    rc = rdna3_sdma_wait_fence(c, sdma, instance, seq, timeout_ms);
    if (rc) return rc;
    if (fence_out) *fence_out = seq;
    sdma->last_error = RDNA3_OK;
    return RDNA3_OK;
}

int rdna3_sdma_smoke_copy(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                          uint32_t timeout_ms, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !sdma) return RDNA3_E_INVAL;
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, instance);
    if (!r) return RDNA3_E_NOENT;
    if (!c->hal.delay_ms) return RDNA3_E_UNSUPP;

    int rc = rdna3_sdma_ring_active(c, sdma, instance);
    if (rc) return rc;

    uint8_t* ring_cpu = NULL;
    uint8_t* wb_cpu = NULL;
    rc = sdma_ring_cpu(c, r, &ring_cpu, &wb_cpu);
    if (rc) return rc;

    volatile uint64_t* fence = (volatile uint64_t*)(wb_cpu + RDNA3_SDMA_WB_FENCE_OFF);
    volatile uint32_t* scratch = (volatile uint32_t*)(wb_cpu + RDNA3_SDMA_WB_SCRATCH_OFF);
    *scratch = 0;
    *fence = 0;
    __sync_synchronize();

    uint64_t wb_gpu = rdna3_sdma_wb_addr(sdma, instance);
    uint64_t scratch_gpu = wb_gpu + RDNA3_SDMA_WB_SCRATCH_OFF;
    uint64_t fence_gpu = wb_gpu + RDNA3_SDMA_WB_FENCE_OFF;

    uint32_t pkt[16];
    uint32_t* p = pkt;
    p = rdna3_sdma_pkt_write(p, scratch_gpu, 0xDEADBEEFu);
    p = rdna3_sdma_pkt_fence(p, fence_gpu, 1u);
    /* pad to 8 DW boundary */
    while (((uint32_t)(p - pkt) & 7u) != 0) *p++ = sdma_pkt_header(SDMA_OP_NOP, 0);

    rdna3_sdma_emit_t emit;
    rc = rdna3_sdma_emit_init(&emit, c, sdma, instance);
    if (rc) return rc;
    rc = rdna3_sdma_ring_emit(&emit, pkt, (uint32_t)(p - pkt));
    if (rc) return rc;

    for (uint32_t i = 0; i <= timeout_ms; i++) {
        uint64_t fv = *fence;
        uint32_t sv = *scratch;
        if (fv == 1u && sv == 0xDEADBEEFu) {
            if (fence_out) *fence_out = fv;
            return RDNA3_OK;
        }
        c->hal.delay_ms(c->hal.ctx, 1);
    }
    sdma_note_err(sdma, RDNA3_E_TIMEDOUT);
    return RDNA3_E_TIMEDOUT;
}

int rdna3_sdma_smoke_ib(rdna3_core_t* c, rdna3_sdma_t* sdma, uint32_t instance,
                        uint32_t timeout_ms, uint64_t* fence_out)
{
    if (fence_out) *fence_out = 0;
    if (!c || !sdma) return RDNA3_E_INVAL;
    rdna3_sdma_ring_t* r = sdma_ring_mut(sdma, instance);
    if (!r) return RDNA3_E_NOENT;
    if (!c->hal.delay_ms || !c->hal.dma_alloc || !c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    int rc = rdna3_sdma_ring_active(c, sdma, instance);
    if (rc) return rc;

    uint8_t *ring_cpu = NULL, *wb_cpu = NULL;
    rc = sdma_ring_cpu(c, r, &ring_cpu, &wb_cpu);
    if (rc) return rc;

    volatile uint64_t* fence = (volatile uint64_t*)(wb_cpu + RDNA3_SDMA_WB_FENCE_OFF);
    volatile uint32_t* scratch = (volatile uint32_t*)(wb_cpu + RDNA3_SDMA_WB_SCRATCH_OFF);
    *scratch = 0;
    *fence = 0;
    __sync_synchronize();

    uint64_t wb_gpu = rdna3_sdma_wb_addr(sdma, instance);
    uint64_t scratch_gpu = wb_gpu + RDNA3_SDMA_WB_SCRATCH_OFF;
    uint64_t fence_gpu = wb_gpu + RDNA3_SDMA_WB_FENCE_OFF;

    /* Allocate a small IB in DMA memory and submit it via INDIRECT packet. */
    uint32_t ib_slot = 0; uint64_t ib_iova = 0;
    rc = rdna3_dma_alloc(c, 256, &ib_slot, &ib_iova);
    if (rc) return rc;
    void* ib_opaque = NULL;
    rc = rdna3_dma_get(c, ib_slot, &ib_opaque);
    uint8_t* ib_cpu = (!rc && ib_opaque) ? (uint8_t*)c->hal.dma_cpu(c->hal.ctx, ib_opaque) : NULL;
    if (rc || !ib_cpu) { rdna3_dma_free(c, ib_slot); return rc ? rc : RDNA3_E_UNSUPP; }
    memset(ib_cpu, 0, 256);
    uint32_t* ib = (uint32_t*)ib_cpu;
    uint32_t* ip = ib;
    ip = rdna3_sdma_pkt_write(ip, scratch_gpu, 0xBADC0DEu);
    ip = rdna3_sdma_pkt_fence(ip, fence_gpu, 2u);
    while (((uint32_t)(ip - ib) & 7u) != 0) *ip++ = sdma_pkt_header(SDMA_OP_NOP, 0);
    uint32_t ib_dw = (uint32_t)(ip - ib);

    uint32_t pkt[16];
    uint32_t* p = pkt;
    p = rdna3_sdma_pkt_indirect(p, ib_iova, ib_dw, 0);
    while (((uint32_t)(p - pkt) & 7u) != 0) *p++ = sdma_pkt_header(SDMA_OP_NOP, 0);

    rdna3_sdma_emit_t emit;
    rc = rdna3_sdma_emit_init(&emit, c, sdma, instance);
    if (!rc) rc = rdna3_sdma_ring_emit(&emit, pkt, (uint32_t)(p - pkt));
    if (rc) { rdna3_dma_free(c, ib_slot); return rc; }

    for (uint32_t i = 0; i <= timeout_ms; i++) {
        uint64_t fv = *fence;
        uint32_t sv = *scratch;
        if (fv == 2u && sv == 0xBADC0DEu) {
            if (fence_out) *fence_out = fv;
            rdna3_dma_free(c, ib_slot);
            return RDNA3_OK;
        }
        c->hal.delay_ms(c->hal.ctx, 1);
    }
    rdna3_dma_free(c, ib_slot);
    sdma_note_err(sdma, RDNA3_E_TIMEDOUT);
    return RDNA3_E_TIMEDOUT;
}
