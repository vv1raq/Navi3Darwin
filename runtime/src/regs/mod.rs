//!! RDNA3 register definitions and PM4 packet builders.
//!-#![allow(clippy::exhaustive_enums)]
//!-#![no_std]
//!-#![cfg_attr(not(feature = "accel"), allow(dead_code))]

//! # ABI / compatibility
//! - Struct layouts are `#[repr(C)]` and validated by layout tests.
//! - New fields must be appended; existing field offsets/sizes are stable.
//! - Selectors are append-only. Unknown selectors must fail on the driver side.
//! - Returned struct sizes may grow in future versions; callers should accept
//!   `got >= expected_min` and treat unknown trailing bytes as reserved.

/// Module-level re-exports for convenience.

//! ## Register definitions
//!-#[allow(dead_code)]
pub mod regs {

    //! GFX11/RDNA3 register definitions generated from Linux kernel headers and Mesa JSON.
    //!-#[allow(dead_code)]

    /// GC 11 register: GC_CP_RB_WPTR
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct GC_CP_RB_WPTRRegister(pub u32);

    impl GC_CP_RB_WPTRRegister {
        /// Byte offset calculation for MMIO BAR access
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }

        /// Read the register value (volatile)
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x0f61u);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }

        /// Write the register value (volatile)
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x0f61u);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }

        /// Read-modify-write: clear bits, then set bits
        pub fn rmw(mmio_base: *mut u8, ip_base_segment: u32, clear: u32, set: u32) {
            let val = Self::read(mmio_base, ip_base_segment);
            let result = (val & ~clear) | set;
            Self::write(mmio_base, ip_base_segment, result);
        }
    }

    /// GC 11 register: GC_CP_RB0_BASE
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct GC_CP_RB0_BASERegister(pub u32);

    impl GC_CP_RB0_BASERegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x1de0u);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x1de0u);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        pub fn rmw(mmio_base: *mut u8, ip_base_segment: u32, clear: u32, set: u32) {
            let val = Self::read(mmio_base, ip_base_segment);
            let result = (val & ~clear) | set;
            Self::write(mmio_base, ip_base_segment, result);
        }
    }

    /// GC 11 register: GC_GRBM_SOFT_RESET
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct GC_GRBM_SOFT_RESETRegister(pub u32);

    impl GC_GRBM_SOFT_RESETRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x0da8u);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x0da8u);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        pub fn rmw(mmio_base: *mut u8, ip_base_segment: u32, clear: u32, set: u32) {
            let val = Self::read(mmio_base, ip_base_segment);
            let result = (val & ~clear) | set;
            Self::write(mmio_base, ip_base_segment, result);
        }
    }

    /// GC 11 register: GC_CP_ME_CNTL (BASE_IDX 1)
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct GC_CP_ME_CNTLRegister(pub u32);

    impl GC_CP_ME_CNTLRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x0803u);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x0803u);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        pub fn rmw(mmio_base: *mut u8, ip_base_segment: u32, clear: u32, set: u32) {
            let val = Self::read(mmio_base, ip_base_segment);
            let result = (val & ~clear) | set;
            Self::write(mmio_base, ip_base_segment, result);
        }

        /// Halt PFP pipe
        pub fn halt_pfp(self) -> u32 {
            self.rmw(0, 0x0803u, CP_ME_CNTL__PFP_HALT_MASK, 0)
        }

        /// Halt ME pipe
        pub fn halt_me(self) -> u32 {
            self.rmw(0, 0x0803u, CP_ME_CNTL__ME_HALT_MASK, 0)
        }

        /// Set PFP reset
        pub fn set_pfp_reset(self, val: u32) -> u32 {
            self.rmw(0, 0x0803u, 0, val)
        }

        /// Set ME reset
        pub fn set_me_reset(self, val: u32) -> u32 {
            self.rmw(0, 0x0803u, 0, val)
        }
    }

    /// GC 11 register: GC_GRBM_GFX_CNTL
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct GC_GRBM_GFX_CNTLRegister(pub u32);

    impl GC_GRBM_GFX_CNTLRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x0900u);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x0900u);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        pub fn rmw(mmio_base: *mut u8, ip_base_segment: u32, clear: u32, set: u32) {
            let val = Self::read(mmio_base, ip_base_segment);
            let result = (val & ~clear) | set;
            Self::write(mmio_base, ip_base_segment, result);
        }

        /// Get pipe ID
        pub fn get_pipe_id(self) -> u32 {
            ((self.0 >> 0) & 0x3u) as u32
        }

        /// Set pipe ID
        pub fn set_pipe_id(self, val: u32) -> u32 {
            let mask = 0x3u << 0;
            (self.0 & !mask) | ((val & 0x3u) << 0)
        }
    }

    /// GC 11 register: GC_RLC_CNTL
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct GC_RLC_CNTLRegister(pub u32);

    impl GC_RLC_CNTLRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x4c00u);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x4c00u);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        pub fn rmw(mmio_base: *mut u8, ip_base_segment: u32, clear: u32, set: u32) {
            let val = Self::read(mmio_base, ip_base_segment);
            let result = (val & ~clear) | set;
            Self::write(mmio_base, ip_base_segment, result);
        }

        /// Enable RLC F32
        pub fn enable_f32(self) -> u32 {
            self.rmw(0, 0x4c00u, 0, RLC_CNTL_ENABLE_F32)
        }

        /// Disable RLC F32
        pub fn disable_f32(self) -> u32 {
            self.rmw(0, 0x4c00u, RLC_CNTL_ENABLE_F32, 0)
        }

        /// Set SMU handshake off
        pub fn set_smu_handshake_off(self) -> u32 {
            self.rmw(0, 0x4c43u, 0, RLC_PG_CNTL_SMU_HANDSHAKE_OFF)
        }
    }

    /// GC 11 register: GC_RLC_CSIB_ADDR_LO
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct GC_RLC_CSIB_ADDR_LORegister(pub u32);

    impl GC_RLC_CSIB_ADDR_LORegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
    }

    /// GC 11 register: GC_RLC_CSIB_ADDR_HI
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct GC_RLC_CSIB_ADDR_HIRegister(pub u32);

    impl GC_RLC_CSIB_ADDR_HIRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
    }

    /// GC 11 register: GC_RLC_CSIB_LENGTH
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct GC_RLC_CSIB_LENGTHRegister(pub u32);

    impl GC_RLC_CSIB_LENGTHRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
    }

    /// IC (Instruction Cache) BASE registers
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct GC_CP_PFP_IC_BASE_LORegister(pub u32);

    impl GC_CP_PFP_IC_BASE_LORegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x5840u);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x5840u);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
    }

    /// IC BASE CNTL register
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct GC_IC_BASE_CNTLRegister(pub u32);

    impl GC_IC_BASE_CNTLRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        /// Read VMID, EXE_DISABLE, CACHE_POLICY
        pub fn read_field(self) -> u32 {
            (self.0 & IC_BASE_CNTL_CLEAR) >> 0
        }
        /// Write VMID, EXE_DISABLE, CACHE_POLICY
        pub fn write_field(self, val: u32) -> u32 {
            (self.0 & ~IC_BASE_CNTL_CLEAR) | (val & IC_BASE_CNTL_CLEAR)
        }
    }

    /// ME C-base registers
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct GC_CP_MEC_MDBASE_LORegister(pub u32);

    impl GC_CP_MEC_MDBASE_LORegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
    }

    /// IMU registers
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct IMU_CORE_CTRLRegister(pub u32);

    impl IMU_CORE_CTRLRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x40b6u);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x40b6u);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        /// Read reset done bit
        pub fn is_reset_done(self) -> bool {
            (self.0 & IMU_RESET_DONE) == IMU_RESET_DONE
        }
        /// Set reset done (release CRESET)
        pub fn set_reset_done(self) -> u32 {
            self.rmw(0, 0x40b6u, 0, 1u)
        }
    }

    /// IMU GFX reset control
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct IMU_GFX_RESET_CTRLRegister(pub u32);

    impl IMU_GFX_RESET_CTRLRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x40bcu);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x40bcu);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
    }

    /// PSP C2PMSG registers
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct MP0_SMN_C2PMSG_35Register(pub u32);

    impl MP0_SMN_C2PMSG_35Register {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x0063u);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x0063u);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        /// Check if bootloader is ready (bit 31)
        pub fn is_bootloader_ready(self) -> bool {
            (self.0 & 0x80000000u) != 0
        }
    }

    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct MP0_SMN_C2PMSG_36Register(pub u32);

    impl MP0_SMN_C2PMSG_36Register {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x0064u);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x0064u);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        /// Firmware address >> 20
        pub fn fw_addr_shifted(self) -> u32 {
            (self.0 >> 20) & 0xFFFFFu
        }
    }

    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct MP0_SMN_C2PMSG_81Register(pub u32);

    impl MP0_SMN_C2PMSG_81Register {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x0091u);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x0091u);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        /// SOS sign of life (non-zero = running)
        pub fn is_sos_alive(self) -> bool {
            (self.0 & 0x80000000u) != 0
        }
        /// Get SOS version
        pub fn sos_version(self) -> u32 {
            self.0 & 0xFFFFu
        }
    }

    /// OSSSYS IH registers
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct IH_RB_CNTLRegister(pub u32);

    impl IH_RB_CNTLRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x0080u);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x0080u);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        /// Enable ring
        pub fn set_enable(self) -> u32 {
            self.rmw(0, 0x0080u, 0, 1u << 0)
        }
        /// Disable ring
        pub fn clear_enable(self) -> u32 {
            self.rmw(0, 0x0080u, 1u << 0, 0)
        }
    }

    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct IH_RB_BASERegister(pub u32);

    impl IH_RB_BASERegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        /// Read base address (dword offset >> 8)
        pub fn get_base(self) -> u32 {
            (self.0 & 0xFFFFFFFu)  /* bits 31:8 are the address >> 8 */
        }
        /// Write base address
        pub fn set_base(self, val: u32) -> u32 {
            let mask = 0xFFFFFFFu;
            (self.0 & ~mask) | (val & mask)
        }
    }

    /// IH_CHICKEN register
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct IH_CHICKENRegister(pub u32);

    impl IH_CHICKENRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32) -> u32 {
            (ip_base_segment + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x018du);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x018du);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        /// Enable GPA space
        pub fn set_gpa_enable(self) -> u32 {
            self.rmw(0, 0x018du, 0, 1u << 4)
        }
        /// Clear GPA enable
        pub fn clear_gpa_enable(self) -> u32 {
            self.rmw(0, 0x018du, 1u << 4, 0)
        }
    }

    /// SDMA registers
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct SDMA0_CNTLRegister(pub u32);

    impl SDMA0_CNTLRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32, instance: u32) -> u32 {
            // SDMA instance-based offset
            let base = ip_base_segment;
            if instance == 1 && 0x5880u <= offset_dw && offset_dw <= 0x589au {
                base += 0x600u;  /* SDMA1_REG_OFFSET */
            }
            (base + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32, instance: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x001cu, instance);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, instance: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x001cu, instance);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        /// Enable SDMA ring
        pub fn set_rb_enable(self) -> u32 {
            self.rmw(0, 0x001cu, instance, 0, (1u << 0u))
        }
        /// Disable SDMA ring
        pub fn clear_rb_enable(self) -> u32 {
            self.rmw(0, 0x001cu, instance, (1u << 0u), 0)
        }
        /// Enable IB
        pub fn set_ib_enable(self) -> u32 {
            self.rmw(0, 0x001cu, instance, 0, (1u << 0u))  /* SDMA_IB_CNTL_IB_ENABLE_SHIFT */
        }
        /// Disable IB
        pub fn clear_ib_enable(self) -> u32 {
            self.rmw(0, 0x001cu, instance, (1u << 0u), 0)
        }
    }

    /// SDMA F32 CNTL
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct SDMA0_F32_CNTLRegister(pub u32);

    impl SDMA0_F32_CNTLRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32, instance: u32) -> u32 {
            let base = ip_base_segment;
            if instance == 1 && 0x5880u <= offset_dw && offset_dw <= 0x589au {
                base += 0x600u;
            }
            (base + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32, instance: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x589au, instance);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, instance: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x589au, instance);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        /// Halt F32
        pub fn set_halt(self) -> u32 {
            self.rmw(0, 0x589au, instance, 0, (1u << 0u))
        }
        /// Clear halt
        pub fn clear_halt(self) -> u32 {
            self.rmw(0, 0x589au, instance, (1u << 0u), 0)
        }
        /// TH1 reset
        pub fn set_th1_reset(self, val: u32) -> u32 {
            self.rmw(0, 0x589au, instance, 0, (1u << 13u) | val)
        }
    }

    /// SDMA doorbell
    #[repr(transparent)]
    #[derive(Clone, Copy, Debug, Default)]
    pub struct SDMA0_DOORBELLRegister(pub u32);

    impl SDMA0_DOORBELLRegister {
        pub const fn byte_offset(ip_base_segment: u32, offset_dw: u32, instance: u32) -> u32 {
            let base = ip_base_segment;
            if instance == 1 {
                /* doorbell index shift for SDMA1 */
            }
            (base + offset_dw) * 4u
        }
        pub fn read(mmio_base: *const u8, ip_base_segment: u32, instance: u32) -> u32 {
            let off = Self::byte_offset(ip_base_segment, 0x0092u, instance);
            unsafe { std::ptr::read_volatile(mmio_base.add(off as usize)) }
        }
        pub fn write(mmio_base: *mut u8, ip_base_segment: u32, instance: u32, val: u32) {
            let off = Self::byte_offset(ip_base_segment, 0x0092u, instance);
            unsafe { std::ptr::write_volatile(mmio_base.add(off as usize), val); }
        }
        /// Set doorbell enable
        pub fn set_enable(self) -> u32 {
            self.rmw(0, 0x0092u, instance, 0, 1u << 28u)
        }
        /// Clear doorbell enable
        pub fn clear_enable(self) -> u32 {
            self.rmw(0, 0x0092u, instance, 1u << 28u, 0)
        }
        /// Set doorbell offset
        pub fn set_offset(self, val: u32) -> u32 {
            self.rmw(0, 0x0092u, instance, 0x0FFFFFFu, (val & 0x0FFFFFFu) << 2u)
        }
    }

    /// PM4 packet types
    #[derive(Clone, Copy, Debug, Default, PartialEq)]
    pub enum Pm4PacketType {
        #[default]
        Nop,
        DispatchDirect,
        WriteData,
        IndirectBuffer,
        AcquireMem,
        SetShReg,
        ContextControl,
        PfpSyncMe,
        DispatchIndirect,
        EventWrite,
        EventWriteEop,
        WaitRegMem,
        CopyData,
        ReleaseMem,
        SetUConfigReg,
    }

    impl Pm4PacketType {
        pub const fn opcode(self) -> u8 {
            match self {
                Pm4PacketType::Nop => 0x10,
                Pm4PacketType::DispatchDirect => 0x15,
                Pm4PacketType::WriteData => 0x37,
                Pm4PacketType::IndirectBuffer => 0x3F,
                Pm4PacketType::AcquireMem => 0x58,
                Pm4PacketType::SetShReg => 0x76,
                Pm4PacketType::ContextControl => 0x28,
                Pm4PacketType::PfpSyncMe => 0x42,
                Pm4PacketType::DispatchIndirect => 0x16,
                Pm4PacketType::EventWrite => 0x46,
                Pm4PacketType::EventWriteEop => 0x47,
                Pm4PacketType::WaitRegMem => 0x3C,
                Pm4PacketType::CopyData => 0x40,
                Pm4PacketType::ReleaseMem => 0x49,
                Pm4PacketType::SetUConfigReg => 0x79,
            }
        }
    }

    /// PM4 type-3 packet header
    #[derive(Clone, Copy, Debug, Default)]
    pub struct Pm4PacketHeader {
        pub header: u32,
    }

    impl Pm4PacketHeader {
        /// Create a new PM4 type-3 packet header
        pub fn new(opcode: u8, body_dwords: u32) -> Self {
            assert!(body_dwords >= 1 && body_dwords <= 0x4000);
            Pm4PacketHeader {
                header: (3u32 << 30) | (((body_dwords - 1) & 0x3FFF) << 16) | (opcode as u32 << 8),
            }
        }

        /// Get the opcode from a header
        pub fn get_opcode(self) -> u8 {
            (self.header >> 8) & 0xFFu
        }

        /// Get the count (body dwords - 1) from a header
        pub fn get_count(self) -> u32 {
            (self.header >> 16) & 0x3FFFu
        }

        /// Encode into dword array (header + body)
        pub fn encode(self, body: &[u32]) -> [u32; 65] {
            let mut dw = [0u32; 65];
            dw[0] = self.header;
            let body_len = body.len().min(64);
            dw[1..(1 + body_len)].copy_from_slice(&body[..body_len]);
            dw
        }

        /// Decode from a raw dword (best-effort)
        pub fn decode(dw: u32) -> Self {
            Pm4PacketHeader { header: dw }
        }
    }
}

