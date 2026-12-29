/* GFX11/RDNA3 unified register + PM4 definitions (deterministic).
 * Generated/maintained by tools/gen_regs.py -- single source of truth inventory.
 * Sources: in-repo C register headers + PM4 encoding from runtime/src/pm4.rs.
 * Compatibility: per-block headers in include/rdna3_regs/ and driver dirs are shims.
 */
#ifndef GFX11_REGS_H
#define GFX11_REGS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Generic bitfield helpers (mask/shift style: FIELD_MASK / FIELD_SHIFT). */
#ifndef GFX11_GET_FIELD
#define GFX11_GET_FIELD(val, field_mask, field_shift) (((uint32_t)(val) & (uint32_t)(field_mask)) >> (uint32_t)(field_shift))
#endif
#ifndef GFX11_SET_FIELD
#define GFX11_SET_FIELD(val, field_mask, field_shift, field_val) (((uint32_t)(val) & ~(uint32_t)(field_mask)) | (((uint32_t)(field_val) << (uint32_t)(field_shift)) & (uint32_t)(field_mask)))
#endif
/* Backward-compatible alias used by some existing headers. */
#ifndef REG_GET_FIELD
#define REG_GET_FIELD(reg, field) (((reg) & (field ## _MASK)) >> (field ## _SHIFT))
#endif
#ifndef REG_SET_FIELD
#define REG_SET_FIELD(reg, field, val) ((reg) = (((reg) & ~(field ## _MASK)) | (((val) << (field ## _SHIFT)) & (field ## _MASK))))
#endif

/* ------------------------------------------------------------------ */
/* PM4 (GFX11 type-3)                                                  */
/* ------------------------------------------------------------------ */
#define PKT3_TYPE_SHIFT        30u
#define PKT3_COUNT_SHIFT       16u
#define PKT3_OPCODE_SHIFT      8u
#define PKT3_SHADER_TYPE_SHIFT 1u
#define PKT3_PREDICATE_SHIFT   0u
#define PKT3_TYPE_MASK         (3u << PKT3_TYPE_SHIFT)
#define PKT3_COUNT_MASK        (0x3FFFu << PKT3_COUNT_SHIFT)
#define PKT3_OPCODE_MASK       (0xFFu << PKT3_OPCODE_SHIFT)
#define PM4_SH_REG_BASE        0x2C00u
#define PM4_SH_REG_END         0x3000u
#define PM4_UCONFIG_REG_BASE   0xC000u
#define PM4_UCONFIG_REG_END    0xD000u
#define PM4_WRITE_DATA_DST_MEM 5u
#define PKT3_NOP                         0x10u
#define PKT3_SET_BASE                    0x11u
#define PKT3_CLEAR_STATE                 0x12u
#define PKT3_INDEX_BUFFER_SIZE           0x13u
#define PKT3_DISPATCH_DIRECT             0x15u
#define PKT3_DISPATCH_INDIRECT           0x16u
#define PKT3_INDIRECT_BUFFER_END         0x17u
#define PKT3_ATOMIC_GDS                  0x1Du
#define PKT3_OCCLUSION_QUERY             0x1Fu
#define PKT3_SET_PREDICATION             0x20u
#define PKT3_REG_RMW                     0x21u
#define PKT3_COND_EXEC                   0x22u
#define PKT3_PRED_EXEC                   0x23u
#define PKT3_DRAW_INDIRECT               0x24u
#define PKT3_DRAW_INDEX_INDIRECT         0x25u
#define PKT3_INDEX_BASE                  0x26u
#define PKT3_DRAW_INDEX_2                0x27u
#define PKT3_CONTEXT_CONTROL             0x28u
#define PKT3_DRAW_INDEX_OFFSET_2         0x29u
#define PKT3_INDEX_TYPE                  0x2Au
#define PKT3_DRAW_INDEX_INDIRECT_MULTI   0x2Cu
#define PKT3_DRAW_INDEX_AUTO             0x2Du
#define PKT3_NUM_INSTANCES               0x2Fu
#define PKT3_DRAW_INDEX_MULTI_AUTO       0x30u
#define PKT3_INDIRECT_BUFFER_PRIV        0x32u
#define PKT3_INDIRECT_BUFFER_CIK         0x33u
#define PKT3_STRMOUT_BUFFER_UPDATE       0x34u
#define PKT3_DRAW_INDEX_OFFSET           0x35u
#define PKT3_DRAW_INDEX                  0x36u
#define PKT3_WRITE_DATA                  0x37u
#define PKT3_DRAW_INDEX_INDIRECT_COUNT_MULTI 0x38u
#define PKT3_COND_WRITE                  0x45u
#define PKT3_EVENT_WRITE                 0x46u
#define PKT3_EVENT_WRITE_EOP             0x47u
#define PKT3_RELEASE_MEM                 0x49u
#define PKT3_DMA_DATA                    0x50u
#define PKT3_ACQUIRE_MEM                 0x58u
#define PKT3_SET_UCONFIG_REG             0x79u
#define PKT3_WAIT_REG_MEM                0x3Cu
#define PKT3_INDIRECT_BUFFER             0x3Fu
#define PKT3_COPY_DATA                   0x40u
#define PKT3_PFP_SYNC_ME                 0x42u
#define PKT3_SURFACE_SYNC                0x43u
#define PKT3_SET_SH_REG                  0x76u
#define PKT3_SET_CONTEXT_REG             0x69u

static inline uint32_t pkt3_type3(uint8_t opcode, uint32_t body_dwords)
{
    return (3u << PKT3_TYPE_SHIFT) | (((body_dwords - 1u) & 0x3FFFu) << PKT3_COUNT_SHIFT) | ((uint32_t)opcode << PKT3_OPCODE_SHIFT);
}
static inline uint32_t pkt3_type(uint32_t header) { return (header >> PKT3_TYPE_SHIFT) & 0x3u; }
static inline uint32_t pkt3_count(uint32_t header) { return ((header >> PKT3_COUNT_SHIFT) & 0x3FFFu) + 1u; }
static inline uint32_t pkt3_opcode(uint32_t header) { return (header >> PKT3_OPCODE_SHIFT) & 0xFFu; }
static inline uint32_t pkt3_shader_type(uint32_t header) { return (header >> PKT3_SHADER_TYPE_SHIFT) & 0x1u; }
static inline uint32_t pkt3_predicate(uint32_t header) { return (header >> PKT3_PREDICATE_SHIFT) & 0x1u; }
static inline uint32_t pkt3_nop_header(uint32_t body_dwords) { return pkt3_type3(PKT3_NOP, body_dwords); }
static inline uint32_t pkt3_set_sh_reg_header(uint32_t body_dwords) { return pkt3_type3(PKT3_SET_SH_REG, body_dwords); }
static inline uint32_t pkt3_set_uconfig_reg_header(uint32_t body_dwords) { return pkt3_type3(PKT3_SET_UCONFIG_REG, body_dwords); }
static inline uint32_t pkt3_dispatch_direct_header(void) { return pkt3_type3(PKT3_DISPATCH_DIRECT, 4u); }
static inline uint32_t pkt3_dispatch_indirect_header(void) { return pkt3_type3(PKT3_DISPATCH_INDIRECT, 4u); }
static inline uint32_t pkt3_write_data_header(uint32_t data_dwords) { return pkt3_type3(PKT3_WRITE_DATA, 3u + data_dwords); }
static inline uint32_t pkt3_acquire_mem_header(void) { return pkt3_type3(PKT3_ACQUIRE_MEM, 7u); }
static inline uint32_t pkt3_release_mem_header(void) { return pkt3_type3(PKT3_RELEASE_MEM, 7u); }
static inline uint32_t pkt3_indirect_buffer_header(void) { return pkt3_type3(PKT3_INDIRECT_BUFFER, 3u); }
static inline uint32_t pkt3_context_control_header(void) { return pkt3_type3(PKT3_CONTEXT_CONTROL, 2u); }
static inline uint32_t pkt3_pfp_sync_me_header(void) { return pkt3_type3(PKT3_PFP_SYNC_ME, 1u); }
static inline uint32_t pkt3_event_write_eop_header(void) { return pkt3_type3(PKT3_EVENT_WRITE_EOP, 7u); }
static inline uint32_t pkt3_wait_reg_mem_header(void) { return pkt3_type3(PKT3_WAIT_REG_MEM, 6u); }
static inline uint32_t pkt3_copy_data_header(void) { return pkt3_type3(PKT3_COPY_DATA, 5u); }
static inline uint32_t pm4_sh_reg_offset(uint32_t reg_byte_offset) { return (reg_byte_offset - PM4_SH_REG_BASE) >> 2; }
static inline uint32_t pm4_uconfig_reg_offset(uint32_t reg_byte_offset) { return (reg_byte_offset - PM4_UCONFIG_REG_BASE) >> 2; }
static inline uint32_t pm4_write_data_dw1(void) { return (PM4_WRITE_DATA_DST_MEM << 8) | (1u << 20); }
static inline uint32_t pm4_release_mem_dw1(uint32_t event_type, uint32_t data_sel, uint32_t int_sel, uint32_t dst_sel) { return (event_type & 0x3Fu) | ((0u & 0xFu) << 8) | ((data_sel & 0x3u) << 29) | ((int_sel & 0x3u) << 24) | ((dst_sel & 0x3u) << 16); }
static inline uint32_t pm4_event_write_eop_dw1(uint32_t event_index, uint32_t data_sel, uint32_t int_sel) { return (event_index & 0xFu) | ((int_sel & 0x3u) << 24) | ((data_sel & 0x3u) << 29); }
static inline uint32_t pm4_wait_reg_mem_dw1(uint32_t engine, uint32_t func, uint32_t poll_interval) { return (func & 0x7u) | ((engine & 0x3u) << 8) | ((poll_interval & 0xFFFFu) << 16); }
static inline uint32_t pm4_copy_data_dw1(uint32_t src_sel, uint32_t dst_sel) { return (src_sel & 0xFu) | ((dst_sel & 0xFu) << 8) | (2u << 20); }
static inline uint32_t pm4_indirect_buffer_dw3(uint32_t size_dw, uint32_t vmid) { return (size_dw & ((1u << 20) - 1u)) | (vmid << 24); }

/* ------------------------------------------------------------------ */
/* GC (GFX11) */
/* Source: tools/regdefs/gc_regs.h */
/* ------------------------------------------------------------------ */
/**
 * GFX11/RDNA3 GC register definitions
 * Generated by tools/gen_regs.py from Linux kernel headers and Mesa JSON
 *
 * Use REG_GET_FIELD(val, reg, field) and REG_SET_FIELD(orig, reg, field, val) macros
 */

#ifndef RDNA3_GC_REGS_H
#define RDNA3_GC_REGS_H

#include <stdint.h>


/*----------------------------------------------------------------------
 * Register bit field masks
 *---------------------------------------------------------------------*/


/* GC 11.0.0 register offsets (dword indices from IP base) */
/* Byte offset in MMIO BAR: (ip_base_segments[ip_id][instance][base_idx] + offset_dw) * 4 */

/* CP registers (BASE_IDX 0) */
#define GC_CP_RB_WPTR_DELAY           0x0f61u
#define GC_CP_RB0_BASE                0x1de0u
#define GC_CP_RB0_CNTL                0x1de1u
#define GC_CP_RB0_RPTR_ADDR           0x1de3u
#define GC_CP_RB0_RPTR_ADDR_HI        0x1de4u
#define GC_CP_DEVICE_ID               0x1debu
#define GC_CP_RB_VMID                 0x1df1u
#define GC_CP_RB0_WPTR                0x1df4u
#define GC_CP_RB0_WPTR_HI             0x1df5u
#define GC_CP_RB_DOORBELL_RANGE_LOWER 0x1dfau
#define GC_CP_RB_DOORBELL_RANGE_UPPER 0x1dfbu
#define GC_CP_MAX_CONTEXT             0x1e4eu
#define GC_CP_RB_BASE_HI              0x1e51u
#define GC_CP_RB_WPTR_POLL_ADDR_LO    0x1e8bu
#define GC_CP_RB_WPTR_POLL_ADDR_HI    0x1e8cu
#define GC_CP_RB_DOORBELL_CONTROL     0x1e8du
#define GC_CP_RB_ACTIVE               0x1f40u
#define GC_CP_STAT                    0x0f40u
#define GC_GRBM_SOFT_RESET            0x0da8u

