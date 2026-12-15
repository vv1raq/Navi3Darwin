//! Disassemble AIR bitcode to textual LLVM IR via `llvm-dis`.
//! Metal emits AIR as bitcode; the emitter works on textual IR.

use std::path::Path;
use std::process::{Command, Stdio};

/// Returns true if the input looks like LLVM bitcode (magic "BC\xC0\xDE").
pub fn is_bitcode(input: &str) -> bool {
    input.starts_with("BC\xC0\xDE")
}

/// Disassemble bitcode to textual IR. Returns the input unchanged if it is
/// already textual. `llvm-dis` must be on PATH (metal2vulkan convention).
pub fn to_textual(ir: &str, scratch: &Path) -> Result<String, String> {
    if !is_bitcode(ir) {
        return Ok(ir.to_string());
    }

    let out_path = scratch.join("navi3_disassembled.ll");
    let mut child = Command::new("llvm-dis")
        .arg("-o")
        .arg(&out_path)
        .arg("-")
        .stdin(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| format!("llvm-dis spawn failed: {e}"))?;

    {
        use std::io::Write;
        let stdin = child.stdin.as_mut().ok_or("llvm-dis stdin unavailable")?;
        stdin
            .write_all(ir.as_bytes())
            .map_err(|e| format!("llvm-dis write failed: {e}"))?;
    }

    let output = child
        .wait_with_output()
        .map_err(|e| format!("llvm-dis wait failed: {e}"))?;

    if !output.status.success() {
        return Err(format!(
            "llvm-dis failed: {}",
            String::from_utf8_lossy(&output.stderr)
        ));
    }

    std::fs::read_to_string(&out_path)
        .map_err(|e| format!("read disassembled IR failed: {e}"))
}
