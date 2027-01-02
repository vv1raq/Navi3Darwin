//! Minimal AIR/LLVM-IR -> SPIR-V 1.3 translator for the `accel` feature.
//!
//! This is not a complete Metal AIR frontend: only one AIR stage metadata
//! declaration and a strict subset of textual LLVM IR are accepted, with no
//! stage I/O or descriptor-metadata lowering. Unsupported input is rejected
//! instead of skipped. See `docs/DRIVER.md#air-to-spir-v-shader-translator`.
//! Pure Rust parsing/emission; calls `llvm-dis`/`spirv-val` externally.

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

/// Compile a Metal AIR input (textual LLVM IR or LLVM bitcode) to a SPIR-V 1.3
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
