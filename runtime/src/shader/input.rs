//! Shared AIR/LLVM input path for the CLI and Metal library loader.
use super::{
    air, emit, ir, llvm,
    msl::{BindingInfo, BindingKind, CompiledMsl},
};
use std::collections::HashMap;

pub fn recognizes(bytes: &[u8]) -> bool {
    bytes.starts_with(b"MTLB")
        || llvm::is_bitcode(bytes)
        || std::str::from_utf8(bytes)
            .is_ok_and(|s| s.lines().any(|l| l.trim_start().starts_with("define ")))
}

fn field<const N: usize>(data: &[u8], at: usize) -> Result<[u8; N], String> {
    data.get(at..at + N)
        .and_then(|b| b.try_into().ok())
        .ok_or_else(|| "truncated metallib or bitcode header".into())
}

fn section(data: &[u8], offset: u64, size: u64) -> Result<&[u8], String> {
    let bad = "bitcode section outside container";
    let start = usize::try_from(offset).map_err(|_| bad)?;
    let len = usize::try_from(size).map_err(|_| bad)?;
    data.get(start..start.checked_add(len).ok_or(bad)?)
        .ok_or_else(|| bad.into())
}

/// Read the MTLB function directory without needing a compatible LLVM toolchain.
pub fn directory(data: &[u8]) -> Result<Vec<(&str, u8, u64)>, String> {
    if !data.starts_with(b"MTLB") {
        return Err("missing metallib signature".into());
    }
    let start = u64::from_le_bytes(field(data, 24)?);
    let size = u64::from_le_bytes(field(data, 32)?);
    if size == 0 {
        return Ok(Vec::new());
    }
    let table = section(
        data,
        start,
        size.checked_add(4).ok_or("invalid function table size")?,
    )?;
    let count = u32::from_le_bytes(field(table, 0)?);
    let mut records = &table[4..];
    let mut out = vec![];
    for _ in 0..count {
        let len = u32::from_le_bytes(field(records, 0)?) as usize;
        let mut tags = records
            .get(4..len)
            .ok_or("invalid metallib function record")?;
        records = &records[len..];
        let (mut name, mut kind, mut offset) = (None, None, None);
        while !tags.starts_with(b"ENDT") {
            let size = u16::from_le_bytes(field(tags, 4)?) as usize;
            let value = tags
                .get(6..6 + size)
                .ok_or("invalid metallib function tag")?;
            match &tags[..4] {
                b"NAME" => {
                    name = Some(
                        std::str::from_utf8(value)
                            .map_err(|e| e.to_string())?
                            .trim_end_matches('\0'),
                    )
                }
                b"TYPE" => kind = value.first().copied(),
                b"OFFT" => offset = Some(u64::from_le_bytes(field(value, 16)?)),
                _ => {}
            }
            tags = &tags[6 + size..];
        }
        out.push((
            name.ok_or("missing NAME")?,
            kind.ok_or("missing TYPE")?,
            offset.ok_or("missing OFFT")?,
        ));
    }
    Ok(out)
}

// MTLB header layout documented by YuAo/MetalLibraryArchive.
// A wrapper contains its own BC magic. Consume its entire payload once.
fn modules(data: &[u8]) -> Result<Vec<&[u8]>, String> {
    let mut rest = if data.starts_with(b"MTLB") {
        let offset = u64::from_le_bytes(field(data, 72)?);
        let len = u64::from_le_bytes(field(data, 80)?);
        if offset < 88 {
            return Err("invalid metallib bitcode offset".into());
        }
        section(data, offset, len)?
    } else {
        data
    };
    let mut result = Vec::new();
    while !rest.is_empty() {
        if rest.starts_with(b"BC\xc0\xde") {
            result.push(rest);
            break;
        }
        if !rest.starts_with(b"\xde\xc0\x17\x0b") {
            return Err("expected LLVM bitcode in metallib or AIR wrapper".into());
        }
        let offset = u32::from_le_bytes(field(rest, 8)?) as u64;
        let size = u32::from_le_bytes(field(rest, 12)?) as u64;
        if offset < 20 {
            return Err("invalid LLVM wrapper offset".into());
        }
        let bc = section(rest, offset, size)?;
        if !bc.starts_with(b"BC\xc0\xde") {
            return Err("invalid wrapped LLVM bitcode".into());
        }
        result.push(bc);
        rest = &rest[(offset + size) as usize..];
        rest = &rest[rest.iter().take_while(|&&b| b == 0).count()..];
    }
    if result.is_empty() {
        return Err("metallib contains no AIR bitcode".into());
    }
    Ok(result)
}

