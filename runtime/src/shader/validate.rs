//! Validate SPIR-V with spirv-val (SPIRV-Tools, must be on PATH).

pub fn run(spirv: &[u8]) -> Result<(), String> {
    let tmp = std::env::temp_dir().join(format!("rdna3_shader_{}.spv", std::process::id()));
    std::fs::write(&tmp, spirv).map_err(|e| e.to_string())?;

    let out = std::process::Command::new("spirv-val").arg(&tmp).output();
    let _ = std::fs::remove_file(&tmp);

    let out = out.map_err(|e| format!("spirv-val not found: {}", e))?;
    if !out.status.success() {
        return Err(String::from_utf8_lossy(&out.stderr).to_string());
    }
    Ok(())
}
