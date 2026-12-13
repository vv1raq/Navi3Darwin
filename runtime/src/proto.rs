//! Must stay in sync with `common/RDNA3Shared.h`.

pub const MAX_BARS: usize = 6;
pub const MAX_DMA: usize = 16;
pub const MAX_IP: usize = 256;
pub const IP_MAX_BASES: usize = 16;

/// `RDNA3IPSummary::flags`
pub const IP_FLAG_64BIT_BASE: u32 = 1 << 0;
pub const IP_FLAG_TRUNCATED: u32 = 1 << 1;

#[repr(u32)]
#[derive(Clone, Copy, Debug)]
pub enum Selector {
    GetInfo = 0,
    ReadReg = 1,
    WriteReg = 2,
    AllocDma = 3,
    FreeDma = 4,
    GetIpSummary = 5,
    GetIpEntry = 6,
}

/// Mirrors `RDNA3Info` (72 bytes).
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

/// Mirrors `RDNA3IPSummary` (32 bytes): what the IP discovery table contained.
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

/// Mirrors `RDNA3IPEntry` (72 bytes): one IP block and its register bases (in dwords).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct IpEntry {
    pub hw_id: u16,
    pub instance: u8,
    pub num_base: u8,
    pub major: u8,
    pub minor: u8,
    pub revision: u8,
    /// table v<3: bits[3:0] harvest; v>=3: bits[3:0] sub-revision, bits[7:4] variant
    pub extra: u8,
    pub base: [u32; IP_MAX_BASES],
}

impl IpEntry {
    /// Base addresses that were actually stored (the table may list more than `IP_MAX_BASES`).
    pub fn bases(&self) -> &[u32] {
        &self.base[..(self.num_base as usize).min(IP_MAX_BASES)]
    }
}

/// Name of a hardware ID, per amdgpu's `soc15_hw_ip.h`.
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
    fn ip_entry_bases_are_clamped() {
        let mut e = IpEntry::default();
        e.num_base = 3;
        assert_eq!(e.bases().len(), 3);
        e.num_base = 200; // table listed more bases than we store
        assert_eq!(e.bases().len(), IP_MAX_BASES);
    }

    #[test]
    fn ip_names() {
        assert_eq!(ip_name(11), "GC");
        assert_eq!(ip_name(255), "MP0");
        assert_eq!(ip_name(9999), "?");
    }
}