/* CP registers (BASE_IDX 1) */
#define GC_CP_MEC_CNTL                0x0802u
#define GC_CP_ME_CNTL                 0x0803u
#define GC_GRBM_GFX_CNTL              0x0900u
#define GC_RLC_GPM_UCODE_ADDR         0x5b60u
#define GC_RLC_GPM_UCODE_DATA         0x5b61u

/* PFP/ME RS64 direct load */
#define GC_CP_PFP_PRGRM_CNTR_START      0x1e44u
#define GC_CP_ME_PRGRM_CNTR_START       0x1e45u
#define GC_CP_PFP_PRGRM_CNTR_START_HI   0x1e59u
#define GC_CP_ME_PRGRM_CNTR_START_HI    0x1e79u

/* IC registers */
#define GC_CP_PFP_IC_BASE_LO          0x5840u
#define GC_CP_ME_IC_BASE_LO           0x5844u
#define GC_CP_CPC_IC_BASE_LO          0x584cu
#define IC_HI                              1u
#define IC_CNTL                            2u
#define IC_OP                              3u
#define GC_CP_GFX_RS64_DC_BASE0_LO         0x5863u
#define GC_CP_GFX_RS64_DC_BASE1_LO         0x5864u
#define GC_CP_GFX_RS64_DC_BASE0_HI         0x5865u
#define GC_CP_GFX_RS64_DC_BASE1_HI         0x5866u
#define GC_CP_MEC_MDBASE_LO                0x5870u
#define GC_CP_MEC_MDBASE_HI                0x5871u

#define IC_BASE_CNTL_CLEAR          0x0380000Fu /* VMID, EXE_DISABLE, CACHE_POLICY */
#define DC_BASE_CNTL_CLEAR          0x0300000Fu /* VMID, CACHE_POLICY */
#define IC_OP_INVALIDATE            0x00000001u
#define IC_OP_INVALIDATE_COMPLETE   0x00000002u
#define IC_OP_PRIME                 0x00000010u
#define IC_OP_PRIMED                0x00000020u
#define DC_OP_INVALIDATE            0x00000001u
#define DC_OP_INVALIDATE_COMPLETE   0x00000002u

#define CP_ME_CNTL__PFP_PIPE0_RESET_MASK 0x00040000u
#define CP_ME_CNTL__ME_PIPE0_RESET_MASK  0x00100000u
#define CP_ME_CNTL__PFP_RESET_BOTH_MASK  0x000C0000u
#define CP_ME_CNTL__ME_RESET_BOTH_MASK   0x00300000u

#define MEC_RS64_INVALIDATE_ICACHE  0x00000010u
#define MEC_RS64_PIPE_RESET_ALL     0x000F0000u
#define MEC_RS64_PIPE_ACTIVE_ALL    0x3C000000u
#define MEC_RS64_HALT               0x40000000u

#define GFX11_MEC_PIPES             4u
#define RS64_ALIGN                  0x10000u    /* amdgpu allocates CP firmware 64 KB aligned */
#define RLCG_UCODE_LOADING_START_ADDRESS 0x2000u

/* RLC registers (BASE_IDX 1) */
#define GC_RLC_GPU_IOV_F32_CNTL    0x5b46u
#define GC_RLC_GPU_IOV_UCODE_ADDR  0x5b48u
#define GC_RLC_GPU_IOV_UCODE_DATA  0x5b49u
#define GC_RLC_LX6_DRAM_ADDR       0x5b68u
#define GC_RLC_LX6_DRAM_DATA       0x5b69u
#define GC_RLC_LX6_IRAM_ADDR       0x5b6au
#define GC_RLC_LX6_IRAM_DATA       0x5b6bu
#define GC_RLC_PACE_UCODE_ADDR     0x5b6cu
#define GC_RLC_PACE_UCODE_DATA     0x5b6du
#define GC_RLC_CNTL                0x4c00u
#define GC_RLC_PG_CNTL             0x4c43u
#define GC_RLC_GPM_THREAD_ENABLE   0x4c45u
#define GC_RLC_CGCG_CGLS_CTRL      0x4c49u
#define GC_RLC_LX6_CNTL            0x4d80u

#define GC_RLC_CSIB_ADDR_LO        0x4c5du
#define GC_RLC_CSIB_ADDR_HI        0x4c5eu
#define GC_RLC_CSIB_LENGTH         0x4c5fu

#define RLC_CNTL_ENABLE_F32            0x00000001u
#define RLC_PG_CNTL_SMU_HANDSHAKE_OFF  0x00800000u
#define RLC_GPM_THREAD1_ENABLE         0x00000002u
#define RLC_LX6_BRESET                 0x00000001u
#define RLC_LX6_PDEBUG_ENABLE          0x00000004u
#define RLC_IOV_F32_ENABLE             0x00000001u

/* CP_RB0_CNTL */
#define CP_RB0_CNTL_RB_BUFSZ_MASK  0x0000003Fu
#define CP_RB0_CNTL_RB_BLKSZ_SHIFT 8u
#define CP_RB0_CNTL_RB_BLKSZ_MASK  0x00003F00u
#define CP_RB0_CNTL_KMD_QUEUE      0x20000000u

/* CP_RB_DOORBELL_CONTROL / RANGE */
#define CP_RB_DOORBELL_CONTROL__DOORBELL_OFFSET_MASK  0x0FFFFFFCu
#define CP_RB_DOORBELL_CONTROL__DOORBELL_EN_MASK      0x40000000u
#define CP_RB_DOORBELL_RANGE_LOWER__MASK              0x00000FFCu
#define CP_RB_DOORBELL_RANGE_UPPER__MASK              0x00000FFCu

/* CP_ME_CNTL / CP_MEC_CNTL */
#define CP_ME_CNTL__PFP_HALT_MASK   0x04000000u
#define CP_ME_CNTL__ME_HALT_MASK    0x10000000u
#define CP_MEC_CNTL__MEC_ME2_HALT_MASK 0x10000000u
#define CP_MEC_CNTL__MEC_ME1_HALT_MASK 0x40000000u

/* GRBM_GFX_CNTL */
#define GRBM_GFX_CNTL__PIPEID_MASK  0x00000003u

/* CP_RB0_RPTR_ADDR_HI */
#define CP_RB0_RPTR_ADDR_HI__RB_RPTR_ADDR_HI_MASK 0x0000FFFFu

/* GRBM_SOFT_RESET: SOFT_RESET_CP | _GFX | _CPF | _CPC | _CPG */
#define GRBM_SOFT_RESET_GFX_CP     0x000F0001u

#define GFX11_MAX_HW_CONTEXTS      8u

/* IMU registers (BASE_IDX 1) */
#define IMU_C2PMSG_16           0x4010u
#define IMU_C2PMSG_ACCESS_CTRL0 0x4040u
#define IMU_C2PMSG_ACCESS_CTRL1 0x4041u
#define IMU_SCRATCH_10          0x4072u
#define IMU_CORE_CTRL           0x40b6u
#define IMU_GFX_RESET_CTRL      0x40bcu
#define IMU_D_RAM_ADDR          0x40fcu
#define IMU_D_RAM_DATA          0x40fdu
#define IMU_I_RAM_ADDR          0x5f90u
#define IMU_I_RAM_DATA          0x5f91u
#define CPG_PSP_DEBUG_REG       0x5c10u
#define CPC_PSP_DEBUG_REG       0x5c11u
#define PSP_DEBUG_GPA_OVERRIDE  0x8u
#define IMU_RESET_DONE          0x1fu
#define IMU_START_TIMEOUT_MS    1000u

/* NBIF registers (from ossys_6_0_0) */
#define IH_RB_CNTL             0x0080u
#define IH_RB_BASE             0x0081u
#define IH_RB_BASE_HI          0x0082u
#define IH_RB_RPTR             0x0083u
#define IH_RB_WPTR             0x0084u
#define IH_RB_WPTR_ADDR_HI     0x0085u
#define IH_RB_WPTR_ADDR_LO     0x0086u
#define IH_DOORBELL_RPTR       0x0087u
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
#define CNTL_MC_SPACE_SHIFT     28u
#define CNTL_MC_SPACE_MASK      0x70000000u
#define CNTL_WPTR_OVERFLOW_CLR  (1u << 31)

#define MC_SPACE_BUS            2u   /* system memory, bus address */
#define MC_SPACE_GPU            4u   /* GPU virtual address (VMID 0 / GART) */

#define WPTR_RB_OVERFLOW        (1u << 0)

#define CHICKEN_MC_SPACE_GPA    (1u << 4)

/* VM_L2_PROTECTION_FAULT_STATUS */
#define GC_VM_L2_PROTECTION_FAULT_STATUS     0x00066Cu
#define MMHUB_VM_L2_PROTECTION_FAULT_STATUS  0x00066Cu
#define VM_L2_PROTECTION_FAULT_STATUS_W1C    0xFFFFFFFFu

/* NBIF registers */
#define BIF_BX0_INTERRUPT_CNTL  0x00f1u
#define BIF_BX0_INTERRUPT_CNTL2 0x00f2u
#define NBIF_BASE_IDX           2u
#define INTCNTL_DUMMY_RD_OVERRIDE (1u << 0)
#define INTCNTL_REQ_NONSNOOP_EN   (1u << 3)

/* SDMA registers (from sdma_6_0_0) */





#define CACHE_READ_POLICY_L2_DEFAULT          2u
#define CACHE_WRITE_POLICY_L2_DEFAULT         3u

#define GRBM_SOFT_RESET_DW 0x0da8u
#define GRBM_SOFT_RESET_SDMA0_MASK 0x00800000u
#define GRBM_SOFT_RESET_SDMA1_MASK 0x01000000u



/* SDMA field masks */



/* PM4 packet opcodes */

/*----------------------------------------------------------------------
 * Bit field mask macros (generated from Linux sh_mask.h patterns)
 *---------------------------------------------------------------------*/









/*----------------------------------------------------------------------
 * Helper inline functions for register access
 *---------------------------------------------------------------------*/

/* Byte offset calculation for a register given its BASE_IDX and dword offset */
static inline uint32_t reg_byte_offset(uint32_t ip_base_segment, uint32_t offset_dw)
{
    return (ip_base_segment + offset_dw) * 4u;
}

/* Read a 32-bit register value from MMIO BAR */

#endif /* RDNA3_GC_REGS_H */

/* ------------------------------------------------------------------ */
/* IH v6 (OSSSYS) */
/* Source: tools/regdefs/ih_regs.h */
/* ------------------------------------------------------------------ */
/**
 * GFX11/RDNA3 IH (Interrupt Handler) v6 register definitions
 * Generated by tools/gen_regs.py from Linux kernel headers and Mesa JSON
 */

#ifndef RDNA3_IH_REGS_H
#define RDNA3_IH_REGS_H

#include <stdint.h>

/* OSSSYS (IH) register offsets (dword indices from OSSSYS BASE_IDX) */
/* Byte offset in MMIO BAR: (ip_base_segments[ip_id][instance][base_idx] + offset_dw) * 4 */

/* Ring 0 registers */

/* Ring 1 (retry page faults) registers */

/* Chip-level registers */

/* Door bell masks */

/* Control bit masks */




/* VM_L2_PROTECTION_FAULT_STATUS */

/*----------------------------------------------------------------------
 * IH ring register groups
 *---------------------------------------------------------------------*/

/* IH byte offset calculation */
static inline uint32_t ih_byte_offset(uint32_t ip_base_segment, uint32_t offset_dw)
{
    return (ip_base_segment + offset_dw) * 4u;
}

