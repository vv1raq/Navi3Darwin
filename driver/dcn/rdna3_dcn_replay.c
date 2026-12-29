/* DCN 3.2 pipe replay table and application, from a Linux capture of one lit
 * pipe (1920x1080@60 over DisplayPort). */

#include "rdna3_dcn_replay.h"
#include "rdna3_dcn_internal.h"
#include "mode_timing.h"

const rdna3_dcn_replay_entry_t rdna3_dcn_replay_table[] = {
    {1, 1, 0x81u,   0x046cf710u, "DP_DTO_PHASE"},
    {1, 1, 0x82u,   0x2ab77490u, "DP_DTO_MODULO"},
    {1, 1, 0x6fu,   0x00000db2u, "OTG_PIXEL_RATE_DIV"},
    {1, 1, 0x80u,   0x00011090u, "OTG_PIXEL_RATE_CNTL"},
    {1, 1, 0x83u,   0x00000000u, "OTG_PHYPLL_PIXEL_RATE_CNTL"},
    {1, 1, 0xa4u,   0x00000401u, "SYMCLK_CLOCK_ENABLE"},
    {2, 2, 0x1acfu, 0x00000007u, "OPTC_INPUT_CLOCK_CONTROL"},
    {2, 2, 0x1b85u, 0x00010103u, "OTG_CLOCK_CONTROL"},
    {2, 2, 0x1e2cu, 0x00000002u, "OPTC_CLOCK_CONTROL"},
    {3, 2, 0x1b2au, 0x00000897u, "OTG_H_TOTAL"},
    {3, 2, 0x1b2bu, 0x00c00840u, "OTG_H_BLANK_START_END"},
    {3, 2, 0x1b2cu, 0x002c0000u, "OTG_H_SYNC_A"},
    {3, 2, 0x1b2du, 0x00000000u, "OTG_H_SYNC_A_CNTL"},
    {3, 2, 0x1b2eu, 0x00030000u, "OTG_H_TIMING_CNTL"},
    {3, 2, 0x1b2fu, 0x00000464u, "OTG_V_TOTAL"},
    {3, 2, 0x1b30u, 0x00000464u, "OTG_V_TOTAL_MIN"},
    {3, 2, 0x1b31u, 0x00000464u, "OTG_V_TOTAL_MAX"},
    {3, 2, 0x1b33u, 0x00020003u, "OTG_V_TOTAL_CONTROL"},
    {3, 2, 0x1b36u, 0x00290461u, "OTG_V_BLANK_START_END"},
    {3, 2, 0x1b37u, 0x00050000u, "OTG_V_SYNC_A"},
    {3, 2, 0x1b38u, 0x00000000u, "OTG_V_SYNC_A_CNTL"},
    {3, 2, 0x1b86u, 0x0000002cu, "OTG_VSTARTUP_PARAM"},
    {3, 2, 0x1b87u, 0x00f70226u, "OTG_VUPDATE_PARAM"},
    {3, 2, 0x1b88u, 0x00000148u, "OTG_VREADY_PARAM"},
    {3, 2, 0x1acbu, 0xfff00000u, "OPTC_DATA_SOURCE_SELECT"},
    {3, 2, 0x1accu, 0x00000000u, "OPTC_DATA_FORMAT_CONTROL"},
    {4, 2, 0x188cu, 0x00000003u, "OPP_PIPE_CONTROL"},
    {4, 2, 0x1840u, 0x00000000u, "FMT_CONTROL"},
    {4, 2, 0x1841u, 0x0000d100u, "FMT_BIT_DEPTH_CONTROL"},
    {4, 2, 0x1845u, 0x00000001u, "FMT_CLAMP_CNTL"},
    {4, 2, 0x183fu, 0x00000001u, "FMT_DYNAMIC_EXP_CNTL"},
    {4, 2, 0x1856u, 0x07800438u, "DPG_DIMENSIONS"},
    {5, 3, 0x3d8u,  0x00000100u, "MPC_OUT_MUX"},
    {5, 3, 0x3d9u,  0x00fff000u, "MPC_OUT_DENORM_CONTROL"},
    {5, 3, 0x3dau,  0x00fff000u, "MPC_OUT_DENORM_CLAMP_GY"},
    {5, 3, 0x3dbu,  0x00fff000u, "MPC_OUT_DENORM_CLAMP_BCB"},
    {5, 3, 0x3f1u,  0x00000081u, "MPC_OUT_CSC_MODE"},
    {6, 2, 0x248bu, 0x01000100u, "DIG_FE_CNTL"},
    {6, 2, 0x24b1u, 0x40001000u, "DIG_BE_CNTL"},
    {6, 2, 0x2491u, 0x0000011du, "DIG_FIFO_CTRL0"},
    {6, 2, 0x2492u, 0x21c98000u, "DIG_FIFO_CTRL1"},
    {6, 2, 0x2509u, 0x42000000u, "DP_PIXEL_FORMAT"},
    {6, 2, 0x250au, 0x40000000u, "DP_MSA_COLORIMETRY"},
    {6, 2, 0x250eu, 0x00000000u, "DP_MSA_MISC"},
    {6, 2, 0x2510u, 0x00000500u, "DP_VID_TIMING"},
    {6, 2, 0x2511u, 0x00008000u, "DP_VID_N"},
    {6, 2, 0x2512u, 0x00007595u, "DP_VID_M"},
    {6, 2, 0x254cu, 0x08980465u, "DP_MSA_TIMING_PARAM1"},
    {6, 2, 0x254du, 0x00c00029u, "DP_MSA_TIMING_PARAM2"},
    {6, 2, 0x254eu, 0x002c0005u, "DP_MSA_TIMING_PARAM3"},
    {6, 2, 0x254fu, 0x07800438u, "DP_MSA_TIMING_PARAM4"},
    {6, 2, 0x2515u, 0x01000000u, "DP_VID_MSA_VBID"},
    {6, 2, 0x2513u, 0x10102000u, "DP_LINK_FRAMING_CNTL"},
    {6, 2, 0x250du, 0x3f000000u, "DP_STEER_FIFO"},
    {7, 2, 0x1b41u, 0x00001201u, "OTG_CONTROL"},
    {8, 2, 0x1854u, 0x00661001u, "DPG_CONTROL"},
    {9, 2, 0x250cu, 0x00000001u, "DP_VID_STREAM_CNTL"},
};