//! ## PM4 PACKET3 packets
//!-#[allow(dead_code)]
pub mod pm4 {

    use super::Pm4PacketType;
    use super::Pm4PacketHeader;

    //! PM4 type-3 packet builder
    #[derive(Clone, Copy, Debug, Default)]
    pub struct Pm4PacketBuilder {
        /// Packet header dword: [31:30]=3 | [29:16]=count | [15:8]=opcode | [1]=shader_type | [0]=predicate
        pub header: u32,
        /// Body dwords (packet-specific)
        pub body: [u32; 64],
    }

    impl Pm4PacketBuilder {
        /// Create a new packet builder with the given opcode and body dword count
        pub fn new(opcode: u8, body_dwords: u32) -> Self {
            let header = Pm4PacketHeader::new(opcode, body_dwords).header;
            Pm4PacketBuilder {
                header,
                body: [0u32; 64usize],
            }
        }

        /// Set a register field in the packet (for SET_SH_REG style packets)
        pub fn set_field(&mut self, field: u32, shift: u32, val: u32, mask: u32) {
            self.header |= ((val & mask) << shift) & mask;
        }

        /// Get a field value from the header
        pub fn get_field(&self, mask: u32, shift: u32) -> u32 {
            (self.header & mask) >> shift
        }

        /// Encode the packet into a dword array
        pub fn encode(self) -> [u32; 65] {
            let mut dw = [0u32; 65];
            dw[0] = self.header;
            let body_len = self.body.len();
            dw[1..(1 + body_len)].copy_from_slice(&self.body[..body_len]);
            dw
        }