/* Read a 32-bit IH register */
static inline uint32_t ih_read_volatile(uint8_t *mmio_base, uint32_t ip_base_segment,
                                        uint32_t offset_dw)
{
    uint32_t off = ih_byte_offset(ip_base_segment, offset_dw);
    return *(uint32_t volatile *)(mmio_base + off);
}

/* Write a 32-bit IH register */
static inline void ih_write_volatile(uint8_t *mmio_base, uint32_t ip_base_segment,
                                     uint32_t offset_dw, uint32_t val)
{
    uint32_t off = ih_byte_offset(ip_base_segment, offset_dw);
    *(uint32_t volatile *)(mmio_base + off) = val;
}

/* IH RMW helper */
static inline void ih_rmw_volatile(uint8_t *mmio_base, uint32_t ip_base_segment,
                                   uint32_t offset_dw, uint32_t clear, uint32_t set)
{
    uint32_t val = ih_read_volatile(mmio_base, ip_base_segment, offset_dw);
    val = (val & ~clear) | set;
    ih_write_volatile(mmio_base, ip_base_segment, offset_dw, val);
}

/* Enable ring 0 */

#endif /* RDNA3_IH_REGS_H */

/* ------------------------------------------------------------------ */
/* MMHUB */
/* Source: tools/regdefs/mmhub_regs.h */
/* ------------------------------------------------------------------ */
/**
 * GFX11/RDNA3 MMHub (MMHub VM) register definitions
 * Generated by tools/gen_regs.py from Linux kernel headers and Mesa JSON
 */

#ifndef RDNA3_MMHUB_REGS_H
#define RDNA3_MMHUB_REGS_H

#include <stdint.h>

/* MMHub 3.0.0 register offsets (dword indices from MMHub BASE_IDX) */
/* Byte offset in MMIO BAR: (ip_base_segments[ip_id][instance][base_idx] + offset_dw) * 4 */

/* VM L2 protection fault status */

/* MMHub general registers ( offsets may vary by revision) */
/* Placeholder - specific MMHub registers are ASIC revision dependent */

/*----------------------------------------------------------------------
 * Helper inline functions for MMHub register access
 *---------------------------------------------------------------------*/

/* MMHub byte offset calculation */
static inline uint32_t mmhub_byte_offset(uint32_t ip_base_segment, uint32_t offset_dw)
{
    return (ip_base_segment + offset_dw) * 4u;
}

/* Read a 32-bit MMHub register */
static inline uint32_t mmhub_read_volatile(uint8_t *mmio_base, uint32_t ip_base_segment,
                                           uint32_t offset_dw)
{
    uint32_t off = mmhub_byte_offset(ip_base_segment, offset_dw);
    return *(uint32_t volatile *)(mmio_base + off);
}

/* Write a 32-bit MMHub register */
static inline void mmhub_write_volatile(uint8_t *mmio_base, uint32_t ip_base_segment,
                                        uint32_t offset_dw, uint32_t val)
{
    uint32_t off = mmhub_byte_offset(ip_base_segment, offset_dw);
    *(uint32_t volatile *)(mmio_base + off) = val;
}

/* MMHub RMW helper */
static inline void mmhub_rmw_volatile(uint8_t *mmio_base, uint32_t ip_base_segment,
                                      uint32_t offset_dw, uint32_t clear, uint32_t set)
{
    uint32_t val = mmhub_read_volatile(mmio_base, ip_base_segment, offset_dw);
    val = (val & ~clear) | set;
    mmhub_write_volatile(mmio_base, ip_base_segment, offset_dw, val);
}

/* Read/clear VM L2 protection fault status */
static inline uint32_t mmhub_read_fault_status_volatile(uint8_t *mmio_base,
                                                       uint32_t ip_base_segment)
{
    uint32_t off = mmhub_byte_offset(ip_base_segment, MMHUB_VM_L2_PROTECTION_FAULT_STATUS);
    return *(uint32_t volatile *)(mmio_base + off);
}

static inline void mmhub_clear_fault_status_volatile(uint8_t *mmio_base, uint32_t ip_base_segment)
{
    uint32_t off = mmhub_byte_offset(ip_base_segment, MMHUB_VM_L2_PROTECTION_FAULT_STATUS);
    *(uint32_t volatile *)(mmio_base + off) = VM_L2_PROTECTION_FAULT_STATUS_W1C;
}

/*----------------------------------------------------------------------
 * End of mmhub_regs.h
 *---------------------------------------------------------------------*/

#endif /* RDNA3_MMHUB_REGS_H */

/* ------------------------------------------------------------------ */
/* NBIO */
/* Source: tools/regdefs/nbio_regs.h */
/* ------------------------------------------------------------------ */
/**
 * GFX11/RDNA3 NBIO (NBIF/PHY) register definitions
 * Generated by tools/gen_regs.py from Linux kernel headers and Mesa JSON
 */

#ifndef RDNA3_NBIO_REGS_H
#define RDNA3_NBIO_REGS_H

#include <stdint.h>

/* NBIO 4.3.0 register offsets (dword indices from NBIF BASE_IDX) */
/* Byte offset in MMIO BAR: (ip_base_segments[ip_id][instance][base_idx] + offset_dw) * 4 */

/* BIF_BX0 registers (BASE_IDX 2) */


/* Interrupt control masks */

/*----------------------------------------------------------------------
 * Helper inline functions for NBIO register access
 *---------------------------------------------------------------------*/

/* NBIO byte offset calculation */
static inline uint32_t nbio_byte_offset(uint32_t ip_base_segment, uint32_t offset_dw)
{
    return (ip_base_segment + offset_dw) * 4u;
}

/* Read a 32-bit NBIO register */
static inline uint32_t nbio_read_volatile(uint8_t *mmio_base, uint32_t ip_base_segment,
                                          uint32_t offset_dw)
{
    uint32_t off = nbio_byte_offset(ip_base_segment, offset_dw);
    return *(uint32_t volatile *)(mmio_base + off);
}

/* Write a 32-bit NBIO register */
static inline void nbio_write_volatile(uint8_t *mmio_base, uint32_t ip_base_segment,
                                       uint32_t offset_dw, uint32_t val)
{
    uint32_t off = nbio_byte_offset(ip_base_segment, offset_dw);
    *(uint32_t volatile *)(mmio_base + off) = val;
}

/* NBIO RMW helper */
static inline void nbio_rmw_volatile(uint8_t *mmio_base, uint32_t ip_base_segment,
                                     uint32_t offset_dw, uint32_t clear, uint32_t set)
{
    uint32_t val = nbio_read_volatile(mmio_base, ip_base_segment, offset_dw);
    val = (val & ~clear) | set;
    nbio_write_volatile(mmio_base, ip_base_segment, offset_dw, val);
}

/* Set dummy read override */

#endif /* RDNA3_NBIO_REGS_H */

/* ------------------------------------------------------------------ */
/* PSP/MP0 */
/* Source: tools/regdefs/psp_regs.h */
/* ------------------------------------------------------------------ */
/**
 * GFX11/RDNA3 PSP (MP0/secure) register definitions
 * Generated by tools/gen_regs.py from Linux kernel headers and Mesa JSON
 * Based on mp_13_0_0_offset.h and mp_13_0_0_sh_mask.h
 */

#ifndef RDNA3_PSP_REGS_H
#define RDNA3_PSP_REGS_H

#include <stdint.h>

/* MP0 (PSP) register offsets (dword indices from MP0 BASE_IDX) */
/* These are SMN (System Management) register offsets */
/* Byte offset in MMIO BAR: (ip_base_segments[ip_id][instance][base_idx] + offset_dw) * 4 */

/* C2PMSG (Command to PSP) registers */
#define MP0_SMN_C2PMSG_35  0x0063u   /* command / bootloader status (bit 31 = ready) */
#define MP0_SMN_C2PMSG_36  0x0064u   /* firmware address >> 20 */
#define MP0_SMN_C2PMSG_58  0x007au   /* SOS firmware version */
#define MP0_SMN_C2PMSG_81  0x0091u   /* SOS sign of life (non-zero = running) */

/* PSP ring registers */
#define MP0_SMN_C2PMSG_64  0x0080u /* ring doorbell / command */
#define MP0_SMN_C2PMSG_67  0x0083u /* ring write pointer */
#define MP0_SMN_C2PMSG_69  0x0085u /* ring base lo */
#define MP0_SMN_C2PMSG_70  0x0086u /* ring base hi */
#define MP0_SMN_C2PMSG_71  0x0087u /* ring size */

/* PSP command definitions */
#define RDNA3_PSP_BL__LOAD_SOSDRV  0x20000u
#define RDNA3_PSP_FW_ALIGN         (1u << 20)   /* C2PMSG_36 carries addr >> 20 */
#define RDNA3_PSP_BOOT_DELAY_MS    20u
#define RDNA3_PSP_POLL_MS          1000u
#define RDNA3_PSP_SOS_POLL_MS      2000u

/* PSP ring types */
#define RDNA3_PSP_RING_TYPE_KM   2u
#define RDNA3_PSP_GFX_FLAG_RESP  0x80000000u
#define RDNA3_PSP_GFX_STATUS_MASK 0x0000FFFFu
#define RDNA3_PSP_GFX_RESP_MASK  (RDNA3_PSP_GFX_FLAG_RESP | RDNA3_PSP_GFX_STATUS_MASK)

/* PSP GFX command IDs */


/* PSP firmware types */

/*----------------------------------------------------------------------
 * PSP register helper macros (from sh_mask.h patterns)
 *---------------------------------------------------------------------*/

#define RDNA3_MP0_SMN_C2PMSG_35_VAL(v)    ((v) << 0)
#define RDNA3_MP0_SMN_C2PMSG_36_VAL(v)    ((v) << 0)
#define RDNA3_MP0_SMN_C2PMSG_58_VAL(v)    ((v) & 0xFFFFu)
#define RDNA3_MP0_SMN_C2PMSG_81_VAL(v)    ((v) & 0xFFFFu) /* non-zero = running */

/* Bit definitions from C2PMSG_81 */
#define PSP_STATUS_SOS_ALIVE (1u << 31)
#define PSP_STATUS_MASK      0x0000FFFFu

/*----------------------------------------------------------------------
 * Helper inline functions for PSP register access
 *---------------------------------------------------------------------*/

/* PSP byte offset calculation */
static inline uint32_t psp_byte_offset(uint32_t ip_base_segment, uint32_t offset_dw)
{
    return (ip_base_segment + offset_dw) * 4u;
}

#endif /* RDNA3_PSP_REGS_H */

/* ------------------------------------------------------------------ */
/* SDMA 6.x */
/* Source: tools/regdefs/sdma_regs.h */
/* ------------------------------------------------------------------ */
/**
 * GFX11/RDNA3 SDMA v6.0 register definitions
 * Generated by tools/gen_regs.py from Linux kernel headers and Mesa JSON
 */

#ifndef RDNA3_SDMA_REGS_H
#define RDNA3_SDMA_REGS_H

#include <stdint.h>

/* SDMA register offsets (dword indices from GC BASE_IDX) */
/* Byte offset in MMIO BAR: (ip_base_segments[ip_id][instance][base_idx] + offset_dw) * 4 */

/* SDMA0 registers (instance 0, BASE_IDX 0) */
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

/* SDMA field masks */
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

#define SDMA_UTCL1_CNTL_RESP_MODE_SHIFT       9u
#define SDMA_UTCL1_CNTL_REDO_DELAY_SHIFT      0u

#define SDMA_UTCL1_PAGE_RD_L2_POLICY_SHIFT    12u
#define SDMA_UTCL1_PAGE_WR_L2_POLICY_SHIFT    14u


