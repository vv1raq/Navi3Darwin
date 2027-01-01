use rdna3::shader::{msl, validate};

pub fn compile_source(src: &str) -> Result<Vec<msl::CompiledMsl>, String> {
    let entries = msl::compile_source(src)?;
    if std::env::var_os("RDNA3_VALIDATE_MSL").is_some() {
        for entry in &entries {
            if let Err(e) = validate::run_vulkan(&entry.spirv) {
                panic!("{}: {e}", entry.entry_point);
            }
        }
    }
    Ok(entries)
}
