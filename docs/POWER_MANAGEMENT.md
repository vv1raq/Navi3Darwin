# RDNA3 Power Management Implementation

This document describes the complete power management implementation for the RDNA3 driver, covering GFXOFF, DPM, BACO, display power management, and PCIe link power management.

## Overview

The implementation follows AMD's reference power management sequences from the Linux kernel (amdgpu) for RDNA 3 (GFX 11.0 / SMU 13 / DCN 3.2).

## Components Implemented

### 1. SMU v13 Power Management Messages (`driver/smu/rdna3_smu.h/c`)

#### DPM Clock Control
- `rdna3_smu_set_soft_min_freq()` / `set_hard_min_freq()` - Set soft/hard minimum frequency for PPCLK domains
- `rdna3_smu_set_soft_max_freq()` / `set_hard_max_freq()` - Set soft/hard maximum frequency
- `rdna3_smu_get_dpm_level_count()` / `get_dpm_freq_by_index()` / `get_dpm_voltage()` - Query DPM tables

**Supported PPCLK Domains:**
```
RDNA3_SMU_PPCLK_GFXCLK     = 0  (Graphics clock)
RDNA3_SMU_PPCLK_SOCCLK     = 1  (SoC clock)
RDNA3_SMU_PPCLK_UCLK       = 2  (Memory clock)
RDNA3_SMU_PPCLK_FCLK       = 3  (Fabric clock)
RDNA3_SMU_PPCLK_VCLK0/1    = 4/6 (Video clocks)
RDNA3_SMU_PPCLK_DCLK0/1    = 5/7 (Display clocks)
RDNA3_SMU_PPCLK_DISPCLK    = 8  (Display engine clock)
RDNA3_SMU_PPCLK_DPPCLK     = 9  (DPP clock)
RDNA3_SMU_PPCLK_DCFCLK     = 10 (DCF clock)
RDNA3_SMU_PPCLK_DTBCLK     = 11 (DTB clock)
```

#### Power Profiles
- `rdna3_smu_get_power_profile_mode()` / `set_power_profile_mode()`
- Modes: BOOTUP_DEFAULT, 3D_PERF, BALANCED, POWER_SAVER, VIDEO, CUSTOM

#### GFXOFF Control
- `rdna3_smu_enter_gfxoff()` / `exit_gfxoff()` / `notify_gfxoff_state()`
- Coordinates with RLC PG/CG for graphics engine power gating

#### Power Limits
- `rdna3_smu_set_ppt_limit()` - Package Power Tracking (watts × 100)
- `rdna3_smu_set_tdc_limit()` - Thermal Design Current (amps × 100)
- `rdna3_smu_get_thermal_limit()` - Thermal limit in °C

#### Fan Control (via SMU)
- `rdna3_smu_set_fan_speed_rpm()` / `set_fan_speed_pwm()`

#### PCIe Link Power Management
- `rdna3_smu_set_pcie_speed_cap()` - Gen1-4
- `rdna3_smu_set_pcie_width_cap()` - x1, x2, x4, x8, x16
- `rdna3_smu_enable_l1_l2()` - L1/L2 sub-states enable mask

#### S0ix / Deep Sleep
- `rdna3_smu_allow_s0ix()` - Allow/disallow S0ix
- `rdna3_smu_get_s0ix_status()` - Residency counters

#### BACO (Bus Active, Chip Off)
- `rdna3_smu_baco_enter()` / `baco_exit()` / `get_baco_state()`
- Full dGPU power off while keeping PCIe link alive

### 2. RLC Power Gating (PG/CG) (`driver/core/rdna3_gfx.h/c`, `rdna3_smu.h/c`)

#### RLC Registers (GC 11.0, BASE_IDX 1)
- `GC_RLC_CGCG_CGLS_CTRL` (0x2B86) - Clock Gating Control
- `GC_RLC_PG_CNTL` (0x2B84) - Power Gating Control with SMU handshake bit

#### Functions
- `rdna3_rlc_enable_cgcg()` - Enable/disable clock gating (CGCG)
- `rdna3_rlc_enable_pg()` - Enable/disable power gating (PG)
- `rdna3_rlc_gfxoff_handshake()` - Configure SMU handshake for GFXOFF

### 3. GFXOFF Sequence (`driver/core/rdna3_gfx.c`)

#### Entry (rdna3_gfx_enter_gfxoff)
1. Wait for CP idle (CP_RB_ACTIVE=0, CP_STAT=0)
2. Disable RLC CGCG (clock gating)
3. Enable RLC PG with SMU handshake
4. Notify SMU of GFXOFF entry
5. SMU enters GFXOFF
6. Halt CP/ME/MEC

#### Exit (rdna3_gfx_exit_gfxoff)
1. Notify SMU of GFXOFF exit
2. SMU exits GFXOFF
3. Disable RLC PG
4. Disable SMU handshake
5. Re-enable RLC CGCG
6. Restart CP (rdna3_gfx_start)
7. Restart MEC (rdna3_gfx_mec_start)

### 4. Sleep/Wake Preparation (`driver/core/rdna3_gfx.c`)