/* SDMA opcodes */
#define SDMA_OP_NOP          0u
#define SDMA_OP_COPY         1u
#define SDMA_OP_WRITE        2u
#define SDMA_OP_INDIRECT     4u
#define SDMA_OP_FENCE        5u
#define SDMA_OP_TRAP         6u
#define SDMA_OP_POLL_REGMEM  8u
#define SDMA_OP_COND_EXE     9u
#define SDMA_OP_CONST_FILL   11u
#define SDMA_OP_SRBM_WRITE   14u
#define SDMA_OP_GCR_REQ      17u

#define SDMA_SUBOP_COPY_LINEAR 0u
#define SDMA_SUBOP_WRITE_LINEAR 0u

/*----------------------------------------------------------------------
 * PM4 packet opcodes (from Mesa pkt3.json / sdma_v6)
 *---------------------------------------------------------------------*/

#define SDMA_PKT3_NOP          0u
#define SDMA_PKT3_COPY         1u
#define SDMA_PKT3_WRITE        2u
#define SDMA_PKT3_INDIRECT     4u
#define SDMA_PKT3_FENCE        5u
#define SDMA_PKT3_TRAP         6u
#define SDMA_PKT3_POLL_REGMEM  8u
#define SDMA_PKT3_COND_EXE     9u
#define SDMA_PKT3_CONST_FILL   11u
#define SDMA_PKT3_SRBM_WRITE   14u
#define SDMA_PKT3_GCR_REQ      17u

/*----------------------------------------------------------------------
 * Helper inline functions for SDMA register access
 *---------------------------------------------------------------------*/

/* SDMA byte offset calculation */
static inline uint32_t sdma_byte_offset(uint32_t ip_base_segment, uint32_t offset_dw, uint32_t instance __attribute__((unused)))
{
    /* SDMA registers use instance-based offset adjustment */
    uint32_t base = ip_base_segment;
    if (offset_dw >= 0x5880 && offset_dw <= 0x589a) {
        /* HYP decoder registers: instance 1 offset */
        base += 0x600u;  /* SDMA1_REG_OFFSET */
    }
    return (base + offset_dw) * 4u;
}

/* Read a 32-bit SDMA register */

#endif /* RDNA3_SDMA_REGS_H */

/* ------------------------------------------------------------------ */
/* GMC/VM (MMHUB+GC VM) */
/* Source: tools/regdefs/gmc_regs.h */
/* ------------------------------------------------------------------ */
/* Generated from the amdgpu asic_reg headers (gc_11_0_0, gc_11_0_3, mmhub_3_0_0,
 * mmhub_3_0_2). Register values are dword offsets; *_IDX is the IP base index. */
#ifndef RDNA3_GMC_REGS_H
#define RDNA3_GMC_REGS_H
#include <stdint.h>

enum rdna3_hubreg {
    HR_MC_VM_FB_LOCATION_BASE,
    HR_MC_VM_FB_LOCATION_TOP,
    HR_MC_VM_FB_OFFSET,
    HR_MC_VM_AGP_BASE,
    HR_MC_VM_AGP_BOT,
    HR_MC_VM_AGP_TOP,
    HR_MC_VM_SYSTEM_APERTURE_LOW_ADDR,
    HR_MC_VM_SYSTEM_APERTURE_HIGH_ADDR,
    HR_MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB,
    HR_MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB,
    HR_MC_VM_MX_L1_TLB_CNTL,
    HR_VM_L2_CNTL,
    HR_VM_L2_CNTL2,
    HR_VM_L2_CNTL3,
    HR_VM_L2_CNTL4,
    HR_VM_L2_CNTL5,
    HR_VM_L2_PROTECTION_FAULT_CNTL,
    HR_VM_L2_PROTECTION_FAULT_CNTL2,
    HR_VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32,
    HR_VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32,
    HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32,
    HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_HI32,
    HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_LO32,
    HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_HI32,
    HR_VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32,
    HR_VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_HI32,
    HR_VM_CONTEXT0_CNTL,
    HR_VM_CONTEXT1_CNTL,
    HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32,
    HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32,
    HR_VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32,
    HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32,
    HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32,
    HR_VM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32,
    HR_VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32,
    HR_VM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32,
    HR_VM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32,
    HR_VM_INVALIDATE_ENG0_SEM,
    HR_VM_INVALIDATE_ENG1_SEM,
    HR_VM_INVALIDATE_ENG0_REQ,
    HR_VM_INVALIDATE_ENG0_ACK,
    HR_VM_INVALIDATE_ENG0_ADDR_RANGE_LO32,
    HR_VM_INVALIDATE_ENG0_ADDR_RANGE_HI32,
    HR_VM_INVALIDATE_ENG1_ADDR_RANGE_LO32,
    HR_VM_L2_BANK_SELECT_RESERVED_CID2,
    HR_COUNT
};

typedef struct { uint16_t off; uint8_t idx; } rdna3_regdef_t;

static const rdna3_regdef_t rdna3_regs_gc_11_0_0[HR_COUNT] = {
    [HR_MC_VM_FB_LOCATION_BASE] = { 0x1678, 0 },
    [HR_MC_VM_FB_LOCATION_TOP] = { 0x1679, 0 },
    [HR_MC_VM_FB_OFFSET] = { 0x15a7, 0 },
    [HR_MC_VM_AGP_BASE] = { 0x167c, 0 },
    [HR_MC_VM_AGP_BOT] = { 0x167b, 0 },
    [HR_MC_VM_AGP_TOP] = { 0x167a, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_LOW_ADDR] = { 0x167d, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_HIGH_ADDR] = { 0x167e, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB] = { 0x15a8, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB] = { 0x15a9, 0 },
    [HR_MC_VM_MX_L1_TLB_CNTL] = { 0x167f, 0 },
    [HR_VM_L2_CNTL] = { 0x15bc, 0 },
    [HR_VM_L2_CNTL2] = { 0x15bd, 0 },
    [HR_VM_L2_CNTL3] = { 0x15be, 0 },
    [HR_VM_L2_CNTL4] = { 0x15d4, 0 },
    [HR_VM_L2_CNTL5] = { 0x15da, 0 },
    [HR_VM_L2_PROTECTION_FAULT_CNTL] = { 0x15c4, 0 },
    [HR_VM_L2_PROTECTION_FAULT_CNTL2] = { 0x15c5, 0 },
    [HR_VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32] = { 0x15cb, 0 },
    [HR_VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32] = { 0x15cc, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32] = { 0x15ce, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_HI32] = { 0x15cf, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_LO32] = { 0x15d0, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_HI32] = { 0x15d1, 0 },
    [HR_VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32] = { 0x15d2, 0 },
    [HR_VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_HI32] = { 0x15d3, 0 },
    [HR_VM_CONTEXT0_CNTL] = { 0x1688, 0 },
    [HR_VM_CONTEXT1_CNTL] = { 0x1689, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32] = { 0x16f3, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32] = { 0x16f4, 0 },
    [HR_VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32] = { 0x16f5, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32] = { 0x1713, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32] = { 0x1714, 0 },
    [HR_VM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32] = { 0x1715, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32] = { 0x1733, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32] = { 0x1734, 0 },
    [HR_VM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32] = { 0x1735, 0 },
    [HR_VM_INVALIDATE_ENG0_SEM] = { 0x1699, 0 },
    [HR_VM_INVALIDATE_ENG1_SEM] = { 0x169a, 0 },
    [HR_VM_INVALIDATE_ENG0_REQ] = { 0x16ab, 0 },
    [HR_VM_INVALIDATE_ENG0_ACK] = { 0x16bd, 0 },
    [HR_VM_INVALIDATE_ENG0_ADDR_RANGE_LO32] = { 0x16cf, 0 },
    [HR_VM_INVALIDATE_ENG0_ADDR_RANGE_HI32] = { 0x16d0, 0 },
    [HR_VM_INVALIDATE_ENG1_ADDR_RANGE_LO32] = { 0x16d1, 0 },
    [HR_VM_L2_BANK_SELECT_RESERVED_CID2] = { 0x15d9, 0 },
};

static const rdna3_regdef_t rdna3_regs_gc_11_0_3[HR_COUNT] = {
    [HR_MC_VM_FB_LOCATION_BASE] = { 0x1688, 0 },
    [HR_MC_VM_FB_LOCATION_TOP] = { 0x1689, 0 },
    [HR_MC_VM_FB_OFFSET] = { 0x15a7, 0 },
    [HR_MC_VM_AGP_BASE] = { 0x168c, 0 },
    [HR_MC_VM_AGP_BOT] = { 0x168b, 0 },
    [HR_MC_VM_AGP_TOP] = { 0x168a, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_LOW_ADDR] = { 0x168d, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_HIGH_ADDR] = { 0x168e, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB] = { 0x15a8, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB] = { 0x15a9, 0 },
    [HR_MC_VM_MX_L1_TLB_CNTL] = { 0x168f, 0 },
    [HR_VM_L2_CNTL] = { 0x15c0, 0 },
    [HR_VM_L2_CNTL2] = { 0x15c1, 0 },
    [HR_VM_L2_CNTL3] = { 0x15c2, 0 },
    [HR_VM_L2_CNTL4] = { 0x15d8, 0 },
    [HR_VM_L2_CNTL5] = { 0x15de, 0 },
    [HR_VM_L2_PROTECTION_FAULT_CNTL] = { 0x15c8, 0 },
    [HR_VM_L2_PROTECTION_FAULT_CNTL2] = { 0x15c9, 0 },
    [HR_VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32] = { 0x15cf, 0 },
    [HR_VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32] = { 0x15d0, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32] = { 0x15d2, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_HI32] = { 0x15d3, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_LO32] = { 0x15d4, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_HI32] = { 0x15d5, 0 },
    [HR_VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32] = { 0x15d6, 0 },
    [HR_VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_HI32] = { 0x15d7, 0 },
    [HR_VM_CONTEXT0_CNTL] = { 0x1698, 0 },
    [HR_VM_CONTEXT1_CNTL] = { 0x1699, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32] = { 0x1703, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32] = { 0x1704, 0 },
    [HR_VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32] = { 0x1705, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32] = { 0x1723, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32] = { 0x1724, 0 },
    [HR_VM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32] = { 0x1725, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32] = { 0x1743, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32] = { 0x1744, 0 },
    [HR_VM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32] = { 0x1745, 0 },
    [HR_VM_INVALIDATE_ENG0_SEM] = { 0x16a9, 0 },
    [HR_VM_INVALIDATE_ENG1_SEM] = { 0x16aa, 0 },
    [HR_VM_INVALIDATE_ENG0_REQ] = { 0x16bb, 0 },
    [HR_VM_INVALIDATE_ENG0_ACK] = { 0x16cd, 0 },
    [HR_VM_INVALIDATE_ENG0_ADDR_RANGE_LO32] = { 0x16df, 0 },
    [HR_VM_INVALIDATE_ENG0_ADDR_RANGE_HI32] = { 0x16e0, 0 },
    [HR_VM_INVALIDATE_ENG1_ADDR_RANGE_LO32] = { 0x16e1, 0 },
    [HR_VM_L2_BANK_SELECT_RESERVED_CID2] = { 0x15dd, 0 },
};

