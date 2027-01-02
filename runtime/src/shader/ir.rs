//! Strict reader for the textual LLVM IR subset supported by the SPIR-V
//! emitter.
//!
//! Everything outside this subset is reported as an error rather than skipped:
//! unsupported types, instructions, function qualifiers, global initializers,
//! qualifiers and metadata lines are rejected. AIR/LLVM metadata is validated
//! and removed by [`crate::shader::air::parse`] before this parser runs.

use std::collections::HashMap;

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub enum Ty {
    Void,
    Bool,
    /// Integer width and signedness. Textual LLVM integers (`i8`, `i32`, ...)
    /// are signless and map to signed SPIR-V integers; unsigned SPIR-V types
    /// are only used transiently by the emitter where an opcode requires them.
    Int(u32, bool),
    Float(u32),
    /// Opaque LLVM pointer with its LLVM address space. Concrete
    /// pointee/storage is tracked on SSA values by the emitter.
    OpaquePtr(u32),
    /// Concrete logical pointer produced by alloca/gep/global/param.
    Ptr(Box<Ty>, u32),
    Array(Box<Ty>, u32),
    /// Synthetic runtime-sized array used only for AIR buffer-arg lowering.
    /// Not parseable from LLVM IR text.
    RuntimeArray(Box<Ty>),
    Vector(Box<Ty>, u32),
    Struct(Vec<Ty>),
}

#[derive(Clone, Debug)]
pub struct Global {
    pub name: String,
    pub ty: Ty,
    /// LLVM address space: 0 private, 1/2 storage buffer, 3 workgroup.
    pub addrspace: u32,
    /// True for `zeroinitializer`, false for `undef`. Global `null` and
    /// non-zero initializers are rejected by the parser.
    pub zero_init: bool,
}

#[derive(Clone, Debug)]
pub struct Param {
    pub name: Option<String>,
    pub ty: Ty,
}

#[derive(Clone, Debug)]
pub struct Function {
    pub name: String,
    pub ret: Ty,
    pub params: Vec<Param>,
    pub blocks: Vec<Block>,
}

#[derive(Clone, Debug)]
pub struct Block {
    pub label: String,
    pub insts: Vec<String>,
}

#[derive(Clone, Debug, Default)]
pub struct Module {
    pub named_types: HashMap<String, Ty>,
    pub globals: Vec<Global>,
    pub functions: Vec<Function>,
}

pub fn parse_module(ir: &str) -> Result<Module, String> {
    let mut m = Module::default();
    let mut lines = ir.lines().peekable();
    while let Some(raw) = lines.next() {
        let line = raw.trim();
        if line.is_empty() || line.starts_with(';') {
            continue;
        }
        if line.starts_with("source_filename =")
            || line.starts_with("target datalayout =")
            || line.starts_with("target triple =")
        {
            continue;
        }
        if line.starts_with('!') {
            return Err(format!("unsupported LLVM metadata line: {line}"));
        }
        if let Some(rest) = line.strip_prefix('%') {
            let (name_part, rhs) = rest
                .split_once('=')
                .ok_or_else(|| format!("unsupported named IR entity: {line}"))?;
            let rhs = rhs
                .trim()
                .strip_prefix("type ")
                .ok_or_else(|| format!("unsupported named IR entity: {line}"))?;
            let name = parse_symbol(name_part.trim(), '%')?;
            if m.named_types.contains_key(&name) {
                return Err(format!("duplicate named type %{name}"));
            }
            let (ty, tail) = parse_type(rhs.trim(), &m.named_types)?;
            if !tail.trim().is_empty() {
                return Err(format!("unexpected trailing type text: {tail}"));
            }
            m.named_types.insert(name, ty);
            continue;
        }
        if line.starts_with('@') {
            let g = parse_global(line, &m.named_types)?;
            if m.globals.iter().any(|x| x.name == g.name) {
                return Err(format!("duplicate global @{}", g.name));
            }
            m.globals.push(g);
            continue;
        }
        if line.starts_with("define ") {
            // The body opening brace is the final token on the header line;
            // literal struct types in the signature also contain braces.
            let header = line
                .strip_suffix('{')
                .ok_or_else(|| format!("function definition missing '{{': {line}"))?
                .trim()
                .to_string();
            let mut body = Vec::new();
            let mut closed = false;
            while let Some(next) = lines.next() {
                let t = next.trim();
                if t == "}" {
                    closed = true;
                    break;
                }
                body.push(t.to_string());
            }
            if !closed {
                return Err("unterminated function body".into());
            }
            let func = parse_function(&header, body, &m.named_types)?;
            if m.functions.iter().any(|f| f.name == func.name) {
                return Err(format!("duplicate function @{}", func.name));
            }
            m.functions.push(func);
            continue;
        }
        if line.starts_with("declare ") {
            // Declarations (LLVM intrinsics, external functions) are never
            // emitted; validate their signature strictly and let the emitter
            // reject any call to a function that is not defined in this module.
            if line.contains('{') {
                return Err(format!("malformed declaration with body: {line}"));
            }
            let rest = line.strip_prefix("declare").unwrap();
            let _ = parse_signature(rest, line, &m.named_types, false)?;
            continue;
        }
        if line.starts_with("attributes #") {
            // Attribute groups are accepted only as inert metadata. They are
            // not interpreted; parameter/function attributes remain validated
            // at use sites.
            if !line.contains('{') || !line.ends_with('}') {
                return Err(format!("malformed attribute group: {line}"));
            }
            continue;
        }
        return Err(format!("unsupported top-level LLVM IR construct: {line}"));
    }
    Ok(m)
}