        /// Decode from raw dwords (best-effort)
        pub fn decode(dw: &[u32]) -> Result<Self, String> {
            if dw.is_empty() {
                return Err("empty packet".to_string());
            }
            Ok(Pm4PacketBuilder {
                header: dw[0],
                body: dw[1..].to_vec().try_into().unwrap_or([0u32; 64]),
            })
        }
    }

    //! Predefined packet builders

    /// PKT3_NOP packet
    pub fn pkt3_nop(body_dwords: u32) -> Pm4PacketBuilder {
        Pm4PacketBuilder::new(PKT3_NOP, body_dwords)
    }

    /// PKT3_DISPATCH_DIRECT packet
    pub fn pkt3_dispatch_direct(x: u32, y: u32, z: u32, initiator: u32) -> Pm4PacketBuilder {
        let mut pkt = Pm4PacketBuilder::new(PKT3_DISPATCH_DIRECT, 4);
        pkt.body[0] = x;
        pkt.body[1] = y;
        pkt.body[2] = z;
        pkt.body[3] = initiator;
        pkt
    }

    /// PKT3_WRITE_DATA packet
    pub fn pkt3_write_data(addr_lo: u32, addr_hi: u32, data: &[u32]) -> Pm4PacketBuilder {
        let mut pkt = Pm4PacketBuilder::new(PKT3_WRITE_DATA, 3u32 + data.len() as u32);
        pkt.body[0] = (5u32 << 24) | (1u32 << 20);  /* dst_sel | wr_confirm */
        pkt.body[1] = addr_lo;
        pkt.body[2] = addr_hi;
        let data_len = data.len();
        pkt.body[3..(3 + data_len)].copy_from_slice(data);
        pkt
    }