static const rdna3_regdef_t rdna3_regs_mmhub_3_0_0[HR_COUNT] = {
    [HR_MC_VM_FB_LOCATION_BASE] = { 0x08ec, 0 },
    [HR_MC_VM_FB_LOCATION_TOP] = { 0x08ed, 0 },
    [HR_MC_VM_FB_OFFSET] = { 0x08d7, 0 },
    [HR_MC_VM_AGP_BASE] = { 0x08f0, 0 },
    [HR_MC_VM_AGP_BOT] = { 0x08ef, 0 },
    [HR_MC_VM_AGP_TOP] = { 0x08ee, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_LOW_ADDR] = { 0x08f1, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_HIGH_ADDR] = { 0x08f2, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB] = { 0x08d8, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB] = { 0x08d9, 0 },
    [HR_MC_VM_MX_L1_TLB_CNTL] = { 0x08f3, 0 },
    [HR_VM_L2_CNTL] = { 0x0700, 0 },
    [HR_VM_L2_CNTL2] = { 0x0701, 0 },
    [HR_VM_L2_CNTL3] = { 0x0702, 0 },
    [HR_VM_L2_CNTL4] = { 0x0718, 0 },
    [HR_VM_L2_CNTL5] = { 0x071e, 0 },
    [HR_VM_L2_PROTECTION_FAULT_CNTL] = { 0x0708, 0 },
    [HR_VM_L2_PROTECTION_FAULT_CNTL2] = { 0x0709, 0 },
    [HR_VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32] = { 0x070f, 0 },
    [HR_VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32] = { 0x0710, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32] = { 0x0712, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_HI32] = { 0x0713, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_LO32] = { 0x0714, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_HI32] = { 0x0715, 0 },
    [HR_VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32] = { 0x0716, 0 },
    [HR_VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_HI32] = { 0x0717, 0 },
    [HR_VM_CONTEXT0_CNTL] = { 0x0740, 0 },
    [HR_VM_CONTEXT1_CNTL] = { 0x0741, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32] = { 0x07ab, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32] = { 0x07ac, 0 },
    [HR_VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32] = { 0x07ad, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32] = { 0x07cb, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32] = { 0x07cc, 0 },
    [HR_VM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32] = { 0x07cd, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32] = { 0x07eb, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32] = { 0x07ec, 0 },
    [HR_VM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32] = { 0x07ed, 0 },
    [HR_VM_INVALIDATE_ENG0_SEM] = { 0x0751, 0 },
    [HR_VM_INVALIDATE_ENG1_SEM] = { 0x0752, 0 },
    [HR_VM_INVALIDATE_ENG0_REQ] = { 0x0763, 0 },
    [HR_VM_INVALIDATE_ENG0_ACK] = { 0x0775, 0 },
    [HR_VM_INVALIDATE_ENG0_ADDR_RANGE_LO32] = { 0x0787, 0 },
    [HR_VM_INVALIDATE_ENG0_ADDR_RANGE_HI32] = { 0x0788, 0 },
    [HR_VM_INVALIDATE_ENG1_ADDR_RANGE_LO32] = { 0x0789, 0 },
    [HR_VM_L2_BANK_SELECT_RESERVED_CID2] = { 0x071b, 0 },
};

static const rdna3_regdef_t rdna3_regs_mmhub_3_0_2[HR_COUNT] = {
    [HR_MC_VM_FB_LOCATION_BASE] = { 0x086c, 0 },
    [HR_MC_VM_FB_LOCATION_TOP] = { 0x086d, 0 },
    [HR_MC_VM_FB_OFFSET] = { 0x0857, 0 },
    [HR_MC_VM_AGP_BASE] = { 0x0870, 0 },
    [HR_MC_VM_AGP_BOT] = { 0x086f, 0 },
    [HR_MC_VM_AGP_TOP] = { 0x086e, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_LOW_ADDR] = { 0x0871, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_HIGH_ADDR] = { 0x0872, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB] = { 0x0858, 0 },
    [HR_MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB] = { 0x0859, 0 },
    [HR_MC_VM_MX_L1_TLB_CNTL] = { 0x0873, 0 },
    [HR_VM_L2_CNTL] = { 0x0680, 0 },
    [HR_VM_L2_CNTL2] = { 0x0681, 0 },
    [HR_VM_L2_CNTL3] = { 0x0682, 0 },
    [HR_VM_L2_CNTL4] = { 0x0698, 0 },
    [HR_VM_L2_CNTL5] = { 0x069e, 0 },
    [HR_VM_L2_PROTECTION_FAULT_CNTL] = { 0x0688, 0 },
    [HR_VM_L2_PROTECTION_FAULT_CNTL2] = { 0x0689, 0 },
    [HR_VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_LO32] = { 0x068f, 0 },
    [HR_VM_L2_PROTECTION_FAULT_DEFAULT_ADDR_HI32] = { 0x0690, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_LO32] = { 0x0692, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_LOW_ADDR_HI32] = { 0x0693, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_LO32] = { 0x0694, 0 },
    [HR_VM_L2_CONTEXT1_IDENTITY_APERTURE_HIGH_ADDR_HI32] = { 0x0695, 0 },
    [HR_VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO32] = { 0x0696, 0 },
    [HR_VM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_HI32] = { 0x0697, 0 },
    [HR_VM_CONTEXT0_CNTL] = { 0x06c0, 0 },
    [HR_VM_CONTEXT1_CNTL] = { 0x06c1, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32] = { 0x072b, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_HI32] = { 0x072c, 0 },
    [HR_VM_CONTEXT1_PAGE_TABLE_BASE_ADDR_LO32] = { 0x072d, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_LO32] = { 0x074b, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_START_ADDR_HI32] = { 0x074c, 0 },
    [HR_VM_CONTEXT1_PAGE_TABLE_START_ADDR_LO32] = { 0x074d, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_END_ADDR_LO32] = { 0x076b, 0 },
    [HR_VM_CONTEXT0_PAGE_TABLE_END_ADDR_HI32] = { 0x076c, 0 },
    [HR_VM_CONTEXT1_PAGE_TABLE_END_ADDR_LO32] = { 0x076d, 0 },
    [HR_VM_INVALIDATE_ENG0_SEM] = { 0x06d1, 0 },
    [HR_VM_INVALIDATE_ENG1_SEM] = { 0x06d2, 0 },
    [HR_VM_INVALIDATE_ENG0_REQ] = { 0x06e3, 0 },
    [HR_VM_INVALIDATE_ENG0_ACK] = { 0x06f5, 0 },
    [HR_VM_INVALIDATE_ENG0_ADDR_RANGE_LO32] = { 0x0707, 0 },
    [HR_VM_INVALIDATE_ENG0_ADDR_RANGE_HI32] = { 0x0708, 0 },
    [HR_VM_INVALIDATE_ENG1_ADDR_RANGE_LO32] = { 0x0709, 0 },
    [HR_VM_L2_BANK_SELECT_RESERVED_CID2] = { 0x069b, 0 },
};

