/* SMU v13 (System Management Unit, "MP1") mailbox, as used by RDNA 3 (Navi 31/32/33).
 *
 * The SMU firmware is driven through three MP1 SMN registers, the same way amdgpu does it
 * in drivers/gpu/drm/amd/pm/swsmu/smu13/smu_v13_0.c and smu_cmn.c:
 *
 *     C2PMSG_66  message (driver -> SMU)
 *     C2PMSG_82  argument; the SMU also returns its result here
 *     C2PMSG_90  response (0 = busy / not answered yet)
 *
 * Protocol for one message:
 *   1. wait until the response register is non-zero (the previous message finished)
 *   2. response = 0, argument = arg, message = msg   (in that order)
 *   3. wait until the response register is non-zero, check it is RDNA3_SMU_RESP_OK
 *   4. read the result from the argument register
 *
 * The MP1 register base is never hard-coded: it comes from IP discovery (rdna3_ip_base()).
 *
 * Only read-only queries are implemented (versions, running feature mask). Nothing here
 * changes clocks, power limits or SMU features. The mailbox is shared hardware state:
 * serialise callers, or call it only before the device is exposed to user clients. */
#ifndef RDNA3_SMU_H
#define RDNA3_SMU_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_discovery.h"
#include "rdna3_gfx.h"
#include "rdna3_dcn.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Dword base of the THM block resolved through IP discovery (0 if not found).
 * Declared here because the fan helpers need it. */
uint32_t rdna3_thm_base(const rdna3_core_t* c);

/* Dword offsets inside the MP1 block (base index 0), from mp_13_0_0_offset.h. */
#define RDNA3_MP1_SMN_C2PMSG_66  0x0282u
#define RDNA3_MP1_SMN_C2PMSG_82  0x0292u
#define RDNA3_MP1_SMN_C2PMSG_90  0x029Au

/* DAL mailbox registers (same MP1 block): argument, response, message. */
#define RDNA3_MP1_SMN_C2PMSG_51  0x0273u
#define RDNA3_MP1_SMN_C2PMSG_52  0x0274u
#define RDNA3_MP1_SMN_C2PMSG_74  0x028Au

/* THM fan duty registers (thm_13_0_2 offset space; dword offsets from the
 * THM IP base resolved through discovery). */
#define RDNA3_THM_CG_FDO_CTRL0   0x008Bu
#define RDNA3_THM_CG_FDO_CTRL1   0x008Cu
#define RDNA3_THM_CG_FDO_CTRL2   0x008Du
#define RDNA3_THM_FDO_STATIC_DUTY_SHIFT 0
#define RDNA3_THM_FDO_STATIC_DUTY_MASK  0x000000FFu
#define RDNA3_THM_FDO_MAX_DUTY100_SHIFT 0
#define RDNA3_THM_FDO_MAX_DUTY100_MASK  0x000000FFu
#define RDNA3_THM_FDO_TMIN_SHIFT        0
#define RDNA3_THM_FDO_TMIN_MASK         0x000000FFu
#define RDNA3_THM_FDO_PWM_MODE_SHIFT    11
#define RDNA3_THM_FDO_PWM_MODE_MASK     0x00003800u
#define RDNA3_THM_FDO_PWM_MODE_STATIC   1u

#define RDNA3_SMU_MAJOR          13       /* MP1 IP major version handled here */

/* Message IDs (smu_v13_0_0_ppsmc.h). Read-only and power-management messages. */
enum {
    RDNA3_SMU_MSG_TEST                  = 0x01,   /* returns arg + 1 */
    RDNA3_SMU_MSG_GET_SMU_VERSION       = 0x02,
    RDNA3_SMU_MSG_GET_DRIVER_IF_VERSION = 0x03,
    RDNA3_SMU_MSG_GET_RUNNING_FEAT_LOW  = 0x0C,
    RDNA3_SMU_MSG_GET_RUNNING_FEAT_HIGH = 0x0D,

