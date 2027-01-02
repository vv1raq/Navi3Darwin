//! Validate SPIR-V with spirv-val (SPIRV-Tools, must be on PATH).
//!
//! Use run for core validation or run_vulkan for the module's Vulkan target.

use std::sync::atomic::{AtomicU64, Ordering};

static NEXT_FILE: AtomicU64 = AtomicU64::new(0);

pub fn run(spirv: &[u8]) -> Result<(), String> {
    validate(spirv, &[])
}

pub fn run_vulkan(spirv: &[u8]) -> Result<(), String> {
    let target = if spirv.get(4..8) == Some(&0x0001_0400u32.to_le_bytes()) {
        "vulkan1.2"
    } else {
        "vulkan1.1"
    };
    validate(spirv, &["--target-env", target])
}

fn validate(spirv: &[u8], args: &[&str]) -> Result<(), String> {
    let n = NEXT_FILE.fetch_add(1, Ordering::Relaxed);
    let tmp = std::env::temp_dir().join(format!("rdna3_shader_{}_{}.spv", std::process::id(), n));
    std::fs::write(&tmp, spirv).map_err(|e| e.to_string())?;

    let out = std::process::Command::new("spirv-val").args(args).arg(&tmp).output();
    let _ = std::fs::remove_file(&tmp);

    let out = out.map_err(|e| format!("spirv-val not found: {}", e))?;
    if !out.status.success() {
        return Err(String::from_utf8_lossy(&out.stderr).to_string());
    }
    Ok(())
}
