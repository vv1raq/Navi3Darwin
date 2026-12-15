//! Validate SPIR-V with spirv-val (SPIRV-Tools, must be on PATH).

pub fn run(spirv: &[u8]) -> Result<(), String> {
    let tmp = std::env::temp_dir().join("rdna3_shader.spv");
    std::fs::write(&tmp, spirv).map_err(|e| e.to_string())?;

    let out = std::process::Command::new("spirv-val")
        .arg(&tmp)
        .output()
        .map_err(|e| format!("spirv-val not found: {}", e))?;

    if !out.status.success() {
        return Err(String::from_utf8_lossy(&out.stderr).to_string());
    }
    Ok(())
}
