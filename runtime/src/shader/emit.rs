//! Emit Vulkan SPIR-V 1.3 words from sanitized AIR LLVM IR.

use crate::shader::air::{ParsedAir, Stage};
use std::path::Path;

pub fn emit(parsed: &ParsedAir, _scratch: &Path) -> Result<Vec<u8>, String> {
    let mut e = Emitter::new();
    e.header(0x00010300); // SPIR-V 1.3, required by RADV on RDNA 3

    match parsed.stage {
        Stage::Vertex | Stage::Fragment => e.capability(1), // Shader
        Stage::Kernel => { e.capability(6); e.capability(4); } // Kernel + Addresses
    }
    e.memory_model(0, 0); // Logical / Logical

    let exec = match parsed.stage {
        Stage::Vertex   => 0,
        Stage::Fragment => 4,
        Stage::Kernel   => 5,
    };
    e.entry_point(exec, &parsed.entry_point);

    // NOTE: real implementation walks `parsed.llvm_ir` and lowers
    // air.* intrinsics (air.sample_texture -> OpImageSample*, etc.).
    // Bring-up emits a minimal void function.
    e.minimal_function();
    e.finalize();
    Ok(e.into_bytes())
}

struct Emitter { words: Vec<u32>, next_id: u32 }

impl Emitter {
    fn new() -> Self { Self { words: Vec::new(), next_id: 1 } }

    fn header(&mut self, version: u32) {
        self.words.extend([0x07230203, version, 0, self.next_id, 0]);
    }
    fn capability(&mut self, cap: u32) {
        self.words.push((17 << 16) | 2);
        self.words.push(cap);
    }
    fn memory_model(&mut self, model: u32, addr: u32) {
        self.words.push((14 << 16) | 3);
        self.words.extend([model, addr]);
    }
    fn entry_point(&mut self, model: u32, name: &str) {
        let enc = encode_str(name);
        self.words.push((15 << 16) | (3 + enc.len() as u32));
        self.words.push(model);
        self.words.push(self.id());
        self.words.extend(enc);
    }
    fn minimal_function(&mut self) {
        self.words.push((54 << 16) | 5);      // OpFunction
        self.words.extend([0, self.id(), 0, 0]);
        self.words.push((248 << 16) | 2);     // OpLabel
        self.words.push(self.id());
        self.words.push((253 << 16) | 1);     // OpReturn
        self.words.push((56 << 16) | 1);      // OpFunctionEnd
    }
    fn id(&mut self) -> u32 { let i = self.next_id; self.next_id += 1; i }
    fn finalize(&mut self) { self.words[3] = self.next_id; }
    fn into_bytes(self) -> Vec<u8> {
        self.words.iter().flat_map(|w| w.to_le_bytes()).collect()
    }
}

fn encode_str(s: &str) -> Vec<u32> {
    let mut b = s.as_bytes().to_vec();
    b.push(0);
    while b.len() % 4 != 0 { b.push(0); }
    b.chunks(4).map(|c| u32::from_le_bytes([c[0],c[1],c[2],c[3]])).collect()
}