fn parse_global(line: &str, named: &HashMap<String, Ty>) -> Result<Global, String> {
    let rest = line.strip_prefix('@').ok_or("not a global")?;
    let (name_part, rhs) = rest
        .split_once('=')
        .ok_or_else(|| format!("malformed global definition: {line}"))?;
    let name = parse_symbol(name_part.trim(), '@')?;
    let rhs = rhs.trim();
    let (prefix, keyword, after_kw) = find_global_kind(rhs)
        .ok_or_else(|| format!("unsupported global definition: {line}"))?;
    if keyword == "constant" {
        return Err(format!("constant globals are unsupported on @{name}"));
    }
    let prefix = prefix.trim();
    let prefix = prefix.strip_prefix("internal ").unwrap_or(prefix);
    let addrspace = if prefix.is_empty() {
        0
    } else {
        parse_addrspace_full(prefix)
            .ok_or_else(|| format!("unsupported global qualifiers on @{name}: {prefix}"))?
    };
    let (ty, tail) = parse_type(after_kw.trim(), named)?;
    if matches!(ty, Ty::Void | Ty::OpaquePtr(_) | Ty::Ptr(..)) {
        return Err(format!("unsupported global type on @{name}"));
    }
    let tail = tail.trim();
    if tail.is_empty() {
        return Err(format!("global @{name} has no initializer"));
    }
    let mut parts = split_top_level(tail, ',');
    let init = parts.remove(0).trim();
    let zero_init = match init {
        "zeroinitializer" => true,
        "undef" => false,
        other => return Err(format!("unsupported initializer for @{name}: {other}")),
    };
    for part in parts {
        let p = part.trim();
        if p.is_empty() {
            continue;
        }
        if let Some(a) = p.strip_prefix("align ") {
            let n = a
                .trim()
                .parse::<u32>()
                .map_err(|_| format!("bad alignment on @{name}: {p}"))?;
            if n == 0 || !n.is_power_of_two() {
                return Err(format!("bad alignment on @{name}: {p}"));
            }
        } else {
            return Err(format!("unsupported global modifier on @{name}: {p}"));
        }
    }
    Ok(Global { name, ty, addrspace, zero_init })
}

