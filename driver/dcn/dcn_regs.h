// Navi3Darwin DCN 3.2 register map.
// Dword offsets from the DMU block base index 2. Derived from the vendor Linux headers
// (dcn_3_2_0_offset.h / dcn_3_2_1_offset.h, MIT licence) and cross-checked against host tests.

#ifndef NAVI3_DCN_REGS_H
#define NAVI3_DCN_REGS_H

#include <stdint.h>

#define NAVI3_DCN_MAX_PIPES   4u
#define NAVI3_DCN_BASE_IDX    2u
#define NAVI3_DCN_DIG_STRIDE  0x100u   // DIG0..DIG4 and DP0..DP4 sit 0x100 dwords apart

/* ---- OTG (timing generator) ---- */
#define NAVI3_DCN_OTG_CONTROL(pipe)      (0x1b41u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_STATUS(pipe)       (0x1b49u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_STATUS_POSITION(pipe) (0x1b4au + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_H_TOTAL(pipe)      (0x1b2au + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_H_BLANK(pipe)      (0x1b2bu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_H_SYNC_A(pipe)     (0x1b2cu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_H_SYNC_A_CNTL(pipe) (0x1b2du + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_H_TIMING_CNTL(pipe) (0x1b2eu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_V_TOTAL(pipe)      (0x1b2fu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_V_TOTAL_MIN(pipe)  (0x1b30u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_V_TOTAL_MAX(pipe)  (0x1b31u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_V_TOTAL_MID(pipe)  (0x1b32u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_V_TOTAL_CONTROL(pipe) (0x1b33u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_V_TOTAL_INT_STATUS(pipe) (0x1b34u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_VSYNC_NOM_INT_STATUS(pipe) (0x1b35u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_V_BLANK(pipe)      (0x1b36u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_V_SYNC_A(pipe)     (0x1b37u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_V_SYNC_A_CNTL(pipe) (0x1b38u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_TRIGA_CNTL(pipe)   (0x1b39u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_TRIGA_MANUAL_TRIG(pipe) (0x1b3au + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_TRIGB_CNTL(pipe)   (0x1b3bu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_TRIGB_MANUAL_TRIG(pipe) (0x1b3cu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_FORCE_COUNT_NOW(pipe) (0x1b3du + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_FLOW_CONTROL(pipe) (0x1b3eu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_STEREO_FORCE_NEXT_EYE(pipe) (0x1b3fu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CONTROL_REG(pipe)  (0x1b41u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_INTERLACE_CONTROL(pipe) (0x1b44u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_INTERLACE_STATUS(pipe) (0x1b45u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_PIXEL_DATA_READBACK0(pipe) (0x1b47u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_PIXEL_DATA_READBACK1(pipe) (0x1b48u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_STATUS2(pipe)      (0x1b49u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_STATUS_POSITION2(pipe) (0x1b4au + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_NOM_VERT_POSITION(pipe) (0x1b4bu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_STATUS_FRAME_COUNT(pipe) (0x1b4cu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_STATUS_VF_COUNT(pipe) (0x1b4du + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_STATUS_HV_COUNT(pipe) (0x1b4eu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_COUNT_CONTROL(pipe) (0x1b4fu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_COUNT_RESET(pipe)  (0x1b50u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_MANUAL_FORCE_VSYNC_NEXT_LINE(pipe) (0x1b51u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_VERT_SYNC_CONTROL(pipe) (0x1b52u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_STEREO_STATUS(pipe) (0x1b53u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_STEREO_CONTROL(pipe) (0x1b54u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_SNAPSHOT_STATUS(pipe) (0x1b55u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_SNAPSHOT_CONTROL(pipe) (0x1b56u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_SNAPSHOT_POSITION(pipe) (0x1b57u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_SNAPSHOT_FRAME(pipe) (0x1b58u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_INTERRUPT_CONTROL(pipe) (0x1b59u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_UPDATE_LOCK(pipe)  (0x1b5au + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_DOUBLE_BUFFER_CONTROL(pipe) (0x1b5bu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_MASTER_EN(pipe)    (0x1b5cu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_VERTICAL_INTERRUPT0_POSITION(pipe) (0x1b62u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_VERTICAL_INTERRUPT0_CONTROL(pipe) (0x1b63u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_VERTICAL_INTERRUPT1_POSITION(pipe) (0x1b64u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_VERTICAL_INTERRUPT1_CONTROL(pipe) (0x1b65u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_VERTICAL_INTERRUPT2_POSITION(pipe) (0x1b66u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_VERTICAL_INTERRUPT2_CONTROL(pipe) (0x1b67u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC_CNTL(pipe)     (0x1b68u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC0_WINDOWA_X_CONTROL(pipe) (0x1b69u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC0_WINDOWA_Y_CONTROL(pipe) (0x1b6au + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC0_WINDOWB_X_CONTROL(pipe) (0x1b6bu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC0_WINDOWB_Y_CONTROL(pipe) (0x1b6cu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC0_DATA_RG(pipe) (0x1b6du + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC0_DATA_B(pipe)  (0x1b6eu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC1_WINDOWA_X_CONTROL(pipe) (0x1b6fu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC1_WINDOWA_Y_CONTROL(pipe) (0x1b70u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC1_WINDOWB_X_CONTROL(pipe) (0x1b71u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC1_WINDOWB_Y_CONTROL(pipe) (0x1b72u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC1_DATA_RG(pipe) (0x1b73u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC1_DATA_B(pipe)  (0x1b74u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC2_DATA_RG(pipe) (0x1b75u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC2_DATA_B(pipe)  (0x1b76u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC3_DATA_RG(pipe) (0x1b77u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC3_DATA_B(pipe)  (0x1b78u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC_SIG_RED_GREEN_MASK(pipe) (0x1b79u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CRC_SIG_BLUE_CONTROL_MASK(pipe) (0x1b7au + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_STATIC_SCREEN_CONTROL(pipe) (0x1b81u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_3D_STRUCTURE_CONTROL(pipe) (0x1b82u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_GSL_VSYNC_GAP(pipe) (0x1b83u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_MASTER_UPDATE_MODE(pipe) (0x1b84u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_CLOCK_CONTROL(pipe) (0x1b85u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_VSTARTUP_PARAM(pipe) (0x1b86u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_VUPDATE_PARAM(pipe) (0x1b87u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_VREADY_PARAM(pipe) (0x1b88u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_GLOBAL_SYNC_STATUS(pipe) (0x1b89u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_MASTER_UPDATE_LOCK(pipe) (0x1b8au + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_GSL_CONTROL(pipe)  (0x1b8bu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_GSL_WINDOW_X(pipe) (0x1b8cu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_GSL_WINDOW_Y(pipe) (0x1b8du + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_VUPDATE_KEEPOUT(pipe) (0x1b8eu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_GLOBAL_CONTROL0(pipe) (0x1b8fu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_GLOBAL_CONTROL1(pipe) (0x1b90u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_GLOBAL_CONTROL2(pipe) (0x1b91u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_GLOBAL_CONTROL3(pipe) (0x1b92u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_GLOBAL_CONTROL4(pipe) (0x1b93u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_TRIG_MANUAL_CONTROL(pipe) (0x1b94u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_MANUAL_FLOW_CONTROL(pipe) (0x1b95u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_DRR_TIMING_INT_STATUS(pipe) (0x1b96u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_DRR_V_TOTAL_REACH_RANGE(pipe) (0x1b97u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_DRR_V_TOTAL_CHANGE(pipe) (0x1b98u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_DRR_TRIGGER_WINDOW(pipe) (0x1b99u + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_DRR_CONTROL(pipe)  (0x1b9au + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_M_CONST_DTO0(pipe) (0x1b9bu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_M_CONST_DTO1(pipe) (0x1b9cu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_REQUEST_CONTROL(pipe) (0x1b9du + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_DSC_START_POSITION(pipe) (0x1b9eu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_PIPE_UPDATE_STATUS(pipe) (0x1b9fu + (pipe) * 0x80u)
#define NAVI3_DCN_OTG_SPARE_REGISTER(pipe) (0x1ba1u + (pipe) * 0x80u)
#define NAVI3_DCN_OPTC_CLOCK_CONTROL(pipe) (0x1e2cu + (pipe) * 0x80u)
#define NAVI3_DCN_OPTC_MISC_SPARE_REGISTER(pipe) (0x1e31u + (pipe) * 0x80u)