/* Field masks and shifts, identical in all four register sets (checked at generation). */
#define RDNA3_M_MC_VM_FB_LOCATION_BASE__FB_BASE 0x00ffffffu
#define RDNA3_S_MC_VM_FB_LOCATION_BASE__FB_BASE 0u
#define RDNA3_M_MC_VM_MX_L1_TLB_CNTL__ENABLE_L1_TLB 0x00000001u
#define RDNA3_S_MC_VM_MX_L1_TLB_CNTL__ENABLE_L1_TLB 0u
#define RDNA3_M_MC_VM_MX_L1_TLB_CNTL__SYSTEM_ACCESS_MODE 0x00000018u
#define RDNA3_S_MC_VM_MX_L1_TLB_CNTL__SYSTEM_ACCESS_MODE 3u
#define RDNA3_M_MC_VM_MX_L1_TLB_CNTL__ENABLE_ADVANCED_DRIVER_MODEL 0x00000040u
#define RDNA3_S_MC_VM_MX_L1_TLB_CNTL__ENABLE_ADVANCED_DRIVER_MODEL 6u
#define RDNA3_M_MC_VM_MX_L1_TLB_CNTL__SYSTEM_APERTURE_UNMAPPED_ACCESS 0x00000020u
#define RDNA3_S_MC_VM_MX_L1_TLB_CNTL__SYSTEM_APERTURE_UNMAPPED_ACCESS 5u
#define RDNA3_M_MC_VM_MX_L1_TLB_CNTL__ECO_BITS 0x00000780u
#define RDNA3_S_MC_VM_MX_L1_TLB_CNTL__ECO_BITS 7u
#define RDNA3_M_MC_VM_MX_L1_TLB_CNTL__MTYPE 0x00003800u
#define RDNA3_S_MC_VM_MX_L1_TLB_CNTL__MTYPE 11u
#define RDNA3_M_VM_L2_CNTL__ENABLE_L2_CACHE 0x00000001u
#define RDNA3_S_VM_L2_CNTL__ENABLE_L2_CACHE 0u
#define RDNA3_M_VM_L2_CNTL__ENABLE_L2_FRAGMENT_PROCESSING 0x00000002u
#define RDNA3_S_VM_L2_CNTL__ENABLE_L2_FRAGMENT_PROCESSING 1u
#define RDNA3_M_VM_L2_CNTL__ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY 0x00000800u
#define RDNA3_S_VM_L2_CNTL__ENABLE_DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY 11u
#define RDNA3_M_VM_L2_CNTL__L2_PDE0_CACHE_TAG_GENERATION_MODE 0x00000100u
#define RDNA3_S_VM_L2_CNTL__L2_PDE0_CACHE_TAG_GENERATION_MODE 8u
#define RDNA3_M_VM_L2_CNTL__PDE_FAULT_CLASSIFICATION 0x00040000u
#define RDNA3_S_VM_L2_CNTL__PDE_FAULT_CLASSIFICATION 18u
#define RDNA3_M_VM_L2_CNTL__CONTEXT1_IDENTITY_ACCESS_MODE 0x00180000u
#define RDNA3_S_VM_L2_CNTL__CONTEXT1_IDENTITY_ACCESS_MODE 19u
#define RDNA3_M_VM_L2_CNTL__IDENTITY_MODE_FRAGMENT_SIZE 0x03e00000u
#define RDNA3_S_VM_L2_CNTL__IDENTITY_MODE_FRAGMENT_SIZE 21u
#define RDNA3_M_VM_L2_CNTL2__INVALIDATE_ALL_L1_TLBS 0x00000001u
#define RDNA3_S_VM_L2_CNTL2__INVALIDATE_ALL_L1_TLBS 0u
#define RDNA3_M_VM_L2_CNTL2__INVALIDATE_L2_CACHE 0x00000002u
#define RDNA3_S_VM_L2_CNTL2__INVALIDATE_L2_CACHE 1u
#define RDNA3_M_VM_L2_CNTL3__BANK_SELECT 0x0000003fu
#define RDNA3_S_VM_L2_CNTL3__BANK_SELECT 0u
#define RDNA3_M_VM_L2_CNTL3__L2_CACHE_BIGK_FRAGMENT_SIZE 0x000f8000u
#define RDNA3_S_VM_L2_CNTL3__L2_CACHE_BIGK_FRAGMENT_SIZE 15u
#define RDNA3_M_VM_L2_CNTL4__VMC_TAP_PDE_REQUEST_PHYSICAL 0x00000040u
#define RDNA3_S_VM_L2_CNTL4__VMC_TAP_PDE_REQUEST_PHYSICAL 6u
#define RDNA3_M_VM_L2_CNTL4__VMC_TAP_PTE_REQUEST_PHYSICAL 0x00000080u
#define RDNA3_S_VM_L2_CNTL4__VMC_TAP_PTE_REQUEST_PHYSICAL 7u
#define RDNA3_M_VM_L2_CNTL5__L2_CACHE_SMALLK_FRAGMENT_SIZE 0x0000001fu
#define RDNA3_S_VM_L2_CNTL5__L2_CACHE_SMALLK_FRAGMENT_SIZE 0u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__RANGE_PROTECTION_FAULT_ENABLE_DEFAULT 0x00000004u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__RANGE_PROTECTION_FAULT_ENABLE_DEFAULT 2u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__PDE0_PROTECTION_FAULT_ENABLE_DEFAULT 0x00000008u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__PDE0_PROTECTION_FAULT_ENABLE_DEFAULT 3u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__PDE1_PROTECTION_FAULT_ENABLE_DEFAULT 0x00000010u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__PDE1_PROTECTION_FAULT_ENABLE_DEFAULT 4u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__PDE2_PROTECTION_FAULT_ENABLE_DEFAULT 0x00000020u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__PDE2_PROTECTION_FAULT_ENABLE_DEFAULT 5u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__TRANSLATE_FURTHER_PROTECTION_FAULT_ENABLE_DEFAULT 0x00000040u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__TRANSLATE_FURTHER_PROTECTION_FAULT_ENABLE_DEFAULT 6u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__NACK_PROTECTION_FAULT_ENABLE_DEFAULT 0x00000080u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__NACK_PROTECTION_FAULT_ENABLE_DEFAULT 7u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__DUMMY_PAGE_PROTECTION_FAULT_ENABLE_DEFAULT 0x00000100u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__DUMMY_PAGE_PROTECTION_FAULT_ENABLE_DEFAULT 8u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__VALID_PROTECTION_FAULT_ENABLE_DEFAULT 0x00000200u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__VALID_PROTECTION_FAULT_ENABLE_DEFAULT 9u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__READ_PROTECTION_FAULT_ENABLE_DEFAULT 0x00000400u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__READ_PROTECTION_FAULT_ENABLE_DEFAULT 10u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__WRITE_PROTECTION_FAULT_ENABLE_DEFAULT 0x00000800u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__WRITE_PROTECTION_FAULT_ENABLE_DEFAULT 11u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__EXECUTE_PROTECTION_FAULT_ENABLE_DEFAULT 0x00001000u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__EXECUTE_PROTECTION_FAULT_ENABLE_DEFAULT 12u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__CRASH_ON_NO_RETRY_FAULT 0x40000000u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__CRASH_ON_NO_RETRY_FAULT 30u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL__CRASH_ON_RETRY_FAULT 0x80000000u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL__CRASH_ON_RETRY_FAULT 31u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL2__ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY 0x00040000u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL2__ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY 18u
#define RDNA3_M_VM_L2_PROTECTION_FAULT_CNTL2__ENABLE_RETRY_FAULT_INTERRUPT 0x00080000u
#define RDNA3_S_VM_L2_PROTECTION_FAULT_CNTL2__ENABLE_RETRY_FAULT_INTERRUPT 19u
#define RDNA3_M_VM_CONTEXT0_CNTL__ENABLE_CONTEXT 0x00000001u
#define RDNA3_S_VM_CONTEXT0_CNTL__ENABLE_CONTEXT 0u
#define RDNA3_M_VM_CONTEXT0_CNTL__PAGE_TABLE_DEPTH 0x00000006u
#define RDNA3_S_VM_CONTEXT0_CNTL__PAGE_TABLE_DEPTH 1u
#define RDNA3_M_VM_CONTEXT0_CNTL__PAGE_TABLE_BLOCK_SIZE 0x00000078u
#define RDNA3_S_VM_CONTEXT0_CNTL__PAGE_TABLE_BLOCK_SIZE 3u
#define RDNA3_M_VM_CONTEXT0_CNTL__RETRY_PERMISSION_OR_INVALID_PAGE_FAULT 0x00000080u
#define RDNA3_S_VM_CONTEXT0_CNTL__RETRY_PERMISSION_OR_INVALID_PAGE_FAULT 7u
#define RDNA3_M_VM_CONTEXT1_CNTL__RANGE_PROTECTION_FAULT_ENABLE_DEFAULT 0x00000400u
#define RDNA3_S_VM_CONTEXT1_CNTL__RANGE_PROTECTION_FAULT_ENABLE_DEFAULT 10u
#define RDNA3_M_VM_CONTEXT1_CNTL__DUMMY_PAGE_PROTECTION_FAULT_ENABLE_DEFAULT 0x00001000u
#define RDNA3_S_VM_CONTEXT1_CNTL__DUMMY_PAGE_PROTECTION_FAULT_ENABLE_DEFAULT 12u
#define RDNA3_M_VM_CONTEXT1_CNTL__PDE0_PROTECTION_FAULT_ENABLE_DEFAULT 0x00004000u
#define RDNA3_S_VM_CONTEXT1_CNTL__PDE0_PROTECTION_FAULT_ENABLE_DEFAULT 14u
#define RDNA3_M_VM_CONTEXT1_CNTL__VALID_PROTECTION_FAULT_ENABLE_DEFAULT 0x00010000u
#define RDNA3_S_VM_CONTEXT1_CNTL__VALID_PROTECTION_FAULT_ENABLE_DEFAULT 16u
#define RDNA3_M_VM_CONTEXT1_CNTL__READ_PROTECTION_FAULT_ENABLE_DEFAULT 0x00040000u
#define RDNA3_S_VM_CONTEXT1_CNTL__READ_PROTECTION_FAULT_ENABLE_DEFAULT 18u
#define RDNA3_M_VM_CONTEXT1_CNTL__WRITE_PROTECTION_FAULT_ENABLE_DEFAULT 0x00100000u
#define RDNA3_S_VM_CONTEXT1_CNTL__WRITE_PROTECTION_FAULT_ENABLE_DEFAULT 20u
#define RDNA3_M_VM_CONTEXT1_CNTL__EXECUTE_PROTECTION_FAULT_ENABLE_DEFAULT 0x00400000u
#define RDNA3_S_VM_CONTEXT1_CNTL__EXECUTE_PROTECTION_FAULT_ENABLE_DEFAULT 22u
#define RDNA3_M_VM_INVALIDATE_ENG0_REQ__PER_VMID_INVALIDATE_REQ 0x0000ffffu
#define RDNA3_S_VM_INVALIDATE_ENG0_REQ__PER_VMID_INVALIDATE_REQ 0u
#define RDNA3_M_VM_INVALIDATE_ENG0_REQ__FLUSH_TYPE 0x00070000u
#define RDNA3_S_VM_INVALIDATE_ENG0_REQ__FLUSH_TYPE 16u
#define RDNA3_M_VM_INVALIDATE_ENG0_REQ__INVALIDATE_L2_PTES 0x00080000u
#define RDNA3_S_VM_INVALIDATE_ENG0_REQ__INVALIDATE_L2_PTES 19u
#define RDNA3_M_VM_INVALIDATE_ENG0_REQ__INVALIDATE_L2_PDE0 0x00100000u
#define RDNA3_S_VM_INVALIDATE_ENG0_REQ__INVALIDATE_L2_PDE0 20u
#define RDNA3_M_VM_INVALIDATE_ENG0_REQ__INVALIDATE_L2_PDE1 0x00200000u
#define RDNA3_S_VM_INVALIDATE_ENG0_REQ__INVALIDATE_L2_PDE1 21u
#define RDNA3_M_VM_INVALIDATE_ENG0_REQ__INVALIDATE_L2_PDE2 0x00400000u
#define RDNA3_S_VM_INVALIDATE_ENG0_REQ__INVALIDATE_L2_PDE2 22u
#define RDNA3_M_VM_INVALIDATE_ENG0_REQ__INVALIDATE_L1_PTES 0x00800000u
#define RDNA3_S_VM_INVALIDATE_ENG0_REQ__INVALIDATE_L1_PTES 23u
/* RESERVED_CID2: bit 25 triggers the private L2 invalidation after an
 * engine-17 flush (mmhub_v3_0_flush_gpu_tlb tail, as the working Navi 33
 * driver does). */
#define RDNA3_M_VM_L2_BANK_SELECT_RESERVED_CID2__L2_INVALIDATE 0x02000000u
#define RDNA3_S_VM_L2_BANK_SELECT_RESERVED_CID2__L2_INVALIDATE 25u

#endif

/* ------------------------------------------------------------------ */
/* DCN 3.2 */
/* Source: tools/regdefs/dcn_regs.h */
/* ------------------------------------------------------------------ */
/* Generated/extended from amdgpu dcn_3_2_0 / dcn_3_2_1 headers.
 * Values are dword offsets inside DCN base index 2 (DMU, hw id 271).
 * DCN 3.2.0 (Navi 31) and 3.2.1 (Navi 32/33) share them for these blocks.
 * Manual extensions (DMUB/DCCG/AUX/HUBP tiling/modeset) are real dcn_3_2_0 offsets. */
#ifndef RDNA3_DCN_REGS_H
#define RDNA3_DCN_REGS_H
#include <stdint.h>

#define RDNA3_DCN_MAX_PIPES 4
#define RDNA3_DCN_MAX_AUX 6
#define RDNA3_DCN_BASE_IDX 2

/* ---- OTG (timing generator) ---- */
#define RDNA3_DCN_OTG_OTG_CONTROL(pipe) (0x1b41u + (pipe) * 0x80u)
#define RDNA3_DCN_OTG_OTG_STATUS(pipe) (0x1b49u + (pipe) * 0x80u)
#define RDNA3_DCN_OTG_OTG_STATUS_POSITION(pipe) (0x1b4au + (pipe) * 0x80u)
#define RDNA3_DCN_OTG_OTG_H_TOTAL(pipe) (0x1b2au + (pipe) * 0x80u)
#define RDNA3_DCN_OTG_OTG_H_BLANK_START_END(pipe) (0x1b2bu + (pipe) * 0x80u)
#define RDNA3_DCN_OTG_OTG_H_SYNC_A(pipe) (0x1b2cu + (pipe) * 0x80u)
#define RDNA3_DCN_OTG_OTG_H_SYNC_A_CNTL(pipe) (0x1b2du + (pipe) * 0x80u)
#define RDNA3_DCN_OTG_OTG_V_TOTAL(pipe) (0x1b2fu + (pipe) * 0x80u)
#define RDNA3_DCN_OTG_OTG_V_BLANK_START_END(pipe) (0x1b36u + (pipe) * 0x80u)
#define RDNA3_DCN_OTG_OTG_V_SYNC_A(pipe) (0x1b37u + (pipe) * 0x80u)
#define RDNA3_DCN_OTG_OTG_V_SYNC_A_CNTL(pipe) (0x1b38u + (pipe) * 0x80u)
#define RDNA3_DCN_OTG_OTG_INTERLACE_CONTROL(pipe) (0x1b44u + (pipe) * 0x80u)
#define RDNA3_DCN_OTG_OTG_GLOBAL_CONTROL0(pipe) (0x1b8fu + (pipe) * 0x80u)

/* ---- HUBP / HUBPREQ (surface) ---- */
#define RDNA3_DCN_HUBP_DCSURF_SURFACE_CONFIG(pipe) (0x05e5u + (pipe) * 0xdcu)
#define RDNA3_DCN_HUBP_DCSURF_ADDR_CONFIG(pipe) (0x05e6u + (pipe) * 0xdcu)
#define RDNA3_DCN_HUBP_DCSURF_TILING_CONFIG(pipe) (0x05e7u + (pipe) * 0xdcu)
#define RDNA3_DCN_HUBP_DCSURF_PRI_VIEWPORT_DIMENSION(pipe) (0x05eau + (pipe) * 0xdcu)
#define RDNA3_DCN_HUBP_DCHUBP_CNTL(pipe) (0x05f3u + (pipe) * 0xdcu)
#define RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_PITCH(pipe) (0x0607u + (pipe) * 0xdcu)
#define RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(pipe) (0x060au + (pipe) * 0xdcu)
#define RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(pipe) (0x060bu + (pipe) * 0xdcu)
#define RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS(pipe) (0x0612u + (pipe) * 0xdcu)
#define RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH(pipe) (0x0613u + (pipe) * 0xdcu)
#define RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_CONTROL(pipe) (0x061au + (pipe) * 0xdcu)
#define RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe) (0x061bu + (pipe) * 0xdcu)

/* ---- DCCG ---- */
#define RDNA3_DCN_DCCG_GATE_DISABLE_CNTL 0x0074u
#define RDNA3_DCN_DCCG_GATE_DISABLE_CNTL2 0x007cu
#define RDNA3_DCN_DCCG_GATE_DISABLE_CNTL3 0x005au

