//! AIR -> SPIR-V translation for the Metal acceleration path.
//! Only compiled with the `accel` feature.
//! Pure Rust for parsing/emission; calls `llvm-dis`/`spirv-val` externally.

pub mod air;
pub mod emit;
pub mod llvm;
pub mod validate;

use std::path::Path;

#[derive(Debug)]
pub enum ShaderError {
    Parse(String),
    Emit(String),
    Validate(String),
    Tool(String),
}

/// Compile a Metal AIR shader (textual LLVM IR or bitcode) to a Vulkan
/// SPIR-V module. `stage` is one of "vertex", "fragment", "kernel".
pub fn compile(air_ir: &[u8], stage: &str, scratch: &Path)
    -> Result<Vec<u8>, ShaderError>
{
    let textual = llvm::to_textual(air_ir, scratch)
        .map_err(ShaderError::Tool)?;
    let parsed = air::parse(&textual, stage)
        .map_err(ShaderError::Parse)?;
    let spirv = emit::emit(&parsed)
        .map_err(ShaderError::Emit)?;
    validate::run(&spirv)
        .map_err(ShaderError::Validate)?;
    Ok(spirv)
}