/* ---- HUBP / HUBPREQ (surface scanout) ---- */
#define NAVI3_DCN_HUBP_DCSURF_SURFACE_CONFIG(pipe)     (0x05e5u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCSURF_ADDR_CONFIG(pipe)        (0x05e6u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCSURF_TILING_CONFIG(pipe)      (0x05e7u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCSURF_PRI_VIEWPORT_START(pipe) (0x05e9u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCSURF_PRI_VIEWPORT_DIMENSION(pipe) (0x05eau + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCSURF_PRI_VIEWPORT_START_C(pipe) (0x05ebu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCSURF_PRI_VIEWPORT_DIMENSION_C(pipe) (0x05ecu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCSURF_SEC_VIEWPORT_START(pipe) (0x05edu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCSURF_SEC_VIEWPORT_DIMENSION(pipe) (0x05eeu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCSURF_SEC_VIEWPORT_START_C(pipe) (0x05efu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCSURF_SEC_VIEWPORT_DIMENSION_C(pipe) (0x05f0u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCHUBP_REQ_SIZE_CONFIG(pipe)    (0x05f1u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCHUBP_REQ_SIZE_CONFIG_C(pipe)  (0x05f2u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCHUBP_CNTL(pipe)               (0x05f3u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_HUBP_CLK_CNTL(pipe)             (0x05f4u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCHUBP_VMPG_CONFIG(pipe)        (0x05f5u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCHUBP_MALL_CONFIG(pipe)        (0x05f6u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_DCHUBP_MALL_SUB_VP(pipe)        (0x05f7u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_HUBPREQ_DEBUG_DB(pipe)          (0x05f8u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_HUBPREQ_DEBUG(pipe)             (0x05f9u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_HUBP_MEASURE_WIN_CTRL_DCFCLK(pipe) (0x05fdu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_HUBP_MEASURE_WIN_CTRL_DPPCLK(pipe) (0x05feu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBP_HUBP_MALL_STATUS(pipe)          (0x05ffu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SURFACE_PITCH(pipe)   (0x0607u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SURFACE_PITCH_C(pipe) (0x0608u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_VMID_SETTINGS_0(pipe)        (0x0609u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(pipe) (0x060au + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(pipe) (0x060bu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_C(pipe) (0x060cu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH_C(pipe) (0x060du + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SECONDARY_SURFACE_ADDRESS(pipe) (0x060eu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH(pipe) (0x060fu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SECONDARY_SURFACE_ADDRESS_C(pipe) (0x0610u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SECONDARY_SURFACE_ADDRESS_HIGH_C(pipe) (0x0611u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS(pipe) (0x0612u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH(pipe) (0x0613u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS_C(pipe) (0x0614u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH_C(pipe) (0x0615u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SECONDARY_META_SURFACE_ADDRESS(pipe) (0x0616u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SECONDARY_META_SURFACE_ADDRESS_HIGH(pipe) (0x0617u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SECONDARY_META_SURFACE_ADDRESS_C(pipe) (0x0618u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SECONDARY_META_SURFACE_ADDRESS_HIGH_C(pipe) (0x0619u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SURFACE_CONTROL(pipe) (0x061au + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(pipe)    (0x061bu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL2(pipe)   (0x061cu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SURFACE_FLIP_INTERRUPT(pipe) (0x061fu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SURFACE_INUSE(pipe)   (0x0620u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SURFACE_INUSE_HIGH(pipe) (0x0621u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SURFACE_INUSE_C(pipe) (0x0622u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SURFACE_INUSE_HIGH_C(pipe) (0x0623u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SURFACE_EARLIEST_INUSE(pipe) (0x0624u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SURFACE_EARLIEST_INUSE_HIGH(pipe) (0x0625u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SURFACE_EARLIEST_INUSE_C(pipe) (0x0626u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCSURF_SURFACE_EARLIEST_INUSE_HIGH_C(pipe) (0x0627u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_EXPANSION_MODE(pipe)     (0x0628u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_TTU_QOS_WM(pipe)         (0x0629u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_GLOBAL_TTU_CNTL(pipe)    (0x062au + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_SURF0_TTU_CNTL0(pipe)    (0x062bu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_SURF0_TTU_CNTL1(pipe)    (0x062cu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_SURF1_TTU_CNTL0(pipe)    (0x062du + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_SURF1_TTU_CNTL1(pipe)    (0x062eu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_CUR0_TTU_CNTL0(pipe)     (0x062fu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_CUR0_TTU_CNTL1(pipe)     (0x0630u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_CUR1_TTU_CNTL0(pipe)     (0x0631u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_CUR1_TTU_CNTL1(pipe)     (0x0632u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_DMDATA_VM_CNTL(pipe)     (0x0633u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_VM_SYSTEM_APERTURE_LOW_ADDR(pipe) (0x0634u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_VM_SYSTEM_APERTURE_HIGH_ADDR(pipe) (0x0635u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DCN_VM_MX_L1_TLB_CNTL(pipe)  (0x0642u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_BLANK_OFFSET_0(pipe)         (0x0643u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_BLANK_OFFSET_1(pipe)         (0x0644u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DST_DIMENSIONS(pipe)         (0x0645u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_DST_AFTER_SCALER(pipe)       (0x0646u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_PREFETCH_SETTINGS(pipe)      (0x0647u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_PREFETCH_SETTINGS_C(pipe)    (0x0648u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_VBLANK_PARAMETERS_0(pipe)    (0x0649u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_VBLANK_PARAMETERS_1(pipe)    (0x064au + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_VBLANK_PARAMETERS_2(pipe)    (0x064bu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_VBLANK_PARAMETERS_3(pipe)    (0x064cu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_VBLANK_PARAMETERS_4(pipe)    (0x064du + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_VBLANK_PARAMETERS_5(pipe)    (0x0662u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_VBLANK_PARAMETERS_6(pipe)    (0x0663u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_FLIP_PARAMETERS_0(pipe)      (0x064eu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_FLIP_PARAMETERS_1(pipe)      (0x064fu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_FLIP_PARAMETERS_2(pipe)      (0x0650u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_FLIP_PARAMETERS_3(pipe)      (0x0664u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_FLIP_PARAMETERS_4(pipe)      (0x0665u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_FLIP_PARAMETERS_5(pipe)      (0x0666u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_FLIP_PARAMETERS_6(pipe)      (0x0667u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_UCLK_PSTATE_FORCE(pipe)      (0x0668u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_HUBPREQ_STATUS_REG0(pipe)    (0x0669u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_HUBPREQ_STATUS_REG1(pipe)    (0x066au + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPREQ_HUBPREQ_STATUS_REG2(pipe)    (0x066bu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPRET_HUBPRET_CONTROL(pipe)        (0x066cu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPRET_HUBPRET_MEM_PWR_CTRL(pipe)   (0x066du + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPRET_HUBPRET_MEM_PWR_STATUS(pipe) (0x066eu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPRET_HUBPRET_READ_LINE_CTRL0(pipe) (0x066fu + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPRET_HUBPRET_READ_LINE_CTRL1(pipe) (0x0670u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPRET_HUBPRET_READ_LINE0(pipe)     (0x0671u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPRET_HUBPRET_READ_LINE1(pipe)     (0x0672u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPRET_HUBPRET_INTERRUPT(pipe)      (0x0673u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPRET_HUBPRET_READ_LINE_VALUE(pipe) (0x0674u + (pipe) * 0xdcu)
#define NAVI3_DCN_HUBPRET_HUBPRET_READ_LINE_STATUS(pipe) (0x0675u + (pipe) * 0xdcu)

