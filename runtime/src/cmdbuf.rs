//! Command-buffer builder.

use crate::pm4;

#[derive(Default, Debug)]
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