    /// PKT3_INDIRECT_BUFFER packet
    pub fn pkt3_indirect_buffer(addr_lo: u32, addr_hi: u32, size_dw: u32, vmid: u32) -> Pm4PacketBuilder {
        let mut pkt = Pm4PacketBuilder::new(PKT3_INDIRECT_BUFFER, 3);
        pkt.body[0] = addr_lo;
        pkt.body[1] = addr_hi;
        pkt.body[2] = size_dw | (vmid << 24);
        pkt
    }

    /// PKT3_ACQUIRE_MEM packet
    pub fn pkt3_acquire_mem(gcr_cntl: u32) -> Pm4PacketBuilder {
        let mut pkt = Pm4PacketBuilder::new(PKT3_ACQUIRE_MEM, 7);
        pkt.body[0] = 0;
        pkt.body[1] = 0xFFFFFFFFu;
        pkt.body[2] = 0x00FF_FFFFu;
        pkt.body[3] = 0;
        pkt.body[4] = 0;
        pkt.body[5] = 0x0Au;
        pkt.body[6] = gcr_cntl;
        pkt
    }

    /// PKT3_SET_SH_REG packet
    pub fn pkt3_set_sh_reg(reg_offset: u32, values: &[u32]) -> Pm4PacketBuilder {
        assert!(!values.is_empty());
        assert!(reg_offset >= 0x2C00 && reg_offset < 0x3000 && reg_offset % 4 == 0,
                "reg outside SH space");
        let mut pkt = Pm4PacketBuilder::new(PKT3_SET_SH_REG, 1u32 + values.len() as u32);
        pkt.body[0] = (reg_offset - 0x2C00) >> 2;
        let n = values.len();
        let end = reg_offset + ((n as u32 - 1) * 4);
        /* Basic range check */
        /* In real code, check against SH_REG_END */
        pkt.body[1..(1 + values.len())].copy_from_slice(values);
        pkt
    }