/* ---- DMCUB ---- */
#define RDNA3_DCN_DMCUB_REGION0_OFFSET 0x018eu
#define RDNA3_DCN_DMCUB_REGION0_OFFSET_HIGH 0x018fu
#define RDNA3_DCN_DMCUB_REGION0_TOP_ADDRESS 0x019eu
#define RDNA3_DCN_DMCUB_REGION3_CW0_OFFSET 0x01b5u
#define RDNA3_DCN_DMCUB_REGION3_CW0_OFFSET_HIGH 0x01b6u
#define RDNA3_DCN_DMCUB_REGION3_CW0_BASE_ADDRESS 0x01a5u
#define RDNA3_DCN_DMCUB_REGION3_CW0_TOP_ADDRESS 0x01adu
#define RDNA3_DCN_DMCUB_SEC_CNTL 0x01ceu
#define RDNA3_DCN_DMCUB_MEM_CNTL 0x01cfu
#define RDNA3_DCN_DMCUB_INBOX0_WPTR 0x01d2u
#define RDNA3_DCN_DMCUB_INBOX0_RPTR 0x01d3u
#define RDNA3_DCN_DMCUB_INBOX1_WPTR 0x01d6u
#define RDNA3_DCN_DMCUB_INBOX1_RPTR 0x01d7u
#define RDNA3_DCN_DMCUB_SCRATCH0 0x01e3u
#define RDNA3_DCN_DMCUB_SCRATCH8 0x01ebu
#define RDNA3_DCN_DMCUB_SCRATCH15 0x01f2u
#define RDNA3_DCN_DMCUB_CNTL 0x01f6u
#define RDNA3_DCN_DMCUB_GPINT_DATAIN0 0x01f7u
#define RDNA3_DCN_DMCUB_GPINT_DATAIN1 0x01f8u

/* ---- DP AUX (instance 0 base; stride 0x1c dwords, DCN32) ---- */
#define RDNA3_DCN_AUX_CONTROL(inst) (0x1f50u + (inst) * 0x1cu)
#define RDNA3_DCN_AUX_SW_CONTROL(inst) (0x1f51u + (inst) * 0x1cu)
#define RDNA3_DCN_AUX_ARB_CONTROL(inst) (0x1f52u + (inst) * 0x1cu)
#define RDNA3_DCN_AUX_INTERRUPT_CONTROL(inst) (0x1f53u + (inst) * 0x1cu)
#define RDNA3_DCN_AUX_SW_STATUS(inst) (0x1f54u + (inst) * 0x1cu)
#define RDNA3_DCN_AUX_SW_DATA(inst) (0x1f56u + (inst) * 0x1cu)
#define RDNA3_DCN_AUX_DPHY_TX_CONTROL(inst) (0x1f59u + (inst) * 0x1cu)
#define RDNA3_DCN_AUX_DPHY_RX_CONTROL0(inst) (0x1f5au + (inst) * 0x1cu)

/* ---- HPD (instance 0 base; stride 8 dwords). Offsets follow dcn_3_2_0 naming;
 * Untested on real hardware. ---- */
#define RDNA3_DCN_HPD_DC_HPD_CONTROL(inst)      (0x1f16u + (inst) * 0x08u)
#define RDNA3_DCN_HPD_DC_HPD_INT_STATUS(inst)    (0x1f14u + (inst) * 0x08u)
#define RDNA3_DCN_HPD_DC_HPD_INT_CONTROL(inst)   (0x1f15u + (inst) * 0x08u)
#define RDNA3_DCN_HPD_DC_HPD_TOGGLE_FILT_CNTL(inst) (0x1f18u + (inst) * 0x08u)
#define RDNA3_DCN_MAX_HPD 6u

/* ---- field masks/shifts ---- */
#define RDNA3_DCN_M_OTG_CONTROL__OTG_MASTER_EN 0x00000001u
#define RDNA3_DCN_S_OTG_CONTROL__OTG_MASTER_EN 0u
#define RDNA3_DCN_M_OTG_CONTROL__OTG_START_MASTER_UPDATE_LOCK 0x00000002u
#define RDNA3_DCN_S_OTG_CONTROL__OTG_START_MASTER_UPDATE_LOCK 1u
#define RDNA3_DCN_M_OTG_CONTROL__OTG_CURRENT_MASTER_EN_STATE 0x00010000u
#define RDNA3_DCN_S_OTG_CONTROL__OTG_CURRENT_MASTER_EN_STATE 16u
#define RDNA3_DCN_M_OTG_CONTROL__OTG_MASTER_UPDATE_LOCK_SEL 0x00000010u
#define RDNA3_DCN_S_OTG_CONTROL__OTG_MASTER_UPDATE_LOCK_SEL 4u

#define RDNA3_DCN_M_OTG_STATUS__OTG_V_BLANK 0x00000001u
#define RDNA3_DCN_S_OTG_STATUS__OTG_V_BLANK 0u
#define RDNA3_DCN_M_OTG_STATUS__OTG_V_ACTIVE_DISP 0x00000002u
#define RDNA3_DCN_S_OTG_STATUS__OTG_V_ACTIVE_DISP 1u
#define RDNA3_DCN_M_OTG_STATUS__OTG_H_BLANK 0x00000004u
#define RDNA3_DCN_S_OTG_STATUS__OTG_H_BLANK 2u
#define RDNA3_DCN_M_OTG_STATUS__OTG_V_UPDATE_PENDING 0x00000020u
#define RDNA3_DCN_S_OTG_STATUS__OTG_V_UPDATE_PENDING 5u

#define RDNA3_DCN_M_OTG_STATUS_POSITION__OTG_HORZ_COUNT 0x00003fffu
#define RDNA3_DCN_S_OTG_STATUS_POSITION__OTG_HORZ_COUNT 0u
#define RDNA3_DCN_M_OTG_STATUS_POSITION__OTG_VERT_COUNT 0x3fff0000u
#define RDNA3_DCN_S_OTG_STATUS_POSITION__OTG_VERT_COUNT 16u
#define RDNA3_DCN_M_OTG_H_TOTAL__OTG_H_TOTAL 0x00007fffu
#define RDNA3_DCN_S_OTG_H_TOTAL__OTG_H_TOTAL 0u
#define RDNA3_DCN_M_OTG_H_BLANK_START_END__OTG_H_BLANK_START 0x00007fffu
#define RDNA3_DCN_S_OTG_H_BLANK_START_END__OTG_H_BLANK_START 0u
#define RDNA3_DCN_M_OTG_H_BLANK_START_END__OTG_H_BLANK_END 0x7fff0000u
#define RDNA3_DCN_S_OTG_H_BLANK_START_END__OTG_H_BLANK_END 16u
#define RDNA3_DCN_M_OTG_H_SYNC_A__OTG_H_SYNC_A_START 0x00007fffu
#define RDNA3_DCN_S_OTG_H_SYNC_A__OTG_H_SYNC_A_START 0u
#define RDNA3_DCN_M_OTG_H_SYNC_A__OTG_H_SYNC_A_END 0x7fff0000u
#define RDNA3_DCN_S_OTG_H_SYNC_A__OTG_H_SYNC_A_END 16u
#define RDNA3_DCN_M_OTG_V_TOTAL__OTG_V_TOTAL 0x00007fffu
#define RDNA3_DCN_S_OTG_V_TOTAL__OTG_V_TOTAL 0u
#define RDNA3_DCN_M_OTG_V_BLANK_START_END__OTG_V_BLANK_START 0x00007fffu
#define RDNA3_DCN_S_OTG_V_BLANK_START_END__OTG_V_BLANK_START 0u
#define RDNA3_DCN_M_OTG_V_BLANK_START_END__OTG_V_BLANK_END 0x7fff0000u
#define RDNA3_DCN_S_OTG_V_BLANK_START_END__OTG_V_BLANK_END 16u
#define RDNA3_DCN_M_OTG_V_SYNC_A__OTG_V_SYNC_A_START 0x00007fffu
#define RDNA3_DCN_S_OTG_V_SYNC_A__OTG_V_SYNC_A_START 0u
#define RDNA3_DCN_M_OTG_V_SYNC_A__OTG_V_SYNC_A_END 0x7fff0000u
#define RDNA3_DCN_S_OTG_V_SYNC_A__OTG_V_SYNC_A_END 16u

#define RDNA3_DCN_M_DCSURF_SURFACE_CONFIG__SURFACE_PIXEL_FORMAT 0x0000007fu
#define RDNA3_DCN_S_DCSURF_SURFACE_CONFIG__SURFACE_PIXEL_FORMAT 0u
#define RDNA3_DCN_M_DCSURF_ADDR_CONFIG__NUM_PIPES 0x00000007u
#define RDNA3_DCN_S_DCSURF_ADDR_CONFIG__NUM_PIPES 0u
#define RDNA3_DCN_M_DCSURF_ADDR_CONFIG__PIPE_INTERLEAVE 0x000000c0u
#define RDNA3_DCN_S_DCSURF_ADDR_CONFIG__PIPE_INTERLEAVE 6u
#define RDNA3_DCN_M_DCSURF_TILING_CONFIG__SW_MODE 0x0000001fu
#define RDNA3_DCN_S_DCSURF_TILING_CONFIG__SW_MODE 0u
#define RDNA3_DCN_M_DCSURF_TILING_CONFIG__PIPE_ALIGNED 0x00000800u
#define RDNA3_DCN_S_DCSURF_TILING_CONFIG__PIPE_ALIGNED 11u

#define RDNA3_DCN_M_DCSURF_PRI_VIEWPORT_DIMENSION__PRI_VIEWPORT_WIDTH 0x00003fffu
#define RDNA3_DCN_S_DCSURF_PRI_VIEWPORT_DIMENSION__PRI_VIEWPORT_WIDTH 0u
#define RDNA3_DCN_M_DCSURF_PRI_VIEWPORT_DIMENSION__PRI_VIEWPORT_HEIGHT 0x3fff0000u
#define RDNA3_DCN_S_DCSURF_PRI_VIEWPORT_DIMENSION__PRI_VIEWPORT_HEIGHT 16u
#define RDNA3_DCN_M_DCHUBP_CNTL__HUBP_BLANK_EN 0x00000001u
#define RDNA3_DCN_S_DCHUBP_CNTL__HUBP_BLANK_EN 0u
#define RDNA3_DCN_M_DCHUBP_CNTL__HUBP_IN_BLANK 0x00000008u
#define RDNA3_DCN_S_DCHUBP_CNTL__HUBP_IN_BLANK 3u
#define RDNA3_DCN_M_DCSURF_SURFACE_PITCH__PITCH 0x00003fffu
#define RDNA3_DCN_S_DCSURF_SURFACE_PITCH__PITCH 0u
#define RDNA3_DCN_M_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH__PRIMARY_SURFACE_ADDRESS_HIGH 0x0000ffffu
#define RDNA3_DCN_S_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH__PRIMARY_SURFACE_ADDRESS_HIGH 0u
#define RDNA3_DCN_M_DCSURF_SURFACE_CONTROL__PRIMARY_SURFACE_DCC_EN 0x00000002u
#define RDNA3_DCN_S_DCSURF_SURFACE_CONTROL__PRIMARY_SURFACE_DCC_EN 1u
#define RDNA3_DCN_M_DCSURF_SURFACE_CONTROL__PRIMARY_SURFACE_DCC_IND_BLK 0x0000000cu
#define RDNA3_DCN_S_DCSURF_SURFACE_CONTROL__PRIMARY_SURFACE_DCC_IND_BLK 2u
#define RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK 0x00000001u
#define RDNA3_DCN_S_DCSURF_FLIP_CONTROL__SURFACE_UPDATE_LOCK 0u
#define RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING 0x00000100u
#define RDNA3_DCN_S_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING 8u

/* DCCG */
#define RDNA3_DCN_M_DCCG_GATE_DISABLE_CNTL2__DISPCLK_DCCG_GATE_DISABLE 0x00040000u
#define RDNA3_DCN_S_DCCG_GATE_DISABLE_CNTL2__DISPCLK_DCCG_GATE_DISABLE 18u

/* DMCUB */
#define RDNA3_DCN_M_DMCUB_SEC_CNTL__DMCUB_SEC_RESET 0x00010000u
#define RDNA3_DCN_S_DMCUB_SEC_CNTL__DMCUB_SEC_RESET 16u
#define RDNA3_DCN_M_DMCUB_SEC_CNTL__DMCUB_SEC_RESET_STATUS 0x00200000u
#define RDNA3_DCN_S_DMCUB_SEC_CNTL__DMCUB_SEC_RESET_STATUS 21u
#define RDNA3_DCN_M_DMCUB_CNTL__DMCUB_ENABLE 0x00010000u
#define RDNA3_DCN_S_DMCUB_CNTL__DMCUB_ENABLE 16u

