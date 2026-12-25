#include <assert.h>
#include <stdint.h>
#include <stdio.h>

/* Unified source of truth */
#include "generated/gfx11_regs.h"
/* Compatibility shims (prove they work) */
#include "rdna3_regs/gc_regs.h"
#include "rdna3_regs/ih_regs.h"
#include "rdna3_regs/sdma_regs.h"
#include "rdna3_regs/mmhub_regs.h"
#include "rdna3_regs/nbio_regs.h"
#include "rdna3_regs/psp_regs.h"

static void expect_u32(const char *name, uint32_t got, uint32_t want)
{
    if (got != want) {
        fprintf(stderr, "%s: got 0x%08X want 0x%08X\n", name, got, want);
        assert(got == want);
    }
}

static uint32_t reg_byte(uint32_t ip_base_dword, uint32_t reg_dword)
{
    return (ip_base_dword + reg_dword) * 4u;
}

int main(void)
{
    /* --- GC offsets (DWORD indices) --- */
    expect_u32("GC_CP_RB0_BASE", GC_CP_RB0_BASE, 0x1de0u);
    expect_u32("GC_CP_RB0_CNTL", GC_CP_RB0_CNTL, 0x1de1u);
    expect_u32("GC_CP_RB0_WPTR", GC_CP_RB0_WPTR, 0x1df4u);
    expect_u32("GC_CP_RB0_RPTR_ADDR", GC_CP_RB0_RPTR_ADDR, 0x1de3u);
    expect_u32("GC_GRBM_SOFT_RESET", GC_GRBM_SOFT_RESET, 0x0da8u);
    expect_u32("GC_CP_ME_CNTL", GC_CP_ME_CNTL, 0x0803u);
    expect_u32("GC_GRBM_GFX_CNTL", GC_GRBM_GFX_CNTL, 0x0900u);
    expect_u32("GC_CP_RB0_BASE_byte", reg_byte(0, GC_CP_RB0_BASE), 0x7780u);

    /* --- IH offsets --- */
    expect_u32("IH_RB_CNTL", IH_RB_CNTL, 0x0080u);
    expect_u32("IH_RB_BASE", IH_RB_BASE, 0x0081u);
    expect_u32("IH_RB_WPTR", IH_RB_WPTR, 0x0084u);
    expect_u32("IH_RB_RPTR", IH_RB_RPTR, 0x0083u);
    expect_u32("IH_DOORBELL_RPTR", IH_DOORBELL_RPTR, 0x0087u);

    /* --- SDMA offsets --- */
    expect_u32("SDMA0_QUEUE0_RB_CNTL", SDMA0_QUEUE0_RB_CNTL, 0x0080u);
    expect_u32("SDMA0_QUEUE0_RB_BASE", SDMA0_QUEUE0_RB_BASE, 0x0081u);
    expect_u32("SDMA0_QUEUE0_RB_WPTR", SDMA0_QUEUE0_RB_WPTR, 0x0085u);
    expect_u32("SDMA0_QUEUE0_DOORBELL", SDMA0_QUEUE0_DOORBELL, 0x0092u);
    expect_u32("SDMA1_REG_OFFSET", SDMA1_REG_OFFSET, 0x600u);

    /* --- MMHUB/NBIO/PSP representative offsets --- */
    expect_u32("MMHUB_VM_L2_PROTECTION_FAULT_STATUS", MMHUB_VM_L2_PROTECTION_FAULT_STATUS, 0x00066Cu);
    expect_u32("GC_VM_L2_PROTECTION_FAULT_STATUS", GC_VM_L2_PROTECTION_FAULT_STATUS, 0x00066Cu);
    expect_u32("NBIO_BIF_BX0_INTERRUPT_CNTL", BIF_BX0_INTERRUPT_CNTL, 0x00f1u);
    expect_u32("PSP_C2PMSG_35", MP0_SMN_C2PMSG_35, 0x0063u);
    expect_u32("PSP_C2PMSG_81", MP0_SMN_C2PMSG_81, 0x0091u);

    /* --- DCN function-like offsets (pipe 0/1) --- */
    expect_u32("DCN_OTG_CONTROL_p0", RDNA3_DCN_OTG_OTG_CONTROL(0), 0x1b41u);
    expect_u32("DCN_OTG_STATUS_p0", RDNA3_DCN_OTG_OTG_STATUS(0), 0x1b49u);
    expect_u32("DCN_HUBP_SURFACE_CFG_p0", RDNA3_DCN_HUBP_DCSURF_SURFACE_CONFIG(0), 0x05e5u);
    expect_u32("DCN_OTG_CONTROL_p1", RDNA3_DCN_OTG_OTG_CONTROL(1), 0x1b41u + 0x80u);
    expect_u32("DCN_HUBP_SURFACE_CFG_p1", RDNA3_DCN_HUBP_DCSURF_SURFACE_CONFIG(1), 0x05e5u + 0xdcu);

    /* --- Bitfield pack/unpack round trip --- */
    {
        uint32_t v = 0;
        /* IH CNTL: RB_SIZE [5:1], RB_ENABLE bit 0 */
        v = GFX11_SET_FIELD(v, CNTL_RB_SIZE_MASK, CNTL_RB_SIZE_SHIFT, 8u);
        expect_u32("IH_RB_SIZE_set", v, (8u << 1));
        expect_u32("IH_RB_SIZE_get", GFX11_GET_FIELD(v, CNTL_RB_SIZE_MASK, CNTL_RB_SIZE_SHIFT), 8u);
        v |= CNTL_RB_ENABLE;
        expect_u32("IH_RB_ENABLE_get", (v & CNTL_RB_ENABLE) != 0, 1u);
        expect_u32("IH_RB_SIZE_still", GFX11_GET_FIELD(v, CNTL_RB_SIZE_MASK, CNTL_RB_SIZE_SHIFT), 8u);
    }

    {
        uint32_t v = 0;
        /* SDMA RB_CNTL: RB_SIZE bits [5:1], ENABLE shift 0 */
        v = GFX11_SET_FIELD(v, SDMA_RB_CNTL_RB_SIZE_MASK, SDMA_RB_CNTL_RB_SIZE_SHIFT, 6u);
        expect_u32("SDMA_RB_SIZE_get", GFX11_GET_FIELD(v, SDMA_RB_CNTL_RB_SIZE_MASK, SDMA_RB_CNTL_RB_SIZE_SHIFT), 6u);
        v |= (1u << SDMA_RB_CNTL_RB_ENABLE_SHIFT);
        expect_u32("SDMA_RB_ENABLE_bit", (v & 1u), 1u);
        expect_u32("SDMA_RB_SIZE_still", GFX11_GET_FIELD(v, SDMA_RB_CNTL_RB_SIZE_MASK, SDMA_RB_CNTL_RB_SIZE_SHIFT), 6u);
    }

    {
        uint32_t v = 0;
        /* GMC/VM MTYPE field round trip */
        v = GFX11_SET_FIELD(v, RDNA3_M_MC_VM_MX_L1_TLB_CNTL__MTYPE, RDNA3_S_MC_VM_MX_L1_TLB_CNTL__MTYPE, 3u);
        expect_u32("MTYPE_get", GFX11_GET_FIELD(v, RDNA3_M_MC_VM_MX_L1_TLB_CNTL__MTYPE, RDNA3_S_MC_VM_MX_L1_TLB_CNTL__MTYPE), 3u);
        v = GFX11_SET_FIELD(v, RDNA3_M_MC_VM_MX_L1_TLB_CNTL__ENABLE_L1_TLB, RDNA3_S_MC_VM_MX_L1_TLB_CNTL__ENABLE_L1_TLB, 1u);
        expect_u32("MTYPE_still", GFX11_GET_FIELD(v, RDNA3_M_MC_VM_MX_L1_TLB_CNTL__MTYPE, RDNA3_S_MC_VM_MX_L1_TLB_CNTL__MTYPE), 3u);
    }

    /* --- No-overlap sanity for key unique offsets within a block --- */
    assert(GC_CP_RB0_BASE != GC_CP_RB0_CNTL);
    assert(GC_CP_RB0_CNTL != GC_CP_RB0_WPTR);
    assert(GC_CP_RB0_WPTR != GC_CP_RB0_RPTR_ADDR);
    assert(IH_RB_CNTL != IH_RB_BASE);
    assert(IH_RB_BASE != IH_RB_RPTR);
    assert(IH_RB_RPTR != IH_RB_WPTR);
    assert(SDMA0_QUEUE0_RB_CNTL != SDMA0_QUEUE0_RB_BASE);
    assert(SDMA0_QUEUE0_RB_BASE != SDMA0_QUEUE0_RB_WPTR);
    assert(SDMA0_QUEUE0_RB_WPTR != SDMA0_QUEUE0_RB_RPTR);

    puts("regs: OK");
    return 0;
}