/* ---- DCCG (display clock) ---- */
#define NAVI3_DCN_DCCG_GATE_DISABLE_CNTL      0x0074u
#define NAVI3_DCN_DCCG_GATE_DISABLE_CNTL2     0x007cu
#define NAVI3_DCN_DCCG_GATE_DISABLE_CNTL3     0x005au
#define NAVI3_DCN_DCCG_GATE_DISABLE_CNTL4     0x0049u
#define NAVI3_DCN_DCCG_GATE_DISABLE_CNTL5     0x0069u
#define NAVI3_DCN_DCCG_INTERRUPT_DEST         0x0148u
#define NAVI3_DCN_DMU_CLK_CNTL                0x00cbu

/* ---- DMCUB (display microcontroller) ---- */
#define NAVI3_DCN_DMCUB_REGION0_OFFSET        0x018eu
#define NAVI3_DCN_DMCUB_REGION0_OFFSET_HIGH   0x018fu
#define NAVI3_DCN_DMCUB_REGION0_TOP_ADDRESS   0x019eu
#define NAVI3_DCN_DMCUB_REGION5_OFFSET        0x0198u
#define NAVI3_DCN_DMCUB_REGION5_OFFSET_HIGH   0x0199u
#define NAVI3_DCN_DMCUB_REGION5_TOP_ADDRESS   0x01a2u
#define NAVI3_DCN_DMCUB_REGION3_CW0_OFFSET    0x01b5u
#define NAVI3_DCN_DMCUB_REGION3_CW0_OFFSET_HIGH 0x01b6u
#define NAVI3_DCN_DMCUB_REGION3_CW0_BASE_ADDRESS 0x01a5u
#define NAVI3_DCN_DMCUB_REGION3_CW0_TOP_ADDRESS 0x01adu
#define NAVI3_DCN_DMCUB_REGION3_CW1_OFFSET    0x01b7u
#define NAVI3_DCN_DMCUB_REGION3_CW1_OFFSET_HIGH 0x01b8u
#define NAVI3_DCN_DMCUB_REGION3_CW1_BASE_ADDRESS 0x01a6u
#define NAVI3_DCN_DMCUB_REGION3_CW1_TOP_ADDRESS 0x01aeu
#define NAVI3_DCN_DMCUB_REGION3_CW2_OFFSET    0x01b9u
#define NAVI3_DCN_DMCUB_REGION3_CW2_OFFSET_HIGH 0x01bau
#define NAVI3_DCN_DMCUB_REGION3_CW2_BASE_ADDRESS 0x01a7u
#define NAVI3_DCN_DMCUB_REGION3_CW2_TOP_ADDRESS 0x01afu
#define NAVI3_DCN_DMCUB_REGION3_CW3_OFFSET    0x01bbu
#define NAVI3_DCN_DMCUB_REGION3_CW3_OFFSET_HIGH 0x01bcu
#define NAVI3_DCN_DMCUB_REGION3_CW3_BASE_ADDRESS 0x01a8u
#define NAVI3_DCN_DMCUB_REGION3_CW3_TOP_ADDRESS 0x01b0u
#define NAVI3_DCN_DMCUB_REGION3_CW4_OFFSET    0x01bdu
#define NAVI3_DCN_DMCUB_REGION3_CW4_OFFSET_HIGH 0x01beu
#define NAVI3_DCN_DMCUB_REGION3_CW4_BASE_ADDRESS 0x01a9u
#define NAVI3_DCN_DMCUB_REGION3_CW4_TOP_ADDRESS 0x01b1u
#define NAVI3_DCN_DMCUB_REGION3_CW5_OFFSET    0x01bfu
#define NAVI3_DCN_DMCUB_REGION3_CW5_OFFSET_HIGH 0x01c0u
#define NAVI3_DCN_DMCUB_REGION3_CW5_BASE_ADDRESS 0x01aau
#define NAVI3_DCN_DMCUB_REGION3_CW5_TOP_ADDRESS 0x01b2u
#define NAVI3_DCN_DMCUB_REGION3_CW6_OFFSET    0x01c1u
#define NAVI3_DCN_DMCUB_REGION3_CW6_OFFSET_HIGH 0x01c2u
#define NAVI3_DCN_DMCUB_REGION3_CW6_BASE_ADDRESS 0x01abu
#define NAVI3_DCN_DMCUB_REGION3_CW6_TOP_ADDRESS 0x01b3u
#define NAVI3_DCN_DMCUB_SEC_CNTL              0x01ceu
#define NAVI3_DCN_DMCUB_MEM_CNTL              0x01cfu
#define NAVI3_DCN_DMCUB_INBOX0_WPTR           0x01d2u
#define NAVI3_DCN_DMCUB_INBOX0_RPTR           0x01d3u
#define NAVI3_DCN_DMCUB_INBOX1_WPTR           0x01d6u
#define NAVI3_DCN_DMCUB_INBOX1_RPTR           0x01d7u
#define NAVI3_DCN_DMCUB_INBOX1_SIZE           0x01d5u
#define NAVI3_DCN_DMCUB_INBOX1_BASE_ADDRESS   0x01d4u
#define NAVI3_DCN_DMCUB_OUTBOX1_WPTR          0x01deu
#define NAVI3_DCN_DMCUB_OUTBOX1_RPTR          0x01dfu
#define NAVI3_DCN_DMCUB_OUTBOX1_SIZE          0x01ddu
#define NAVI3_DCN_DMCUB_OUTBOX1_BASE_ADDRESS  0x01dcu
#define NAVI3_DCN_DMCUB_GPINT_DATAIN0         0x01f7u
#define NAVI3_DCN_DMCUB_GPINT_DATAIN1         0x01f8u
#define NAVI3_DCN_DMCUB_SCRATCH0              0x01e3u
#define NAVI3_DCN_DMCUB_SCRATCH7              0x01eau
#define NAVI3_DCN_DMCUB_SCRATCH8              0x01ebu
#define NAVI3_DCN_DMCUB_SCRATCH14             0x01f1u
#define NAVI3_DCN_DMCUB_SCRATCH15             0x01f2u
#define NAVI3_DCN_DMCUB_CNTL                  0x01f6u
#define NAVI3_DCN_DMCUB_CNTL2                 0x0200u