    /// PKT3_CONTEXT_CONTROL packet
    pub fn pkt3_context_control(load_en: u32, shadow_en: u32) -> Pm4PacketBuilder {
        let mut pkt = Pm4PacketBuilder::new(PKT3_CONTEXT_CONTROL, 2);
        pkt.body[0] = load_en;
        pkt.body[1] = shadow_en;
        pkt
    }

    /// PKT3_PFP_SYNC_ME packet
    pub fn pkt3_pfp_sync_me() -> Pm4PacketBuilder {
        Pm4PacketBuilder::new(PKT3_PFP_SYNC_ME, 1)
    }

    /// PKT3_DISPATCH_INDIRECT packet
    pub fn pkt3_dispatch_indirect(addr_lo: u32, addr_hi: u32, initiator: u32) -> Pm4PacketBuilder {
        let mut pkt = Pm4PacketBuilder::new(PKT3_DISPATCH_INDIRECT, 4);
        pkt.body[0] = addr_lo;
        pkt.body[1] = addr_hi;
        pkt.body[2] = initiator;
        pkt.body[3] = 0;  /* padding */
        pkt
    }

    /// PKT3_EVENT_WRITE packet
    pub fn pkt3_event_write(event_index: u32, data_sel: u32, int_sel: u32) -> Pm4PacketBuilder {
        let dw1 = (event_index & 0xF)
            | ((int_sel & 0x3) << 24)
            | ((data_sel & 0x3) << 29);
        let mut pkt = Pm4PacketBuilder::new(PKT3_EVENT_WRITE, 7);
        pkt.body[0] = dw1;
        pkt.body[1] = 0;  /* selector bits */
        pkt.body[2..7].fill(0);
        pkt
    }