#### Sleep (rdna3_gfx_prepare_sleep)
- Wait for CP idle
- Halt CP (ME/PFP)
- Halt MEC (compute)
- Stop RLC (disable, clear PG/CG)

#### Wake (rdna3_gfx_resume_wake)
- Reload/start RLC if needed
- Restart CP (ME/PFP)
- Restart MEC (compute)

### 5. Display Power Management (`driver/dcn/rdna3_dcn.h/c`)

#### Clock Gating
- `rdna3_dcn_clocks_gate()` - Gate/ungate DISPCLK, DPPCLK, DCFCLK via SMU (preferred) or DCCG registers (fallback)
- `rdna3_dcn_clocks_set_min()` - Set minimum display clocks

#### PHY Power Gating
- `rdna3_dcn_phy_power_gate()` - UNIPHY power gate (UNVERIFIED offsets)

#### Pipe Power State
- `rdna3_dcn_pipes_power_state()` - Enable/disable all active pipes (blank HUBP, OTG master)

#### Full Sleep/Wake
- `rdna3_dcn_prepare_sleep()` - Disable pipes → Gate clocks → Gate PHYs
- `rdna3_dcn_resume_wake()` - Ungate PHYs → Ungate clocks → Re-enable pipes

### 6. KEXT Integration (`driver/kext/RDNA3Driver_Internal.cpp/h`)

#### Power States (4 states registered with IOKit PM)
```
State 0: Off/Sleep (BACO) - Full dGPU power gate
State 1: GFXOFF          - Graphics engine power gated, display/memory alive
State 2: Idle            - Clocks gated, engines ready
State 3: Performance     - Full clocks, all engines active
```

#### setPowerState() Handler
Transitions between all 4 states with proper sequencing:
- 0→1: Exit BACO, enter GFXOFF
- 1→2: Exit GFXOFF, restore display clocks
- 2→3: Set performance clocks
- 3→2: Gate clocks
- 2→1: Enter GFXOFF
- 1→0: Prepare sleep → BACO enter

#### Bring-up Flags from Personality
- `RDNA3Bringup` → `RDNA3_DCN_BRINGUP_MODESET`
- `RDNA3DMUBLoad` → `RDNA3_DCN_BRINGUP_DMUB`
- `RDNA3PSPLoad` → `RDNA3_DCN_BRINGUP_DCCG | RDNA3_DCN_BRINGUP_LINK`

### 7. PCIe Link Power Management

#### Via SMU
- `rdna3_gfx_pcie_set_l1_l2()` - Enable/disable L1/L2 sub-states
- `rdna3_smu_set_pcie_speed_cap()` / `set_pcie_width_cap()`

## Usage from User Space

### rdna3ctl Commands (to be added)
```bash
# DPM clock control
rdna3ctl smu dpm <ppclk> <min_mhz> <max_mhz>

# Power profile
rdna3ctl smu profile <mode>

# GFXOFF
rdna3ctl gfxoff enter|exit

# Sleep/wake
rdna3ctl pm sleep|wake

# PCIe L1/L2
rdna3ctl pcie l1l2 enable|disable
```

### N48N/RADV Integration
The N48N backend can expose power management through the existing ABI:
- `N48N_SEL_PM_CONTROL` (new selector)
- Query DPM levels, set power profiles, control GFXOFF

## Verification Status

| Component | Host Tests | Hardware Validated |
|-----------|------------|-------------------|
| SMU DPM messages | ✅ (mock) | ❌ |
| GFXOFF sequence | ✅ (mock) | ❌ |
| RLC PG/CG | ✅ (mock) | ❌ |
| BACO | ✅ (mock) | ❌ |
| Display PM | ✅ (mock) | ❌ |
| KEXT setPowerState | ❌ | ❌ |
| PCIe L1/L2 | ❌ | ❌ |

## Hardware Bring-Up Requirements

Before enabling on real hardware:
1. Validate SMU message IDs against firmware version
2. Verify RLC PG/CG register offsets for specific ASIC
3. Confirm DCCG clock gate register behavior
4. Validate UNIPHY power gate offsets
5. Test GFXOFF entry/exit latency
6. Verify BACO sequence with platform firmware
7. Test PCIe L1/L2 with platform root complex

## Files Modified

### New Power Management APIs
- `driver/smu/rdna3_smu.h` - SMU PM message IDs, PPCLK enum, function declarations
- `driver/smu/rdna3_smu.c` - All SMU PM function implementations
- `driver/core/rdna3_gfx.h` - GFXOFF, sleep/wake, RLC PG/CG declarations
- `driver/core/rdna3_gfx.c` - GFXOFF sequence, sleep/wake, RLC control
- `driver/dcn/rdna3_dcn.h` - Display PM declarations
- `driver/dcn/rdna3_dcn.c` - Display PM implementation

### KEXT Integration
- `driver/kext/RDNA3Driver_Internal.h` - IVars bringupFlags field
- `driver/kext/RDNA3Driver_Internal.cpp` - 4-state PM, setPowerState handler, bringupFlags init

### Internal Headers
- `driver/core/rdna3_gfx_internal.h` - RLC PG/CG register definitions