    /* Power management / DPM messages (GFXOFF, DPM, clocks) */
    RDNA3_SMU_MSG_SET_SOFT_MIN_BY_FREQ  = 0x23,   /* (PPCLK_e << 16) | MHz */
    RDNA3_SMU_MSG_SET_HARD_MIN_BY_FREQ  = 0x24,   /* (PPCLK_e << 16) | MHz */
    RDNA3_SMU_MSG_SET_SOFT_MAX_BY_FREQ  = 0x25,   /* (PPCLK_e << 16) | MHz */
    RDNA3_SMU_MSG_SET_HARD_MAX_BY_FREQ  = 0x26,   /* (PPCLK_e << 16) | MHz */
    RDNA3_SMU_MSG_GET_DPM_LEVEL_COUNT   = 0x27,   /* PPCLK_e in arg, returns count */
    RDNA3_SMU_MSG_GET_DPM_FREQ_BY_INDEX = 0x28,   /* (PPCLK_e << 16) | index, returns MHz */
    RDNA3_SMU_MSG_GET_DPM_VOLTAGE       = 0x29,   /* PPCLK_e in arg, returns mV */
    RDNA3_SMU_MSG_GET_POWER_PROFILE_MODE = 0x2A,  /* returns current power profile */
    RDNA3_SMU_MSG_SET_POWER_PROFILE_MODE = 0x2B,  /* set power profile (custom) */

    /* GFXOFF / ULPS / S0i3 */
    RDNA3_SMU_MSG_ENTER_GFXOFF          = 0x30,   /* request GFXOFF entry */
    RDNA3_SMU_MSG_EXIT_GFXOFF           = 0x31,   /* request GFXOFF exit */
    RDNA3_SMU_MSG_NOTIFY_GFXOFF_STATE   = 0x32,   /* driver notifies SMU of GFXOFF state change */

    /* PPT / TDC / Thermal limits */
    RDNA3_SMU_MSG_SET_PPT_LIMIT         = 0x3A,   /* arg: watts * 100 */
    RDNA3_SMU_MSG_SET_TDC_LIMIT         = 0x3B,   /* arg: amps * 100 */
    RDNA3_SMU_MSG_GET_THERMAL_LIMIT     = 0x3C,   /* returns temp in C */

    /* Fan control */
    RDNA3_SMU_MSG_SET_FAN_SPEED_RPM     = 0x3D,   /* arg: RPM */
    RDNA3_SMU_MSG_SET_FAN_SPEED_PWM     = 0x3E,   /* arg: PWM % */

    /* PCIe link power management */
    RDNA3_SMU_MSG_SET_PCIE_SPEED_CAP    = 0x40,   /* arg: target speed (1=Gen1, 2=Gen2, 3=Gen3, 4=Gen4) */
    RDNA3_SMU_MSG_SET_PCIE_WIDTH_CAP    = 0x41,   /* arg: target width (x1, x2, x4, x8, x16) */
    RDNA3_SMU_MSG_ENABLE_L1_L2          = 0x42,   /* arg: bitmask of L1/L2 substates to enable */

    /* S0ix / Deep sleep */
    RDNA3_SMU_MSG_ALLOW_S0IX            = 0x50,   /* arg: 1=allow, 0=disallow */
    RDNA3_SMU_MSG_GET_S0IX_STATUS       = 0x51,   /* returns S0ix residency counters */

    /* BACO (Bus Active, Chip Off) - for dGPU power gating */
    RDNA3_SMU_MSG_BACO_ENTER            = 0x55,
    RDNA3_SMU_MSG_BACO_EXIT             = 0x56,
    RDNA3_SMU_MSG_GET_BACO_STATE        = 0x57,
};

/* Table transfer and clock-request messages used by the display bring-up path. */
enum {
    RDNA3_SMU_MSG_SET_DRIVER_DRAM_ADDR_HIGH = 0x0E,
    RDNA3_SMU_MSG_SET_DRIVER_DRAM_ADDR_LOW  = 0x0F,
    RDNA3_SMU_MSG_TRANSFER_TABLE_SMU2DRAM   = 0x12,
    RDNA3_SMU_MSG_TRANSFER_TABLE_DRAM2SMU    = 0x13
};