fn find_global_kind(s: &str) -> Option<(&str, &str, &str)> {
    for kw in ["global", "constant"] {
        let mut start = 0usize;
        while let Some(pos) = s[start..].find(kw) {
            let i = start + pos;
            let before_ok = i == 0
                || s[..i]
                    .chars()
                    .next_back()
                    .map(|c| c.is_whitespace())
                    .unwrap_or(false);
            let after = &s[i + kw.len()..];
            let after_ok = after.starts_with(' ') || after.starts_with('\t');
            if before_ok && after_ok && !s[..i].contains('@') {
                return Some((&s[..i], kw, after.trim_start()));
            }
            start = i + kw.len();
        }
    }
    None
}

fn parse_addrspace_full(s: &str) -> Option<u32> {
    let rest = s.trim().strip_prefix("addrspace(")?;
    let end = rest.find(')')?;
    if !rest[end + 1..].trim().is_empty() {
        return None;
    }
    rest[..end].trim().parse().ok()
}

fn parse_signature(
    h: &str,
    header: &str,
    named: &HashMap<String, Ty>,
    allow_suffix: bool,
) -> Result<(String, Ty, Vec<Param>), String> {
    let at = h.find('@').ok_or_else(|| format!("function header missing @: {header}"))?;
    let before = h[..at].trim();
    let before = strip_optional_linkage(before);
    let (ret, tail) = parse_type(before, named)
        .map_err(|e| format!("cannot parse return type in '{header}': {e}"))?;
    if !tail.trim().is_empty() {
        return Err(format!("unsupported function linkage/attributes in header: {header}"));
    }
    let after_at = h[at + 1..].trim_start();
    let paren = after_at
        .find('(')
        .ok_or_else(|| format!("function header missing '(': {header}"))?;
    let name = parse_symbol(after_at[..paren].trim(), '@')?;
    let after_paren = &after_at[paren + 1..];
    let close = find_matching(after_paren, '(', ')')
        .ok_or_else(|| format!("unterminated parameter list: {header}"))?;
    let params_raw = &after_paren[..close];
    let suffix = after_paren[close + 1..].trim();
    if !suffix.is_empty() {
        if !allow_suffix {
            return Err(format!("unsupported function attributes/suffix in header: {header}"));
        }
        validate_fn_suffix(suffix, header)?;
    }
    let mut params = Vec::new();
    let mut saw_void = false;
    for p in split_top_level(params_raw, ',') {
        let p = p.trim();
        if p.is_empty() {
            continue;
        }
        if p == "void" {
            if saw_void || !params.is_empty() {
                return Err(format!("malformed parameter list: {header}"));
            }
            saw_void = true;
            continue;
        }
        if saw_void {
            return Err(format!("malformed parameter list: {header}"));
        }
        let (ty, rest) = parse_type(p, named)?;
        if matches!(ty, Ty::Void) {
            return Err(format!("void parameter in: {header}"));
        }
        let rest = strip_param_attrs(rest.trim(), header)?;
        let pname = if rest.is_empty() {
            None
        } else if rest.starts_with('%') {
            Some(parse_symbol(rest, '%')?)
        } else {
            return Err(format!("unsupported parameter attribute in header: {header}"));
        };
        if let Some(n) = &pname {
            if params.iter().any(|q: &Param| q.name.as_deref() == Some(n.as_str())) {
                return Err(format!("duplicate parameter %{n} in @{name}"));
            }
        }
        params.push(Param { name: pname, ty });
    }
    Ok((name, ret, params))
}

fn strip_optional_linkage(s: &str) -> &str {
    let mut rest = s.trim_start();
    // Minimal allowlist seen in real Metal AIR IR.
    for tok in ["dso_local", "internal", "private", "hidden"] {
        if let Some(r) = keyword(rest, tok) {
            rest = r.trim_start();
            break;
        }
    }
    // Optional calling convention before return type.
    for tok in ["fastcc", "ccc", "coldcc"] {
        if let Some(r) = keyword(rest, tok) {
            rest = r.trim_start();
            break;
        }
    }
    rest
}

