//! Direct Metal Shading Language -> SPIR-V 1.3 compiler for
//! `newLibraryWithSource:`.
//!
//! This is a self-contained front end for a practical subset of MSL. It does
//! not shell out to any tool: source text is lexed, parsed and lowered straight
//! to SPIR-V binary words. Unsupported constructs are rejected with a
//! descriptive error instead of being silently miscompiled.
//!
//! Supported: structs, helper functions (no recursion), `vertex`/`fragment`/
//! `kernel` entry points, buffer/texture/sampler bindings, stage-in/out,
//! compute built-ins, locals, structured control flow, vector/matrix
//! arithmetic, constructors, swizzles and the common math intrinsics.
//!
//! Scalar integer and floating-point widths are retained in the parsed type
//! tree. Lowering emits the corresponding SPIR-V types and capabilities, and
//! reports operations that the selected backend cannot represent.

use std::collections::{HashMap, HashSet};

include!("types.rs");
include!("lexer.rs");
include!("parser/mod.rs");
include!("semantic.rs");
include!("spirv.rs");
include!("lower/mod.rs");
#[cfg(test)]
include!("tests.rs");
