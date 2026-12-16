//! Disassemble AIR bitcode to textual LLVM IR via `llvm-dis`.
//! Metal emits AIR as bitcode; the emitter works on textual IR.

use std::path::Path;
use std::process::Command;

/// Returns true if the input looks like LLVM bitcode: either the raw magic
/// `BC 0xC0DE` or the bitcode wrapper magic `0x0B17C0DE` (little-endian).
pub fn is_bitcode(input: &[u8]) -> bool {
    input.starts_with(&[b'B', b'C', 0xC0, 0xDE]) || input.starts_with(&[0xDE, 0xC0, 0x17, 0x0B])
}

/// Return textual IR for `input`. Textual input is returned unchanged;
/// bitcode is disassembled with `llvm-dis`, which must be on PATH.
pub fn to_textual(input: &[u8], scratch: &Path) -> Result<String, String> {
    if !is_bitcode(input) {
        return std::str::from_utf8(input)
            .map(str::to_owned)
            .map_err(|e| format!("AIR input is neither bitcode nor UTF-8 text: {e}"));
    }

    std::fs::create_dir_all(scratch).map_err(|e| format!("scratch dir: {e}"))?;
    let stem = format!("navi3_{}", std::process::id());
    let in_path = scratch.join(format!("{stem}.bc"));
    let out_path = scratch.join(format!("{stem}.ll"));
    std::fs::write(&in_path, input).map_err(|e| format!("write bitcode failed: {e}"))?;

    let result = Command::new("llvm-dis")
        .arg("-o")
        .arg(&out_path)
        .arg(&in_path)
        .output()
        .map_err(|e| format!("llvm-dis spawn failed: {e}"))
        .and_then(|out| {
            if out.status.success() {
                std::fs::read_to_string(&out_path)
                    .map_err(|e| format!("read disassembled IR failed: {e}"))
            } else {
                Err(format!("llvm-dis failed: {}", String::from_utf8_lossy(&out.stderr)))
            }
        });

    let _ = std::fs::remove_file(&in_path);
    let _ = std::fs::remove_file(&out_path);
    result
}
