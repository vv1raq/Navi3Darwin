//! Native GFX11 PM4 indirect-buffer encoding for Metal command recording.
//! This is a backend alongside the existing Vulkan translation path.

use crate::pm4;

/// GFX11 SH register byte offsets (subset used by Metal compute dispatch).
pub const COMPUTE_PGM_LO: u32 = 0x2E00;
pub const COMPUTE_PGM_HI: u32 = 0x2E04;
pub const COMPUTE_PGM_RSRC1: u32 = 0x2E08;
pub const COMPUTE_PGM_RSRC2: u32 = 0x2E0C;
pub const COMPUTE_NUM_THREAD_X: u32 = 0x2E10;
pub const COMPUTE_NUM_THREAD_Y: u32 = 0x2E14;
pub const COMPUTE_NUM_THREAD_Z: u32 = 0x2E18;

pub const CONTEXT_REG_BASE: u32 = 0xA000;
pub const PA_SC_VIEWPORT_ZMIN_0: u32 = 0xA1F0;
pub const DB_DEPTH_CONTROL: u32 = 0xA010;
pub const CB_COLOR0_BASE: u32 = 0xA318;

pub const PKT3_SET_CONTEXT_REG: u8 = 0x69;
pub const PKT3_DRAW_INDEX_AUTO: u8 = 0x2D;
pub const PKT3_DRAW_INDEX_2: u8 = 0x27;

#[derive(Clone, Debug, Default)]
pub struct Gfx11Ib {
    pub dwords: Vec<u32>,
}

impl Gfx11Ib {
    pub fn new() -> Self { Self { dwords: Vec::new() } }
    pub fn as_slice(&self) -> &[u32] { &self.dwords }

    pub fn set_sh_reg(&mut self, reg: u32, values: &[u32]) {
        pm4::set_sh_reg(&mut self.dwords, reg, values);
    }

    pub fn set_context_reg(&mut self, reg: u32, values: &[u32]) {
        assert!(!values.is_empty());
        assert!(reg >= CONTEXT_REG_BASE && reg % 4 == 0, "reg outside CONTEXT space");
        self.dwords.push(pm4::type3(PKT3_SET_CONTEXT_REG, 1 + values.len() as u32));
        self.dwords.push((reg - CONTEXT_REG_BASE) >> 2);
        self.dwords.extend_from_slice(values);
    }

    pub fn dispatch_direct(&mut self, x: u32, y: u32, z: u32) {
        pm4::dispatch_direct(&mut self.dwords, x, y, z, 1);
    }

    pub fn draw_index_auto(&mut self, index_count: u32) {
        self.dwords.push(pm4::type3(PKT3_DRAW_INDEX_AUTO, 1));
        self.dwords.push(index_count);
    }

    pub fn draw_index_2(&mut self, max_size: u32, index_offset: u32, index_count: u32) {
        self.dwords.push(pm4::type3(PKT3_DRAW_INDEX_2, 4));
        self.dwords.push(max_size);
        self.dwords.push(index_offset);
        self.dwords.push(index_count);
        self.dwords.push(0);
    }

    pub fn acquire_mem(&mut self) {
        pm4::acquire_mem(&mut self.dwords, 0);
    }

    pub fn release_mem_fence(&mut self, addr: u64, value: u64) {
        pm4::release_mem(&mut self.dwords, addr, value, 0x16, 2, 0, 2);
    }
}

/// Encode a Metal compute pass into a GFX11 PM4 IB.
pub fn encode_compute_dispatch(
    program_addr: u64,
    rsrc1: u32,
    rsrc2: u32,
    threads: [u32; 3],
    groups: [u32; 3],
    fence_addr: Option<u64>,
    fence_value: u64,
) -> Gfx11Ib {
    let mut ib = Gfx11Ib::new();
    ib.acquire_mem();
    ib.set_sh_reg(COMPUTE_PGM_LO, &[(program_addr & 0xFFFF_FFFC) as u32, (program_addr >> 32) as u32]);
    ib.set_sh_reg(COMPUTE_PGM_RSRC1, &[rsrc1]);
    ib.set_sh_reg(COMPUTE_PGM_RSRC2, &[rsrc2]);
    ib.set_sh_reg(COMPUTE_NUM_THREAD_X, &[threads[0].saturating_sub(1), threads[1].saturating_sub(1), threads[2].saturating_sub(1)]);
    ib.dispatch_direct(groups[0], groups[1], groups[2]);
    if let Some(addr) = fence_addr {
        ib.release_mem_fence(addr, fence_value);
    }
    ib
}

/// Encode a minimal Metal render pass into a GFX11 PM4 IB.
pub fn encode_render_draw(
    _viewport: [f32; 4],
    scissor: [u32; 4],
    index_count: u32,
    fence_addr: Option<u64>,
    fence_value: u64,
) -> Gfx11Ib {
    let mut ib = Gfx11Ib::new();
    ib.acquire_mem();
    ib.set_context_reg(PA_SC_VIEWPORT_ZMIN_0, &[0f32.to_bits(), 1f32.to_bits()]);
    ib.set_context_reg(DB_DEPTH_CONTROL, &[0]);
    ib.set_context_reg(CB_COLOR0_BASE, &[scissor[0], scissor[1]]);
    ib.draw_index_auto(index_count);
    if let Some(addr) = fence_addr {
        ib.release_mem_fence(addr, fence_value);
    }
    ib
}

#[cfg(test)]
mod tests {
    use super::*;

    fn collect_opcodes(dw: &[u32]) -> Vec<u8> {
        let mut ops = Vec::new();
        let mut i = 0usize;
        while i < dw.len() {
            let h = dw[i];
            let ty = h >> 30;
            if ty == 3 {
                let count = ((h >> 16) & 0x3FFF) + 1;
                ops.push(((h >> 8) & 0xFF) as u8);
                i += 1 + count as usize;
            } else {
                i += 1;
            }
        }
        ops
    }

    #[test]
    fn compute_dispatch_emits_expected_pm4_packets() {
        let ib = encode_compute_dispatch(
            0x0000_0000_1234_5000,
            0x0001_0040,
            0x0000_0004,
            [64, 1, 1],
            [8, 1, 1],
            Some(0x0000_0000_8000_1000),
            1,
        );
        let ops = collect_opcodes(&ib.dwords);
        assert!(ops.contains(&pm4::PKT3_ACQUIRE_MEM));
        assert!(ops.contains(&pm4::PKT3_SET_SH_REG));
        assert!(ops.contains(&pm4::PKT3_DISPATCH_DIRECT));
        assert!(ops.contains(&pm4::PKT3_RELEASE_MEM));
        assert!(ib.dwords.iter().any(|&v| v == 0x1234_5000));
    }

    #[test]
    fn render_draw_emits_context_and_draw_packets() {
        let ib = encode_render_draw([0.0,0.0,1920.0,1080.0], [0,0,1920,1080], 36, Some(0x8000_2000), 2);
        let ops = collect_opcodes(&ib.dwords);
        assert!(ops.contains(&PKT3_SET_CONTEXT_REG));
        assert!(ops.contains(&PKT3_DRAW_INDEX_AUTO));
        assert!(ops.contains(&pm4::PKT3_RELEASE_MEM));
        assert!(ib.dwords.iter().any(|&v| v == 36));
    }
}