/* PPCLK (clock domain) identifiers used by SMU messages. */
enum {
    RDNA3_SMU_PPCLK_GFXCLK     = 0,   /* Graphics clock */
    RDNA3_SMU_PPCLK_SOCCLK     = 1,   /* SoC clock */
    RDNA3_SMU_PPCLK_UCLK       = 2,   /* Memory clock (UCLK/FCLK) */
    RDNA3_SMU_PPCLK_FCLK       = 3,   /* Fabric clock */
    RDNA3_SMU_PPCLK_VCLK0      = 5,   /* Video clock 0 */
    RDNA3_SMU_PPCLK_DCLK0      = 4,   /* Display clock 0 */
    RDNA3_SMU_PPCLK_VCLK1      = 7,   /* Video clock 1 */
    RDNA3_SMU_PPCLK_DCLK1      = 6,   /* Display clock 1 */
    RDNA3_SMU_PPCLK_DISPCLK    = 8,   /* Display clock (DISPCLK) */
    RDNA3_SMU_PPCLK_DPPCLK     = 9,   /* DPP clock */
    RDNA3_SMU_PPCLK_DPREFCLK   = 10,
    RDNA3_SMU_PPCLK_DCFCLK     = 11,  /* DCF clock */
    RDNA3_SMU_PPCLK_DTBCLK     = 12,  /* DTB clock */
    RDNA3_SMU_PPCLK_COUNT      = 13,
};

/* Display (DAL) mailbox message IDs, relative to the MP1 base. The display
 * clocks are only reachable here: the PPSMC mailbox rejects those messages. */
enum {
    RDNA3_DALSMC_GET_SMU_VERSION       = 0x02,
    RDNA3_DALSMC_SET_HARD_MIN_BY_FREQ  = 0x09,   /* (PPCLK_e << 16) | MHz */
    RDNA3_DALSMC_GET_DPM_FREQ_BY_INDEX = 0x0B,   /* index 0xFF: level count */
    RDNA3_DALSMC_SET_MIN_DEEPSLEEP_DCFCLK = 0x0D,
    RDNA3_DALSMC_NUM_OF_DISPLAYS       = 0x0E,
    RDNA3_DALSMC_RETURN_HARD_MIN_STATUS = 0x15
};

/* Power profile mode (for SetPowerProfileMode). */
#define RDNA3_SMU_POWER_PROFILE_BOOTUP_DEFAULT  0
#define RDNA3_SMU_POWER_PROFILE_3D_PERF         1
#define RDNA3_SMU_POWER_PROFILE_BALANCED        2
#define RDNA3_SMU_POWER_PROFILE_POWER_SAVER     3
#define RDNA3_SMU_POWER_PROFILE_VIDEO           4
#define RDNA3_SMU_POWER_PROFILE_CUSTOM          0xFF

/* Response codes (PPSMC_Result_*). */
enum {
    RDNA3_SMU_RESP_OK       = 0x01,
    RDNA3_SMU_RESP_BUSY     = 0xFC,   /* command rejected, SMU busy */
    RDNA3_SMU_RESP_PREREQ   = 0xFD,   /* command rejected, prerequisite not met */
    RDNA3_SMU_RESP_UNKNOWN  = 0xFE,   /* unknown command */
    RDNA3_SMU_RESP_FAILED   = 0xFF
};

#define RDNA3_SMU_POLL_MAX   2000u    /* polls of the response register; 1 ms apart if the HAL can sleep */
#define RDNA3_SMU_TEST_ARG   0x1234u

/* SMU firmware version: [31:24] program, [23:16] major, [15:8] minor, [7:0] debug. */
#define RDNA3_SMU_VER_PROGRAM(v) ((uint8_t)((v) >> 24))
#define RDNA3_SMU_VER_MAJOR(v)   ((uint8_t)((v) >> 16))
#define RDNA3_SMU_VER_MINOR(v)   ((uint8_t)((v) >> 8))
#define RDNA3_SMU_VER_DEBUG(v)   ((uint8_t)(v))

/* Send one message. `out` (may be NULL) receives the argument register after the SMU
 * answered; `resp` (may be NULL) receives the raw response register.
 * Returns RDNA3_OK; RDNA3_E_NOENT if IP discovery has not run or has no MP1;
 * RDNA3_E_UNSUPP if MP1 is not v13; RDNA3_E_NODEV if the device reads all ones;
 * RDNA3_E_TIMEDOUT if the SMU never answered; RDNA3_E_REJECT if it answered with an error. */
int rdna3_smu_send(rdna3_core_t* c, uint32_t msg, uint32_t arg, uint32_t* out, uint32_t* resp);

/* Send one message through the display (DAL) mailbox. Same result codes as
 * rdna3_smu_send(). Used for display clocks: the PPSMC mailbox rejects them. */
int rdna3_smu_dal_send(rdna3_core_t* c, uint32_t msg, uint32_t arg, uint32_t* out, uint32_t* resp);

