//! MSL and AIR shader translation for the `accel` feature.
//! See runtime/MSL.md for input formats, stage support and validation.

pub mod air;
pub mod emit;
pub mod gfx11_isa;
mod graphics;
pub mod ir;
pub mod input;
pub mod llvm;
pub mod msl;
pub mod validate;

use std::path::Path;

#[derive(Debug)]
pub enum ShaderError {
    Parse(String),
    Emit(String),
    Validate(String),
    Tool(String),
}

/// Compile a Metal AIR input (textual LLVM IR or LLVM bitcode) to a SPIR-V
/// module. `stage` is one of "vertex", "fragment", "kernel", "object"/"task",
/// "mesh", "tile", or a ray-tracing stage ("raygeneration"/"rgen",
/// "intersection"/"rint", "anyhit"/"rahit", "closesthit"/"rchit", "miss"/"rmiss",
/// "callable"/"rcall") and must match the single `!air.<stage>` metadata
/// declaration. The LLVM IR must be inside the strict subset described in
/// `docs/DRIVER.md`; the emitted module is checked with `spirv-val` before it
/// is returned.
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
