//! Parse the minimal Metal AIR metadata accepted by this translator.
//!
//! The supported input is textual LLVM IR (after bitcode disassembly) with
//! one named metadata declaration of the form `!air.<stage> = !{!"<entry>"}`.
//! Any other `!air.*` metadata (argument buffers, buffer bindings,
//! vertex/fragment attributes, compile options, debug metadata, ...) and any
//! other `!` metadata line is rejected rather than silently discarded.

#[derive(Debug)]
pub struct ParsedAir {
    pub llvm_ir: String,
    pub entry_point: String,
    pub stage: Stage,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Stage {
    Vertex,
    Fragment,
    Kernel,
}

pub fn parse(air_ir: &str, stage_hint: &str) -> Result<ParsedAir, String> {
    let hint = match stage_hint {
        "vertex" => Stage::Vertex,
        "fragment" => Stage::Fragment,
        "kernel" => Stage::Kernel,
        other => {
            return Err(format!(
                "unsupported shader stage '{other}' (expected vertex, fragment or kernel)"
            ))
        }
    };
    let mut found: Option<(Stage, String)> = None;
    let mut kept = Vec::new();
    for line in air_ir.lines() {
        match parse_stage_metadata(line)? {
            Some((stage, name)) => {
                if found.is_some() {
                    return Err("multiple AIR stage metadata declarations".into());
                }
                found = Some((stage, name));
            }
            None => kept.push(line),
        }
    }
    let (meta_stage, entry_point) = found.ok_or_else(|| {
        "AIR stage metadata not found (expected !air.vertex, !air.fragment or !air.kernel)".to_string()
    })?;
    if hint != meta_stage {
        return Err(format!(
            "AIR metadata declares {meta_stage:?}, but stage {hint:?} was requested"
        ));
    }
    Ok(ParsedAir {
        llvm_ir: kept.join("\n"),
        entry_point,
        stage: meta_stage,
    })
}

/// Returns `Ok(None)` for non-metadata lines, `Ok(Some(..))` for the one
/// recognized AIR stage declaration, and an error for every other metadata
/// line.
fn parse_stage_metadata(line: &str) -> Result<Option<(Stage, String)>, String> {
    let t = line.trim();
    if !t.starts_with('!') {
        return Ok(None);
    }
    if !t.starts_with("!air.") {
        return Err(format!("unsupported LLVM metadata line: {t}"));
    }
    let (lhs, rhs) = t
        .split_once('=')
        .ok_or_else(|| format!("malformed AIR metadata: {t}"))?;
    let stage = match lhs.trim() {
        "!air.vertex" => Stage::Vertex,
        "!air.fragment" => Stage::Fragment,
        "!air.kernel" => Stage::Kernel,
        _ => return Err(format!("unsupported AIR metadata: {t}")),
    };
    let inner = rhs
        .trim()
        .strip_prefix("!{")
        .and_then(|r| r.strip_suffix('}'))
        .ok_or_else(|| format!("unsupported AIR stage metadata payload: {t}"))?
        .trim();
    let name = inner
        .strip_prefix("!\"")
        .and_then(|r| r.strip_suffix('"'))
        .ok_or_else(|| format!("unsupported AIR stage metadata payload: {t}"))?;
    if name.is_empty() || name.contains('"') || name.contains(',') || name.contains('!') {
        return Err(format!("unsupported AIR entry point name in: {t}"));
    }
    Ok(Some((stage, name.to_string())))
}