/* Query SMU version, driver interface version and running features; fills c->smu_info and
 * sets c->smu_valid. Versions are required (an error is returned and smu_valid stays 0),
 * TestMessage and the feature mask are best effort and only set flags. */
int rdna3_smu_probe(rdna3_core_t* c);

/* ---- SMU driver-table and clock helpers (display bring-up path) ---- */

/* SMU table IDs (smu_v13_0_0 driver IF table). */
#define RDNA3_SMU_TABLE_SMU_METRICS  5
#define RDNA3_SMU_TABLE_OVERDRIVE    8

/* Fixed MC address of the SMU driver-table window in VRAM (BAR0-visible
 * aperture, below the GART region). Set with SetDriverDramAddrHigh/Low. */
#define RDNA3_SMU_DRIVER_TABLE_MC  0x0C300000ull

/* Metrics table head (as far as the display path reads it). Clocks in MHz,
 * power in W (socket/board), temperatures in C, activity in percent. */
typedef struct {
    uint32_t curr_clock[13];            /* PPCLK_COUNT; 0 GFX, 1 SOC, 2 UCLK, 3 FCLK */
    uint16_t gfxclk_target, gfxclk_pre_ds, gfxclk_post_ds;
    uint16_t fclk_pre_ds, fclk_post_ds;
    uint16_t uclk_pre_ds, uclk_post_ds;
    uint16_t vclk0, dclk0, vclk1, dclk1;
    uint16_t pcie_busy, dgpu_wmax, padding;
    uint32_t metrics_counter;
    uint16_t voltage[5], current[5];
    uint16_t gfx_activity, uclk_activity, vcn0_activity, vcn1_activity;
    uint32_t energy;
    uint16_t socket_power, board_power;
    uint16_t temperature[13];
    uint16_t fan_intake;
    uint8_t  pcie_rate, pcie_width, fan_pwm, padding0;
    uint16_t fan_rpm;
} rdna3_smu_metrics_t;

/* OverDrive table (SMU 13.0.7 / Navi 33 layout). */
#define RDNA3_SMU_OD_VF_POINTS 6
#define RDNA3_SMU_OD_FAN_POINTS 6
typedef struct {
    uint32_t feature_ctrl_mask;
    int16_t  voltage_offset_per_zone_boundary[RDNA3_SMU_OD_VF_POINTS];
    uint32_t reserved;
    int16_t  gfxclk_fmin, gfxclk_fmax;
    uint16_t uclk_fmin, uclk_fmax;
    int16_t  ppt, tdc;
    uint8_t  fan_linear_pwm_points[RDNA3_SMU_OD_FAN_POINTS];
    uint8_t  fan_linear_temp_points[RDNA3_SMU_OD_FAN_POINTS];
    uint16_t fan_minimum_pwm;
    uint16_t fan_target_temp;
    uint8_t  fan_zero_rpm_enable;
    uint8_t  fan_zero_rpm_stop_temp;
    uint8_t  fan_mode;
    uint8_t  max_op_temp;
    uint8_t  padding[4];
    uint32_t spare[12];
    uint32_t mmhub_padding[8];
} rdna3_smu_od_table_t;

/* Point the SMU at the driver table in VRAM (both address halves), then copy
 * the requested table between the SMU and that VRAM window. The VRAM window
 * must be inside the BAR0-visible aperture. */
int rdna3_smu_set_driver_table_addr(rdna3_core_t* c, uint64_t mc_addr);
int rdna3_smu_read_metrics(rdna3_core_t* c, rdna3_smu_metrics_t* out);
int rdna3_smu_read_od_table(rdna3_core_t* c, rdna3_smu_od_table_t* out);
int rdna3_smu_write_od_table(rdna3_core_t* c, const rdna3_smu_od_table_t* in);

/* Fan control through the THM block (no SMU message involved). */
int rdna3_smu_fan_set_static_duty(rdna3_core_t* c, uint8_t duty_percent);
int rdna3_smu_fan_set_pwm_mode(rdna3_core_t* c, uint8_t mode);
int rdna3_smu_fan_get_duty(const rdna3_core_t* c, uint8_t* duty_percent);

/* Display clock requests through the DAL mailbox, shaped as the DCN state
 * machine's clock interface (rdna3_dcn_clock_if_t). `core` is the ctx. */
