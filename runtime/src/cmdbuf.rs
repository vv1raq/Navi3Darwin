//! Command-buffer builder.

use crate::pm4;

#[derive(Default, Debug, Clone)]
pub struct CommandBuffer {
    dw: Vec<u32>,
}

impl CommandBuffer {
    pub fn new() -> Self { Self::default() }
    pub fn as_dwords(&self) -> &[u32] { &self.dw }
    pub fn len_dw(&self) -> usize { self.dw.len() }
    pub fn clear(&mut self) { self.dw.clear(); }

    /// Mutable access to the raw dword vector, for PM4 helpers in `pm4.rs`.
    /// Prefer the typed methods (`write_data`, `set_sh_reg`, ...) elsewhere.
    pub fn dwords_mut(&mut self) -> &mut Vec<u32> {
        &mut self.dw
    }

    pub fn nop(&mut self, body: u32) -> &mut Self { pm4::nop(&mut self.dw, body); self }
    pub fn write_data(&mut self, addr: u64, data: &[u32]) -> &mut Self { pm4::write_data(&mut self.dw, addr, data); self }
    pub fn set_sh_reg(&mut self, reg: u32, vals: &[u32]) -> &mut Self { pm4::set_sh_reg(&mut self.dw, reg, vals); self }
    pub fn dispatch(&mut self, x: u32, y: u32, z: u32) -> &mut Self { pm4::dispatch_direct(&mut self.dw, x, y, z, 1); self }
    pub fn acquire_mem(&mut self, gcr: u32) -> &mut Self { pm4::acquire_mem(&mut self.dw, gcr); self }
    pub fn indirect_buffer(&mut self, addr: u64, size_dw: u32, vmid: u32) -> &mut Self {
        pm4::indirect_buffer(&mut self.dw, addr, size_dw, vmid); self
    }

    pub fn set_uconfig_reg(&mut self, reg: u32, vals: &[u32]) -> &mut Self {
        pm4::set_uconfig_reg(&mut self.dw, reg, vals); self
    }
    pub fn context_control(&mut self, load_en: u32, shadow_en: u32) -> &mut Self {
        pm4::context_control(&mut self.dw, load_en, shadow_en); self
    }
    pub fn pfp_sync_me(&mut self) -> &mut Self { pm4::pfp_sync_me(&mut self.dw); self }
    pub fn dispatch_indirect(&mut self, addr: u64, initiator: u32) -> &mut Self {
        pm4::dispatch_indirect(&mut self.dw, addr, initiator); self
    }
    pub fn event_write_eop(&mut self, event_index: u32, data_sel: u32, addr: u64, value: u64, int_sel: u32) -> &mut Self {
        pm4::event_write_eop(&mut self.dw, event_index, data_sel, addr, value, int_sel); self
    }
    pub fn wait_reg_mem(&mut self, engine: u32, func: u32, addr: u64, ref_value: u32, mask: u32, poll_interval: u32) -> &mut Self {
        pm4::wait_reg_mem(&mut self.dw, engine, func, addr, ref_value, mask, poll_interval); self
    }
    pub fn copy_data(&mut self, src_sel: u32, dst_sel: u32, src_addr: u64, dst_addr: u64) -> &mut Self {
        pm4::copy_data(&mut self.dw, src_sel, dst_sel, src_addr, dst_addr); self
    }

    /// Pad with NOPs so the length is a multiple of `align` dwords (IBs are usually 8-dword aligned).
    pub fn pad_to(&mut self, align: usize) -> &mut Self {
        assert!(align >= 2);
        let rem = self.dw.len() % align;
        if rem != 0 {
            let mut need = align - rem;
            if need == 1 { need += align; } // a NOP is at least 2 dwords
            self.nop(need as u32 - 1);
        }
        self
    }

    /// Write a 64-bit fence value to `addr` when prior commands complete.
    /// Uses RELEASE_MEM (gfx10+/gfx11). This is the real HW synchronization primitive
    /// for PM4 command buffers.
    pub fn write_fence(&mut self, addr: u64, value: u64) -> &mut Self {
        // event_type=0x16 (CACHE_FLUSH_AND_INV_TS_EVENT) is a common choice for fence writes.
        // data_sel=2 (64-bit), int_sel=0 (none), dst_sel=2 (memory).
        pm4::release_mem(&mut self.dw, addr, value, 0x16, 2, 0, 2);
        self
    }

    /// Write a 32-bit fence value to `addr` when prior commands complete.
    pub fn write_fence32(&mut self, addr: u64, value: u32) -> &mut Self {
        pm4::release_mem(&mut self.dw, addr, value as u64, 0x16, 1, 0, 2);
        self
    }

    /// Validate packet stream structure (headers/sizes/ranges).
    pub fn validate(&self) -> Result<(), String> {
        pm4::validate_pm4(&self.dw)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn padding_aligns() {
        for start in 0..20 {
            let mut cb = CommandBuffer::new();
            for _ in 0..start { cb.dw.push(0); }
            cb.pad_to(8);
            assert_eq!(cb.len_dw() % 8, 0, "start={start}");
        }
    }

    #[test]
    fn chain() {
        let mut cb = CommandBuffer::new();
        cb.write_data(0x1000, &[1, 2, 3]).dispatch(4, 1, 1).pad_to(8);
        assert_eq!(cb.len_dw() % 8, 0);
        assert_eq!(cb.as_dwords()[0] >> 30, 3);
    }
}