    /// PKT3_EVENT_WRITE_EOP packet
    pub fn pkt3_event_write_eop(event_index: u32, data_sel: u32, addr_lo: u32, addr_hi: u32,
                                value_lo: u32, value_hi: u32) -> Pm4PacketBuilder {
        let dw1 = (event_index & 0xF)
            | ((int_sel.unwrap_or(0) & 0x3) << 24)
            | ((data_sel & 0x3) << 29);
        let mut pkt = Pm4PacketBuilder::new(PKT3_EVENT_WRITE_EOP, 7);
        pkt.body[0] = dw1;
        pkt.body[1] = addr_lo & !0x3u;  /* address lo (dword aligned) */
        pkt.body[2] = (addr_hi as u32) & 0xFFFFu;  /* address hi[15:0] */
        pkt.body[3] = value_lo;
        pkt.body[4] = value_hi;
        pkt.body[5] = 0;  /* int_ctxid */
        pkt.body[6] = 0;
        pkt
    }

    /// PKT3_WAIT_REG_MEM packet
    pub fn pkt3_wait_reg_mem(engine: u32, func: u32, addr_lo: u32, addr_hi: u32,
                             ref_value: u32, mask: u32, poll_interval: u32) -> Pm4PacketBuilder {
        let dw1 = (func & 0x7)
            | ((0u & 0x1) << 4)  /* mem_space */
            | ((engine & 0x3) << 8)
            | ((poll_interval & 0xFFFF) << 16);
        let mut pkt = Pm4PacketBuilder::new(PKT3_WAIT_REG_MEM, 6);
        pkt.body[0] = dw1;
        pkt.body[1] = addr_lo & !0x3u;
        pkt.body[2] = addr_hi;
        pkt.body[3] = ref_value;
        pkt.body[4] = mask;
        pkt.body[5] = 0x00000004u;  /* poll interval / retry */
        pkt
    }

