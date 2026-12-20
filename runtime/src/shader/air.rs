use std::collections::{BTreeMap};

#[derive(Debug)]
pub struct ParsedAir {
    pub llvm_ir: String,
    pub entry_point: String,
    pub stage: Stage,
    pub kernel_args: Vec<KernelArg>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Stage {
    Vertex,
    Fragment,
    Kernel,
    Object,
    Mesh,
    Tile,
    RayGeneration,
    Intersection,
    AnyHit,
    ClosestHit,
    Miss,
    Callable,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct KernelArg {
    pub index: u32,
    pub kind: KernelArgKind,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum KernelArgKind {
    /// `air.buffer` argument bound at a Metal buffer index (`air.location_index`).
    /// The binding is mapped to a SPIR-V StorageBuffer descriptor binding.
    Buffer {
        location_index: u32,
        access: BufferAccess,
    },
    /// `air.thread_position_in_grid` scalar argument (i32/i64 in LLVM IR).
    /// Mapped to `GlobalInvocationId.x` (Builtin).
    ThreadPositionInGrid,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BufferAccess {
    Read,
    Write,
    ReadWrite,
}

pub fn parse(air_ir: &str, stage_hint: &str) -> Result<ParsedAir, String> {
    let hint = match stage_hint {
        "vertex" => Stage::Vertex,
        "fragment" => Stage::Fragment,
        "kernel" | "compute" => Stage::Kernel,
        "object" | "task" => Stage::Object,
        "mesh" => Stage::Mesh,
        "tile" => Stage::Tile,
        "raygeneration" | "rgen" => Stage::RayGeneration,
        "intersection" | "rint" => Stage::Intersection,
        "anyhit" | "rahit" => Stage::AnyHit,
        "closesthit" | "rchit" => Stage::ClosestHit,
        "miss" | "rmiss" => Stage::Miss,
        "callable" | "rcall" => Stage::Callable,
        other => {
            return Err(format!(
                "unsupported shader stage '{other}' (expected vertex, fragment, kernel, object, mesh, tile, raygeneration, intersection, anyhit, closesthit, miss, or callable)"
            ))
        }
    };

    let mut found: Option<(Stage, StageDecl)> = None;
    let mut numbered: BTreeMap<String, String> = BTreeMap::new();
    let mut kept = Vec::new();

    for line in air_ir.lines() {
        let t = line.trim();
        if !t.starts_with('!') {
            kept.push(line);
            continue;
        }
        if let Some((stage, decl)) = parse_stage_metadata_line(t)? {
            if found.is_some() {
                return Err("multiple AIR stage metadata declarations".into());
            }
            found = Some((stage, decl));
            continue;
        }
        if is_ignored_metadata_decl(t) {
            // Harmless module metadata; stripped before the LLVM IR parser.
            continue;
        }
        if let Some((name, rhs)) = parse_numbered_metadata_decl(t)? {
            numbered.insert(name, rhs);
            continue;
        }
        if t.starts_with("!air.") {
            return Err(format!("unsupported AIR metadata: {t}"));
        }
        return Err(format!("unsupported LLVM metadata line: {t}"));
    }

    let (meta_stage, decl) = found.ok_or_else(|| {
        "AIR stage metadata not found (expected !air.vertex, !air.fragment or !air.kernel)".to_string()
    })?;
    if hint != meta_stage {
        return Err(format!(
            "AIR metadata declares {meta_stage:?}, but stage {hint:?} was requested"
        ));
    }

    let (entry_point, kernel_args) = match decl {
        StageDecl::Name(name) => (name, Vec::new()),
        StageDecl::Kernel { name, arg_refs } => {
            if !matches!(meta_stage, Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh) {
                return Err("AIR argument metadata is only supported for compute-like entry points".into());
            }
            let mut args = Vec::new();
            for r in arg_refs {
                let rhs = numbered
                    .get(&r)
                    .ok_or_else(|| format!("kernel arg metadata {r} not found"))?;
                args.push(parse_kernel_arg_node(rhs)?);
            }
            // Ensure arg indices are a unique 0..N-1 set matching function params.
            args.sort_by_key(|a| a.index);
            for (i, a) in args.iter().enumerate() {
                if a.index as usize != i {
                    return Err(format!(
                        "kernel arg metadata indices must be contiguous from 0 (missing or duplicate near index {})",
                        a.index
                    ));
                }
            }
            (name, args)
        }
    };

    if !kernel_args.is_empty() && !matches!(meta_stage, Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh) {
        return Err("AIR argument metadata is only supported for compute-like kernels".into());
    }

    Ok(ParsedAir {
        llvm_ir: kept.join("\n"),
        entry_point,
        stage: meta_stage,
        kernel_args,
    })
}

#[derive(Debug)]
enum StageDecl {
    Name(String),
    Kernel { name: String, arg_refs: Vec<String> },
}

fn parse_stage_metadata_line(line: &str) -> Result<Option<(Stage, StageDecl)>, String> {
    let t = line.trim();
    if !t.starts_with("!air.") {
        return Ok(None);
    }
    let (lhs, rhs) = t
        .split_once('=')
        .ok_or_else(|| format!("malformed AIR metadata: {t}"))?;
    let stage = match lhs.trim() {
        "!air.vertex" => Stage::Vertex,
        "!air.fragment" => Stage::Fragment,
        "!air.kernel" => Stage::Kernel,
        "!air.object" => Stage::Object,
        "!air.mesh" => Stage::Mesh,
        "!air.tile" => Stage::Tile,
        "!air.raygeneration" => Stage::RayGeneration,
        "!air.intersection" => Stage::Intersection,
        "!air.anyhit" => Stage::AnyHit,
        "!air.closesthit" => Stage::ClosestHit,
        "!air.miss" => Stage::Miss,
        "!air.callable" => Stage::Callable,
        _ => return Ok(None), // unknown/auxiliary AIR metadata handled by caller
    };
    let rhs = rhs.trim();
    let inner = rhs
        .strip_prefix("!{")
        .and_then(|r| r.strip_suffix('}'))
        .ok_or_else(|| format!("unsupported AIR stage metadata payload: {t}"))?
        .trim();
    if inner.is_empty() {
        return Err(format!("unsupported AIR stage metadata payload: {t}"));
    }
    // Simple form: !{!"name"}
    if let Some(name) = parse_md_string(inner) {
        if name.is_empty() || name.contains(',') || name.contains('!') {
            return Err(format!("unsupported AIR entry point name in: {t}"));
        }
        return Ok(Some((stage, StageDecl::Name(name))));
    }
    // Real kernel form: !{ptr @name, !0, !1, ...}
    let parts = split_md_top_level(inner);
    if parts.is_empty() {
        return Err(format!("unsupported AIR stage metadata payload: {t}"));
    }
    let name = parse_md_function_ref(parts[0])
        .ok_or_else(|| format!("unsupported AIR stage metadata payload: {t}"))?;
    if parts.len() == 1 {
        return Ok(Some((stage, StageDecl::Name(name))));
    }
    let mut arg_refs = Vec::new();
    for p in &parts[1..] {
        let r = p.trim();
        if let Some(id) = r.strip_prefix('!') {
            let id = id.trim();
            if id.is_empty() || !id.chars().all(|c| c.is_ascii_digit()) {
                return Err(format!("unsupported AIR stage metadata payload: {t}"));
            }
            arg_refs.push(format!("!{id}"));
        } else {
            return Err(format!("unsupported AIR stage metadata payload: {t}"));
        }
    }
    Ok(Some((stage, StageDecl::Kernel { name, arg_refs })))
}

fn is_ignored_metadata_decl(line: &str) -> bool {
    // Small explicit allowlist of harmless module metadata emitted by Metal/clang.
    for prefix in [
        "!llvm.ident =",
        "!llvm.module.flags =",
        "!air.version =",
        "!air.language_version =",
        "!air.compile_options =",
        "!air.source_file =",
    ] {
        if line.starts_with(prefix) {
            return true;
        }
    }
    false
}

fn parse_numbered_metadata_decl(line: &str) -> Result<Option<(String, String)>, String> {
    // Accept numbered metadata nodes: !0 = !{...} or !0 = !"..."
    if !line.starts_with('!') {
        return Ok(None);
    }
    let (lhs, rhs) = match line.split_once('=') {
        Some(v) => v,
        None => return Ok(None),
    };
    let lhs = lhs.trim();
    let id = match lhs.strip_prefix('!') {
        Some(rest) => rest,
        None => return Ok(None),
    };
    if id.is_empty() || !id.chars().all(|c| c.is_ascii_digit()) {
        return Ok(None);
    }
    let rhs = rhs.trim();
    // Only accept metadata node payloads (not function-local metadata attachments).
    if !(rhs.starts_with("!{") || rhs.starts_with("!\"") || rhs == "null" || rhs.starts_with("distinct ")) {
        // Still a numbered metadata node, but with an unsupported payload shape.
        return Err(format!("unsupported LLVM metadata line: {line}"));
    }
    Ok(Some((lhs.to_string(), rhs.to_string())))
}

fn parse_kernel_arg_node(rhs: &str) -> Result<KernelArg, String> {
    let rhs = rhs.trim().strip_prefix("distinct ").unwrap_or(rhs.trim()).trim();
    let inner = rhs
        .strip_prefix("!{")
        .and_then(|r| r.strip_suffix('}'))
        .ok_or_else(|| format!("unsupported kernel arg metadata payload: {rhs}"))?;
    let parts = split_md_top_level(inner);
    if parts.len() < 2 {
        return Err(format!("unsupported kernel arg metadata payload: {rhs}"));
    }
    let index = parse_md_i32(parts[0])
        .ok_or_else(|| format!("kernel arg metadata missing i32 index: {rhs}"))? as u32;
    let tag = parse_md_string(parts[1])
        .ok_or_else(|| format!("kernel arg metadata missing tag string: {rhs}"))?;
    match tag.as_str() {
        "air.buffer" => parse_buffer_arg(index, &parts, rhs),
        "air.thread_position_in_grid" => Ok(KernelArg {
            index,
            kind: KernelArgKind::ThreadPositionInGrid,
        }),
        other => Err(format!("unsupported AIR kernel arg kind '{other}'")),
    }
}

fn parse_buffer_arg(index: u32, parts: &[&str], rhs: &str) -> Result<KernelArg, String> {
    let mut location_index: Option<u32> = None;
    let mut access = BufferAccess::ReadWrite; // conservative default only overridden by explicit tag
    let mut saw_access = false;
    let mut i = 2;
    while i < parts.len() {
        let p = parts[i].trim();
        if let Some(s) = parse_md_string(p) {
            match s.as_str() {
                "air.location_index" => {
                    // air.location_index, i32 <index>, i32 1
                    let val = parts
                        .get(i + 1)
                        .and_then(|v| parse_md_i32(v))
                        .ok_or_else(|| format!("malformed air.location_index in: {rhs}"))?;
                    if val < 0 {
                        return Err(format!("negative air.location_index in: {rhs}"));
                    }
                    location_index = Some(val as u32);
                    // Skip the optional size/count field if present (usually i32 1).
                    i += 2;
                    if parts.get(i + 1).is_some() {
                        if let Some(_n) = parts.get(i + 1).and_then(|v| parse_md_i32(v)) {
                            // Only consume if it looks like the count field following an i32 index.
                            // Be conservative: consume one extra i32.
                            i += 1;
                        }
                    }
                    i += 1;
                    continue;
                }
                "air.read" => {
                    access = BufferAccess::Read;
                    saw_access = true;
                }
                "air.write" => {
                    access = BufferAccess::Write;
                    saw_access = true;
                }
                "air.read_write" => {
                    access = BufferAccess::ReadWrite;
                    saw_access = true;
                }
                "air.arg_type_name" | "air.arg_name" | "air.arg_type_size"
                | "air.arg_type_align_size" | "air.buffer_size" | "air.address_space" => {
                    // Known descriptive fields; skip optional following value.
                    // Some are key+value pairs (name/type_name), others are standalone.
                    if matches!(s.as_str(), "air.arg_type_name" | "air.arg_name") {
                        i += 2;
                        continue;
                    }
                    // air.address_space / air.buffer_size / type_size / align_size may have i32 value
                    if matches!(s.as_str(), "air.address_space" | "air.buffer_size" | "air.arg_type_size" | "air.arg_type_align_size") {
                        if parts.get(i + 1).and_then(|v| parse_md_i32(v)).is_some() {
                            i += 2;
                            continue;
                        }
                    }
                }
                // Unknown air.* string inside arg node: reject to keep strictness.
                other if other.starts_with("air.") => {
                    return Err(format!("unsupported AIR buffer arg metadata field '{other}'"));
                }
                _ => {
                    // Non-air string field: ignore.
                }
            }
        }
        i += 1;
    }
    let location_index = location_index
        .ok_or_else(|| format!("air.buffer arg missing air.location_index: {rhs}"))?;
    // access is optional in some forms; default read_write is safe for lowering.
    let _ = saw_access;
    Ok(KernelArg {
        index,
        kind: KernelArgKind::Buffer { location_index, access },
    })
}

fn parse_md_function_ref(s: &str) -> Option<String> {
    let s = s.trim();
    let s = s.strip_prefix("ptr ")?;
    let s = s.trim().strip_prefix('@')?;
    let name = s.trim().trim_matches('"');
    if name.is_empty() {
        return None;
    }
    Some(name.to_string())
}

fn parse_md_string(s: &str) -> Option<String> {
    let s = s.trim();
    let inner = s.strip_prefix("!\"")?.strip_suffix('"')?;
    Some(inner.to_string())
}

fn parse_md_i32(s: &str) -> Option<i64> {
    let s = s.trim();
    let rest = s.strip_prefix("i32 ")?;
    rest.trim().parse::<i64>().ok()
}

fn split_md_top_level(s: &str) -> Vec<&str> {
    let mut out = Vec::new();
    let mut depth = 0i32;
    let mut start = 0usize;
    let mut in_str = false;
    let bytes = s.as_bytes();
    let mut i = 0usize;
    while i < bytes.len() {
        let c = bytes[i] as char;
        if in_str {
            if c == '\\' && i + 1 < bytes.len() {
                i += 2;
                continue;
            }
            if c == '"' {
                in_str = false;
            }
            i += 1;
            continue;
        }
        match c {
            '"' => in_str = true,
            '{' | '(' | '[' | '<' => depth += 1,
            '}' | ')' | ']' | '>' => depth -= 1,
            ',' if depth == 0 => {
                out.push(s[start..i].trim());
                start = i + 1;
                i += 1;
                continue;
            }
            _ => {}
        }
        i += 1;
    }
    let tail = s[start..].trim();
    if !tail.is_empty() {
        out.push(tail);
    }
    out
}