fn node<'a>(nodes: &HashMap<&str, &'a str>, id: &str) -> Result<&'a str, String> {
    nodes
        .get(id)
        .and_then(|s| s.strip_prefix("!{"))
        .and_then(|s| s.strip_suffix('}'))
        .map(str::trim)
        .ok_or_else(|| format!("invalid AIR metadata reference {id}"))
}

// LLVM bitcode uses named metadata pointing to numbered entry nodes.
// Normalize these to the inline representation understood by air::parse.
fn declarations(
    text: &str,
    stage: Option<&str>,
    entry: Option<&str>,
) -> Result<Vec<air::ParsedAir>, String> {
    let nodes: HashMap<_, _> = text
        .lines()
        .filter_map(|l| l.split_once('='))
        .map(|(k, v)| (k.trim(), v.trim()))
        .filter(|(k, _)| k.starts_with('!'))
        .collect();
    let mut body = String::new();
    let mut decls = vec![];
    for line in text.lines() {
        if let Some((key, value)) = line.split_once('=') {
            if let Some(kind) = key.trim().strip_prefix("!air.") {
                if matches!(
                    kind,
                    "kernel"
                        | "vertex"
                        | "fragment"
                        | "tile"
                        | "object"
                        | "mesh"
                        | "raygeneration"
                        | "intersection"
                        | "anyhit"
                        | "closesthit"
                        | "miss"
                        | "callable"
                ) {
                    let inner = value
                        .trim()
                        .strip_prefix("!{")
                        .and_then(|s| s.strip_suffix('}'))
                        .ok_or("invalid AIR entry metadata")?
                        .trim();
                    if inner.starts_with('!') && !inner.starts_with("!\"") {
                        for id in inner.split(',') {
                            let payload = node(&nodes, id.trim())?;
                            let parts = ir::split_top_level(payload, ',');
                            let normalized = if parts.len() == 3
                                && node(&nodes, parts[1].trim()).is_ok_and(str::is_empty)
                            {
                                let args = node(&nodes, parts[2].trim())?;
                                if args.is_empty() {
                                    parts[0].to_owned()
                                } else {
                                    format!("{}, {args}", parts[0])
                                }
                            } else {
                                payload.to_owned()
                            };
                            decls.push((kind, normalized));
                        }
                    } else {
                        decls.push((kind, inner.to_owned()));
                    }
                    continue;
                }
            }
        }
        body.push_str(line);
        body.push('\n');
    }
    if decls.is_empty() {
        let module = ir::parse_module(&body)?;
        let name = match (entry, module.functions.as_slice()) {
            (Some(name), _) => name,
            (None, [f]) => &f.name,
            _ => {
                return Err(
                    "LLVM IR without AIR metadata requires --entry for multiple functions".into(),
                )
            }
        };
        let kind = stage.unwrap_or("kernel");
        let key = if kind == "compute" { "kernel" } else { kind };
        if !module
            .functions
            .iter()
            .any(|f| f.name == name && f.params.is_empty() && f.ret == ir::Ty::Void)
        {
            return Err(format!(
                "LLVM entry @{name} must be a defined void () function without AIR metadata"
            ));
        }
        decls.push((key, format!("!\"{name}\"")));
    }
    decls
        .into_iter()
        .filter(|(_, payload)| {
            entry.is_none_or(|name| {
                let first = payload.split(',').next().unwrap_or("").trim();
                first
                    .strip_prefix("ptr @")
                    .or_else(|| first.strip_prefix('!'))
                    .is_some_and(|s| s.trim_matches('"') == name)
            })
        })
        .map(|(kind, payload)| {
            air::parse(
                &format!("{body}!air.{kind} = !{{{payload}}}"),
                stage.unwrap_or(kind),
            )
        })
        .collect()
}

