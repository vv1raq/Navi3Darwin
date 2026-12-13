//! Must stay in sync with `common/RDNA3Shared.h`.

pub const MAX_BARS: usize = 6;
pub const MAX_DMA: usize = 16;

#[repr(u32)]
#[derive(Clone, Copy, Debug)]
pub enum Selector {
    GetInfo = 0,
    ReadReg = 1,
    WriteReg = 2,
    AllocDma = 3,
    FreeDma = 4,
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

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn info_layout_matches_c() {
        assert_eq!(core::mem::size_of::<Info>(), 72);
        assert_eq!(core::mem::align_of::<Info>(), 8);
    }
}