fn strip_param_attrs<'a>(mut s: &'a str, header: &str) -> Result<&'a str, String> {
    loop {
        s = s.trim_start();
        if s.is_empty() || s.starts_with('%') {
            return Ok(s);
        }
        // Quoted string attribute, e.g. "air-buffer-no-alias"
        if s.starts_with('"') {
            let rest = &s[1..];
            let Some(end) = rest.find('"') else {
                return Err(format!("unterminated parameter attribute in header: {header}"));
            };
            let attr = &rest[..end];
            if !matches!(
                attr,
                "air-buffer-no-alias"
                    | "air-buffer-no-copy"
                    | "air-buffer-no-read"
                    | "air-buffer-no-write"
            ) {
                return Err(format!("unsupported parameter attribute in header: {header}"));
            }
            s = &rest[end + 1..];
            continue;
        }
        // align N
        if let Some(rest) = s.strip_prefix("align ") {
            let rest = rest.trim_start();
            let n = rest.chars().take_while(|c| c.is_ascii_digit()).count();
            if n == 0 {
                return Err(format!("unsupported parameter attribute in header: {header}"));
            }
            let v: u32 = rest[..n]
                .parse()
                .map_err(|_| format!("unsupported parameter attribute in header: {header}"))?;
            if v == 0 || !v.is_power_of_two() {
                return Err(format!("unsupported parameter attribute in header: {header}"));
            }
            s = &rest[n..];
            continue;
        }
        // Bare attributes we ignore.
        let mut matched = false;
        for attr in [
            "nocapture",
            "captures(none)",
            "noundef",
            "readonly",
            "readnone",
            "writeonly",
            "nonnull",
            "noalias",
            "signext",
            "zeroext",
            "immarg",
            "nofree",
            "willreturn",
            "noundef",
        ] {
            if let Some(rest) = keyword(s, attr) {
                s = rest;
                matched = true;
                break;
            }
        }
        if matched {
            continue;
        }
        return Err(format!("unsupported parameter attribute in header: {header}"));
    }
}

fn validate_fn_suffix(suffix: &str, header: &str) -> Result<(), String> {
    let mut s = suffix.trim();
    while !s.is_empty() {
        s = s.trim_start();
        if s.is_empty() {
            break;
        }
        if let Some(rest) = keyword(s, "local_unnamed_addr") {
            s = rest;
            continue;
        }
        if let Some(rest) = keyword(s, "unnamed_addr") {
            s = rest;
            continue;
        }
        // Attribute group reference: #0
        if let Some(rest) = s.strip_prefix('#') {
            let n = rest.chars().take_while(|c| c.is_ascii_digit()).count();
            if n == 0 {
                return Err(format!("unsupported function attributes/suffix in header: {header}"));
            }
            s = &rest[n..];
            continue;
        }
        return Err(format!("unsupported function attributes/suffix in header: {header}"));
    }
    Ok(())
}

fn parse_function(
    header: &str,
    body: Vec<String>,
    named: &HashMap<String, Ty>,
) -> Result<Function, String> {
    let h = header
        .strip_prefix("define")
        .ok_or("not a function header")?
        .trim_start();
    let (name, ret, params) = parse_signature(h, header, named, true)?;

    let mut blocks: Vec<Block> = Vec::new();
    let mut current: Option<Block> = None;
    let mut pending = String::new();
    for raw in body {
        let t = raw.trim();
        if t.is_empty() || t.starts_with(';') {
            continue;
        }
        // Join multi-line switch instructions.
        if !pending.is_empty() {
            pending.push(' ');
            pending.push_str(t);
            if pending.contains(']') {
                push_inst(&mut current, &mut blocks, std::mem::take(&mut pending));
            } else if pending.contains('}') {
                return Err(format!("malformed multi-line switch in @{name}"));
            }
            continue;
        }
        if t.starts_with("switch ") && !t.contains(']') {
            pending.push_str(t);
            continue;
        }
        if let Some(label) = parse_label_line(t) {
            if let Some(b) = current.take() {
                blocks.push(b);
            }
            current = Some(Block { label, insts: Vec::new() });
        } else {
            if current.is_none() {
                current = Some(Block { label: "entry".into(), insts: Vec::new() });
            }
            if let Some(b) = current.as_mut() {
                b.insts.push(t.to_string());
            }
        }
    }
    if !pending.is_empty() {
        return Err(format!("unterminated switch in function @{name}"));
    }
    if let Some(b) = current.take() {
        blocks.push(b);
    }
    if blocks.is_empty() {
        return Err(format!("function @{name} has no blocks"));
    }
    Ok(Function { name, ret, params, blocks })
}

