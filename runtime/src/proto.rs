//! Must stay in sync with `common/RDNA3Shared.h`.
//!
//! # ABI / compatibility
//! - Struct layouts are `#[repr(C)]` and validated by layout tests.
//! - New fields must be appended; existing field offsets/sizes are stable.
//! - Selectors are append-only. Unknown selectors must fail on the driver side.
//! - Returned struct sizes may grow in future versions; callers should accept
//!   `got >= expected_min` and treat unknown trailing bytes as reserved.

pub const ABI_MAJOR: u16 = 1;
pub const ABI_MINOR: u16 = 1;

pub const MAX_BARS: usize = 6;
pub const MAX_DMA: usize = 16;
pub const MAX_IP: usize = 256;
pub const IP_MAX_BASES: usize = 16;
pub const MAX_RINGS: usize = 16;

pub const IP_FLAG_64BIT_BASE: u32 = 1 << 0;
pub const IP_FLAG_TRUNCATED: u32 = 1 << 1;

// IOKit interest-notification messages (mirror RDNA3Shared.h). Kept here so
// user-mode code can decode async notifications without hardcoding values.
pub const MSG_EOP: u32 = 0xe000_0000u32 | 0x5244_4e33u32;   // iokit_vendor_specific_msg('RDN3')
pub const MSG_EVENT: u32 = 0xe000_0000u32 | 0x5244_4e34u32; // iokit_vendor_specific_msg('RDN4')

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum EventType {
    None = 0,
    Eop = 1,
    VmFault = 2,
    CpFault = 3,
    SdmaIrq = 4,
    MesIrq = 5,
    Overflow = 6,
    Storm = 7,
    Reset = 8,
    Recovery = 9,
}

impl EventType {
    pub const fn from_u8(v: u8) -> Self {
        match v {
            1 => Self::Eop,
            2 => Self::VmFault,
            3 => Self::CpFault,
            4 => Self::SdmaIrq,
            5 => Self::MesIrq,
            6 => Self::Overflow,
            7 => Self::Storm,
            8 => Self::Reset,
            9 => Self::Recovery,
            _ => Self::None,
        }
    }
    pub const fn name(self) -> &'static str {
        match self {
            Self::None => "none",
            Self::Eop => "eop",
            Self::VmFault => "vm_fault",
            Self::CpFault => "cp_fault",
            Self::SdmaIrq => "sdma_irq",
            Self::MesIrq => "mes_irq",
            Self::Overflow => "overflow",
            Self::Storm => "storm",
            Self::Reset => "reset",
            Self::Recovery => "recovery",
        }
    }
}

/// Packed event argument (mirrors `rdna3_event_pack` in RDNA3Shared.h).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PackedEvent {
    pub ty: EventType,
    pub source: u8,
    pub counter: u64,
}

impl PackedEvent {
    pub fn pack(self) -> u64 {
        (self.ty as u64) | ((self.source as u64) << 8) | (self.counter << 16)
    }
    pub fn unpack(v: u64) -> Self {
        Self {
            ty: EventType::from_u8((v & 0xFF) as u8),
            source: ((v >> 8) & 0xFF) as u8,
            counter: v >> 16,
        }
    }
}

/// Validates that a returned struct size is usable for the expected ABI type.
/// Accepts larger sizes for forward-compatible driver extensions.
pub fn check_struct_size(name: &str, expected: usize, got: usize) -> Result<(), String> {
    if got < expected {
        return Err(format!(
            "{name}: driver returned {got} bytes, but runtime expects at least {expected} bytes (ABI mismatch)"
        ));
    }
    Ok(())
}