/* ---- DP AUX (instance base; stride 0x1c dwords) ---- */
#define NAVI3_DCN_AUX_CONTROL(inst)       (0x1f50u + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_SW_CONTROL(inst)    (0x1f51u + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_ARB_CONTROL(inst)   (0x1f52u + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_INTERRUPT_CONTROL(inst) (0x1f53u + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_SW_STATUS(inst)     (0x1f54u + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_LS_STATUS(inst)     (0x1f55u + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_SW_DATA(inst)       (0x1f56u + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_LS_DATA(inst)       (0x1f57u + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_DPHY_TX_REF_CONTROL(inst) (0x1f58u + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_DPHY_TX_CONTROL(inst) (0x1f59u + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_DPHY_RX_CONTROL0(inst) (0x1f5au + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_DPHY_RX_CONTROL1(inst) (0x1f5bu + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_DPHY_TX_STATUS(inst)  (0x1f5cu + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_DPHY_RX_STATUS(inst)  (0x01f5du + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_GTC_SYNC_CONTROL(inst)  (0x1f5eu + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_GTC_SYNC_ERROR_CONTROL(inst) (0x1f5fu + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_GTC_SYNC_CONTROLLER_STATUS(inst) (0x1f60u + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_GTC_SYNC_STATUS(inst)   (0x1f61u + (inst) * 0x1cu)
#define NAVI3_DCN_AUX_PHY_WAKE_CNTL(inst)   (0x1f66u + (inst) * 0x1cu)