/* AUX */
#define RDNA3_DCN_M_AUX_CONTROL__AUX_EN 0x00000001u
#define RDNA3_DCN_S_AUX_CONTROL__AUX_EN 0u
#define RDNA3_DCN_M_AUX_CONTROL__AUX_RESET 0x00000010u
#define RDNA3_DCN_S_AUX_CONTROL__AUX_RESET 4u
#define RDNA3_DCN_M_AUX_CONTROL__AUX_RESET_DONE 0x00000020u
#define RDNA3_DCN_S_AUX_CONTROL__AUX_RESET_DONE 5u

/* HPD (UNVERIFIED mask names/positions, follow dcn_3_2_0 convention) */
#define RDNA3_DCN_M_DC_HPD_INT_STATUS__DC_HPD_SENSE_DELAYED 0x00000010u
#define RDNA3_DCN_S_DC_HPD_INT_STATUS__DC_HPD_SENSE_DELAYED 4u
#define RDNA3_DCN_M_DC_HPD_INT_STATUS__DC_HPD_RX_INT_DELAYED 0x00000100u
#define RDNA3_DCN_S_DC_HPD_INT_STATUS__DC_HPD_RX_INT_DELAYED 8u
#define RDNA3_DCN_M_DC_HPD_CONTROL__DC_HPD_EN 0x10000000u
#define RDNA3_DCN_S_DC_HPD_CONTROL__DC_HPD_EN 28u
#define RDNA3_DCN_M_AUX_SW_CONTROL__AUX_SW_GO 0x00000001u
#define RDNA3_DCN_S_AUX_SW_CONTROL__AUX_SW_GO 0u
#define RDNA3_DCN_M_AUX_SW_CONTROL__AUX_SW_START_DELAY 0x000000f0u
#define RDNA3_DCN_S_AUX_SW_CONTROL__AUX_SW_START_DELAY 4u
#define RDNA3_DCN_M_AUX_SW_CONTROL__AUX_SW_WR_BYTES 0x001f0000u
#define RDNA3_DCN_S_AUX_SW_CONTROL__AUX_SW_WR_BYTES 16u
#define RDNA3_DCN_M_AUX_SW_STATUS__AUX_SW_DONE 0x00000001u
#define RDNA3_DCN_S_AUX_SW_STATUS__AUX_SW_DONE 0u
#define RDNA3_DCN_M_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT 0x1f000000u
#define RDNA3_DCN_S_AUX_SW_STATUS__AUX_SW_REPLY_BYTE_COUNT 24u
#define RDNA3_DCN_M_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK 0x00000002u
#define RDNA3_DCN_S_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK 1u

/* ---- cold bring-up (generated from dcn_3_2_0_offset.h) ---- */
#define RDNA3_DCN_DMCUB_CNTL2 0x0200u
#define RDNA3_DCN_MMHUBBUB_SOFT_RESET 0x0342u
#define RDNA3_DCN_DCN_VM_FB_LOCATION_BASE 0x0475u
#define RDNA3_DCN_DCN_VM_FB_OFFSET 0x0477u
#define RDNA3_DCN_DMCUB_SCRATCH7 0x01eau
#define RDNA3_DCN_DMCUB_SCRATCH14 0x01f1u
#define RDNA3_DCN_DMCUB_INBOX1_BASE_ADDRESS 0x01d4u
#define RDNA3_DCN_DMCUB_INBOX1_SIZE 0x01d5u
#define RDNA3_DCN_DMCUB_REGION3_CW1_OFFSET 0x01b7u
#define RDNA3_DCN_DMCUB_REGION3_CW1_OFFSET_HIGH 0x01b8u
#define RDNA3_DCN_DMCUB_REGION3_CW1_BASE_ADDRESS 0x01a6u
#define RDNA3_DCN_DMCUB_REGION3_CW1_TOP_ADDRESS 0x01aeu
#define RDNA3_DCN_DMCUB_REGION3_CW3_OFFSET 0x01bbu
#define RDNA3_DCN_DMCUB_REGION3_CW3_OFFSET_HIGH 0x01bcu
#define RDNA3_DCN_DMCUB_REGION3_CW3_BASE_ADDRESS 0x01a8u
#define RDNA3_DCN_DMCUB_REGION3_CW3_TOP_ADDRESS 0x01b0u
#define RDNA3_DCN_DMCUB_REGION3_CW4_OFFSET 0x01bdu
#define RDNA3_DCN_DMCUB_REGION3_CW4_OFFSET_HIGH 0x01beu
#define RDNA3_DCN_DMCUB_REGION3_CW4_BASE_ADDRESS 0x01a9u
#define RDNA3_DCN_DMCUB_REGION3_CW4_TOP_ADDRESS 0x01b1u
/* MPC registers use DCN base index 3. */
#define RDNA3_DCN_MPC_BASE_IDX 3
#define RDNA3_DCN_MPCC_TOP_SEL(i) (0x0000u + (i) * 0x15u)
#define RDNA3_DCN_MPCC_BOT_SEL(i) (0x0001u + (i) * 0x15u)
#define RDNA3_DCN_MPCC_OPP_ID(i) (0x0002u + (i) * 0x15u)
#define RDNA3_DCN_MPC_OUT_MUX(i) (0x03d8u + (i) * 0x4u)
#define RDNA3_DCN_OPTC_DATA_SOURCE(i) (0x1acbu + (i) * 0x10u)
#define RDNA3_DCN_DIG_FE_CNTL(i) (0x208bu + (i) * 0x100u)
#define RDNA3_DCN_DP_LINK_CNTL(i) (0x2108u + (i) * 0x100u)
#define RDNA3_DCN_DP_VID_STREAM_CNTL(i) (0x210cu + (i) * 0x100u)
#define RDNA3_DCN_DP_STEER_FIFO(i) (0x210du + (i) * 0x100u)
#define RDNA3_DCN_DP_VID_TIMING(i) (0x2110u + (i) * 0x100u)
#define RDNA3_DCN_DP_VID_N(i) (0x2111u + (i) * 0x100u)
#define RDNA3_DCN_DP_VID_M(i) (0x2112u + (i) * 0x100u)
#define RDNA3_DCN_DP_DPHY_CNTL(i) (0x2117u + (i) * 0x100u)
#define RDNA3_DCN_DP_DPHY_TRAINING_PATTERN_SEL(i) (0x2118u + (i) * 0x100u)


/* ---- DCCG (base index 1), HUBBUB, DPP, OPP, OPTC (base index 2) ---- */
#define RDNA3_DCN_DCCG_BASE_IDX 1
#define RDNA3_DCN_DPPCLK_DTO_CTRL 0x00b6u
#define RDNA3_DCN_DCHUBBUB_ARB_SAT_LEVEL 0x04fau
#define RDNA3_DCN_DCHUBBUB_ARB_DF_REQ_OUTSTAND 0x04f9u
#define RDNA3_DCN_DPPCLK_DTO_PARAM(i) (0x0099u + (i) * 0x1u)
#define RDNA3_DCN_OTG_PIXEL_RATE_CNTL(i) (0x0080u + (i) * 0x4u)
#define RDNA3_DCN_DP_DTO_PHASE(i) (0x0081u + (i) * 0x4u)
#define RDNA3_DCN_DP_DTO_MODULO(i) (0x0082u + (i) * 0x4u)
#define RDNA3_DCN_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK(i) (0x04feu + (i) * 0x9u)
#define RDNA3_DCN_DCHUBBUB_ARB_REFCYC_PER_TRIP_TO_MEMORY(i) (0x0500u + (i) * 0x9u)
#define RDNA3_DCN_DCHUBBUB_ARB_ALLOW_SR_ENTER_WATERMARK(i) (0x0501u + (i) * 0x9u)
#define RDNA3_DCN_DCHUBBUB_ARB_ALLOW_SR_EXIT_WATERMARK(i) (0x0502u + (i) * 0x9u)
#define RDNA3_DCN_DCHUBBUB_ARB_UCLK_PSTATE_CHANGE_WATERMARK(i) (0x0503u + (i) * 0x9u)
#define RDNA3_DCN_DCHUBBUB_ARB_FCLK_PSTATE_CHANGE_WATERMARK(i) (0x0504u + (i) * 0x9u)
#define RDNA3_DCN_DCHUBBUB_ARB_FRAC_URG_BW_NOM(i) (0x0505u + (i) * 0x9u)
#define RDNA3_DCN_DCHUBBUB_ARB_FRAC_URG_BW_FLIP(i) (0x0506u + (i) * 0x9u)
#define RDNA3_DCN_DPP_CONTROL(i) (0x0cc5u + (i) * 0x16bu)
#define RDNA3_DCN_CNVC_SURFACE_PIXEL_FORMAT(i) (0x0ccfu + (i) * 0x16bu)
#define RDNA3_DCN_FORMAT_CONTROL(i) (0x0cd0u + (i) * 0x16bu)
#define RDNA3_DCN_SCL_MODE(i) (0x0cfbu + (i) * 0x16bu)
#define RDNA3_DCN_RECOUT_START(i) (0x0d11u + (i) * 0x16bu)
#define RDNA3_DCN_RECOUT_SIZE(i) (0x0d12u + (i) * 0x16bu)
#define RDNA3_DCN_MPC_SIZE(i) (0x0d13u + (i) * 0x16bu)
#define RDNA3_DCN_CM_CONTROL(i) (0x0d20u + (i) * 0x16bu)
#define RDNA3_DCN_OPP_PIPE_CONTROL(i) (0x188cu + (i) * 0x5au)
#define RDNA3_DCN_FMT_CONTROL(i) (0x1840u + (i) * 0x5au)
#define RDNA3_DCN_FMT_BIT_DEPTH_CONTROL(i) (0x1841u + (i) * 0x5au)
#define RDNA3_DCN_OPPBUF_CONTROL(i) (0x1884u + (i) * 0x5au)
#define RDNA3_DCN_OPTC_WIDTH_CONTROL(i) (0x1aceu + (i) * 0x10u)


/* ---- DMCUB outbox1, region5, CW5/CW6 ---- */
#define RDNA3_DCN_DMCUB_OUTBOX1_BASE_ADDRESS 0x01dcu
#define RDNA3_DCN_DMCUB_OUTBOX1_SIZE 0x01ddu
#define RDNA3_DCN_DMCUB_OUTBOX1_RPTR 0x01dfu
#define RDNA3_DCN_DMCUB_OUTBOX1_WPTR 0x01deu
#define RDNA3_DCN_DMCUB_REGION5_OFFSET 0x0198u
#define RDNA3_DCN_DMCUB_REGION5_OFFSET_HIGH 0x0199u
#define RDNA3_DCN_DMCUB_REGION5_TOP_ADDRESS 0x01a2u
#define RDNA3_DCN_DMCUB_REGION3_CW5_OFFSET 0x01bfu
#define RDNA3_DCN_DMCUB_REGION3_CW5_OFFSET_HIGH 0x01c0u
#define RDNA3_DCN_DMCUB_REGION3_CW5_BASE_ADDRESS 0x01aau
#define RDNA3_DCN_DMCUB_REGION3_CW5_TOP_ADDRESS 0x01b2u
#define RDNA3_DCN_DMCUB_REGION3_CW6_OFFSET 0x01c1u
#define RDNA3_DCN_DMCUB_REGION3_CW6_OFFSET_HIGH 0x01c2u
#define RDNA3_DCN_DMCUB_REGION3_CW6_BASE_ADDRESS 0x01abu
#define RDNA3_DCN_DMCUB_REGION3_CW6_TOP_ADDRESS 0x01b3u

#endif

#ifdef __cplusplus
}
#endif

#endif /* GFX11_REGS_H */
