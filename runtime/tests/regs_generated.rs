#[allow(dead_code, non_camel_case_types)]
mod gfx11_regs {
    include!("../../generated/gfx11_regs.rs");
}

fn get_field(val: u32, mask: u32, shift: u32) -> u32 {
    (val & mask) >> shift
}
fn set_field(val: u32, mask: u32, shift: u32, field: u32) -> u32 {
    (val & !mask) | ((field << shift) & mask)
}

#[test]
fn generated_register_offsets_gc_ih_sdma() {
    use gfx11_regs::{gc, ih, sdma};
    assert_eq!(gc::GC_CP_RB0_BASE, 0x1de0);
    assert_eq!(gc::GC_CP_RB0_CNTL, 0x1de1);
    assert_eq!(gc::GC_CP_RB0_WPTR, 0x1df4);
    assert_eq!(gc::GC_CP_RB0_RPTR_ADDR, 0x1de3);
    assert_eq!(gc::GC_GRBM_SOFT_RESET, 0x0da8);
    // byte offset = (ip_base_dword + reg_dword) * 4
    assert_eq!((0u32 + gc::GC_CP_RB0_BASE) * 4, 0x7780);

    assert_eq!(ih::IH_RB_CNTL, 0x0080);
    assert_eq!(ih::IH_RB_BASE, 0x0081);
    assert_eq!(ih::IH_RB_RPTR, 0x0083);
    assert_eq!(ih::IH_RB_WPTR, 0x0084);

    assert_eq!(sdma::SDMA0_QUEUE0_RB_CNTL, 0x0080);
    assert_eq!(sdma::SDMA0_QUEUE0_RB_BASE, 0x0081);
    assert_eq!(sdma::SDMA0_QUEUE0_RB_WPTR, 0x0085);
    assert_eq!(sdma::SDMA1_REG_OFFSET, 0x600);
}

#[test]
fn generated_register_offsets_mmhub_psp_nbio_dcn() {
    use gfx11_regs::{dcn, gmc, mmhub, nbio, psp};
    assert_eq!(mmhub::MMHUB_VM_L2_PROTECTION_FAULT_STATUS, 0x00066C);
    assert_eq!(nbio::BIF_BX0_INTERRUPT_CNTL, 0x00f1);
    assert_eq!(psp::MP0_SMN_C2PMSG_35, 0x0063);
    assert_eq!(psp::MP0_SMN_C2PMSG_81, 0x0091);

    // DCN constants present (function-like macros are C-only; constants must exist)
    assert_eq!(dcn::RDNA3_DCN_BASE_IDX, 2);
    assert_eq!(dcn::RDNA3_DCN_MAX_PIPES, 4);

    // GMC field masks/shifts exist
    assert_eq!(gmc::RDNA3_S_MC_VM_MX_L1_TLB_CNTL__MTYPE, 11);
    assert_eq!(gmc::RDNA3_M_MC_VM_MX_L1_TLB_CNTL__MTYPE, 0x00003800);
}

#[test]
fn bitfield_pack_unpack_round_trip() {
    use gfx11_regs::{gmc, ih, sdma};
    // IH RB_SIZE [5:1]
    let mut v = 0u32;
    v = set_field(v, ih::CNTL_RB_SIZE_MASK, ih::CNTL_RB_SIZE_SHIFT, 8);
    assert_eq!(get_field(v, ih::CNTL_RB_SIZE_MASK, ih::CNTL_RB_SIZE_SHIFT), 8);
    v |= ih::CNTL_RB_ENABLE;
    assert_ne!(v & ih::CNTL_RB_ENABLE, 0);
    assert_eq!(get_field(v, ih::CNTL_RB_SIZE_MASK, ih::CNTL_RB_SIZE_SHIFT), 8);

    // SDMA RB_SIZE
    let mut s = 0u32;
    s = set_field(s, sdma::SDMA_RB_CNTL_RB_SIZE_MASK, sdma::SDMA_RB_CNTL_RB_SIZE_SHIFT, 6);
    assert_eq!(get_field(s, sdma::SDMA_RB_CNTL_RB_SIZE_MASK, sdma::SDMA_RB_CNTL_RB_SIZE_SHIFT), 6);
    s |= 1u32 << sdma::SDMA_RB_CNTL_RB_ENABLE_SHIFT;
    assert_eq!(s & 1, 1);
    assert_eq!(get_field(s, sdma::SDMA_RB_CNTL_RB_SIZE_MASK, sdma::SDMA_RB_CNTL_RB_SIZE_SHIFT), 6);

    // GMC MTYPE round-trip and non-clobber
    let mut g = 0u32;
    g = set_field(g, gmc::RDNA3_M_MC_VM_MX_L1_TLB_CNTL__MTYPE, gmc::RDNA3_S_MC_VM_MX_L1_TLB_CNTL__MTYPE, 3);
    assert_eq!(get_field(g, gmc::RDNA3_M_MC_VM_MX_L1_TLB_CNTL__MTYPE, gmc::RDNA3_S_MC_VM_MX_L1_TLB_CNTL__MTYPE), 3);
    g = set_field(g, gmc::RDNA3_M_MC_VM_MX_L1_TLB_CNTL__ENABLE_L1_TLB, gmc::RDNA3_S_MC_VM_MX_L1_TLB_CNTL__ENABLE_L1_TLB, 1);
    assert_eq!(get_field(g, gmc::RDNA3_M_MC_VM_MX_L1_TLB_CNTL__MTYPE, gmc::RDNA3_S_MC_VM_MX_L1_TLB_CNTL__MTYPE), 3);
    assert_eq!(get_field(g, gmc::RDNA3_M_MC_VM_MX_L1_TLB_CNTL__ENABLE_L1_TLB, gmc::RDNA3_S_MC_VM_MX_L1_TLB_CNTL__ENABLE_L1_TLB), 1);
}

#[test]
fn no_overlap_regressions_key_blocks() {
    use gfx11_regs::{gc, ih, sdma};
    // GC ring regs must be distinct
    let gc_regs = [gc::GC_CP_RB0_BASE, gc::GC_CP_RB0_CNTL, gc::GC_CP_RB0_WPTR, gc::GC_CP_RB0_RPTR_ADDR, gc::GC_CP_RB0_RPTR_ADDR_HI];
    for i in 0..gc_regs.len() {
        for j in (i+1)..gc_regs.len() {
            assert_ne!(gc_regs[i], gc_regs[j], "GC reg collision at {i},{j}");
        }
    }
    // IH
    let ih_regs = [ih::IH_RB_CNTL, ih::IH_RB_BASE, ih::IH_RB_BASE_HI, ih::IH_RB_RPTR, ih::IH_RB_WPTR];
    for i in 0..ih_regs.len() { for j in (i+1)..ih_regs.len() { assert_ne!(ih_regs[i], ih_regs[j]); } }
    // SDMA
    let sdma_regs = [sdma::SDMA0_QUEUE0_RB_CNTL, sdma::SDMA0_QUEUE0_RB_BASE, sdma::SDMA0_QUEUE0_RB_RPTR, sdma::SDMA0_QUEUE0_RB_WPTR, sdma::SDMA0_QUEUE0_DOORBELL];
    for i in 0..sdma_regs.len() { for j in (i+1)..sdma_regs.len() { assert_ne!(sdma_regs[i], sdma_regs[j]); } }
}