/* ---- HPD ---- */
#define NAVI3_DCN_HPD_DC_HPD_INT_STATUS(inst)      (0x1f14u + (inst) * 0x08u)
#define NAVI3_DCN_HPD_DC_HPD_INT_CONTROL(inst)     (0x1f15u + (inst) * 0x08u)
#define NAVI3_DCN_HPD_DC_HPD_CONTROL(inst)         (0x1f16u + (inst) * 0x08u)
#define NAVI3_DCN_HPD_DC_HPD_FAST_TRAIN_CNTL(inst) (0x1f17u + (inst) * 0x08u)
#define NAVI3_DCN_HPD_DC_HPD_TOGGLE_FILT_CNTL(inst) (0x1f18u + (inst) * 0x08u)

/* ---- DIG / DP (instance base; DIG0=0x208b, stride 0x100) ---- */
#define NAVI3_DCN_DIG_FE_CNTL(inst)       (0x208bu + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DIG_BE_CNTL(inst)       (0x20b1u + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DIG_FIFO_CTRL0(inst)    (0x2091u + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DIG_FIFO_CTRL1(inst)    (0x2092u + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_PIXEL_FORMAT(inst)   (0x2109u + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_MSA_COLORIMETRY(inst) (0x210au + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_VID_STREAM_CNTL(inst) (0x210cu + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_STEER_FIFO(inst)     (0x210du + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_MSA_MISC(inst)       (0x210eu + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_VID_TIMING(inst)     (0x2110u + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_VID_N(inst)          (0x2111u + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_VID_M(inst)          (0x2112u + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_LINK_FRAMING_CNTL(inst) (0x2113u + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_VID_MSA_VBID(inst)   (0x2115u + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_MSA_TIMING_PARAM1(inst) (0x214cu + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_MSA_TIMING_PARAM2(inst) (0x214du + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_MSA_TIMING_PARAM3(inst) (0x214eu + (inst) * NAVI3_DCN_DIG_STRIDE)
#define NAVI3_DCN_DP_MSA_TIMING_PARAM4(inst) (0x214fu + (inst) * NAVI3_DCN_DIG_STRIDE)

/* ---- MMHUB (framebuffer location) ---- */
#define NAVI3_DCN_MMHUB_FB_LOCATION_BASE     0x08ecu
#define NAVI3_DCN_MMHUB_FB_LOCATION_TOP      0x08edu
#define NAVI3_DCN_MMHUB_FB_OFFSET            0x08d7u
#define NAVI3_DCN_MMHUB_AGP_BASE             0x08f0u
#define NAVI3_DCN_MMHUB_AGP_BOT              0x08efu
#define NAVI3_DCN_MMHUB_AGP_TOP              0x08eeu

/* Navi 33 (MMHUB 3.0.2): same registers 0x80 dwords lower */
#define NAVI3_DCN_MMHUB_302_FB_LOCATION_BASE 0x086cu
#define NAVI3_DCN_MMHUB_302_FB_LOCATION_TOP  0x086du
#define NAVI3_DCN_MMHUB_302_FB_OFFSET        0x0857u
#define NAVI3_DCN_MMHUB_302_AGP_BASE         0x0870u
#define NAVI3_DCN_MMHUB_302_AGP_BOT          0x086fu
#define NAVI3_DCN_MMHUB_302_AGP_TOP          0x086eu

#endif // NAVI3_DCN_REGS_H