pub fn compile(
    bytes: &[u8],
    stage: Option<&str>,
    entry: Option<&str>,
) -> Result<Vec<CompiledMsl>, String> {
    let directory = if bytes.starts_with(b"MTLB") {
        directory(bytes)?
    } else {
        vec![]
    };
    let blobs = if !directory.is_empty() {
        let start = u64::from_le_bytes(field(bytes, 72)?);
        let size = u64::from_le_bytes(field(bytes, 80)?);
        if start < 88 {
            return Err("invalid metallib bitcode offset".into());
        }
        let data = section(bytes, start, size)?;
        let mut offsets = std::collections::BTreeMap::new();
        for (name, _, offset) in directory {
            if offset >= size {
                return Err("invalid metallib function offset".into());
            }
            let selected = offsets.entry(offset).or_insert(false);
            *selected |= entry.is_none_or(|e| e == name);
        }
        let mut blobs = vec![];
        let mut iter = offsets.into_iter().peekable();
        while let Some((offset, selected)) = iter.next() {
            if selected {
                let end = iter.peek().map_or(size, |v| v.0);
                blobs.extend(modules(section(data, offset, end - offset)?)?);
            }
        }
        blobs
    } else if bytes.starts_with(b"MTLB") || llvm::is_bitcode(bytes) {
        modules(bytes)?
    } else {
        vec![bytes]
    };
    let mut entries = vec![];
    for blob in blobs {
        let text = llvm::to_textual(blob, &std::env::temp_dir())?;
        let nodes: HashMap<_, _> = text
            .lines()
            .filter_map(|l| l.split_once(" = "))
            .filter(|(k, _)| k.starts_with('!'))
            .collect();
        let mut graphics = false;
        for kind in ["vertex", "fragment"] {
            let key = format!("!air.{kind}");
            if !nodes.contains_key(key.as_str()) {
                continue;
            }
            for id in node(&nodes, &key)?.split(',') {
                if !id.trim().starts_with('!') || id.contains('"') {
                    continue;
                }
                let fields = ir::split_top_level(node(&nodes, id.trim())?, ',');
                let [symbol, out, args] = fields.as_slice() else {
                    continue;
                };
                let name = symbol
                    .trim()
                    .strip_prefix("ptr @")
                    .ok_or("bad AIR graphics symbol")?
                    .trim_matches('"');
                graphics = true;
                if entry.is_some_and(|s| s != name) {
                    continue;
                }
                if stage.is_some_and(|s| s != kind) {
                    return Err("AIR stage mismatch".into());
                }
                let list = |r: &str| {
                    node(&nodes, r.trim())?
                        .split(',')
                        .filter(|s| !s.is_empty())
                        .map(|s| node(&nodes, s.trim()))
                        .collect::<Result<Vec<_>, String>>()
                };
                entries.push(
                    super::graphics::compile(&text, kind, name, list(out)?, list(args)?)
                        .map_err(|e| format!("{name}: {e}"))?,
                );
            }
        }
        if graphics {
            continue;
        }
        for parsed in declarations(text.trim_start_matches('\u{feff}'), stage, entry)? {
            if entry.is_some_and(|n| n != parsed.entry_point) {
                continue;
            }
            let spirv = emit::emit(&parsed)?;
            let mut bindings = vec![];
            let mut buffer = |binding| {
                bindings.push(BindingInfo {
                    set: 0,
                    binding,
                    msl_index: binding,
                    kind: BindingKind::StorageBuffer,
                    stage: parsed.stage,
                })
            };
            for (i, _) in ir::parse_module(&parsed.llvm_ir)?
                .globals
                .iter()
                .filter(|g| matches!(g.addrspace, 1 | 2))
                .enumerate()
            {
                buffer(i as u32);
            }
            for arg in &parsed.kernel_args {
                if let air::KernelArgKind::Buffer { location_index, .. } = arg.kind {
                    buffer(location_index);
                }
            }
            entries.push(CompiledMsl {
                spirv,
                stage: parsed.stage,
                entry_point: parsed.entry_point,
                workgroup_size: [1; 3],
                bindings,
                vertex_inputs: vec![],
            });
        }
    }
    if entries.is_empty() {
        return Err(format!("no matching AIR entry {:?}", entry));
    }
    Ok(entries)
}