fn push_inst(current: &mut Option<Block>, blocks: &mut Vec<Block>, inst: String) {
    if current.is_none() {
        *current = Some(Block { label: "entry".into(), insts: Vec::new() });
    }
    let _ = blocks;
    if let Some(b) = current.as_mut() {
        b.insts.push(inst);
    }
}

fn parse_label_line(t: &str) -> Option<String> {
    let core = t.strip_suffix(':')?.trim();
    if core.contains(' ') || core.contains('=') || core.contains('{') || core.contains(':') {
        return None;
    }
    let name = core.trim_start_matches('%').trim_matches('"');
    if name.is_empty() {
        None
    } else {
        Some(name.to_string())
    }
}

fn parse_symbol(s: &str, sigil: char) -> Result<String, String> {
    let t = s.trim();
    let t = match t.strip_prefix(sigil) {
        Some(r) => r,
        None if sigil == '%' || sigil == '@' => t,
        None => return Err(format!("expected symbol with {sigil}: {s}")),
    };
    let name = t.trim_matches('"');
    if name.is_empty()
        || name.chars().any(|c| {
            c.is_whitespace() || matches!(c, '(' | ')' | ',' | ';' | '{' | '}' | '=' | ':' | '"' | '@' | '%')
        })
    {
        return Err(format!("unsupported or empty symbol name: {s}"));
    }
    Ok(name.to_string())
}

/// Find the closing delimiter for an opener immediately preceding `s`.
/// `s` starts inside the delimiter, so the initial nesting depth is one.
pub fn find_matching(s: &str, open: char, close: char) -> Option<usize> {
    let mut depth = 1usize;
    for (i, c) in s.char_indices() {
        if c == open {
            depth += 1;
        } else if c == close {
            depth -= 1;
            if depth == 0 {
                return Some(i);
            }
        }
    }
    None
}

pub fn split_top_level(s: &str, sep: char) -> Vec<&str> {
    let mut out = Vec::new();
    let mut depth = 0i32;
    let mut start = 0usize;
    for (i, c) in s.char_indices() {
        match c {
            '(' | '[' | '<' | '{' => depth += 1,
            ')' | ']' | '>' | '}' => depth -= 1,
            _ => {}
        }
        if c == sep && depth == 0 {
            out.push(&s[start..i]);
            start = i + c.len_utf8();
        }
    }
    out.push(&s[start..]);
    out
}

fn keyword<'a>(s: &'a str, kw: &str) -> Option<&'a str> {
    let rest = s.strip_prefix(kw)?;
    if let Some(c) = rest.chars().next() {
        if c.is_ascii_alphanumeric() || c == '_' {
            return None;
        }
    }
    Some(rest)
}