int rdna3_smu_set_dcfclk_min(rdna3_core_t* core, uint32_t khz);
int rdna3_smu_dcn_clock_if(rdna3_core_t* core, rdna3_dcn_clock_if_t* out);

/* Human readable name of a response code ("?" if unknown). */
const char* rdna3_smu_resp_name(uint32_t resp);

/* ---- Power Management API (SMU v13) ---- */

/* DPM clock control: set soft/hard min/max for a PPCLK domain.
 * Returns RDNA3_OK, RDNA3_E_REJECT (SMU rejected), RDNA3_E_UNSUPP (not v13), etc. */
int rdna3_smu_set_soft_min_freq(rdna3_core_t* c, uint32_t ppclk, uint32_t mhz);
int rdna3_smu_set_hard_min_freq(rdna3_core_t* c, uint32_t ppclk, uint32_t mhz);
int rdna3_smu_set_soft_max_freq(rdna3_core_t* c, uint32_t ppclk, uint32_t mhz);
int rdna3_smu_set_hard_max_freq(rdna3_core_t* c, uint32_t ppclk, uint32_t mhz);

/* Query DPM levels for a PPCLK domain. */
int rdna3_smu_get_dpm_level_count(rdna3_core_t* c, uint32_t ppclk, uint32_t* count);
int rdna3_smu_get_dpm_freq_by_index(rdna3_core_t* c, uint32_t ppclk, uint32_t index, uint32_t* mhz);
int rdna3_smu_get_dpm_voltage(rdna3_core_t* c, uint32_t ppclk, uint32_t* mv);

/* Power profile management. */
int rdna3_smu_get_power_profile_mode(rdna3_core_t* c, uint32_t* mode);
int rdna3_smu_set_power_profile_mode(rdna3_core_t* c, uint32_t mode);

/* GFXOFF control (graphics engine power gating). */
int rdna3_smu_enter_gfxoff(rdna3_core_t* c);
int rdna3_smu_exit_gfxoff(rdna3_core_t* c);
int rdna3_smu_notify_gfxoff_state(rdna3_core_t* c, uint8_t entering);

/* PPT / TDC limits (power/throttle limits). */
int rdna3_smu_set_ppt_limit(rdna3_core_t* c, uint32_t watts_x100);
int rdna3_smu_set_tdc_limit(rdna3_core_t* c, uint32_t amps_x100);
int rdna3_smu_get_thermal_limit(rdna3_core_t* c, int16_t* temp_c);

/* Fan control via SMU (alternative to THM direct registers). */
int rdna3_smu_set_fan_speed_rpm(rdna3_core_t* c, uint32_t rpm);
int rdna3_smu_set_fan_speed_pwm(rdna3_core_t* c, uint8_t pwm_percent);

/* PCIe link power management. */
int rdna3_smu_set_pcie_speed_cap(rdna3_core_t* c, uint8_t target_speed);  /* 1=Gen1..4=Gen4 */
int rdna3_smu_set_pcie_width_cap(rdna3_core_t* c, uint8_t target_width);  /* 1,2,4,8,16 */
int rdna3_smu_enable_l1_l2(rdna3_core_t* c, uint32_t l1_l2_mask);

/* S0ix / Deep sleep control. */
int rdna3_smu_allow_s0ix(rdna3_core_t* c, uint8_t allow);
int rdna3_smu_get_s0ix_status(rdna3_core_t* c, uint64_t* residency_us);

/* BACO (Bus Active, Chip Off) - full dGPU power gating. */
int rdna3_smu_baco_enter(rdna3_core_t* c);
int rdna3_smu_baco_exit(rdna3_core_t* c);
int rdna3_smu_get_baco_state(rdna3_core_t* c, uint8_t* state);

/* ---- RLC Power Gating (PG/CG) ---- */

/* Enable/disable RLC clock gating (CGCG) and power gating (PG).
 * These registers are in the GC 11.0 register space (base index 1). */
int rdna3_rlc_enable_cgcg(rdna3_core_t* c, const rdna3_gfx_t* gfx, uint8_t enable);
int rdna3_rlc_enable_pg(rdna3_core_t* c, const rdna3_gfx_t* gfx, uint8_t enable);

/* Configure RLC PG/CG for GFXOFF (SMU handshake). */
int rdna3_rlc_gfxoff_handshake(rdna3_core_t* c, const rdna3_gfx_t* gfx, uint8_t enable);

#ifdef __cplusplus
}
#endif
#endif
