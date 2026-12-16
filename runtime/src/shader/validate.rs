//! Validate SPIR-V with spirv-val (SPIRV-Tools, must be on PATH).
//!
//! This runs core SPIR-V validation (default target environment) on a uniquely
//! named temporary file; it is not a Vulkan target-environment or GPU check.

use std::sync::atomic::{AtomicU64, Ordering};

static NEXT_FILE: AtomicU64 = AtomicU64::new(0);

pub fn run(spirv: &[u8]) -> Result<(), String> {
    let n = NEXT_FILE.fetch_add(1, Ordering::Relaxed);
    let tmp = std::env::temp_dir().join(format!("rdna3_shader_{}_{}.spv", std::process::id(), n));
    std::fs::write(&tmp, spirv).map_err(|e| e.to_string())?;

    let out = std::process::Command::new("spirv-val").arg(&tmp).output();
    let _ = std::fs::remove_file(&tmp);

    let out = out.map_err(|e| format!("spirv-val not found: {}", e))?;
    if !out.status.success() {
        return Err(String::from_utf8_lossy(&out.stderr).to_string());
    }
    Ok(())
}
