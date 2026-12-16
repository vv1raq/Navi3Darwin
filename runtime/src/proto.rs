//! Must stay in sync with `common/RDNA3Shared.h`.

pub const MAX_BARS: usize = 6;
pub const MAX_DMA: usize = 16;
pub const MAX_IP: usize = 256;
pub const IP_MAX_BASES: usize = 16;

pub const IP_FLAG_64BIT_BASE: u32 = 1 << 0;
pub const IP_FLAG_TRUNCATED: u32 = 1 << 1;

#[repr(u32)]
#[derive(Clone, Copy, Debug)]
pub enum Selector {
    GetInfo = 0,
    ReadReg = 1,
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
    Submit = 19,
    GetRingHead = 20,
    GetDcnInfo = 21,
    DcnSetScanout = 22,
    GetIhStats = 23,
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

pub const MAX_RINGS: usize = 16;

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
        assert_eq!(Selector::Submit as u32, 19);
        assert_eq!(Selector::GetRingHead as u32, 20);
        assert_eq!(Selector::GetDcnInfo as u32, 21);
        assert_eq!(Selector::DcnSetScanout as u32, 22);
        assert_eq!(Selector::GetIhStats as u32, 23);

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
        assert_eq!(core::mem::size_of::<DcnPipe>(), 64);
        assert_eq!(core::mem::align_of::<DcnPipe>(), 8);
        assert_eq!(core::mem::size_of::<DcnInfo>(), 16 + DCN_MAX_PIPES * 64);
        assert_eq!(core::mem::align_of::<DcnInfo>(), 8);
        assert_eq!(core::mem::size_of::<IhStats>(), 72);
        assert_eq!(core::mem::align_of::<IhStats>(), 8);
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
}