const uint32_t rdna3_dcn_replay_count =
    sizeof(rdna3_dcn_replay_table) / sizeof(rdna3_dcn_replay_table[0]);

int rdna3_dcn_replay_pipe(rdna3_core_t* c, uint32_t pipe, uint64_t mc_addr,
                          const struct navi3_mode* mode, uint32_t bringup_flags)
{
    dcn_loc_t l;
    int rc;

    if (!c || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET));
    TRY(dcn_locate(c, &l));

    struct navi3_mode_ctx ctx = {};
    struct navi3_mode base = {};
    if (mode) {
        base = *mode;
        ctx.mode = &base;
        ctx.pitch_pixels = navi3_pitch_pixels(base.h_active);
        ctx.lanes = 4;   /* the capture is a 4-lane DP link */
    }

    for (uint32_t i = 0; i < rdna3_dcn_replay_count; i++) {
        const rdna3_dcn_replay_entry_t* e = &rdna3_dcn_replay_table[i];
        uint32_t val = e->value;

        if (mode) {
            uint32_t out = val;
            if (navi3_mode_register(e->name, val, &ctx, &out))
                val = out;
        }

        TRY(wr(c, l.base, e->dword, val));
    }

    /* The capture does not include the scanout address (it was a live surface):
     * program HUBP0 to the caller's surface once the pipe is lit. */
    if (mc_addr)
        return rdna3_dcn_set_scanout(c, pipe, mc_addr, NULL);
    return RDNA3_OK;
}