#[repr(u32)]
#[derive(Clone, Copy, Debug)]
pub enum Selector {
    GetInfo = 0,
    ReadReg = 1,
    // 2 is reserved (kRDNA3Reserved2 / legacy WriteReg slot; not exposed).
    AllocDma = 3,
    FreeDma = 4,
    GetIpSummary = 5,
    GetIpEntry = 6,
    GetSmuInfo = 7,
    GetGmcInfo = 8,
    GetPspInfo = 9,
    LoadFirmware = 10,
    LoadFirmwareVram = 11,
    GetRingInfo = 12,
    AllocRing = 13,
    FreeRing = 14,
    BindRingVmid = 15,
    LoadGcFirmware = 16,
    MesMapQueue = 17,
    MesRemoveQueue = 18,
    MesCreateQueue = 19,
    MesDestroyQueue = 20,
    MesSuspendQueue = 21,
    MesResumeQueue = 22,
    Submit = 23,
    GetRingHead = 24,
    GetDcnInfo = 25,
    DcnSetScanout = 26,
    GetIhStats = 27,
    GfxSmoke = 28,
    GetGfxStatus = 29,
    GfxReset = 30,
    SdmaSmoke = 31,
    GetMesStatus = 32,
    GetSdmaStatus = 33,
    DcnPageFlip = 34,
    DcnGetFlipStatus = 35,
    DcnGetVblank = 36,
    DcnWaitVblank = 37,
    DcnSetMode = 38,
    DcnDisablePipe = 39,
    DcnHpdRead = 40,
    DcnListOutputs = 41,
    DcnReadEdid = 42,
    GpuReset = 43,
    GpuRecovery = 44,
    RecoverSource = 45,
}

/// Firmware kind for `Selector::LoadGcFirmware` (kRDNA3LoadGCFirmware, selector 16).
/// Values must stay in sync with `rdna3_fw_kind_t` in `driver/core/rdna3_fw.h`.
#[repr(u32)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FwKind {
    Sos = 0,
    Smu = 1,
    Sdma = 2,
    Rlc = 3,
    Mec = 4,
    Pfp = 5,
    Me = 6,
    Mes = 7,
    Vcn = 8,
    Imu = 9,
    MesKiq = 10,
}

impl FwKind {
    pub const COUNT: u32 = 11;

    pub const fn from_u32(v: u32) -> Option<Self> {
        match v {
            0 => Some(Self::Sos),
            1 => Some(Self::Smu),
            2 => Some(Self::Sdma),
            3 => Some(Self::Rlc),
            4 => Some(Self::Mec),
            5 => Some(Self::Pfp),
            6 => Some(Self::Me),
            7 => Some(Self::Mes),
            8 => Some(Self::Vcn),
            9 => Some(Self::Imu),
            10 => Some(Self::MesKiq),
            _ => None,
        }
    }