/// Parse one LLVM type from the front of `s`, returning the rest of the text.
pub fn parse_type<'a>(input: &'a str, named: &HashMap<String, Ty>) -> Result<(Ty, &'a str), String> {
    let s = input.trim_start();
    if let Some(rest) = keyword(s, "void") {
        return Ok((Ty::Void, rest));
    }
    if let Some(rest) = keyword(s, "bool") {
        return Ok((Ty::Bool, rest));
    }
    if let Some(rest) = keyword(s, "float") {
        return Ok((Ty::Float(32), rest));
    }
    if let Some(rest) = keyword(s, "double") {
        return Ok((Ty::Float(64), rest));
    }
    if let Some(rest) = keyword(s, "half") {
        return Ok((Ty::Float(16), rest));
    }
    if let Some(rest) = s.strip_prefix('i') {
        let n = rest.chars().take_while(|c| c.is_ascii_digit()).count();
        if n > 0 {
            let w: u32 = rest[..n].parse().map_err(|_| "bad integer width".to_string())?;
            if !matches!(w, 1 | 8 | 16 | 32 | 64) {
                return Err(format!("unsupported integer width i{w}"));
            }
            let tail = &rest[n..];
            let ty = if w == 1 { Ty::Bool } else { Ty::Int(w, true) };
            return Ok((ty, tail));
        }
    }
    if let Some(rest) = keyword(s, "ptr") {
        let (asp, tail) = parse_optional_addrspace(rest)?;
        return Ok((Ty::OpaquePtr(asp), tail));
    }
    if let Some(rest) = s.strip_prefix('[') {
        let (n, tail) = parse_count(rest)?;
        if n == 0 || n > i32::MAX as u32 {
            return Err(format!("unsupported array length {n}"));
        }
        let tail = tail.trim_start().strip_prefix('x').ok_or("expected 'x' in array type")?;
        let (elem, tail) = parse_type(tail, named)?;
        if matches!(elem, Ty::Void) {
            return Err("array of void is unsupported".into());
        }
        let tail = tail.trim_start().strip_prefix(']').ok_or("expected ']' in array type")?;
        return Ok((Ty::Array(Box::new(elem), n), tail));
    }
    if let Some(rest) = s.strip_prefix('<') {
        let (n, tail) = parse_count(rest)?;
        if !(2..=4).contains(&n) {
            return Err(format!("unsupported vector component count {n}"));
        }
        let tail = tail.trim_start().strip_prefix('x').ok_or("expected 'x' in vector type")?;
        let (elem, tail) = parse_type(tail, named)?;
        if matches!(elem, Ty::Void) {
            return Err("vector of void is unsupported".into());
        }
        let tail = tail.trim_start().strip_prefix('>').ok_or("expected '>' in vector type")?;
        return Ok((Ty::Vector(Box::new(elem), n), tail));
    }
    if let Some(rest) = s.strip_prefix('{') {
        let (inner, tail) = match find_matching(rest, '{', '}') {
            Some(i) => (&rest[..i], &rest[i + 1..]),
            None => return Err("unterminated literal struct type".into()),
        };
        let mut fields = Vec::new();
        for f in split_top_level(inner, ',') {
            if f.trim().is_empty() {
                continue;
            }
            let (ty, t) = parse_type(f, named)?;
            if !t.trim().is_empty() {
                return Err(format!("bad struct field type: {f}"));
            }
            if matches!(ty, Ty::Void) {
                return Err("struct field of void is unsupported".into());
            }
            fields.push(ty);
        }
        return Ok((Ty::Struct(fields), tail));
    }
    if let Some(rest) = s.strip_prefix('%') {
        let n = rest
            .chars()
            .take_while(|c| !c.is_whitespace() && !matches!(c, ',' | ')' | ']' | '}' | '>'))
            .count();
        let name = &rest[..n];
        if name.is_empty() {
            return Err("empty named type".into());
        }
        let key = name.trim_matches('"');
        let ty = named
            .get(key)
            .cloned()
            .ok_or_else(|| format!("unknown named type %{key}"))?;
        return Ok((ty, &rest[n..]));
    }
    Err(format!("unsupported or invalid LLVM type: {s}"))
}

fn parse_count(s: &str) -> Result<(u32, &str), String> {
    let s = s.trim_start();
    let n = s.chars().take_while(|c| c.is_ascii_digit()).count();
    if n == 0 {
        return Err("expected numeric type count".into());
    }
    let v = s[..n].parse().map_err(|_| "bad type count".to_string())?;
    Ok((v, &s[n..]))
}

fn parse_optional_addrspace(s: &str) -> Result<(u32, &str), String> {
    let t = s.trim_start();
    if let Some(rest) = t.strip_prefix("addrspace(") {
        let n = rest.chars().take_while(|c| c.is_ascii_digit()).count();
        if n == 0 || !rest[n..].starts_with(')') {
            return Err(format!("malformed pointer address space: {s}"));
        }
        let v = rest[..n]
            .parse()
            .map_err(|_| format!("bad pointer address space: {s}"))?;
        return Ok((v, &rest[n + 1..]));
    }
    Ok((0, s))
}