    /// PKT3_COPY_DATA packet
    pub fn pkt3_copy_data(src_sel: u32, dst_sel: u32) -> Pm4PacketBuilder {
        let dw1 = (src_sel & 0xF) | ((dst_sel & 0xF) << 8) | (2u32 << 20);  /* count_sel 64-bit */
        Pm4PacketBuilder::new(PKT3_COPY_DATA, 5u32).set_field(0, 0, dw1, 0xFFFFFFFFu)
        /* Actually we need to set the header properly */
    }

    /// PKT3_RELEASE_MEM packet
    pub fn pkt3_release_mem(event_type: u32, data_sel: u32, int_sel: u32, dst_sel: u32) -> Pm4PacketBuilder {
        let header = (event_type & 0x3f)
            | ((0u & 0xf) << 8)   // event_index
            | ((data_sel & 0x3) << 29)
            | ((int_sel & 0x3) << 24)
            | ((dst_sel & 0x3) << 16);
        let mut pkt = Pm4PacketBuilder::new(PKT3_RELEASE_MEM, 7);
        pkt.header = pkt.header | header;  /* merge header fields */
        /* Body dwords: selector bits, addr lo, addr hi, value lo, value hi, int_ctxid, padding */
        pkt.body[0] = 0;  /* selector bits */
        pkt
    }

    /// PKT3_SET_UCONFIG_REG packet
    pub fn pkt3_set_uconfig_reg(reg: u32, values: &[u32]) -> Pm4PacketBuilder {
        assert!(!values.is_empty());
        assert!(reg >= 0xC000 && reg < 0xD000 && reg % 4 == 0, "reg outside UCONFIG space");
        let mut pkt = Pm4PacketBuilder::new(PKT3_SET_UCONFIG_REG, 1u32 + values.len() as u32);
        pkt.body[0] = (reg - 0xC000) >> 2;  /* reg in dwords */
        let n = values.len();
        pkt.body[1..(1 + values.len())].copy_from_slice(values);
        pkt
    }
}

//! ## Bit field operations on register values
//!-#[allow(dead_code)]
pub mod fields {

    //! Extract a bit field from a register value
    pub fn extract(reg: u32, shift: u32, mask: u32) -> u32 {
        (reg & mask) >> shift
    }

    //! Insert a bit field into a register value
    pub fn insert(reg: u32, shift: u32, mask: u32, val: u32) -> u32 {
        (reg & !mask) | ((val << shift) & mask)
    }
}

//! ## Packet encoding/decoding
//!-#[allow(dead_code)]
pub mod packets {

    use crate::regs::pm4::*;
    //use crate::regs::fields::*;

    //! Packet enums and builders are defined in regs.pm4 above
}

//! End of regs module