    pub const fn name(self) -> &'static str {
        match self {
            Self::Sos => "sos",
            Self::Smu => "smu",
            Self::Sdma => "sdma",
            Self::Rlc => "rlc",
            Self::Mec => "mec",
            Self::Pfp => "pfp",
            Self::Me => "me",
            Self::Mes => "mes",
            Self::Vcn => "vcn",
            Self::Imu => "imu",
            Self::MesKiq => "mes_kiq",
        }
    }

    /// Parse a firmware kind name (case-insensitive). Accepts common aliases
    /// such as `gc_rlc` / `gc-rlc`. Also accepts a numeric kind id.
    pub fn parse(name: &str) -> Option<Self> {
        let n = name.trim().to_ascii_lowercase();
        if let Ok(v) = n.parse::<u32>() {
            return Self::from_u32(v);
        }
        let n = n
            .strip_prefix("gc_")
            .or_else(|| n.strip_prefix("gc-"))
            .unwrap_or(&n);
        match n {
            "sos" | "psp_sos" | "psp-sos" => Some(Self::Sos),
            "smu" => Some(Self::Smu),
            "sdma" => Some(Self::Sdma),
            "rlc" => Some(Self::Rlc),
            "mec" => Some(Self::Mec),
            "pfp" => Some(Self::Pfp),
            "me" => Some(Self::Me),
            "mes" => Some(Self::Mes),
            "vcn" => Some(Self::Vcn),
            "imu" => Some(Self::Imu),
            "mes_kiq" | "mes-kiq" | "mes1" => Some(Self::MesKiq),
            _ => None,
        }
    }

    pub const fn is_gc_or_mes(self) -> bool {
        matches!(self, Self::Rlc | Self::Mec | Self::Pfp | Self::Me | Self::Mes | Self::Imu | Self::MesKiq)
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct Info {
    pub vendor_id: u16,
    pub device_id: u16,
    pub revision: u8,
    pub mmio_bar_index: u8,
    pub _pad: [u8; 2],
    pub bar_size: [u64; MAX_BARS],
    pub bar_index: [u8; MAX_BARS],
    pub bar_type: [u8; MAX_BARS],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct IpSummary {
    pub tmr_offset: u64,
    pub vram_size_mb: u32,
    pub binary_size: u32,
    pub bin_ver_major: u16,
    pub bin_ver_minor: u16,
    pub table_version: u16,
    pub num_dies: u16,
    pub num_ips: u16,
    pub total_ips: u16,
    pub flags: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct IpEntry {
    pub hw_id: u16,
    pub instance: u8,
    pub num_base: u8,
    pub major: u8,
    pub minor: u8,
    pub revision: u8,
    pub extra: u8,
    pub base: [u32; IP_MAX_BASES],
}

impl IpEntry {
    pub fn bases(&self) -> &[u32] {
        &self.base[..(self.num_base as usize).min(IP_MAX_BASES)]
    }
}

pub const SMU_FLAG_TEST_OK: u32 = 1 << 0;
pub const SMU_FLAG_FEATURES_VALID: u32 = 1 << 1;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct SmuInfo {
    pub enabled_features: u64,
    pub smu_version: u32,
    pub driver_if_version: u32,
    pub mp1_base: u32,
    pub flags: u32,
    pub mp1_major: u8,
    pub mp1_minor: u8,
    pub mp1_revision: u8,
    pub _pad: u8,
    pub _reserved: u32,
}

impl SmuInfo {
    pub fn version(&self) -> (u8, u8, u8, u8) {
        let v = self.smu_version;
        ((v >> 24) as u8, (v >> 16) as u8, (v >> 8) as u8, v as u8)
    }
    pub fn test_ok(&self) -> bool { self.flags & SMU_FLAG_TEST_OK != 0 }
    pub fn features(&self) -> Option<u64> {
        (self.flags & SMU_FLAG_FEATURES_VALID != 0).then_some(self.enabled_features)
    }
}

pub const GMC_FLAG_LARGE_BAR: u32 = 1 << 0;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct GmcInfo {
    pub vram_size: u64,
    pub visible_vram_size: u64,
    pub fb_start: u64,
    pub fb_end: u64,
    pub fb_offset: u64,
    pub gart_start: u64,
    pub gart_end: u64,
    pub sys_aperture_low: u64,
    pub sys_aperture_high: u64,
    pub gc_version: u32,
    pub mmhub_version: u32,
    pub flags: u32,
    pub num_vmids: u32,
}

pub const PSP_FLAG_VALID: u32 = 1 << 0;
pub const PSP_FLAG_SOS_ALIVE: u32 = 1 << 1;
pub const PSP_FLAG_FW_LOADED: u32 = 1 << 2;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct PspInfo {
    pub fw_mc_addr: u64,
    pub mp0_base: u32,
    pub sos_version: u32,
    pub status: u32,
    pub bootloader: u32,
    pub fw_size: u32,
    pub flags: u32,
}

impl PspInfo {
    pub fn valid(&self) -> bool { self.flags & PSP_FLAG_VALID != 0 }
    pub fn sos_alive(&self) -> bool { self.flags & PSP_FLAG_SOS_ALIVE != 0 }
    pub fn fw_loaded(&self) -> bool { self.flags & PSP_FLAG_FW_LOADED != 0 }
}

pub const RING_FLAG_DOORBELL: u32 = 1 << 0;
pub const RING_FLAG_FENCED: u32 = 1 << 1;
pub const RING_FLAG_HUNG: u32 = 1 << 2;
pub const RING_FLAG_IRQ: u32 = 1 << 3;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct Ring {
    pub index: u32,
    pub used: u32,
    pub slot: u32,
    pub ip_index: u32,
    pub base: u32,
    pub nslots: u32,
    pub wptr: u32,
    pub rptr: u32,
    pub size: u32,
    pub doorbell: u32,
    pub flags: u32,
    pub vmid: u32,
    pub irq_index: u32,
    pub irq_source: u32,
    pub iova: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct RingSummary {
    pub count: u32,
    pub rings: [Ring; MAX_RINGS],
}

pub const DCN_MAX_PIPES: usize = 4;
pub const DCN_MAX_OUTPUTS: usize = 6;
pub const DCN_FMT_ARGB1555: u32 = 1;
pub const DCN_FMT_RGB565: u32 = 3;
pub const DCN_FMT_ARGB8888: u32 = 8;
pub const DCN_FMT_RGBA8888: u32 = 9;
pub const DCN_FMT_ARGB2101010: u32 = 10;
pub const DCN_FMT_FP16: u32 = 24;
pub const DCN_FMT_ARGB16161616: u32 = 26;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DcnPipe {
    pub pipe: u8,
    pub otg_enabled: u8,
    pub hubp_active: u8,
    pub bpp: u8,
    pub pixel_format: u32,
    pub h_total: u32,
    pub v_total: u32,
    pub h_active: u32,
    pub v_active: u32,
    pub pitch_pixels: u32,
    pub viewport_w: u32,
    pub viewport_h: u32,
    pub surface_mc: u64,
    pub vram_offset: u64,
    pub in_vram: u8,
    pub cpu_visible: u8,
    pub sw_mode: u8,
    pub pipe_aligned: u8,
    pub num_pipes: u8,
    pub pipe_interleave: u8,
    pub dcc_enable: u8,
    pub dcc_ind_blk: u8,
    pub _pad_layout: u16,
    pub meta_surface_mc: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DcnInfo {
    pub major: u8,
    pub minor: u8,
    pub revision: u8,
    pub npipes: u8,
    pub active_pipes: u8,
    pub _pad: [u8; 3],
    pub base: u32,
    pub pipe: [DcnPipe; DCN_MAX_PIPES],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DcnFlipStatus {
    pub pipe: u8,
    pub pending: u8,
    pub locked: u8,
    pub _pad: u8,
    pub current_mc: u64,
    pub requested_mc: u64,
    pub flip_count: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DcnVblank {
    pub pipe: u8,
    pub in_vblank: u8,
    pub in_active: u8,
    pub v_update_pending: u8,
    pub v_count: u32,
    pub h_count: u32,
    pub vblank_count: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DcnHpd {
    pub hpd: u8,
    pub connected: u8,
    pub rx_int: u8,
    pub enabled: u8,
    pub raw_status: u32,
    pub raw_control: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DcnOutput {
    pub id: u8,
    pub out_type: u8,
    pub aux_inst: u8,
    pub hpd_inst: u8,
    pub pipe: i8,
    pub connected: u8,
    pub _pad: [u8; 2],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DcnOutputs {
    pub count: u8,
    pub _pad: [u8; 3],
    pub out: [DcnOutput; DCN_MAX_OUTPUTS],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct DcnModeSet {
    pub h_active: u32,
    pub v_active: u32,
    pub h_total: u32,
    pub v_total: u32,
    pub h_sync_start: u32,
    pub h_sync_end: u32,
    pub v_sync_start: u32,
    pub v_sync_end: u32,
    pub pixel_format: u32,
    pub pitch_pixels: u32,
    pub mc_addr: u64,
    pub pipe: u32,
    pub flags: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct IhStats {
    pub batches: u64,
    pub entries: u64,
    pub unhandled: u64,
    pub overflows: u64,
    pub cp_eop: u64,
    pub cp_faults: u64,
    pub vm_faults: u64,
    pub last_vm_fault_addr: u64,
    pub last_vm_fault_pasid: u16,
    pub last_vm_fault_vmid: u8,
    pub last_vm_fault_hub: u8,
    pub last_cp_fault_source: u8,
    pub _pad: [u8; 3],
    pub sdma_irqs: u64,
    pub mes_irqs: u64,
    pub vm_fault_retries: u64,
    pub storms: u64,
    pub last_vm_fault_status: u32,
    pub notify_dropped: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct GfxStatus {
    pub stage: u32,
    pub fail_stage: u32,
    pub error: i32,
    pub cp_stat: u32,
    pub rb_active: u32,
    pub grbm_soft_reset: u32,
    pub rlc_cntl: u32,
    pub me_cntl: u32,
    pub mec_cntl: u32,
    pub rb_cntl: u32,
    pub gfx_enabled: u32,
    pub rlc_loaded: u32,
    pub pfp_loaded: u32,
    pub me_loaded: u32,
    pub mec_loaded: u32,
    pub ring_size: u32,
    pub ring_gpu: u64,
    pub wb_gpu: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct MesStatus {
    pub ready: u32,
    pub booted: u32,
    pub running: u32,
    pub hw_resources_set: u32,
    pub kiq_ready: u32,
    pub kiq_booted: u32,
    pub kiq_running: u32,
    pub queue_count: u32,
    pub ucode_version: u32,
    pub data_version: u32,
    pub ring_size: u32,
    pub _pad: u32,
    pub ring_iova: u64,
    pub wptr: u64,
    pub next_fence: u64,
    /* ABI 1.1+ MES lifecycle/status extensions */
    pub hw_resources_1_set: u32,
    pub scheduling_config_set: u32,
    pub log_enabled: u32,
    pub log_size: u32,
    pub kiq_hw_resources_set: u32,
    pub schq_initialized: u32,
    pub reserved: [u32; 2],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct SdmaStatus {
    pub num_instances: u32,
    pub error: i32,
    pub enabled: [u32; 2],
    pub ring_size: [u32; 2],
    pub ring_gpu: [u64; 2],
    pub wb_gpu: [u64; 2],
    pub wptr: [u32; 2],
    pub status_reg: [u32; 2],
    pub rb_cntl: [u32; 2],
    pub f32_cntl: [u32; 2],
}

impl Selector {
    pub const fn name(self) -> &'static str {
        match self {
            Selector::GetInfo => "GetInfo",
            Selector::ReadReg => "ReadReg",
            Selector::AllocDma => "AllocDma",
            Selector::FreeDma => "FreeDma",
            Selector::GetIpSummary => "GetIpSummary",
            Selector::GetIpEntry => "GetIpEntry",
            Selector::GetSmuInfo => "GetSmuInfo",
            Selector::GetGmcInfo => "GetGmcInfo",
            Selector::GetPspInfo => "GetPspInfo",
            Selector::LoadFirmware => "LoadFirmware",
            Selector::LoadFirmwareVram => "LoadFirmwareVram",
            Selector::GetRingInfo => "GetRingInfo",
            Selector::AllocRing => "AllocRing",
            Selector::FreeRing => "FreeRing",
            Selector::BindRingVmid => "BindRingVmid",
            Selector::LoadGcFirmware => "LoadGcFirmware",
            Selector::MesMapQueue => "MesMapQueue",
            Selector::MesRemoveQueue => "MesRemoveQueue",
            Selector::MesCreateQueue => "MesCreateQueue",
            Selector::MesDestroyQueue => "MesDestroyQueue",
            Selector::MesSuspendQueue => "MesSuspendQueue",
            Selector::MesResumeQueue => "MesResumeQueue",
            Selector::Submit => "Submit",
            Selector::GetRingHead => "GetRingHead",
            Selector::GetDcnInfo => "GetDcnInfo",
            Selector::DcnSetScanout => "DcnSetScanout",
            Selector::GetIhStats => "GetIhStats",
            Selector::GfxSmoke => "GfxSmoke",
            Selector::GetGfxStatus => "GetGfxStatus",
            Selector::GfxReset => "GfxReset",
            Selector::SdmaSmoke => "SdmaSmoke",
            Selector::GetMesStatus => "GetMesStatus",
            Selector::GetSdmaStatus => "GetSdmaStatus",
            Selector::DcnPageFlip => "DcnPageFlip",
            Selector::DcnGetFlipStatus => "DcnGetFlipStatus",
            Selector::DcnGetVblank => "DcnGetVblank",
            Selector::DcnWaitVblank => "DcnWaitVblank",
            Selector::DcnSetMode => "DcnSetMode",
            Selector::DcnDisablePipe => "DcnDisablePipe",
            Selector::DcnHpdRead => "DcnHpdRead",
            Selector::DcnListOutputs => "DcnListOutputs",
            Selector::DcnReadEdid => "DcnReadEdid",
            Selector::GpuReset => "GpuReset",
            Selector::GpuRecovery => "GpuRecovery",
            Selector::RecoverSource => "RecoverSource",
        }
    }
}

pub fn ip_name(hw_id: u16) -> &'static str {
    match hw_id {
        1 => "MP1", 2 => "MP2", 3 => "THM", 4 => "SMUIO", 5 => "FUSE", 6 => "CLKA", 10 => "PWR",
        11 => "GC", 12 => "UVD/VCN", 13 => "AUDIO_AZ", 14 => "ACP", 15 => "DCI", 16 => "DCO",
        17 => "XDMA", 18 => "DCEAZ", 19 => "SDPMUX", 20 => "NTB", 21 => "VPE", 22 => "UMSCH",
        24 => "IOHC", 28 => "L2IMU", 32 => "VCE", 34 => "MMHUB", 35 => "ATHUB", 36 => "DBGU_NBIO",
        37 => "DFX", 38 => "DBGU0", 39 => "DBGU1", 40 => "OSSSYS", 41 => "HDP", 42 => "SDMA0",
        43 => "SDMA1", 44 => "ISP", 45 => "DBGU_IO", 46 => "DF", 47 => "CLKB", 48 => "FCH",
        49 => "DFX_DAP", 50 => "L1IMU_PCIE", 51 => "L1IMU_NBIF", 52 => "L1IMU_IOAGR",
        66 => "WAFLC", 67 => "FCH_USB_PD", 68 => "SDMA2", 69 => "SDMA3", 70 => "PCIE",
        80 => "PCS", 89 => "DDCL", 90 => "SST", 91 => "LSDMA", 100 => "IOAGR", 108 => "NBIF",
        124 => "IOAPIC", 128 => "SYSTEMHUB", 144 => "NTBCCP", 150 => "UMC", 168 => "SATA",
        170 => "USB", 176 => "CCXSEC", 200 => "XGMI", 216 => "XGBE", 255 => "MP0",
        271 => "DMU", 272 => "DIO", 274 => "DAZ", 294 => "ATU", 295 => "AIGC",
        _ => "?",
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn info_layout_matches_c() {
        assert_eq!(core::mem::size_of::<Info>(), 72);
        assert_eq!(core::mem::align_of::<Info>(), 8);
    }

    #[test]
    fn ip_layouts_match_c() {
        assert_eq!(core::mem::size_of::<IpSummary>(), 32);
        assert_eq!(core::mem::align_of::<IpSummary>(), 8);
        assert_eq!(core::mem::size_of::<IpEntry>(), 8 + 4 * IP_MAX_BASES);
        assert_eq!(core::mem::align_of::<IpEntry>(), 4);
    }

    #[test]
    fn selectors_match_c() {
        assert_eq!(Selector::FreeDma as u32, 4);
        assert_eq!(Selector::GetIpSummary as u32, 5);
        assert_eq!(Selector::GetIpEntry as u32, 6);
    }

    #[test]
    fn fw_kind_values_match_c() {
        assert_eq!(FwKind::Sos as u32, 0);
        assert_eq!(FwKind::Smu as u32, 1);
        assert_eq!(FwKind::Sdma as u32, 2);
        assert_eq!(FwKind::Rlc as u32, 3);
        assert_eq!(FwKind::Mec as u32, 4);
        assert_eq!(FwKind::Pfp as u32, 5);
        assert_eq!(FwKind::Me as u32, 6);
        assert_eq!(FwKind::Mes as u32, 7);
        assert_eq!(FwKind::Vcn as u32, 8);
        assert_eq!(FwKind::Imu as u32, 9);
        assert_eq!(FwKind::MesKiq as u32, 10);
        assert_eq!(FwKind::COUNT, 11);
    }

    #[test]
    fn fw_kind_names_round_trip() {
        let all = [
            FwKind::Sos,
            FwKind::Smu,
            FwKind::Sdma,
            FwKind::Rlc,
            FwKind::Mec,
            FwKind::Pfp,
            FwKind::Me,
            FwKind::Mes,
            FwKind::Vcn,
            FwKind::Imu,
            FwKind::MesKiq,
        ];
        for kind in all {
            assert_eq!(FwKind::from_u32(kind as u32), Some(kind));
            assert_eq!(FwKind::parse(kind.name()), Some(kind));
            assert_eq!(FwKind::parse(&kind.name().to_ascii_uppercase()), Some(kind));
            assert_eq!(FwKind::parse(&(kind as u32).to_string()), Some(kind));
        }
        assert_eq!(FwKind::from_u32(FwKind::COUNT), None);
        assert_eq!(FwKind::from_u32(999), None);
        assert_eq!(FwKind::parse("gc_rlc"), Some(FwKind::Rlc));
        assert_eq!(FwKind::parse("gc-mes"), Some(FwKind::Mes));
        assert_eq!(FwKind::parse("psp_sos"), Some(FwKind::Sos));
        assert_eq!(FwKind::parse(""), None);
        assert_eq!(FwKind::parse("unknown"), None);
        assert_eq!(FwKind::parse("gc_"), None);
        assert_eq!(FwKind::parse("11"), None);
    }

    #[test]
    fn fw_kind_gc_or_mes_classification() {
        assert!(!FwKind::Sos.is_gc_or_mes());
        assert!(!FwKind::Smu.is_gc_or_mes());
        assert!(!FwKind::Sdma.is_gc_or_mes());
        assert!(!FwKind::Vcn.is_gc_or_mes());
        assert!(FwKind::Rlc.is_gc_or_mes());
        assert!(FwKind::Mec.is_gc_or_mes());
        assert!(FwKind::Pfp.is_gc_or_mes());
        assert!(FwKind::Me.is_gc_or_mes());
        assert!(FwKind::Mes.is_gc_or_mes());
    }

    #[test]
    fn smu_layout_matches_c() {
        assert_eq!(core::mem::size_of::<SmuInfo>(), 32);
        assert_eq!(core::mem::align_of::<SmuInfo>(), 8);
        assert_eq!(Selector::GetSmuInfo as u32, 7);
    }

    #[test]
    fn gmc_layout_matches_c() {
        assert_eq!(core::mem::size_of::<GmcInfo>(), 88);
        assert_eq!(core::mem::align_of::<GmcInfo>(), 8);
        assert_eq!(Selector::GetGmcInfo as u32, 8);
    }

    #[test]
    fn psp_layout_matches_c() {
        assert_eq!(core::mem::size_of::<PspInfo>(), 32);
        assert_eq!(core::mem::align_of::<PspInfo>(), 8);
        assert_eq!(Selector::GetPspInfo as u32, 9);
        assert_eq!(Selector::LoadFirmware as u32, 10);
        assert_eq!(Selector::LoadFirmwareVram as u32, 11);
        assert_eq!(Selector::GetRingInfo as u32, 12);
        assert_eq!(Selector::AllocRing as u32, 13);
        assert_eq!(Selector::FreeRing as u32, 14);
        assert_eq!(Selector::BindRingVmid as u32, 15);
        assert_eq!(Selector::LoadGcFirmware as u32, 16);
        assert_eq!(Selector::MesMapQueue as u32, 17);
        assert_eq!(Selector::MesRemoveQueue as u32, 18);
        assert_eq!(Selector::MesCreateQueue as u32, 19);
        assert_eq!(Selector::MesDestroyQueue as u32, 20);
        assert_eq!(Selector::MesSuspendQueue as u32, 21);
        assert_eq!(Selector::MesResumeQueue as u32, 22);
        assert_eq!(Selector::Submit as u32, 23);
        assert_eq!(Selector::GetRingHead as u32, 24);
        assert_eq!(Selector::GetDcnInfo as u32, 25);
        assert_eq!(Selector::DcnSetScanout as u32, 26);
        assert_eq!(Selector::GetIhStats as u32, 27);
        assert_eq!(Selector::GfxSmoke as u32, 28);

        let mut p = PspInfo::default();
        assert!(!p.valid() && !p.sos_alive() && !p.fw_loaded());
        p.flags = PSP_FLAG_VALID | PSP_FLAG_SOS_ALIVE;
        assert!(p.valid() && p.sos_alive() && !p.fw_loaded());
    }

    #[test]
    fn ring_layout_matches_c() {
        assert_eq!(core::mem::size_of::<Ring>(), 64);
        assert_eq!(core::mem::align_of::<Ring>(), 8);
        assert_eq!(core::mem::align_of::<RingSummary>(), 8);
        assert_eq!(Selector::GetRingInfo as u32, 12);
        assert_eq!(Selector::AllocRing as u32, 13);
        assert_eq!(Selector::FreeRing as u32, 14);
        assert_eq!(Selector::BindRingVmid as u32, 15);
    }

    #[test]
    fn smu_version_and_flags() {
        let mut i = SmuInfo::default();
        i.smu_version = (1 << 24) | (78 << 16) | (10 << 8) | 3;
        assert_eq!(i.version(), (1, 78, 10, 3));
        assert!(!i.test_ok());
        assert_eq!(i.features(), None);
        i.flags = SMU_FLAG_TEST_OK | SMU_FLAG_FEATURES_VALID;
        i.enabled_features = 0x2_00AB_CDEF;
        assert!(i.test_ok());
        assert_eq!(i.features(), Some(0x2_00AB_CDEF));
    }

    #[test]
    fn dcn_and_ih_layouts_match_c() {
        assert_eq!(core::mem::size_of::<DcnPipe>(), 80);
        assert_eq!(core::mem::align_of::<DcnPipe>(), 8);
        assert_eq!(core::mem::size_of::<DcnInfo>(), 16 + DCN_MAX_PIPES * 80);
        assert_eq!(core::mem::align_of::<DcnInfo>(), 8);
        assert_eq!(core::mem::size_of::<IhStats>(), 112);
        assert_eq!(core::mem::align_of::<IhStats>(), 8);
        assert_eq!(core::mem::size_of::<DcnFlipStatus>(), 32);
        assert_eq!(core::mem::size_of::<DcnVblank>(), 24);
        assert_eq!(core::mem::size_of::<DcnHpd>(), 12);
        assert_eq!(core::mem::size_of::<DcnOutput>(), 8);
        assert_eq!(core::mem::size_of::<DcnOutputs>(), 4 + DCN_MAX_OUTPUTS * 8);
        assert_eq!(core::mem::size_of::<DcnModeSet>(), 56);
        assert_eq!(Selector::DcnPageFlip as u32, 34);
        assert_eq!(Selector::DcnGetFlipStatus as u32, 35);
        assert_eq!(Selector::DcnGetVblank as u32, 36);
        assert_eq!(Selector::DcnWaitVblank as u32, 37);
        assert_eq!(Selector::DcnSetMode as u32, 38);
        assert_eq!(Selector::DcnDisablePipe as u32, 39);
        assert_eq!(Selector::DcnHpdRead as u32, 40);
        assert_eq!(Selector::DcnListOutputs as u32, 41);
        assert_eq!(Selector::DcnReadEdid as u32, 42);
    }

    #[test]
    fn ip_entry_bases_are_clamped() {
        let mut e = IpEntry::default();
        e.num_base = 3;
        assert_eq!(e.bases().len(), 3);
        e.num_base = 200;
        assert_eq!(e.bases().len(), IP_MAX_BASES);
    }

    #[test]
    fn ip_names() {
        assert_eq!(ip_name(11), "GC");
        assert_eq!(ip_name(255), "MP0");
        assert_eq!(ip_name(9999), "?");
    }

    #[test]
    fn status_layouts_match_c() {
        assert_eq!(core::mem::size_of::<GfxStatus>(), 80);
        assert_eq!(core::mem::align_of::<GfxStatus>(), 8);
        assert_eq!(core::mem::size_of::<MesStatus>(), 104);
        assert_eq!(core::mem::align_of::<MesStatus>(), 8);
        assert_eq!(core::mem::size_of::<SdmaStatus>(), 88);
        assert_eq!(core::mem::align_of::<SdmaStatus>(), 8);
    }

    #[test]
    fn selectors_match_c_extended() {
        assert_eq!(Selector::GetGfxStatus as u32, 29);
        assert_eq!(Selector::GfxReset as u32, 30);
        assert_eq!(Selector::SdmaSmoke as u32, 31);
        assert_eq!(Selector::GetMesStatus as u32, 32);
        assert_eq!(Selector::GetSdmaStatus as u32, 33);
        assert_eq!(Selector::GpuReset as u32, 43);
        assert_eq!(Selector::GpuRecovery as u32, 44);
        assert_eq!(Selector::RecoverSource as u32, 45);
        assert_eq!(Selector::name(Selector::GetGfxStatus), "GetGfxStatus");
        assert_eq!(Selector::name(Selector::GfxReset), "GfxReset");
    }

    #[test]
    fn event_pack_unpack_round_trip() {
        let e = PackedEvent { ty: EventType::VmFault, source: 1, counter: 0x1122_3344_5566 };
        let packed = e.pack();
        let got = PackedEvent::unpack(packed);
        assert_eq!(got.ty, EventType::VmFault);
        assert_eq!(got.source, 1);
        assert_eq!(got.counter, 0x1122_3344_5566);
        assert_eq!(PackedEvent::unpack(0).ty, EventType::None);
    }

    #[test]
    fn event_type_names() {
        assert_eq!(EventType::Eop.name(), "eop");
        assert_eq!(EventType::Reset.name(), "reset");
        assert_eq!(EventType::from_u8(200), EventType::None);
    }

    #[test]
    fn struct_size_check() {
        assert!(check_struct_size("X", 16, 16).is_ok());
        assert!(check_struct_size("X", 16, 32).is_ok()); // forward compat
        assert!(check_struct_size("X", 16, 8).is_err());
    }

    #[test]
    fn abi_constants_present() {
        assert_eq!(ABI_MAJOR, 1);
        assert_eq!(MSG_EOP, 0xe000_0000u32 | 0x5244_4e33u32);
        assert_eq!(MSG_EVENT, 0xe000_0000u32 | 0x5244_4e34u32);
    }
}
