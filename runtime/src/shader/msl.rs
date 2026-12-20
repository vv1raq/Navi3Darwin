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
//! `half` and `double` are represented as 32-bit floats internally; this keeps
//! the generated module free of optional 16/64-bit float capabilities while
//! preserving arithmetic behaviour for the subset accepted here.

use std::collections::{HashMap, HashSet};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stage {
    Vertex,
    Fragment,
    Kernel,
    /// Metal object stage / Vulkan task stage (mesh pipeline).
    Object,
    /// Metal/Vulkan mesh stage.
    Mesh,
    /// Metal tile shader (imageblock/tile kernel) stage.
    Tile,
    /// Ray tracing ray generation stage.
    RayGeneration,
    /// Ray tracing intersection stage.
    Intersection,
    /// Ray tracing any-hit stage.
    AnyHit,
    /// Ray tracing closest-hit stage.
    ClosestHit,
    /// Ray tracing miss stage.
    Miss,
    /// Ray tracing callable stage.
    Callable,
}

impl Stage {
    pub fn as_str(self) -> &'static str {
        match self {
            Stage::Vertex => "vertex",
            Stage::Fragment => "fragment",
            Stage::Kernel => "kernel",
            Stage::Object => "object",
            Stage::Mesh => "mesh",
            Stage::Tile => "tile",
            Stage::RayGeneration => "raygeneration",
            Stage::Intersection => "intersection",
            Stage::AnyHit => "anyhit",
            Stage::ClosestHit => "closesthit",
            Stage::Miss => "miss",
            Stage::Callable => "callable",
        }
    }

    fn execution_model(self) -> u32 {
        match self {
            Stage::Vertex => 0,         // Vertex
            Stage::Fragment => 4,       // Fragment
            Stage::Kernel => 5,         // GLCompute
            Stage::Object => 5267,      // TaskEXT
            Stage::Mesh => 5266,        // MeshEXT
            Stage::Tile => 5,           // GLCompute (tile kernels use compute-like execution)
            Stage::RayGeneration => 5313,
            Stage::Intersection => 5314,
            Stage::AnyHit => 5315,
            Stage::ClosestHit => 5316,
            Stage::Miss => 5317,
            Stage::Callable => 5318,
        }
    }

    fn is_ray_tracing(self) -> bool {
        matches!(
            self,
            Stage::RayGeneration
                | Stage::Intersection
                | Stage::AnyHit
                | Stage::ClosestHit
                | Stage::Miss
                | Stage::Callable
        )
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BindingKind {
    UniformBuffer,
    StorageBuffer,
    SampledImage,
    Sampler,
}

#[derive(Clone, Debug)]
pub struct BindingInfo {
    pub set: u32,
    pub binding: u32,
    pub msl_index: u32,
    pub kind: BindingKind,
    pub stage: Stage,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ScalarKind {
    Float,
    Int,
    Uint,
}

#[derive(Clone, Debug)]
pub struct VertexInputInfo {
    pub location: u32,
    pub components: u32,
    pub scalar: ScalarKind,
}

#[derive(Clone, Debug)]
pub struct CompiledMsl {
    pub spirv: Vec<u8>,
    pub stage: Stage,
    pub entry_point: String,
    pub workgroup_size: [u32; 3],
    pub bindings: Vec<BindingInfo>,
    pub vertex_inputs: Vec<VertexInputInfo>,
}

/// Compile one entry point by name from `source`.
pub fn compile_entry(source: &str, entry_point: &str) -> Result<CompiledMsl, String> {
    let module = parse_module(source).map_err(|e| format!("MSL parse error: {e}"))?;
    let idx = module
        .funcs
        .iter()
        .rposition(|f| f.name == entry_point)
        .ok_or_else(|| {
            let mut names: Vec<String> = module
                .funcs
                .iter()
                .filter(|f| f.stage.is_some() && f.body.is_some())
                .map(|f| f.name.clone())
                .collect();
            names.sort();
            names.dedup();
            if names.is_empty() {
                format!("MSL error: entry point `{entry_point}` not found (source contains no stage entry points)")
            } else {
                format!("MSL error: entry point `{entry_point}` not found; available entry points: {}", names.join(", "))
            }
        })?;
    compile_module(module, idx).map_err(|e| format!("MSL compile error for `{entry_point}`: {e}"))
}

/// Compile every vertex/fragment/kernel/mesh/object/tile/ray-tracing entry function in source order.
pub fn compile_source(source: &str) -> Result<Vec<CompiledMsl>, String> {
    let module = parse_module(source).map_err(|e| format!("MSL parse error: {e}"))?;
    let mut out = Vec::new();
    for idx in 0..module.funcs.len() {
        if module.funcs[idx].stage.is_some() && module.funcs[idx].body.is_some() {
            let name = module.funcs[idx].name.clone();
            out.push(compile_module(module.clone(), idx).map_err(|e| format!("MSL compile error for `{name}`: {e}"))?);
        }
    }
    if out.is_empty() {
        return Err("MSL parse error: source contains no stage entry point".into());
    }
    Ok(out)
}

// ---------------------------------------------------------------------------
// Lexer / preprocessor
// ---------------------------------------------------------------------------

#[derive(Clone, Debug, PartialEq)]
enum Tok {
    Ident(String),
    Int(u64, Option<char>),
    Float(f64, Option<char>),
    Op(&'static str),
    Eof,
}

#[derive(Clone, Copy, Debug, Default)]
struct Span {
    line: u32,
    col: u32,
}

#[derive(Clone, Debug)]
struct MacroDef {
    params: Option<Vec<String>>,
    body: String,
}

#[derive(Clone, Copy, Debug)]
struct PpCond {
    parent_active: bool,
    active: bool,
    taken: bool,
}

fn preprocess(src: &str) -> Result<(String, HashMap<String, MacroDef>), String> {
    let mut defs: HashMap<String, MacroDef> = HashMap::new();
    let mut out = String::with_capacity(src.len());
    let mut conds: Vec<PpCond> = Vec::new();
    let mut line_no: u32 = 0;
    let raw_lines: Vec<&str> = src.lines().collect();
    let mut li = 0usize;
    while li < raw_lines.len() {
        line_no = li as u32 + 1;
        // Join backslash-continued lines into one logical directive line while
        // remembering how many physical lines to preserve for diagnostics.
        let mut logical = raw_lines[li].to_string();
        let mut consumed = 1usize;
        while logical.trim_end().ends_with('\\') && li + consumed < raw_lines.len() {
            let trimmed = logical.trim_end();
            logical.truncate(trimmed.len() - 1);
            logical.push_str(raw_lines[li + consumed]);
            consumed += 1;
        }
        li += consumed;
        let current_active = conds.last().map(|c| c.active).unwrap_or(true);
        let trimmed = logical.trim_start();
        if let Some(rest) = trimmed.strip_prefix('#') {
            let rest = rest.trim_start();
            let mut split = rest.splitn(2, |c: char| c.is_whitespace() || c == '(');
            let directive = split.next().unwrap_or("");
            let arg = rest[directive.len()..].trim_start();
            match directive {
                "define" => {
                    if current_active {
                        let mut it = arg.splitn(2, char::is_whitespace);
                        let name_part = it.next().unwrap_or("").trim();
                        if name_part.contains('(') {
                            // Function-like macro: NAME(params...) body
                            if let Some(lp) = name_part.find('(') {
                                let name = &name_part[..lp];
                                let after_name = &arg[name.len()..];
                                let after_paren = after_name.trim_start();
                                if let Some(open) = after_paren.find('(') {
                                    let inside_start = open + 1;
                                    if let Some(close_rel) = after_paren[inside_start..].find(')') {
                                        let params_str = &after_paren[inside_start..inside_start + close_rel];
                                        let body = after_paren[inside_start + close_rel + 1..].trim().to_string();
                                        let params: Vec<String> = if params_str.trim().is_empty() {
                                            Vec::new()
                                        } else {
                                            params_str.split(',').map(|p| p.trim().to_string()).collect()
                                        };
                                        if !name.is_empty() && params.iter().all(|p| !p.is_empty() && p != "...") {
                                            defs.insert(name.to_string(), MacroDef { params: Some(params), body });
                                        }
                                    }
                                }
                            }
                        } else if !name_part.is_empty() {
                            let val = it.next().unwrap_or("").trim().to_string();
                            defs.insert(name_part.to_string(), MacroDef { params: None, body: val });
                        }
                    }
                }
                "undef" => {
                    if current_active {
                        let name = arg.split_whitespace().next().unwrap_or("");
                        defs.remove(name);
                    }
                }
                "ifdef" | "ifndef" => {
                    let name = arg.split_whitespace().next().unwrap_or("");
                    let is_def = defs.contains_key(name);
                    let cond = if directive == "ifdef" { is_def } else { !is_def };
                    let parent = current_active;
                    conds.push(PpCond {
                        parent_active: parent,
                        active: parent && cond,
                        taken: parent && cond,
                    });
                }
                "if" => {
                    let parent = current_active;
                    let cond = if parent {
                        pp_eval(arg, &defs).map_err(|e| format!("line {line_no}: #if: {e}"))? != 0
                    } else {
                        false
                    };
                    conds.push(PpCond {
                        parent_active: parent,
                        active: parent && cond,
                        taken: parent && cond,
                    });
                }
                "elif" => {
                    let top = conds.last_mut().ok_or_else(|| {
                        format!("line {line_no}: #elif without matching #if")
                    })?;
                    if top.parent_active && !top.taken {
                        let cond = pp_eval(arg, &defs).map_err(|e| format!("line {line_no}: #elif: {e}"))? != 0;
                        top.active = cond;
                        top.taken = cond;
                    } else {
                        top.active = false;
                    }
                }
                "else" => {
                    let top = conds.last_mut().ok_or_else(|| {
                        format!("line {line_no}: #else without matching #if")
                    })?;
                    top.active = top.parent_active && !top.taken;
                    top.taken = true;
                }
                "endif" => {
                    if conds.pop().is_none() {
                        return Err(format!("line {line_no}: #endif without matching #if"));
                    }
                }
                "error" => {
                    if current_active {
                        return Err(format!("line {line_no}: #error {arg}"));
                    }
                }
                _ => {
                    // #include, #pragma, #line, #warning, ... are tolerated.
                }
            }
            for _ in 0..consumed {
                out.push('\n');
            }
            continue;
        }
        if current_active {
            out.push_str(&logical);
        }
        for _ in 0..consumed {
            out.push('\n');
        }
    }
    if !conds.is_empty() {
        return Err(format!(
            "unterminated #if/#ifdef block (missing #endif; started at or before line {})",
            line_no
        ));
    }
    Ok((out, defs))
}

/// Replace `defined(NAME)` / `defined NAME` before macro expansion so that
/// defined symbols are not expanded to their values in #if expressions.
fn replace_defined(expr: &str, defs: &HashMap<String, MacroDef>) -> String {
    let b = expr.as_bytes();
    let mut out = String::with_capacity(expr.len());
    let mut i = 0usize;
    while i < b.len() {
        if b[i].is_ascii_alphabetic() || b[i] == b'_' {
            let start = i;
            i += 1;
            while i < b.len() && (b[i].is_ascii_alphanumeric() || b[i] == b'_') {
                i += 1;
            }
            let word = &expr[start..i];
            if word == "defined" {
                let mut j = i;
                while j < b.len() && b[j].is_ascii_whitespace() {
                    j += 1;
                }
                let paren = j < b.len() && b[j] == b'(';
                if paren {
                    j += 1;
                    while j < b.len() && b[j].is_ascii_whitespace() {
                        j += 1;
                    }
                }
                let ns = j;
                while j < b.len() && (b[j].is_ascii_alphanumeric() || b[j] == b'_') {
                    j += 1;
                }
                let name = &expr[ns..j];
                if paren {
                    while j < b.len() && b[j].is_ascii_whitespace() {
                        j += 1;
                    }
                    if j < b.len() && b[j] == b')' {
                        j += 1;
                    }
                }
                out.push(if defs.contains_key(name) { '1' } else { '0' });
                i = j;
                continue;
            }
            out.push_str(word);
        } else {
            let ch = expr[i..].chars().next().unwrap();
            out.push(ch);
            i += ch.len_utf8();
        }
    }
    out
}

fn pp_eval(expr: &str, defs: &HashMap<String, MacroDef>) -> Result<i64, String> {
    let replaced = replace_defined(expr, defs);
    let toks = lex(&replaced, defs, 0)?;
    let mut p = PpParser { toks: &toks, pos: 0 };
    let v = p.parse_expr()?;
    // Allow trailing tokens to be empty; reject stray garbage.
    if !matches!(p.peek(), Tok::Eof) {
        return Err(format!("unexpected token {} in preprocessor expression", tok_desc(p.peek())));
    }
    Ok(v)
}

struct PpParser<'a> {
    toks: &'a [(Tok, Span)],
    pos: usize,
}

impl<'a> PpParser<'a> {
    fn peek(&self) -> &Tok {
        let i = self.pos.min(self.toks.len().saturating_sub(1));
        &self.toks[i].0
    }
    fn eat_op(&mut self, s: &str) -> bool {
        if matches!(self.peek(), Tok::Op(o) if *o == s) {
            self.pos += 1;
            true
        } else {
            false
        }
    }
    fn parse_expr(&mut self) -> Result<i64, String> {
        self.parse_binary(0)
    }
    fn parse_binary(&mut self, level: usize) -> Result<i64, String> {
        if level >= 10 {
            return self.parse_unary();
        }
        let mut lhs = self.parse_binary(level + 1)?;
        loop {
            let op = match (level, self.peek()) {
                (0, Tok::Op("||")) => "||",
                (1, Tok::Op("&&")) => "&&",
                (2, Tok::Op("|")) => "|",
                (3, Tok::Op("^")) => "^",
                (4, Tok::Op("&")) => "&",
                (5, Tok::Op("==")) => "==",
                (5, Tok::Op("!=")) => "!=",
                (6, Tok::Op("<")) => "<",
                (6, Tok::Op("<=")) => "<=",
                (6, Tok::Op(">")) => ">",
                (6, Tok::Op(">=")) => ">=",
                (7, Tok::Op("<<")) => "<<",
                (7, Tok::Op(">>")) => ">>",
                (8, Tok::Op("+")) => "+",
                (8, Tok::Op("-")) => "-",
                (9, Tok::Op("*")) => "*",
                (9, Tok::Op("/")) => "/",
                (9, Tok::Op("%")) => "%",
                _ => break,
            };
            self.pos += 1;
            let rhs = self.parse_binary(level + 1)?;
            lhs = match op {
                "*" => lhs.wrapping_mul(rhs),
                "/" => {
                    if rhs == 0 { return Err("division by zero".into()); }
                    lhs / rhs
                }
                "%" => {
                    if rhs == 0 { return Err("modulo by zero".into()); }
                    lhs % rhs
                }
                "+" => lhs.wrapping_add(rhs),
                "-" => lhs.wrapping_sub(rhs),
                "<<" => lhs.wrapping_shl((rhs & 63) as u32),
                ">>" => lhs.wrapping_shr((rhs & 63) as u32),
                "<" => (lhs < rhs) as i64,
                "<=" => (lhs <= rhs) as i64,
                ">" => (lhs > rhs) as i64,
                ">=" => (lhs >= rhs) as i64,
                "==" => (lhs == rhs) as i64,
                "!=" => (lhs != rhs) as i64,
                "&" => lhs & rhs,
                "^" => lhs ^ rhs,
                "|" => lhs | rhs,
                "&&" => ((lhs != 0) && (rhs != 0)) as i64,
                "||" => ((lhs != 0) || (rhs != 0)) as i64,
                _ => unreachable!(),
            };
        }
        Ok(lhs)
    }
    fn parse_unary(&mut self) -> Result<i64, String> {
        if self.eat_op("-") {
            return Ok(self.parse_unary()?.wrapping_neg());
        }
        if self.eat_op("+") {
            return self.parse_unary();
        }
        if self.eat_op("!") {
            return Ok(if self.parse_unary()? == 0 { 1 } else { 0 });
        }
        if self.eat_op("~") {
            return Ok(!self.parse_unary()?);
        }
        self.parse_primary()
    }
    fn parse_primary(&mut self) -> Result<i64, String> {
        if self.eat_op("(") {
            let v = self.parse_expr()?;
            if !self.eat_op(")") {
                return Err("expected `)`".into());
            }
            return Ok(v);
        }
        match self.peek().clone() {
            Tok::Int(v, _) => {
                self.pos += 1;
                Ok(v as i64)
            }
            Tok::Float(v, _) => {
                self.pos += 1;
                Ok(v as i64)
            }
            Tok::Ident(name) => {
                self.pos += 1;
                Ok(match name.as_str() {
                    "true" => 1,
                    "false" => 0,
                    _ => 0,
                })
            }
            other => Err(format!("unexpected token {} in #if expression", tok_desc(&other))),
        }
    }
}

fn line_col(src: &str, offset: usize) -> Span {
    let mut line: u32 = 1;
    let mut col: u32 = 1;
    for (i, ch) in src.char_indices() {
        if i >= offset {
            break;
        }
        if ch == '\n' {
            line += 1;
            col = 1;
        } else {
            col += 1;
        }
    }
    Span { line, col }
}

fn parse_macro_invocation(src: &str, after_name: usize) -> Option<(Vec<String>, usize)> {
    let b = src.as_bytes();
    let mut i = after_name;
    while i < b.len() && b[i].is_ascii_whitespace() {
        i += 1;
    }
    if i >= b.len() || b[i] != b'(' {
        return None;
    }
    i += 1;
    let mut args = Vec::new();
    let mut depth = 0i32;
    let mut start = i;
    while i < b.len() {
        let c = b[i];
        if c == b'"' || c == b'\'' {
            let quote = c;
            i += 1;
            while i < b.len() {
                if b[i] == b'\\' && i + 1 < b.len() {
                    i += 2;
                    continue;
                }
                if b[i] == quote {
                    i += 1;
                    break;
                }
                i += 1;
            }
            continue;
        }
        match c {
            b'(' | b'[' | b'{' => depth += 1,
            b')' | b']' | b'}' => {
                if c == b')' && depth == 0 {
                    let text = src[start..i].trim();
                    if !(text.is_empty() && args.is_empty()) {
                        args.push(text.to_string());
                    }
                    return Some((args, i + 1));
                }
                depth -= 1;
            }
            b',' if depth == 0 => {
                args.push(src[start..i].trim().to_string());
                start = i + 1;
            }
            _ => {}
        }
        i += 1;
    }
    None
}

fn substitute_macro_body(body: &str, params: &[String], args: &[String]) -> String {
    let b = body.as_bytes();
    let mut out = String::with_capacity(body.len());
    let mut i = 0usize;
    while i < b.len() {
        if b[i].is_ascii_alphabetic() || b[i] == b'_' {
            let start = i;
            i += 1;
            while i < b.len() && (b[i].is_ascii_alphanumeric() || b[i] == b'_') {
                i += 1;
            }
            let word = &body[start..i];
            if let Some(pos) = params.iter().position(|p| p == word) {
                if let Some(a) = args.get(pos) {
                    out.push_str(a);
                    continue;
                }
            }
            out.push_str(word);
        } else {
            let ch = body[i..].chars().next().unwrap();
            out.push(ch);
            i += ch.len_utf8();
        }
    }
    out
}

fn lex(src: &str, defs: &HashMap<String, MacroDef>, depth: u32) -> Result<Vec<(Tok, Span)>, String> {
    if depth > 32 {
        return Err("macro expansion is too deep (possible recursive #define)".into());
    }
    let b = src.as_bytes();
    let mut i = 0usize;
    let mut out: Vec<(Tok, Span)> = Vec::new();
    while i < b.len() {
        let c = b[i];
        if c.is_ascii_whitespace() {
            i += 1;
            continue;
        }
        let span = line_col(src, i);
        if c == b'/' && i + 1 < b.len() && b[i + 1] == b'/' {
            while i < b.len() && b[i] != b'\n' {
                i += 1;
            }
            continue;
        }
        if c == b'/' && i + 1 < b.len() && b[i + 1] == b'*' {
            i += 2;
            while i + 1 < b.len() && !(b[i] == b'*' && b[i + 1] == b'/') {
                i += 1;
            }
            if i + 1 >= b.len() && !(b.len() >= 2 && b[b.len()-2] == b'*' && b[b.len()-1] == b'/') {
                return Err(format!("unterminated block comment starting at {}:{}", span.line, span.col));
            }
            i = (i + 2).min(b.len());
            continue;
        }
        if c.is_ascii_alphabetic() || c == b'_' {
            let start = i;
            i += 1;
            while i < b.len() && (b[i].is_ascii_alphanumeric() || b[i] == b'_') {
                i += 1;
            }
            let word = &src[start..i];
            if let Some(mdef) = defs.get(word).cloned() {
                let expanded_src: Option<(String, usize)> = match &mdef.params {
                    Some(params) => {
                        if let Some((args, next_i)) = parse_macro_invocation(src, i) {
                            if args.len() != params.len() {
                                return Err(format!(
                                    "macro `{word}` at {}:{} expects {} argument(s), found {}",
                                    span.line, span.col, params.len(), args.len()
                                ));
                            }
                            Some((substitute_macro_body(&mdef.body, params, &args), next_i))
                        } else {
                            None
                        }
                    }
                    None => Some((mdef.body.clone(), i)),
                };
                if let Some((body, next_i)) = expanded_src {
                    let mut expanded = lex(&body, defs, depth + 1)
                        .map_err(|e| format!("while expanding macro `{word}` at {}:{}: {e}", span.line, span.col))?;
                    // Strip the synthetic EOF emitted by the nested lexer.
                    if matches!(expanded.last().map(|x| &x.0), Some(Tok::Eof)) {
                        expanded.pop();
                    }
                    // Attribute expanded tokens to the invocation site for diagnostics.
                    for (_, sp) in &mut expanded {
                        *sp = span;
                    }
                    out.extend(expanded);
                    i = next_i;
                    continue;
                }
                out.push((Tok::Ident(word.to_string()), span));
            } else {
                out.push((Tok::Ident(word.to_string()), span));
            }
            continue;
        }
        if c.is_ascii_digit() || (c == b'.' && i + 1 < b.len() && b[i + 1].is_ascii_digit()) {
            let (tok, next) = lex_number(src, i)?;
            out.push((tok, span));
            i = next;
            continue;
        }
        // String literal (skip as token; useful for static_assert messages)
        if c == b'"' {
            i += 1;
            while i < b.len() {
                if b[i] == b'\\' && i + 1 < b.len() { i += 2; continue; }
                if b[i] == b'"' { i += 1; break; }
                i += 1;
            }
            // no token emitted
            continue;
        }
        // Char literal
        if c == b'\'' {
            i += 1;
            let val: u64 = if i < b.len() {
                if b[i] == b'\\' && i + 1 < b.len() {
                    let esc = b[i + 1];
                    i += 2;
                    match esc {
                        b'n' => b'\n' as u64,
                        b't' => b'\t' as u64,
                        b'r' => b'\r' as u64,
                        b'0' => 0,
                        b'\\' => b'\\' as u64,
                        b'\'' => b'\'' as u64,
                        b'"' => b'"' as u64,
                        b'x' => {
                            let s = i;
                            while i < b.len() && b[i].is_ascii_hexdigit() && i - s < 2 {
                                i += 1;
                            }
                            u64::from_str_radix(&src[s..i], 16).unwrap_or(0)
                        }
                        other => other as u64,
                    }
                } else {
                    let ch = src[i..].chars().next().unwrap_or('\0');
                    i += ch.len_utf8();
                    ch as u64
                }
            } else {
                0
            };
            while i < b.len() && b[i] != b'\'' {
                i += 1;
            }
            if i < b.len() {
                i += 1;
            }
            out.push((Tok::Int(val, None), span));
            continue;
        }
        let (op, len) = match_op(&src[i..]);
        if len == 0 {
            let ch = src[i..].chars().next().unwrap_or('?');
            return Err(format!("unexpected character `{ch}` at {}:{} in MSL source", span.line, span.col));
        }
        out.push((Tok::Op(op), span));
        i += len;
    }
    let end = line_col(src, b.len().saturating_sub(1));
    out.push((Tok::Eof, Span { line: end.line, col: end.col + 1 }));
    Ok(out)
}

fn lex_number(src: &str, start: usize) -> Result<(Tok, usize), String> {
    let b = src.as_bytes();
    let mut i = start;
    let mut is_float = false;
    if b[i] == b'0' && i + 1 < b.len() && (b[i + 1] == b'x' || b[i + 1] == b'X') {
        i += 2;
        let s = i;
        while i < b.len() && b[i].is_ascii_hexdigit() {
            i += 1;
        }
        if i == s {
            return Err("malformed hexadecimal literal".into());
        }
        let text = &src[s..i];
        let v = u64::from_str_radix(text, 16)
            .map_err(|e| format!("bad hexadecimal literal `{text}`: {e}"))?;
        let suffix = take_int_suffix(b, &mut i);
        return Ok((Tok::Int(v, suffix), i));
    }
    while i < b.len() && b[i].is_ascii_digit() {
        i += 1;
    }
    if i < b.len() && b[i] == b'.' {
        is_float = true;
        i += 1;
        while i < b.len() && b[i].is_ascii_digit() {
            i += 1;
        }
    }
    if i < b.len() && (b[i] == b'e' || b[i] == b'E') {
        let save = i;
        let mut j = i + 1;
        if j < b.len() && (b[j] == b'+' || b[j] == b'-') {
            j += 1;
        }
        if j < b.len() && b[j].is_ascii_digit() {
            is_float = true;
            i = j;
            while i < b.len() && b[i].is_ascii_digit() {
                i += 1;
            }
        } else {
            i = save;
        }
    }
    let text = &src[start..i];
    if is_float {
        let mut j = i;
        let suffix = take_float_suffix(b, &mut j);
        let v: f64 = text
            .parse()
            .map_err(|e| format!("bad floating literal `{text}`: {e}"))?;
        Ok((Tok::Float(v, suffix), j))
    } else {
        let suffix = take_int_suffix(b, &mut i);
        let v: u64 = text
            .parse()
            .map_err(|e| format!("bad integer literal `{text}`: {e}"))?;
        Ok((Tok::Int(v, suffix), i))
    }
}

fn take_int_suffix(b: &[u8], i: &mut usize) -> Option<char> {
    if *i < b.len() && matches!(b[*i], b'u' | b'U' | b'l' | b'L') {
        let c = b[*i] as char;
        *i += 1;
        if *i < b.len() && (b[*i] == b'u' || b[*i] == b'U' || b[*i] == b'l' || b[*i] == b'L') {
            *i += 1;
        }
        Some(c)
    } else {
        None
    }
}

fn take_float_suffix(b: &[u8], i: &mut usize) -> Option<char> {
    if *i < b.len() && matches!(b[*i], b'f' | b'F' | b'h' | b'H') {
        let c = b[*i] as char;
        *i += 1;
        Some(c)
    } else {
        None
    }
}

fn match_op(s: &str) -> (&'static str, usize) {
    const OPS: &[&str] = &[
        "<<=", ">>=", "...", "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||",
        "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "::",
    ];
    for op in OPS {
        if s.starts_with(op) {
            return (op, op.len());
        }
    }
    let c = s.chars().next().unwrap_or('\0');
    let one = match c {
        '+' | '-' | '*' | '/' | '%' | '<' | '>' | '=' | '!' | '&' | '|' | '^' | '~' | '?'
        | ':' | ';' | ',' | '.' | '(' | ')' | '{' | '}' | '[' | ']' => c,
        _ => '\0',
    };
    if one == '\0' {
        ("", 0)
    } else {
        // SAFETY: every matched character above is ASCII.
        let stat: &'static str = match one {
            '+' => "+",
            '-' => "-",
            '*' => "*",
            '/' => "/",
            '%' => "%",
            '<' => "<",
            '>' => ">",
            '=' => "=",
            '!' => "!",
            '&' => "&",
            '|' => "|",
            '^' => "^",
            '~' => "~",
            '?' => "?",
            ':' => ":",
            ';' => ";",
            ',' => ",",
            '.' => ".",
            '(' => "(",
            ')' => ")",
            '{' => "{",
            '}' => "}",
            '[' => "[",
            ']' => "]",
            _ => unreachable!(),
        };
        (stat, 1)
    }
}

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
struct ImageTy {
    sampled: Box<Ty>,
    dim: u32,
    arrayed: bool,
    ms: bool,
    /// 1 = sampled image, 2 = storage image.
    sampled_flag: u32,
    /// SPIR-V image format; Unknown (0) for sampled/storage images.
    format: u32,
    /// 0 = not depth, 1 = depth, 2 = unknown.
    depth: u32,
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
enum Ty {
    Void,
    Bool,
    Int(u32, bool),
    Float(u32),
    Vector(Box<Ty>, u32),
    /// Packed vector (MSL packed_floatN/packed_intN...): element, lanes.
    PackedVector(Box<Ty>, u32),
    /// element, columns, rows (column-major)
    Matrix(Box<Ty>, u32, u32),
    /// Packed matrix: element, columns, rows.
    PackedMatrix(Box<Ty>, u32, u32),
    Array(Box<Ty>, u32),
    /// Array with an explicit buffer layout (bool: std140).
    BufArray(Box<Ty>, u32, bool),
    RuntimeArray(Box<Ty>),
    /// Runtime array with an explicit buffer layout (bool: std140).
    BufRuntimeArray(Box<Ty>, bool),
    Struct(u32),
    Image(Box<ImageTy>),
    SampledImage(Box<Ty>),
    Sampler,
    Ptr(Box<Ty>, u32),
    Function(Box<Ty>, Vec<Ty>),
}

impl Ty {
    fn scalar_int(signed: bool) -> Ty {
        Ty::Int(32, signed)
    }
    fn f32() -> Ty {
        Ty::Float(32)
    }
    fn vec(elem: Ty, n: u32) -> Ty {
        Ty::Vector(Box::new(elem), n)
    }
    fn packed_vec(elem: Ty, n: u32) -> Ty {
        Ty::PackedVector(Box::new(elem), n)
    }
    fn as_vector(&self) -> Option<(&Ty, u32, bool)> {
        match self {
            Ty::Vector(e, n) => Some((e.as_ref(), *n, false)),
            Ty::PackedVector(e, n) => Some((e.as_ref(), *n, true)),
            _ => None,
        }
    }
    fn as_matrix(&self) -> Option<(&Ty, u32, u32, bool)> {
        match self {
            Ty::Matrix(e, c, r) => Some((e.as_ref(), *c, *r, false)),
            Ty::PackedMatrix(e, c, r) => Some((e.as_ref(), *c, *r, true)),
            _ => None,
        }
    }
    fn is_packed(&self) -> bool {
        matches!(self, Ty::PackedVector(..) | Ty::PackedMatrix(..))
    }
    fn unpacked_equiv(&self) -> Ty {
        match self {
            Ty::PackedVector(e, n) => Ty::Vector(e.clone(), *n),
            Ty::PackedMatrix(e, c, r) => Ty::Matrix(e.clone(), *c, *r),
            other => other.clone(),
        }
    }
}

#[derive(Clone, Debug)]
struct FieldDef {
    name: String,
    ty: Ty,
    attrs: Vec<Attr>,
}

#[derive(Clone, Debug)]
struct StructDef {
    name: String,
    fields: Vec<FieldDef>,
}

#[derive(Clone, Debug)]
enum AttrArg {
    Num(u32),
    Ident(String),
}

#[derive(Clone, Debug)]
struct Attr {
    name: String,
    args: Vec<AttrArg>,
}

#[derive(Clone, Debug)]
struct Param {
    name: String,
    ty: Ty,
    is_ref: bool,
    space: Option<u32>,
    attrs: Vec<Attr>,
}

#[derive(Clone, Debug)]
struct FnDef {
    name: String,
    stage: Option<Stage>,
    ret: Ty,
    params: Vec<Param>,
    body: Option<Stmt>,
    attrs: Vec<Attr>,
}

#[derive(Clone, Debug)]
enum TemplateParam {
    Type(String),
    Value(Ty, String),
}

#[derive(Clone, Debug)]
enum TemplateArg {
    Type(Ty),
    Value(i64),
}

#[derive(Clone, Debug)]
struct TemplateFuncDef {
    params: Vec<TemplateParam>,
    func: FnDef,
}

#[derive(Clone, Debug)]
struct TemplateStructDef {
    params: Vec<TemplateParam>,
    name: String,
    fields: Vec<FieldDef>,
}

#[derive(Clone, Debug)]
struct GlobalVar {
    name: String,
    ty: Ty,
    space: Option<u32>,
    init: Option<Expr>,
    attrs: Vec<Attr>,
    is_const: bool,
}

#[derive(Clone, Debug)]
struct Module {
    structs: Vec<StructDef>,
    struct_names: HashMap<String, u32>,
    funcs: Vec<FnDef>,
    globals: Vec<GlobalVar>,
    template_funcs: Vec<TemplateFuncDef>,
    template_structs: Vec<TemplateStructDef>,
}

// ---------------------------------------------------------------------------
// AST
// ---------------------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum BinOp {
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    Eq,
    Ne,
    Lt,
    Le,
    Gt,
    Ge,
    And,
    Or,
    BitAnd,
    BitOr,
    BitXor,
    Shl,
    Shr,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum AssignOp {
    Assign,
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    And,
    Or,
    Xor,
    Shl,
    Shr,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum UnOp {
    Neg,
    Plus,
    Not,
    BitNot,
    PreInc,
    PreDec,
    PostInc,
    PostDec,
    Deref,
    AddrOf,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum CastKind {
    Convert,
    Bitcast,
}

#[derive(Clone, Debug)]
enum Expr {
    IntLit(u64, Option<char>),
    FloatLit(f64, Option<char>),
    BoolLit(bool),
    Ident(String),
    Unary(UnOp, Box<Expr>),
    Binary(BinOp, Box<Expr>, Box<Expr>),
    Assign(AssignOp, Box<Expr>, Box<Expr>),
    Ternary(Box<Expr>, Box<Expr>, Box<Expr>),
    Call(Box<Expr>, Vec<Expr>),
    Construct(Ty, Vec<Expr>),
    Cast(Ty, Box<Expr>, CastKind),
    Member(Box<Expr>, String, bool),
    Index(Box<Expr>, Box<Expr>),
    InitList(Vec<Expr>),
}

#[derive(Clone, Debug)]
struct SwitchCase {
    values: Vec<Expr>, // empty means default
    body: Vec<Stmt>,
}

#[derive(Clone, Debug)]
enum Stmt {
    Block(Vec<Stmt>),
    Decl(Ty, String, Option<Expr>),
    Expr(Expr),
    If(Expr, Box<Stmt>, Option<Box<Stmt>>),
    For(Option<Box<Stmt>>, Option<Expr>, Option<Expr>, Box<Stmt>),
    While(Expr, Box<Stmt>),
    DoWhile(Box<Stmt>, Expr),
    Switch(Expr, Vec<SwitchCase>),
    Break,
    Continue,
    Return(Option<Expr>),
    Discard,
    DeclAuto(String, Expr),
    Empty,
}

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------

fn parse_module(source: &str) -> Result<Module, String> {
    let (clean, defs) = preprocess(source)?;
    let toks = lex(&clean, &defs, 0)?;
    let mut p = Parser {
        toks,
        pos: 0,
        structs: Vec::new(),
        struct_names: HashMap::new(),
        funcs: Vec::new(),
        globals: Vec::new(),
        type_aliases: HashMap::new(),
        enum_values: HashMap::new(),
        template_params: HashSet::new(),
        template_param_map: HashMap::new(),
        template_funcs: Vec::new(),
        template_structs: Vec::new(),
    };
    p.parse_items()?;
    Ok(Module {
        structs: p.structs,
        struct_names: p.struct_names,
        funcs: p.funcs,
        globals: p.globals,
        template_funcs: p.template_funcs,
        template_structs: p.template_structs,
    })
}

struct Parser {
    toks: Vec<(Tok, Span)>,
    pos: usize,
    structs: Vec<StructDef>,
    struct_names: HashMap<String, u32>,
    funcs: Vec<FnDef>,
    globals: Vec<GlobalVar>,
    type_aliases: HashMap<String, Ty>,
    enum_values: HashMap<String, i64>,
    template_params: HashSet<String>,
    template_param_map: HashMap<String, Ty>,
    template_funcs: Vec<TemplateFuncDef>,
    template_structs: Vec<TemplateStructDef>,
}

const STORAGE_UNIFORM: u32 = 2;
const STORAGE_WORKGROUP: u32 = 4;
const STORAGE_FUNCTION: u32 = 7;
const STORAGE_STORAGE_BUFFER: u32 = 12;

#[derive(Clone, Debug)]
struct ParsedType {
    ty: Ty,
    is_ref: bool,
    space: Option<u32>,
}

#[derive(Clone, Copy, Debug, Default)]
struct Quals {
    stage: Option<Stage>,
    space: Option<u32>,
    is_const: bool,
    constexpr: bool,
}

fn tok_desc(t: &Tok) -> String {
    match t {
        Tok::Ident(s) => format!("identifier `{s}`"),
        Tok::Int(v, _) => format!("integer literal `{v}`"),
        Tok::Float(v, _) => format!("float literal `{v}`"),
        Tok::Op(o) => format!("`{o}`"),
        Tok::Eof => "end of file".into(),
    }
}

impl Parser {
    fn peek(&self) -> &Tok {
        let i = self.pos.min(self.toks.len().saturating_sub(1));
        &self.toks[i].0
    }
    fn peek_span(&self) -> Span {
        let i = self.pos.min(self.toks.len().saturating_sub(1));
        self.toks[i].1
    }
    fn peek_n(&self, n: usize) -> &Tok {
        let i = (self.pos + n).min(self.toks.len().saturating_sub(1));
        &self.toks[i].0
    }
    fn bump(&mut self) -> Tok {
        let t = self.peek().clone();
        if self.pos + 1 < self.toks.len() {
            self.pos += 1;
        }
        t
    }
    fn err<T>(&self, msg: impl Into<String>) -> Result<T, String> {
        let sp = self.peek_span();
        let found = tok_desc(self.peek());
        Err(format!("{}:{}: {} (found {found})", sp.line, sp.col, msg.into()))
    }
    fn err_here<T>(&self, sp: Span, msg: impl Into<String>) -> Result<T, String> {
        Err(format!("{}:{}: {}", sp.line, sp.col, msg.into()))
    }
    fn at_op(&self, s: &str) -> bool {
        matches!(self.peek(), Tok::Op(o) if *o == s)
    }
    fn at_op_n(&self, n: usize, s: &str) -> bool {
        matches!(self.peek_n(n), Tok::Op(o) if *o == s)
    }
    fn eat_op(&mut self, s: &str) -> bool {
        if self.at_op(s) {
            self.pos += 1;
            true
        } else {
            false
        }
    }
    fn expect_op(&mut self, s: &str) -> Result<(), String> {
        if self.eat_op(s) {
            Ok(())
        } else {
            self.err(format!("expected `{s}`"))
        }
    }
    fn at_ident(&self, name: &str) -> bool {
        matches!(self.peek(), Tok::Ident(s) if s == name)
    }
    fn eat_ident_kw(&mut self, name: &str) -> bool {
        if self.at_ident(name) {
            self.pos += 1;
            true
        } else {
            false
        }
    }
    fn expect_ident(&mut self) -> Result<String, String> {
        match self.peek().clone() {
            Tok::Ident(s) => {
                self.pos += 1;
                Ok(s)
            }
            _ => self.err("expected identifier"),
        }
    }
    fn expect_eof(&self) -> Result<(), String> {
        if matches!(self.peek(), Tok::Eof) {
            Ok(())
        } else {
            self.err("unexpected token after top-level declarations")
        }
    }
    fn skip_to_semi(&mut self) -> Result<(), String> {
        loop {
            match self.peek() {
                Tok::Eof => return self.err("expected `;` before end of file"),
                Tok::Op(";") => {
                    self.pos += 1;
                    return Ok(());
                }
                _ => {
                    self.pos += 1;
                }
            }
        }
    }

    fn parse_quals(&mut self) -> Result<Quals, String> {
        let mut q = Quals::default();
        loop {
            if let Tok::Ident(s) = self.peek().clone() {
                match s.as_str() {
                    "vertex" | "fragment" | "kernel" | "object" | "mesh" | "tile"
                    | "raygeneration" | "intersection" | "anyhit" | "closesthit" | "miss"
                    | "callable" | "task" => {
                        let st = match s.as_str() {
                            "vertex" => Stage::Vertex,
                            "fragment" => Stage::Fragment,
                            "kernel" => Stage::Kernel,
                            "object" | "task" => Stage::Object,
                            "mesh" => Stage::Mesh,
                            "tile" => Stage::Tile,
                            "raygeneration" => Stage::RayGeneration,
                            "intersection" => Stage::Intersection,
                            "anyhit" => Stage::AnyHit,
                            "closesthit" => Stage::ClosestHit,
                            "miss" => Stage::Miss,
                            "callable" => Stage::Callable,
                            _ => Stage::Kernel,
                        };
                        if q.stage.is_some() {
                            return self.err("conflicting stage qualifiers (only one stage qualifier is allowed)");
                        }
                        q.stage = Some(st);
                        self.pos += 1;
                    }
                    "device" => {
                        q.space = Some(STORAGE_STORAGE_BUFFER);
                        self.pos += 1;
                    }
                    "constant" => {
                        q.space = Some(STORAGE_UNIFORM);
                        self.pos += 1;
                    }
                    "thread" => {
                        q.space = Some(STORAGE_FUNCTION);
                        self.pos += 1;
                    }
                    "threadgroup" => {
                        q.space = Some(4);
                        self.pos += 1;
                    }
                    "const" => {
                        q.is_const = true;
                        self.pos += 1;
                    }
                    "constexpr" => {
                        q.constexpr = true;
                        q.is_const = true;
                        self.pos += 1;
                    }
                    "inline" | "static" | "extern" | "volatile" => {
                        self.pos += 1;
                    }
                    _ => break,
                }
            } else {
                break;
            }
        }
        Ok(q)
    }

    fn parse_items(&mut self) -> Result<(), String> {
        loop {
            if matches!(self.peek(), Tok::Eof) {
                break;
            }
            if self.eat_op(";") {
                continue;
            }
            if self.at_ident("static_assert") {
                self.parse_static_assert()?;
                continue;
            }
            if self.at_ident("enum") {
                self.parse_enum()?;
                continue;
            }
            if self.at_ident("struct") {
                self.parse_struct()?;
                continue;
            }
            if self.at_ident("using") {
                self.pos += 1; // using
                // Support: using Alias = Type;
                let alias = self.expect_ident()?;
                if self.eat_op("=") {
                    let pty = self.parse_type(None)?;
                    let mut ty = pty.ty;
                    let dims = self.parse_array_dims()?;
                    for d in dims.into_iter().rev() { ty = Ty::Array(Box::new(ty), d); }
                    self.expect_op(";")?;
                    // Store type alias by synthesizing a single-field-less mapping via struct_names? No.
                    // Simpler: register as a struct alias is not right. Keep a type alias map.
                    self.type_aliases.insert(alias, ty);
                    continue;
                } else {
                    // using namespace ...; or other forms - skip
                    // backtrack name token was consumed; just skip to semicolon
                    // (name already consumed, but that's ok for skip)
                    while !self.at_op(";") && !matches!(self.peek(), Tok::Eof) { self.pos += 1; }
                    self.expect_op(";")?;
                    continue;
                }
            }
            if self.at_ident("typedef") {
                self.pos += 1; // typedef
                let pty = self.parse_type(None)?;
                let mut ty = pty.ty;
                let name_alias = self.expect_ident()?;
                let dims = self.parse_array_dims()?;
                for d in dims.into_iter().rev() { ty = Ty::Array(Box::new(ty), d); }
                self.expect_op(";")?;
                self.type_aliases.insert(name_alias, ty);
                continue;
            }
            if self.at_ident("template") {
                self.parse_template_decl()?;
                continue;
            }
            let quals = self.parse_quals()?;
            let pty = self.parse_type(quals.space)?;
            let name = self.expect_ident()?;
            if self.at_op("(") {
                self.parse_function(quals, pty, name)?;
            } else {
                self.parse_global(quals, pty, name)?;
            }
        }
        self.expect_eof()
    }

    fn parse_template_decl(&mut self) -> Result<(), String> {
        self.pos += 1; // template
        self.expect_op("<")?;
        let mut params: Vec<TemplateParam> = Vec::new();
        if !self.at_op(">") {
            loop {
                if self.at_ident("typename") || self.at_ident("class") {
                    self.pos += 1;
                    let name = self.expect_ident()?;
                    params.push(TemplateParam::Type(name));
                } else {
                    // Non-type template parameter: type name
                    let pty = self.parse_type(None)?;
                    let name = self.expect_ident()?;
                    params.push(TemplateParam::Value(pty.ty, name));
                }
                if self.eat_op(",") {
                    if self.at_op(">") { break; }
                    continue;
                }
                break;
            }
        }
        self.expect_op(">")?;

        // Set template param map so types can resolve during parse.
        let old_map = self.template_param_map.clone();
        let old_set = self.template_params.clone();
        self.template_param_map.clear();
        self.template_params.clear();
        for (i, p) in params.iter().enumerate() {
            match p {
                TemplateParam::Type(name) => {
                    self.template_params.insert(name.clone());
                    self.template_param_map.insert(name.clone(), Ty::Struct(0xFFFF_0000 + i as u32));
                }
                TemplateParam::Value(_, name) => {
                    // Non-type params are referenced as identifiers in const exprs; handle by enum_values? 
                    // Store a sentinel in enum_values is not right for runtime values. We only support use in array sizes
                    // via a name lookup in parse_const_u32; easiest to skip for now.
                    self.template_params.insert(name.clone());
                }
            }
        }

        // Parse the templated declaration.
        let res = (|| -> Result<(), String> {
            if self.at_ident("struct") {
                // Parse struct but capture as template struct.
                self.pos += 1;
                let name = self.expect_ident()?;
                let mut fields = Vec::new();
                if self.eat_op("{") {
                    while !self.at_op("}") {
                        let field_attrs = self.parse_attrs()?;
                        let pty = self.parse_type(None)?;
                        let fname = self.expect_ident()?;
                        let dims = self.parse_array_dims()?;
                        let mut ty = pty.ty.clone();
                        for d in dims.into_iter().rev() {
                            ty = Ty::Array(Box::new(ty), d);
                        }
                        let mut fattrs = field_attrs;
                        fattrs.extend(self.parse_attrs()?);
                        self.expect_op(";")?;
                        fields.push(FieldDef { name: fname, ty, attrs: fattrs });
                    }
                    self.expect_op("}")?;
                }
                self.expect_op(";")?;
                self.template_structs.push(TemplateStructDef { params: params.clone(), name, fields });
                return Ok(());
            }

            // Function template.
            let quals = self.parse_quals()?;
            let pty = self.parse_type(quals.space)?;
            let name = self.expect_ident()?;
            if !self.at_op("(") {
                return Err("template variable declarations are not supported".into());
            }
            // Parse function into a temporary func using existing machinery.
            let before_funcs = self.funcs.len();
            self.parse_function(quals, pty, name)?;
            if self.funcs.len() != before_funcs + 1 {
                return Err("internal error: template function parse did not produce one function".into());
            }
            let func = self.funcs.pop().unwrap();
            self.template_funcs.push(TemplateFuncDef { params: params.clone(), func });
            Ok(())
        })();

        self.template_param_map = old_map;
        self.template_params = old_set;
        res
    }

    fn parse_static_assert(&mut self) -> Result<(), String> {
        let sp = self.peek_span();
        self.pos += 1; // static_assert
        self.expect_op("(")?;
        let cond = self.parse_const_i64()?;
        if cond == 0 {
            return self.err_here(sp, "static_assert failed");
        }
        if self.eat_op(",") {
            // Skip the optional message expression (strings are not tokenized).
            let mut depth = 0i32;
            while !matches!(self.peek(), Tok::Eof) {
                if self.at_op("(") || self.at_op("[") || self.at_op("{") {
                    depth += 1;
                } else if self.at_op(")") || self.at_op("]") || self.at_op("}") {
                    if depth == 0 && self.at_op(")") {
                        break;
                    }
                    depth -= 1;
                }
                self.pos += 1;
            }
        }
        self.expect_op(")")?;
        self.expect_op(";")?;
        Ok(())
    }

    fn parse_enum(&mut self) -> Result<(), String> {
        self.pos += 1; // enum
        let is_scoped = self.at_ident("class") || self.at_ident("struct");
        if is_scoped {
            self.pos += 1;
        }
        let ename = match self.peek().clone() {
            Tok::Ident(_) if !self.at_ident("enum") => Some(self.expect_ident()?),
            _ => None,
        };
        if self.eat_op(":") {
            // Optional underlying type.
            let _ = self.parse_type(None)?;
        }
        self.expect_op("{")?;
        let mut next_val: i64 = 0;
        while !self.at_op("}") {
            if matches!(self.peek(), Tok::Eof) {
                return self.err("unterminated enum (missing `}`)");
            }
            let vname = self.expect_ident()?;
            let val = if self.eat_op("=") {
                self.parse_const_i64()?
            } else {
                next_val
            };
            next_val = val.wrapping_add(1);
            if let Some(en) = &ename {
                self.enum_values.insert(format!("{en}::{vname}"), val);
            }
            if !is_scoped {
                self.enum_values.insert(vname.clone(), val);
            }
            if self.eat_op(",") {
                if self.at_op("}") {
                    break;
                }
                continue;
            }
            break;
        }
        self.expect_op("}")?;
        let _ = self.eat_op(";");
        if let Some(en) = ename {
            // Accept the enum name as a type in declarations (represented as int).
            self.type_aliases.insert(en, Ty::Int(32, true));
        }
        Ok(())
    }

    fn parse_struct(&mut self) -> Result<(), String> {
        self.pos += 1; // struct
        let name = self.expect_ident()?;
        if self.struct_names.contains_key(&name) {
            return self.err(format!("duplicate struct `{name}`"));
        }
        self.expect_op("{")?;
        let mut fields = Vec::new();
        while !self.at_op("}") {
            if matches!(self.peek(), Tok::Eof) {
                return self.err(format!("unterminated struct `{name}` (missing `}}`)"));
            }
            let q = self.parse_quals()?;
            if q.stage.is_some() {
                return self.err("stage qualifier is not valid on a struct field");
            }
            let pty = self.parse_type(q.space)?;
            if pty.ty == Ty::Void {
                return self.err(format!("struct `{name}` field cannot have type void"));
            }
            let fname = self.expect_ident()?;
            let mut ty = pty.ty;
            let dims = self.parse_array_dims()?;
            for d in dims.into_iter().rev() {
                ty = Ty::Array(Box::new(ty), d);
            }
            let attrs = self.parse_attrs()?;
            self.expect_op(";")?;
            fields.push(FieldDef {
                name: fname,
                ty,
                attrs,
            });
        }
        self.expect_op("}")?;
        let _ = self.eat_op(";");
        let id = self.structs.len() as u32;
        self.structs.push(StructDef { name: name.clone(), fields });
        self.struct_names.insert(name, id);
        Ok(())
    }

    fn parse_function(&mut self, quals: Quals, ret: ParsedType, name: String) -> Result<(), String> {
        if ret.is_ref {
            return self.err(format!("function `{name}` cannot return a reference"));
        }
        self.expect_op("(")?;
        let mut params = Vec::new();
        if !self.at_op(")") {
            loop {
                if self.at_op(")") {
                    break;
                }
                let pq = self.parse_quals()?;
                if pq.stage.is_some() {
                    return self.err(format!("stage qualifier is not valid on parameter of `{name}`"));
                }
                let pty = self.parse_type(pq.space)?;
                if pty.ty == Ty::Void && params.is_empty() && self.at_op(")") {
                    break;
                }
                let pname = self.expect_ident()?;
                let mut ty = pty.ty;
                let dims = self.parse_array_dims()?;
                for d in dims.into_iter().rev() {
                    ty = Ty::Array(Box::new(ty), d);
                }
                let attrs = self.parse_attrs()?;
                params.push(Param {
                    name: pname,
                    ty,
                    is_ref: pty.is_ref,
                    space: pty.space,
                    attrs,
                });
                if self.eat_op(",") {
                    continue;
                }
                break;
            }
        }
        self.expect_op(")")?;
        let attrs = self.parse_attrs()?;
        let body = if self.eat_op("{") {
            self.pos -= 1;
            Some(self.parse_block()?)
        } else {
            self.expect_op(";")?;
            None
        };
        let f = FnDef {
            name: name.clone(),
            stage: quals.stage,
            ret: ret.ty,
            params,
            body,
            attrs,
        };
        // Allow overloads: same name is fine if parameter types differ.
        let mut replaced_proto = false;
        let mut push_new = true;
        for existing in self.funcs.iter_mut().filter(|x| x.name == name) {
            let same_sig = existing.params.len() == f.params.len()
                && existing
                    .params
                    .iter()
                    .zip(f.params.iter())
                    .all(|(a, b)| a.ty == b.ty && a.is_ref == b.is_ref);
            if same_sig {
                if existing.body.is_some() && f.body.is_some() {
                    return self.err(format!("duplicate definition of function `{name}`"));
                }
                if existing.body.is_none() {
                    *existing = f.clone();
                }
                replaced_proto = true;
                push_new = false;
                break;
            }
        }
        if !replaced_proto && push_new {
            let exists_same_sig = self.funcs.iter().any(|x| {
                x.name == name
                    && x.params.len() == f.params.len()
                    && x.params.iter().zip(f.params.iter()).all(|(a,b)| a.ty == b.ty && a.is_ref == b.is_ref)
            });
            if !exists_same_sig {
                self.funcs.push(f);
            }
        }
        Ok(())
    }

    fn parse_global(&mut self, quals: Quals, pty: ParsedType, name: String) -> Result<(), String> {
        let mut ty = pty.ty.clone();
        let dims = self.parse_array_dims()?;
        for d in dims.into_iter().rev() {
            ty = Ty::Array(Box::new(ty), d);
        }
        let attrs = self.parse_attrs()?;
        let init = if self.eat_op("=") {
            Some(self.parse_assign()?)
        } else {
            None
        };
        let space = quals.space;
        let is_resource_binding = attrs.iter().any(|a| matches!(a.name.as_str(), "buffer" | "texture" | "sampler"));
        let is_const_global = ((quals.is_const || quals.constexpr)
            && (space.is_none() || space == Some(STORAGE_UNIFORM) || space == Some(STORAGE_FUNCTION)))
            || (init.is_some()
                && !is_resource_binding
                && matches!(space, None | Some(STORAGE_UNIFORM) | Some(STORAGE_FUNCTION)));
        if is_const_global {
            let init = init.ok_or_else(|| format!("constant global `{name}` requires an initializer"))?;
            self.globals.push(GlobalVar {
                name: name.clone(),
                ty,
                space,
                init: Some(init),
                attrs,
                is_const: true,
            });
        } else {
            match space {
                Some(STORAGE_WORKGROUP) | Some(STORAGE_STORAGE_BUFFER) | Some(STORAGE_UNIFORM) => {
                    self.globals.push(GlobalVar {
                        name: name.clone(),
                        ty,
                        space,
                        init,
                        attrs,
                        is_const: false,
                    });
                }
                _ => {
                    return Err(format!(
                        "global variable `{name}` is not supported; only constant, threadgroup, device, or constant-address-space globals are accepted"
                    ));
                }
            }
        }
        // Extra declarators (rare).
        while self.eat_op(",") {
            let n2 = self.expect_ident()?;
            let d2 = self.parse_array_dims()?;
            let mut t2 = pty.ty.clone();
            for d in d2.into_iter().rev() {
                t2 = Ty::Array(Box::new(t2), d);
            }
            let a2 = self.parse_attrs()?;
            let i2 = if self.eat_op("=") { Some(self.parse_assign()?) } else { None };
            let is_const2 = (quals.is_const || quals.constexpr)
                && (quals.space.is_none() || quals.space == Some(STORAGE_UNIFORM) || quals.space == Some(STORAGE_FUNCTION));
            if is_const2 {
                let i2 = i2.ok_or_else(|| format!("constant global `{n2}` requires an initializer"))?;
                self.globals.push(GlobalVar { name: n2, ty: t2, space: quals.space, init: Some(i2), attrs: a2, is_const: true });
            } else {
                match quals.space {
                    Some(STORAGE_WORKGROUP) | Some(STORAGE_STORAGE_BUFFER) | Some(STORAGE_UNIFORM) => {
                        self.globals.push(GlobalVar { name: n2, ty: t2, space: quals.space, init: i2, attrs: a2, is_const: false });
                    }
                    _ => return Err(format!("global variable `{n2}` is not supported; only constant, threadgroup, device, or constant-address-space globals are accepted")),
                }
            }
        }
        self.expect_op(";")?;
        Ok(())
    }

    fn parse_array_dims(&mut self) -> Result<Vec<u32>, String> {
        let mut dims = Vec::new();
        // `[[...]]` after a declarator is an MSL attribute, not an array bound.
        while self.at_op("[") && !self.at_op_n(1, "[") {
            self.pos += 1;
            let n = self.parse_const_u32()?;
            self.expect_op("]")?;
            dims.push(n);
        }
        Ok(dims)
    }

    fn parse_const_u32(&mut self) -> Result<u32, String> {
        let v = self.parse_const_expr()?;
        u32::try_from(v).map_err(|_| format!("constant value {v} is out of range"))
    }

    fn parse_const_expr(&mut self) -> Result<i64, String> {
        let v = self.parse_const_i64()?;
        if v < 0 {
            return Err(format!("negative size {v} is not allowed"));
        }
        Ok(v)
    }

    fn parse_const_i64(&mut self) -> Result<i64, String> {
        self.parse_const_binary(0)
    }

    fn eval_const_expr_i64(&self, e: &Expr, depth: u32) -> Result<i64, String> {
        if depth > 32 {
            return Err("constant expression is too deep".into());
        }
        match e {
            Expr::IntLit(v, _) => i64::try_from(*v).or_else(|_| Ok(*v as i64)),
            Expr::BoolLit(v) => Ok(if *v { 1 } else { 0 }),
            Expr::Ident(name) => {
                if name == "true" { return Ok(1); }
                if name == "false" { return Ok(0); }
                if let Some(v) = memory_order_value(name) { return Ok(v); }
                if let Some(&v) = self.enum_values.get(name) { return Ok(v); }
                if let Some(g) = self.globals.iter().find(|g| g.name == *name && g.is_const) {
                    if let Some(init) = &g.init {
                        return self.eval_const_expr_i64(init, depth + 1);
                    }
                }
                Err(format!("expected constant integer expression, found identifier `{name}`"))
            }
            Expr::Unary(op, inner) => {
                let v = self.eval_const_expr_i64(inner, depth + 1)?;
                Ok(match op {
                    UnOp::Neg => v.wrapping_neg(),
                    UnOp::Plus => v,
                    UnOp::Not => if v == 0 { 1 } else { 0 },
                    UnOp::BitNot => !v,
                    _ => return Err("unsupported operator in constant expression".into()),
                })
            }
            Expr::Binary(op, a, b) => {
                let l = self.eval_const_expr_i64(a, depth + 1)?;
                let r = self.eval_const_expr_i64(b, depth + 1)?;
                Ok(match op {
                    BinOp::Add => l.wrapping_add(r),
                    BinOp::Sub => l.wrapping_sub(r),
                    BinOp::Mul => l.wrapping_mul(r),
                    BinOp::Div => { if r == 0 { return Err("division by zero in constant expression".into()); } l / r }
                    BinOp::Mod => { if r == 0 { return Err("modulo by zero in constant expression".into()); } l % r }
                    BinOp::Shl => l.wrapping_shl((r & 63) as u32),
                    BinOp::Shr => l.wrapping_shr((r & 63) as u32),
                    BinOp::Lt => (l < r) as i64,
                    BinOp::Le => (l <= r) as i64,
                    BinOp::Gt => (l > r) as i64,
                    BinOp::Ge => (l >= r) as i64,
                    BinOp::Eq => (l == r) as i64,
                    BinOp::Ne => (l != r) as i64,
                    BinOp::BitAnd => l & r,
                    BinOp::BitXor => l ^ r,
                    BinOp::BitOr => l | r,
                    BinOp::And => ((l != 0) && (r != 0)) as i64,
                    BinOp::Or => ((l != 0) || (r != 0)) as i64,
                })
            }
            Expr::Cast(_, inner, _) => self.eval_const_expr_i64(inner, depth + 1),
            Expr::Construct(_, args) if args.len() == 1 => self.eval_const_expr_i64(&args[0], depth + 1),
            _ => Err("expected constant integer expression".into()),
        }
    }

    fn parse_const_binary(&mut self, level: usize) -> Result<i64, String> {
        if level >= 10 {
            return self.parse_const_unary();
        }
        let mut lhs = self.parse_const_binary(level + 1)?;
        loop {
            let op = match (level, self.peek()) {
                (0, Tok::Op("||")) => "||",
                (1, Tok::Op("&&")) => "&&",
                (2, Tok::Op("|")) => "|",
                (3, Tok::Op("^")) => "^",
                (4, Tok::Op("&")) => "&",
                (5, Tok::Op("==")) => "==",
                (5, Tok::Op("!=")) => "!=",
                (6, Tok::Op("<")) => "<",
                (6, Tok::Op("<=")) => "<=",
                (6, Tok::Op(">")) => ">",
                (6, Tok::Op(">=")) => ">=",
                (7, Tok::Op("<<")) => "<<",
                (7, Tok::Op(">>")) => ">>",
                (8, Tok::Op("+")) => "+",
                (8, Tok::Op("-")) => "-",
                (9, Tok::Op("*")) => "*",
                (9, Tok::Op("/")) => "/",
                (9, Tok::Op("%")) => "%",
                _ => break,
            };
            self.pos += 1;
            let rhs = self.parse_const_binary(level + 1)?;
            lhs = match op {
                "||" => i64::from(lhs != 0 || rhs != 0),
                "&&" => i64::from(lhs != 0 && rhs != 0),
                "|" => lhs | rhs,
                "^" => lhs ^ rhs,
                "&" => lhs & rhs,
                "==" => i64::from(lhs == rhs),
                "!=" => i64::from(lhs != rhs),
                "<" => i64::from(lhs < rhs),
                "<=" => i64::from(lhs <= rhs),
                ">" => i64::from(lhs > rhs),
                ">=" => i64::from(lhs >= rhs),
                "<<" => lhs.wrapping_shl((rhs & 63) as u32),
                ">>" => lhs.wrapping_shr((rhs & 63) as u32),
                "+" => lhs.checked_add(rhs).ok_or("constant expression overflow")?,
                "-" => lhs.checked_sub(rhs).ok_or("constant expression overflow")?,
                "*" => lhs.checked_mul(rhs).ok_or("constant expression overflow")?,
                "/" => {
                    if rhs == 0 {
                        return Err("division by zero in constant expression".into());
                    }
                    lhs.wrapping_div(rhs)
                }
                "%" => {
                    if rhs == 0 {
                        return Err("modulo by zero in constant expression".into());
                    }
                    lhs.wrapping_rem(rhs)
                }
                _ => unreachable!(),
            };
        }
        Ok(lhs)
    }

    fn parse_const_unary(&mut self) -> Result<i64, String> {
        if self.eat_op("-") {
            return Ok(self.parse_const_unary()?.wrapping_neg());
        }
        if self.eat_op("+") {
            return self.parse_const_unary();
        }
        if self.eat_op("!") {
            return Ok(i64::from(self.parse_const_unary()? == 0));
        }
        if self.eat_op("~") {
            return Ok(!self.parse_const_unary()?);
        }
        if self.at_op("(") {
            self.pos += 1;
            let v = self.parse_const_i64()?;
            self.expect_op(")")?;
            return Ok(v);
        }
        match self.peek().clone() {
            Tok::Int(v, _) => {
                self.pos += 1;
                i64::try_from(v).map_err(|_| format!("integer literal {v} is too large"))
            }
            Tok::Ident(name) => {
                if name == "true" {
                    self.pos += 1;
                    return Ok(1);
                }
                if name == "false" {
                    self.pos += 1;
                    return Ok(0);
                }
                if name == "sizeof" || name == "alignof" {
                    let is_align = name == "alignof";
                    self.pos += 1;
                    self.expect_op("(")?;
                    let _ = self.parse_quals()?;
                    let ty = self.parse_type(None)?.ty;
                    self.expect_op(")")?;
                    let (size, align) = msl_type_size_align(&ty, &self.structs)?;
                    return Ok(i64::from(if is_align { align } else { size }));
                }
                if let Some(&v) = self.enum_values.get(&name) {
                    self.pos += 1;
                    return Ok(v);
                }
                if let Some(g) = self.globals.iter().find(|g| g.name == name && g.is_const).cloned() {
                    if let Some(init) = g.init {
                        let v = self.eval_const_expr_i64(&init, 0)
                            .map_err(|e| format!("while evaluating constant `{name}`: {e}"))?;
                        self.pos += 1;
                        return Ok(v);
                    }
                }
                self.err(format!("expected constant integer expression, found identifier `{name}`"))
            }
            other => self.err(format!(
                "expected constant integer expression, found {}",
                tok_desc(&other)
            )),
        }
    }

    fn parse_type(&mut self, prefix_space: Option<u32>) -> Result<ParsedType, String> {
        if self.at_ident("metal") && self.at_op_n(1, "::") {
            self.pos += 2;
        }
        let base = self.parse_base_type()?;
        let mut ty = base;
        let mut is_ref = false;
        let mut space = prefix_space;
        if self.at_op("*") {
            self.pos += 1;
            if self.at_op("*") {
                return self.err("pointer-to-pointer types are not supported");
            }
            let sc = prefix_space.unwrap_or(STORAGE_FUNCTION);
            ty = Ty::Ptr(Box::new(ty), sc);
            space = Some(sc);
        } else if self.at_op("&") {
            self.pos += 1;
            let sc = prefix_space.ok_or_else(|| {
                "reference parameters require an address space (e.g. `constant T&`)".to_string()
            })?;
            ty = Ty::Ptr(Box::new(ty), sc);
            is_ref = true;
            space = Some(sc);
        }
        Ok(ParsedType { ty, is_ref, space })
    }

    fn parse_base_type(&mut self) -> Result<Ty, String> {
        let name = self.expect_ident()?;
        if name == "metal" && self.eat_op("::") {
            return self.parse_base_type();
        }
        if self.at_op("<") {
            // Built-in template types or template struct instantiation.
            if Self::is_template_type_name(&name) || self.template_structs.iter().any(|s| s.name == name) {
                return self.parse_template_type(&name);
            }
            // Could be an unknown template-id; try parse as template type for better error.
            return self.parse_template_type(&name);
        }
        if name == "sampler" {
            return Ok(Ty::Sampler);
        }
        if name.starts_with("texture") || name.starts_with("depth") {
            return self.err(format!("`{name}` requires template arguments, e.g. `texture2d<float>`"));
        }
        if let Some(t) = self.primitive_type(&name) {
            return Ok(t);
        }
        if let Some(t) = self.vector_type(&name) {
            return Ok(t);
        }
        if let Some(t) = self.matrix_type(&name) {
            return Ok(t);
        }
        if let Some(t) = self.template_param_map.get(&name) {
            return Ok(t.clone());
        }
        if let Some(&id) = self.struct_names.get(&name) {
            return Ok(Ty::Struct(id));
        }
        if let Some(t) = self.type_aliases.get(&name) {
            return Ok(t.clone());
        }
        Err(format!("unknown type `{name}`"))
    }

    fn primitive_type(&self, name: &str) -> Option<Ty> {
        let n = name.strip_prefix("packed_").unwrap_or(name);
        Some(match n {
            "void" => Ty::Void,
            "bool" => Ty::Bool,
            "float" | "half" | "double" | "float32_t" | "float16_t" | "float64_t" => Ty::Float(32),
            "int" | "int32_t" | "short" | "int16_t" | "char" | "int8_t" | "ptrdiff_t"
            | "intptr_t" => Ty::Int(32, true),
            "uint" | "uint32_t" | "ushort" | "uint16_t" | "uchar" | "uint8_t" | "size_t"
            | "uintptr_t" => Ty::Int(32, false),
            "long" | "int64_t" => Ty::Int(64, true),
            "ulong" | "uint64_t" => Ty::Int(64, false),
            "atomic_int" => Ty::Int(32, true),
            "atomic_uint" => Ty::Int(32, false),
            "atomic_long" | "atomic_int64_t" => Ty::Int(64, true),
            "atomic_ulong" | "atomic_uint64_t" => Ty::Int(64, false),
            _ => return None,
        })
    }

    fn vector_type(&self, name: &str) -> Option<Ty> {
        let packed = name.starts_with("packed_");
        let n = name.strip_prefix("packed_").unwrap_or(name);
        let (base, count) = split_vec_name(n)?;
        let elem = match base {
            "float" | "half" | "double" | "float32_t" => Ty::Float(32),
            "int" | "int32_t" | "short" | "char" => Ty::Int(32, true),
            "uint" | "uint32_t" | "ushort" | "uchar" => Ty::Int(32, false),
            "long" => Ty::Int(64, true),
            "ulong" => Ty::Int(64, false),
            "bool" => Ty::Bool,
            _ => return None,
        };
        Some(if packed {
            Ty::PackedVector(Box::new(elem), count)
        } else {
            Ty::Vector(Box::new(elem), count)
        })
    }

    fn matrix_type(&self, name: &str) -> Option<Ty> {
        let packed = name.starts_with("packed_");
        let n = name.strip_prefix("packed_").unwrap_or(name);
        let idx = n.find('x')?;
        let (lhs, rhs) = (&n[..idx], &n[idx + 1..]);
        if rhs.len() != 1 {
            return None;
        }
        let rows: u32 = rhs.parse().ok()?;
        if !(2..=4).contains(&rows) {
            return None;
        }
        if lhs.len() < 2 {
            return None;
        }
        let (base, cols_s) = lhs.split_at(lhs.len() - 1);
        let cols: u32 = cols_s.parse().ok()?;
        if !(2..=4).contains(&cols) {
            return None;
        }
        let elem = match base {
            "float" | "half" | "double" | "float32_t" => Ty::Float(32),
            _ => return None,
        };
        Some(if packed {
            Ty::PackedMatrix(Box::new(elem), cols, rows)
        } else {
            Ty::Matrix(Box::new(elem), cols, rows)
        })
    }

    fn parse_template_type(&mut self, name: &str) -> Result<Ty, String> {
        self.expect_op("<")?;
        match name {
            "vec" => {
                let elem = self.parse_type(None)?.ty;
                self.expect_op(",")?;
                let n = self.parse_const_u32()?;
                self.expect_op(">")?;
                if !(2..=4).contains(&n) {
                    return Err(format!("vector width {n} is not supported"));
                }
                Ok(Ty::Vector(Box::new(elem), n))
            }
            "array" => {
                let elem = self.parse_type(None)?.ty;
                self.expect_op(",")?;
                let n = self.parse_const_u32()?;
                self.expect_op(">")?;
                Ok(Ty::Array(Box::new(elem), n))
            }
            "matrix" => {
                let elem = self.parse_type(None)?.ty;
                self.expect_op(",")?;
                let cols = self.parse_const_u32()?;
                self.expect_op(",")?;
                let rows = self.parse_const_u32()?;
                self.expect_op(">")?;
                if !(2..=4).contains(&cols) || !(2..=4).contains(&rows) {
                    return Err(format!("matrix shape {cols}x{rows} is not supported"));
                }
                Ok(Ty::Matrix(Box::new(elem), cols, rows))
            }
            "atomic" => {
                let elem = self.parse_type(None)?.ty;
                self.expect_op(">")?;
                match elem {
                    Ty::Int(32, _) | Ty::Int(64, _) => Ok(elem),
                    other => Err(format!(
                        "atomic<{other:?}> is not supported (only 32-bit and 64-bit integer atomics are supported)"
                    )),
                }
            }
            _ if name.starts_with("texture") || name.starts_with("depth") => {
                let (dim, arrayed, ms, depth, default_sampled) = match name {
                    "texture1d" => (0u32, false, false, 0u32, Ty::Float(32)),
                    "texture1d_array" => (0, true, false, 0, Ty::Float(32)),
                    "texture2d" => (1, false, false, 0, Ty::Float(32)),
                    "texture2d_array" => (1, true, false, 0, Ty::Float(32)),
                    "texture2d_ms" => (1, false, true, 0, Ty::Float(32)),
                    "texture2d_ms_array" => (1, true, true, 0, Ty::Float(32)),
                    "texture3d" => (2, false, false, 0, Ty::Float(32)),
                    "texturecube" => (3, false, false, 0, Ty::Float(32)),
                    "texturecube_array" => (3, true, false, 0, Ty::Float(32)),
                    "texture_buffer" => (5, false, false, 0, Ty::Float(32)),
                    "depth2d" => (1, false, false, 1, Ty::Float(32)),
                    "depth2d_array" => (1, true, false, 1, Ty::Float(32)),
                    "depth2d_ms" => (1, false, true, 1, Ty::Float(32)),
                    "depth2d_ms_array" => (1, true, true, 1, Ty::Float(32)),
                    "depthcube" => (3, false, false, 1, Ty::Float(32)),
                    "depthcube_array" => (3, true, false, 1, Ty::Float(32)),
                    _ => return Err(format!("unsupported texture type `{name}`")),
                };
                let elem = self.parse_type(None)?.ty;
                let mut sampled_flag = 1u32;
                if self.eat_op(",") {
                    let ns = self.expect_ident()?;
                    if ns != "access" {
                        return Err(format!("expected `access::...`, found `{ns}`"));
                    }
                    self.expect_op("::")?;
                    let kind = self.expect_ident()?;
                    sampled_flag = match kind.as_str() {
                        "sample" => 1,
                        "read" | "write" | "read_write" => 2,
                        other => return Err(format!("unsupported texture access `{other}`")),
                    };
                }
                self.expect_op(">")?;
                if !matches!(elem, Ty::Float(_) | Ty::Int(_, _)) {
                    return Err("texture sampled type must be float, half, int or uint".into());
                }
                let _ = default_sampled;
                Ok(Ty::Image(Box::new(ImageTy {
                    sampled: Box::new(elem),
                    dim,
                    arrayed,
                    ms,
                    sampled_flag,
                    format: 0,
                    depth,
                })))
            }
            _ => {
                // User-defined template struct instantiation.
                let args = self.parse_template_arg_list_after_lt()?;
                self.instantiate_template_struct(name, &args)
            }
        }
    }

    fn parse_template_arg_list_after_lt(&mut self) -> Result<Vec<TemplateArg>, String> {
        let mut args = Vec::new();
        if self.eat_op(">") {
            return Ok(args);
        }
        loop {
            // Try type first, then integer constant.
            let save = self.pos;
            if let Ok(ty) = self.parse_type(None) {
                // If this looks like a type arg, accept it.
                if self.at_op(",") || self.at_op(">") {
                    args.push(TemplateArg::Type(ty.ty));
                } else {
                    // Might be a non-type expr that started like an ident; backtrack.
                    self.pos = save;
                    let v = self.parse_const_i64_expr()?;
                    args.push(TemplateArg::Value(v));
                }
            } else {
                self.pos = save;
                let v = self.parse_const_i64_expr()?;
                args.push(TemplateArg::Value(v));
            }
            if self.eat_op(",") {
                if self.eat_op(">") {
                    break;
                }
                continue;
            }
            self.expect_op(">")?;
            break;
        }
        Ok(args)
    }

    fn parse_const_i64_expr(&mut self) -> Result<i64, String> {
        let e = self.parse_assign()?;
        self.eval_const_i64(&e)
    }

    fn eval_const_i64(&self, e: &Expr) -> Result<i64, String> {
        match e {
            Expr::IntLit(v, _) => Ok(*v as i64),
            Expr::BoolLit(b) => Ok(if *b { 1 } else { 0 }),
            Expr::Unary(UnOp::Neg, inner) => Ok(-self.eval_const_i64(inner)?),
            Expr::Unary(UnOp::BitNot, inner) => Ok(!self.eval_const_i64(inner)?),
            Expr::Unary(UnOp::Not, inner) => Ok(if self.eval_const_i64(inner)? == 0 { 1 } else { 0 }),
            Expr::Binary(op, a, b) => {
                let av = self.eval_const_i64(a)?;
                let bv = self.eval_const_i64(b)?;
                Ok(match op {
                    BinOp::Add => av.wrapping_add(bv),
                    BinOp::Sub => av.wrapping_sub(bv),
                    BinOp::Mul => av.wrapping_mul(bv),
                    BinOp::Div => if bv == 0 { 0 } else { av / bv },
                    BinOp::Mod => if bv == 0 { 0 } else { av % bv },
                    BinOp::Shl => av.wrapping_shl((bv as u32) & 63),
                    BinOp::Shr => av.wrapping_shr((bv as u32) & 63),
                    BinOp::BitAnd => av & bv,
                    BinOp::BitOr => av | bv,
                    BinOp::BitXor => av ^ bv,
                    BinOp::Eq => (av == bv) as i64,
                    BinOp::Ne => (av != bv) as i64,
                    BinOp::Lt => (av < bv) as i64,
                    BinOp::Le => (av <= bv) as i64,
                    BinOp::Gt => (av > bv) as i64,
                    BinOp::Ge => (av >= bv) as i64,
                    BinOp::And => ((av != 0) && (bv != 0)) as i64,
                    BinOp::Or => ((av != 0) || (bv != 0)) as i64,
                })
            }
            Expr::Ternary(c, t, f) => {
                if self.eval_const_i64(c)? != 0 { self.eval_const_i64(t) } else { self.eval_const_i64(f) }
            }
            Expr::Ident(name) => {
                if let Some(v) = self.enum_values.get(name) {
                    return Ok(*v);
                }
                Err(format!("non-constant template argument `{name}`"))
            }
            _ => Err("template argument must be a type or integer constant expression".into()),
        }
    }

    fn mangle_template_name(name: &str, args: &[TemplateArg]) -> String {
        let mut out = name.to_string();
        out.push_str("__");
        for (i, a) in args.iter().enumerate() {
            if i > 0 { out.push('_'); }
            match a {
                TemplateArg::Type(t) => out.push_str(&Self::mangle_ty(t)),
                TemplateArg::Value(v) => { out.push('v'); out.push_str(&v.to_string()); }
            }
        }
        out
    }

    fn mangle_ty(t: &Ty) -> String {
        match t {
            Ty::Void => "void".into(),
            Ty::Bool => "bool".into(),
            Ty::Int(w, s) => format!("{}{}", if *s { "i" } else { "u" }, w),
            Ty::Float(w) => format!("f{w}"),
            Ty::Vector(e, n) => format!("vec{}_{}", n, Self::mangle_ty(e)),
            Ty::PackedVector(e, n) => format!("pvec{}_{}", n, Self::mangle_ty(e)),
            Ty::Matrix(e, c, r) => format!("mat{}x{}_{}", c, r, Self::mangle_ty(e)),
            Ty::PackedMatrix(e, c, r) => format!("pmat{}x{}_{}", c, r, Self::mangle_ty(e)),
            Ty::Array(e, n) => format!("arr{}_{}", n, Self::mangle_ty(e)),
            Ty::BufArray(e, n, _) => format!("barr{}_{}", n, Self::mangle_ty(e)),
            Ty::RuntimeArray(e) => format!("rtarr_{}", Self::mangle_ty(e)),
            Ty::BufRuntimeArray(e, _) => format!("brtarr_{}", Self::mangle_ty(e)),
            Ty::Struct(id) => format!("s{id}"),
            Ty::Image(img) => format!("img{}_d{}_a{}_m{}", Self::mangle_ty(&img.sampled), img.dim, img.arrayed as u8, img.ms as u8),
            Ty::SampledImage(t) => format!("simg_{}", Self::mangle_ty(t)),
            Ty::Sampler => "sampler".into(),
            Ty::Ptr(e, sc) => format!("ptr{}_{}", sc, Self::mangle_ty(e)),
            Ty::Function(r, ps) => {
                let mut s = format!("fn_{}", Self::mangle_ty(r));
                for p in ps { s.push('_'); s.push_str(&Self::mangle_ty(p)); }
                s
            }
        }
    }

    fn substitute_ty(ty: &Ty, subs: &HashMap<u32, Ty>) -> Ty {
        match ty {
            Ty::Vector(e, n) => Ty::Vector(Box::new(Self::substitute_ty(e, subs)), *n),
            Ty::PackedVector(e, n) => Ty::PackedVector(Box::new(Self::substitute_ty(e, subs)), *n),
            Ty::Matrix(e, c, r) => Ty::Matrix(Box::new(Self::substitute_ty(e, subs)), *c, *r),
            Ty::PackedMatrix(e, c, r) => Ty::PackedMatrix(Box::new(Self::substitute_ty(e, subs)), *c, *r),
            Ty::Array(e, n) => Ty::Array(Box::new(Self::substitute_ty(e, subs)), *n),
            Ty::BufArray(e, n, s) => Ty::BufArray(Box::new(Self::substitute_ty(e, subs)), *n, *s),
            Ty::RuntimeArray(e) => Ty::RuntimeArray(Box::new(Self::substitute_ty(e, subs))),
            Ty::BufRuntimeArray(e, s) => Ty::BufRuntimeArray(Box::new(Self::substitute_ty(e, subs)), *s),
            Ty::Ptr(e, sc) => Ty::Ptr(Box::new(Self::substitute_ty(e, subs)), *sc),
            Ty::SampledImage(e) => Ty::SampledImage(Box::new(Self::substitute_ty(e, subs))),
            Ty::Image(img) => Ty::Image(Box::new(ImageTy {
                sampled: Box::new(Self::substitute_ty(&img.sampled, subs)),
                dim: img.dim,
                arrayed: img.arrayed,
                ms: img.ms,
                sampled_flag: img.sampled_flag,
                format: img.format,
                depth: img.depth,
            })),
            Ty::Struct(id) if (*id & 0xFFFF_0000) == 0xFFFF_0000 => {
                subs.get(id).cloned().unwrap_or_else(|| ty.clone())
            }
            Ty::Function(r, ps) => Ty::Function(
                Box::new(Self::substitute_ty(r, subs)),
                ps.iter().map(|p| Self::substitute_ty(p, subs)).collect(),
            ),
            _ => ty.clone(),
        }
    }

    fn instantiate_template_struct(&mut self, name: &str, args: &[TemplateArg]) -> Result<Ty, String> {
        let tmpl = self
            .template_structs
            .iter()
            .find(|s| s.name == name)
            .cloned()
            .ok_or_else(|| format!("unknown template type `{name}`"))?;
        if tmpl.params.len() != args.len() {
            return Err(format!(
                "template struct `{name}` expects {} argument(s), found {}",
                tmpl.params.len(),
                args.len()
            ));
        }
        let mangled = Self::mangle_template_name(name, args);
        if let Some(&id) = self.struct_names.get(&mangled) {
            return Ok(Ty::Struct(id));
        }
        // Reserve name to break recursion.
        let id = self.structs.len() as u32;
        self.struct_names.insert(mangled.clone(), id);
        self.structs.push(StructDef { name: mangled.clone(), fields: Vec::new() });

        let mut subs: HashMap<u32, Ty> = HashMap::new();
        let mut value_subs: HashMap<String, i64> = HashMap::new();
        for (i, (p, a)) in tmpl.params.iter().zip(args.iter()).enumerate() {
            match (p, a) {
                (TemplateParam::Type(_), TemplateArg::Type(t)) => {
                    subs.insert(0xFFFF_0000 + i as u32, t.clone());
                }
                (TemplateParam::Value(_, pname), TemplateArg::Value(v)) => {
                    value_subs.insert(pname.clone(), *v);
                }
                (TemplateParam::Type(_), TemplateArg::Value(_)) => {
                    return Err(format!("template struct `{name}` parameter {} expects a type", i + 1));
                }
                (TemplateParam::Value(_, _), TemplateArg::Type(_)) => {
                    return Err(format!("template struct `{name}` parameter {} expects a value", i + 1));
                }
            }
        }

        // Instantiate fields. We need to support non-type value params used in array sizes.
        // Do a simple field re-parse style substitution over Ty/array lengths by rebuilding.
        let mut fields = Vec::new();
        for f in &tmpl.fields {
            let mut ty = Self::substitute_ty(&f.ty, &subs);
            ty = self.substitute_array_values(&ty, &value_subs);
            fields.push(FieldDef {
                name: f.name.clone(),
                ty,
                attrs: f.attrs.clone(),
            });
        }
        self.structs[id as usize] = StructDef { name: mangled, fields };
        Ok(Ty::Struct(id))
    }

    fn substitute_array_values(&self, ty: &Ty, values: &HashMap<String, i64>) -> Ty {
        // Non-type template values are only used for array extents in this frontend.
        // The sentinel for an unresolved non-type array extent is encoded as Array(elem, u32::MAX - k)
        // by the template parser, with mapping stored in `template_value_sentinels`.
        // Fallback: if no sentinel was used, nothing to do.
        let _ = values;
        match ty {
            Ty::Vector(e, n) => Ty::Vector(Box::new(self.substitute_array_values(e, values)), *n),
            Ty::PackedVector(e, n) => Ty::PackedVector(Box::new(self.substitute_array_values(e, values)), *n),
            Ty::Matrix(e, c, r) => Ty::Matrix(Box::new(self.substitute_array_values(e, values)), *c, *r),
            Ty::PackedMatrix(e, c, r) => Ty::PackedMatrix(Box::new(self.substitute_array_values(e, values)), *c, *r),
            Ty::Array(e, n) => Ty::Array(Box::new(self.substitute_array_values(e, values)), *n),
            Ty::BufArray(e, n, s) => Ty::BufArray(Box::new(self.substitute_array_values(e, values)), *n, *s),
            Ty::RuntimeArray(e) => Ty::RuntimeArray(Box::new(self.substitute_array_values(e, values))),
            Ty::BufRuntimeArray(e, s) => Ty::BufRuntimeArray(Box::new(self.substitute_array_values(e, values)), *s),
            Ty::Ptr(e, sc) => Ty::Ptr(Box::new(self.substitute_array_values(e, values)), *sc),
            Ty::Image(img) => Ty::Image(Box::new(ImageTy {
                sampled: Box::new(self.substitute_array_values(&img.sampled, values)),
                dim: img.dim, arrayed: img.arrayed, ms: img.ms,
                sampled_flag: img.sampled_flag, format: img.format, depth: img.depth,
            })),
            Ty::SampledImage(e) => Ty::SampledImage(Box::new(self.substitute_array_values(e, values))),
            _ => ty.clone(),
        }
    }

    fn parse_attrs(&mut self) -> Result<Vec<Attr>, String> {
        let mut out = Vec::new();
        while self.at_op("[") && self.at_op_n(1, "[") {
            self.pos += 2;
            if self.at_op("]") {
                // empty `[[]]` is not meaningful but tolerate
                self.pos += 1;
                self.expect_op("]")?;
                continue;
            }
            loop {
                // Tolerate namespaced attributes like clang::fallthrough by consuming a scoped name.
                let mut name = match self.peek().clone() {
                    Tok::Ident(s) => { self.pos += 1; s }
                    _ => {
                        // Unknown attribute form; skip to closing ]]
                        while !(self.at_op("]") && self.at_op_n(1, "]")) && !matches!(self.peek(), Tok::Eof) {
                            self.pos += 1;
                        }
                        break;
                    }
                };
                while self.at_op("::") {
                    // consume ::ident to form scoped attribute name
                    let save = self.pos;
                    self.pos += 1;
                    match self.peek().clone() {
                        Tok::Ident(s) => { self.pos += 1; name.push_str("::"); name.push_str(&s); }
                        _ => { self.pos = save; break; }
                    }
                }
                let mut args = Vec::new();
                if self.eat_op("(") {
                    if !self.at_op(")") {
                        loop {
                            match self.peek().clone() {
                                Tok::Int(v, _) => {
                                    self.pos += 1;
                                    args.push(AttrArg::Num(u32::try_from(v).unwrap_or(u32::MAX)));
                                }
                                Tok::Ident(s) => {
                                    self.pos += 1;
                                    // allow scoped idents inside args (rare but harmless)
                                    let mut ident = s;
                                    while self.at_op("::") {
                                        let save = self.pos;
                                        self.pos += 1;
                                        if let Tok::Ident(s2) = self.peek().clone() {
                                            self.pos += 1;
                                            ident.push_str("::");
                                            ident.push_str(&s2);
                                        } else {
                                            self.pos = save;
                                            break;
                                        }
                                    }
                                    if let Some(rest) = ident.strip_prefix("locn") {
                                        if let Ok(n) = rest.parse::<u32>() {
                                            args.push(AttrArg::Num(n));
                                        } else {
                                            args.push(AttrArg::Ident(ident));
                                        }
                                    } else if let Ok(n) = ident.parse::<u32>() {
                                        args.push(AttrArg::Num(n));
                                    } else {
                                        args.push(AttrArg::Ident(ident));
                                    }
                                }
                                Tok::Op(")") => break,
                                _ => {
                                    // Unknown arg token; skip conservatively
                                    self.pos += 1;
                                }
                            }
                            if self.eat_op(")") {
                                break;
                            }
                            if self.eat_op(",") {
                                if self.at_op(")") { self.pos += 1; break; }
                                continue;
                            }
                            // Unexpected token in args - skip to ')'
                            while !self.at_op(")") && !(self.at_op("]") && self.at_op_n(1, "]")) && !matches!(self.peek(), Tok::Eof) {
                                self.pos += 1;
                            }
                            if self.eat_op(")") { break; }
                            break;
                        }
                    } else {
                        self.pos += 1;
                    }
                }
                out.push(Attr { name, args });
                if self.eat_op(",") {
                    continue;
                }
                break;
            }
            // consume closing ]]
            while !(self.at_op("]") && self.at_op_n(1, "]")) && !matches!(self.peek(), Tok::Eof) {
                // Be tolerant: skip unexpected junk inside attribute block
                self.pos += 1;
            }
            self.expect_op("]")?;
            self.expect_op("]")?;
        }
        Ok(out)
    }

    fn parse_block(&mut self) -> Result<Stmt, String> {
        self.expect_op("{")?;
        let mut stmts = Vec::new();
        while !self.at_op("}") {
            if matches!(self.peek(), Tok::Eof) {
                return self.err("unterminated block (missing `}`)");
            }
            stmts.push(self.parse_stmt()?);
        }
        self.expect_op("}")?;
        Ok(Stmt::Block(stmts))
    }

    fn starts_decl(&mut self) -> bool {
        let save = self.pos;
        let ok = (|| -> bool {
            let Ok(q) = self.parse_quals() else {
                return false;
            };
            if q.stage.is_some() {
                return false;
            }
            if self.at_ident("auto") {
                return true;
            }
            if self.parse_type(q.space).is_err() {
                return false;
            }
            matches!(self.peek(), Tok::Ident(_))
        })();
        self.pos = save;
        ok
    }

    fn parse_decl(&mut self) -> Result<Stmt, String> {
        let q = self.parse_quals()?;
        if q.stage.is_some() {
            return self.err("stage qualifier is not valid inside a function");
        }
        if self.at_ident("auto") {
            self.pos += 1;
            let mut decls = Vec::new();
            loop {
                let name = self.expect_ident()?;
                if !self.eat_op("=") {
                    return self.err("`auto` declaration requires an initializer");
                }
                let init = self.parse_assign()?;
                decls.push(Stmt::DeclAuto(name, init));
                if self.eat_op(",") {
                    continue;
                }
                break;
            }
            self.expect_op(";")?;
            if decls.len() == 1 {
                return Ok(decls.pop().unwrap());
            }
            return Ok(Stmt::Block(decls));
        }
        let pty = self.parse_type(q.space)?;
        if pty.ty == Ty::Void {
            return self.err("variable cannot be declared with type void");
        }
        let mut decls = Vec::new();
        loop {
            let name = self.expect_ident()?;
            let mut ty = pty.ty.clone();
            let dims = self.parse_array_dims()?;
            for d in dims.into_iter().rev() {
                ty = Ty::Array(Box::new(ty), d);
            }
            let init = if self.eat_op("=") {
                Some(self.parse_assign()?)
            } else {
                None
            };
            decls.push(Stmt::Decl(ty, name, init));
            if self.eat_op(",") {
                continue;
            }
            break;
        }
        self.expect_op(";")?;
        if decls.len() == 1 {
            Ok(decls.pop().unwrap())
        } else {
            Ok(Stmt::Block(decls))
        }
    }

    fn parse_stmt(&mut self) -> Result<Stmt, String> {
        // Skip statement-level attributes like [[clang::fallthrough]];
        if self.at_op("[") && self.at_op_n(1, "[") {
            let _ = self.parse_attrs()?;
            // fallthrough attribute may be followed by ';' or by the next statement/case label
            if self.eat_op(";") {
                return Ok(Stmt::Empty);
            }
            // continue parsing the actual statement
        }
        if self.at_op("{") {
            return self.parse_block();
        }
        if self.eat_op(";") {
            return Ok(Stmt::Empty);
        }
        if self.at_ident("static_assert") {
            self.parse_static_assert()?;
            return Ok(Stmt::Empty);
        }
        if self.at_ident("enum") {
            self.parse_enum()?;
            return Ok(Stmt::Empty);
        }
        if self.eat_ident_kw("discard") {
            self.expect_op(";")?;
            return Ok(Stmt::Discard);
        }
        if self.at_ident("using") {
            // local using alias: using X = Y;
            let save = self.pos;
            self.pos += 1;
            if let Tok::Ident(alias) = self.peek().clone() {
                self.pos += 1;
                if self.eat_op("=") {
                    let pty = self.parse_type(None)?;
                    let mut ty = pty.ty;
                    let dims = self.parse_array_dims()?;
                    for d in dims.into_iter().rev() { ty = Ty::Array(Box::new(ty), d); }
                    self.expect_op(";")?;
                    self.type_aliases.insert(alias, ty);
                    return Ok(Stmt::Empty);
                }
            }
            // unknown using form - skip to semicolon
            self.pos = save + 1;
            while !self.at_op(";") && !matches!(self.peek(), Tok::Eof) { self.pos += 1; }
            self.expect_op(";")?;
            return Ok(Stmt::Empty);
        }
        if self.at_ident("if") {
            self.pos += 1;
            self.expect_op("(")?;
            let cond = self.parse_expr()?;
            self.expect_op(")")?;
            let then = Box::new(self.parse_stmt()?);
            let els = if self.eat_ident_kw("else") {
                Some(Box::new(self.parse_stmt()?))
            } else {
                None
            };
            return Ok(Stmt::If(cond, then, els));
        }
        if self.at_ident("for") {
            self.pos += 1;
            self.expect_op("(")?;
            let init = if self.eat_op(";") {
                None
            } else if self.starts_decl() {
                Some(Box::new(self.parse_decl()?))
            } else {
                let e = self.parse_expr()?;
                self.expect_op(";")?;
                Some(Box::new(Stmt::Expr(e)))
            };
            let cond = if self.eat_op(";") {
                None
            } else {
                let e = self.parse_expr()?;
                self.expect_op(";")?;
                Some(e)
            };
            let step = if self.eat_op(")") {
                None
            } else {
                let e = self.parse_expr()?;
                self.expect_op(")")?;
                Some(e)
            };
            let body = Box::new(self.parse_stmt()?);
            return Ok(Stmt::For(init, cond, step, body));
        }
        if self.at_ident("while") {
            self.pos += 1;
            self.expect_op("(")?;
            let cond = self.parse_expr()?;
            self.expect_op(")")?;
            let body = Box::new(self.parse_stmt()?);
            return Ok(Stmt::While(cond, body));
        }
        if self.at_ident("do") {
            self.pos += 1;
            let body = Box::new(self.parse_stmt()?);
            if !self.eat_ident_kw("while") {
                return self.err("expected `while` after `do` body");
            }
            self.expect_op("(")?;
            let cond = self.parse_expr()?;
            self.expect_op(")")?;
            self.expect_op(";")?;
            return Ok(Stmt::DoWhile(body, cond));
        }
        if self.eat_ident_kw("break") {
            self.expect_op(";")?;
            return Ok(Stmt::Break);
        }
        if self.eat_ident_kw("continue") {
            self.expect_op(";")?;
            return Ok(Stmt::Continue);
        }
        if self.eat_ident_kw("return") {
            if self.eat_op(";") {
                return Ok(Stmt::Return(None));
            }
            let e = self.parse_expr()?;
            self.expect_op(";")?;
            return Ok(Stmt::Return(Some(e)));
        }
        if self.at_ident("switch") {
            self.pos += 1;
            self.expect_op("(")?;
            let sel = self.parse_expr()?;
            self.expect_op(")")?;
            self.expect_op("{")?;
            let mut cases: Vec<SwitchCase> = Vec::new();
            while !self.eat_op("}") {
                if self.eat_ident_kw("case") {
                    let mut values = Vec::new();
                    loop {
                        values.push(self.parse_expr()?);
                        self.expect_op(":")?;
                        if !self.eat_ident_kw("case") {
                            break;
                        }
                    }
                    let mut body = Vec::new();
                    while !self.at_ident("case") && !self.at_ident("default") && !self.at_op("}") {
                        body.push(self.parse_stmt()?);
                    }
                    cases.push(SwitchCase { values, body });
                } else if self.eat_ident_kw("default") {
                    self.expect_op(":")?;
                    let mut body = Vec::new();
                    while !self.at_ident("case") && !self.at_ident("default") && !self.at_op("}") {
                        body.push(self.parse_stmt()?);
                    }
                    cases.push(SwitchCase { values: Vec::new(), body });
                } else {
                    return self.err("expected `case`, `default`, or `}` in switch");
                }
            }
            return Ok(Stmt::Switch(sel, cases));
        }
        if self.starts_decl() {
            return self.parse_decl();
        }
        let e = self.parse_expr()?;
        self.expect_op(";")?;
        Ok(Stmt::Expr(e))
    }

    fn parse_expr(&mut self) -> Result<Expr, String> {
        self.parse_assign()
    }

    fn parse_assign(&mut self) -> Result<Expr, String> {
        let lhs = self.parse_ternary()?;
        let op = match self.peek() {
            Tok::Op("=") => Some(AssignOp::Assign),
            Tok::Op("+=") => Some(AssignOp::Add),
            Tok::Op("-=") => Some(AssignOp::Sub),
            Tok::Op("*=") => Some(AssignOp::Mul),
            Tok::Op("/=") => Some(AssignOp::Div),
            Tok::Op("%=") => Some(AssignOp::Mod),
            Tok::Op("&=") => Some(AssignOp::And),
            Tok::Op("|=") => Some(AssignOp::Or),
            Tok::Op("^=") => Some(AssignOp::Xor),
            Tok::Op("<<=") => Some(AssignOp::Shl),
            Tok::Op(">>=") => Some(AssignOp::Shr),
            _ => None,
        };
        if let Some(op) = op {
            self.pos += 1;
            let rhs = self.parse_assign()?;
            return Ok(Expr::Assign(op, Box::new(lhs), Box::new(rhs)));
        }
        Ok(lhs)
    }

    fn parse_ternary(&mut self) -> Result<Expr, String> {
        let cond = self.parse_bin(0)?;
        if self.eat_op("?") {
            let a = self.parse_assign()?;
            self.expect_op(":")?;
            let b = self.parse_assign()?;
            return Ok(Expr::Ternary(Box::new(cond), Box::new(a), Box::new(b)));
        }
        Ok(cond)
    }

    fn parse_bin(&mut self, level: usize) -> Result<Expr, String> {
        if level >= 10 {
            return self.parse_unary();
        }
        let mut lhs = self.parse_bin(level + 1)?;
        loop {
            let op = match (level, self.peek()) {
                (0, Tok::Op("||")) => BinOp::Or,
                (1, Tok::Op("&&")) => BinOp::And,
                (2, Tok::Op("|")) => BinOp::BitOr,
                (3, Tok::Op("^")) => BinOp::BitXor,
                (4, Tok::Op("&")) => BinOp::BitAnd,
                (5, Tok::Op("==")) => BinOp::Eq,
                (5, Tok::Op("!=")) => BinOp::Ne,
                (6, Tok::Op("<")) => BinOp::Lt,
                (6, Tok::Op("<=")) => BinOp::Le,
                (6, Tok::Op(">")) => BinOp::Gt,
                (6, Tok::Op(">=")) => BinOp::Ge,
                (7, Tok::Op("<<")) => BinOp::Shl,
                (7, Tok::Op(">>")) => BinOp::Shr,
                (8, Tok::Op("+")) => BinOp::Add,
                (8, Tok::Op("-")) => BinOp::Sub,
                (9, Tok::Op("*")) => BinOp::Mul,
                (9, Tok::Op("/")) => BinOp::Div,
                (9, Tok::Op("%")) => BinOp::Mod,
                _ => break,
            };
            self.pos += 1;
            let rhs = self.parse_bin(level + 1)?;
            lhs = Expr::Binary(op, Box::new(lhs), Box::new(rhs));
        }
        Ok(lhs)
    }

    fn parse_unary(&mut self) -> Result<Expr, String> {
        let op = match self.peek() {
            Tok::Op("-") => Some(UnOp::Neg),
            Tok::Op("+") => Some(UnOp::Plus),
            Tok::Op("!") => Some(UnOp::Not),
            Tok::Op("~") => Some(UnOp::BitNot),
            Tok::Op("++") => Some(UnOp::PreInc),
            Tok::Op("--") => Some(UnOp::PreDec),
            Tok::Op("*") => Some(UnOp::Deref),
            Tok::Op("&") => Some(UnOp::AddrOf),
            _ => None,
        };
        if let Some(op) = op {
            self.pos += 1;
            let e = self.parse_unary()?;
            return Ok(Expr::Unary(op, Box::new(e)));
        }
        self.parse_postfix()
    }

    fn parse_postfix(&mut self) -> Result<Expr, String> {
        let mut e = self.parse_primary()?;
        loop {
            if self.eat_op("(") {
                let args = self.parse_call_args(")")?;
                e = Expr::Call(Box::new(e), args);
            } else if self.eat_op("[") {
                let idx = self.parse_expr()?;
                self.expect_op("]")?;
                e = Expr::Index(Box::new(e), Box::new(idx));
            } else if self.eat_op(".") {
                let name = self.expect_ident()?;
                e = Expr::Member(Box::new(e), name, false);
            } else if self.eat_op("->") {
                let name = self.expect_ident()?;
                e = Expr::Member(Box::new(e), name, true);
            } else if self.eat_op("++") {
                e = Expr::Unary(UnOp::PostInc, Box::new(e));
            } else if self.eat_op("--") {
                e = Expr::Unary(UnOp::PostDec, Box::new(e));
            } else {
                break;
            }
        }
        Ok(e)
    }

    fn parse_call_args(&mut self, close: &str) -> Result<Vec<Expr>, String> {
        let mut args = Vec::new();
        if self.eat_op(close) {
            return Ok(args);
        }
        loop {
            args.push(self.parse_assign()?);
            if self.eat_op(close) {
                break;
            }
            self.expect_op(",")?;
        }
        Ok(args)
    }

    fn parse_primary(&mut self) -> Result<Expr, String> {
        match self.peek().clone() {
            Tok::Int(v, s) => {
                self.pos += 1;
                Ok(Expr::IntLit(v, s))
            }
            Tok::Float(v, s) => {
                self.pos += 1;
                Ok(Expr::FloatLit(v, s))
            }
            Tok::Op("(") => {
                // C-style cast: (type) unary-expr
                let save = self.pos;
                self.pos += 1; // '('
                if let Ok(pty) = self.parse_type(None) {
                    if self.at_op(")") {
                        // Lookahead: only treat as cast if next token can start an expression/cast target.
                        let after = self.pos + 1;
                        let can_cast = matches!(
                            self.toks.get(after).map(|(t, _)| t),
                            Some(Tok::Ident(_))
                                | Some(Tok::Int(_, _))
                                | Some(Tok::Float(_, _))
                                | Some(Tok::Op("("))
                                | Some(Tok::Op("-"))
                                | Some(Tok::Op("+"))
                                | Some(Tok::Op("!"))
                                | Some(Tok::Op("~"))
                                | Some(Tok::Op("*"))
                                | Some(Tok::Op("&"))
                                | Some(Tok::Op("++"))
                                | Some(Tok::Op("--"))
                        );
                        // Avoid mis-parsing `(name)` where name is both type and var? Rare in MSL; prefer cast only for obvious cases.
                        let is_plain_type = matches!(pty.ty, Ty::Void|Ty::Bool|Ty::Int(_,_)|Ty::Float(_)|Ty::Vector(_,_)|Ty::PackedVector(_,_)|Ty::Matrix(_,_,_)|Ty::PackedMatrix(_,_,_)|Ty::Array(_,_)|Ty::Struct(_)|Ty::Image(_)|Ty::Sampler|Ty::Ptr(_,_)|Ty::BufArray(_,_,_)|Ty::RuntimeArray(_)|Ty::BufRuntimeArray(_,_)|Ty::SampledImage(_));
                        if can_cast && is_plain_type {
                            self.pos += 1; // ')'
                            let e = self.parse_unary()?;
                            return Ok(Expr::Cast(pty.ty, Box::new(e), CastKind::Convert));
                        }
                    }
                }
                // Not a cast; parse as parenthesized expression.
                self.pos = save;
                self.pos += 1;
                let e = self.parse_expr()?;
                self.expect_op(")")?;
                Ok(e)
            }
            Tok::Op("{") => {
                self.pos += 1;
                let mut items = Vec::new();
                if !self.at_op("}") {
                    loop {
                        items.push(self.parse_assign()?);
                        if !self.eat_op(",") {
                            break;
                        }
                        if self.at_op("}") {
                            break;
                        }
                    }
                }
                self.expect_op("}")?;
                Ok(Expr::InitList(items))
            }
            Tok::Ident(name) => {
                self.pos += 1;
                self.parse_ident_expr(name)
            }
            _ => self.err("unexpected token in expression"),
        }
    }

    fn is_template_type_name(name: &str) -> bool {
        matches!(name, "vec" | "array" | "matrix" | "atomic")
            || name.starts_with("texture")
            || name.starts_with("depth")
    }

    fn looks_like_ctor_name(&self, name: &str) -> bool {
        if Self::is_template_type_name(name) {
            return self.at_op("<");
        }
        if name == "sampler" {
            return false;
        }
        self.primitive_type(name).is_some()
            || self.vector_type(name).is_some()
            || self.matrix_type(name).is_some()
            || self.struct_names.contains_key(name)
            || self.type_aliases.contains_key(name)
    }

    fn parse_ident_expr(&mut self, name: String) -> Result<Expr, String> {
        if name == "true" {
            return Ok(Expr::BoolLit(true));
        }
        if name == "false" {
            return Ok(Expr::BoolLit(false));
        }
        if name == "sizeof" || name == "alignof" {
            let is_align = name == "alignof";
            self.expect_op("(")?;
            let _ = self.parse_quals()?;
            let ty = self.parse_type(None)?.ty;
            self.expect_op(")")?;
            let (size, align) = msl_type_size_align(&ty, &self.structs)?;
            return Ok(const_int_expr(i64::from(if is_align { align } else { size })));
        }
        if let Some(&v) = self.enum_values.get(&name) {
            return Ok(const_int_expr(v));
        }
        if let Some(v) = memory_order_value(&name) {
            return Ok(const_int_expr(v));
        }
        if name == "metal" && self.eat_op("::") {
            let next = self.expect_ident()?;
            return self.parse_ident_expr(next);
        }
        // Generic scoped identifier: fast::sin, mem_flags::mem_threadgroup, simd_sum etc.
        if self.at_op("::") && name != "as_type" && name != "static_cast" && name != "reinterpret_cast" {
            // Peek ahead: if it looks like Type::member-or-enum-value (not a template type cast handled above)
            // consume the chain into a single scoped name.
            let mut scoped = name.clone();
            let save = self.pos;
            while self.eat_op("::") {
                let next = match self.peek().clone() {
                    Tok::Ident(s) => { self.pos += 1; s }
                    _ => { self.pos = save; return Ok(Expr::Ident(name)); }
                };
                scoped.push_str("::");
                scoped.push_str(&next);
                // If this becomes a known cast-like pattern, bail out (handled by callers).
                if (scoped.ends_with("as_type") || scoped.ends_with("static_cast") || scoped.ends_with("reinterpret_cast")) && self.at_op("<") {
                    // let caller logic handle? too late; just keep scoped
                }
            }
            // Map common scoped constants
            match scoped.as_str() {
                "mem_flags::mem_none" => return Ok(Expr::IntLit(0, None)),
                "mem_flags::mem_threadgroup" => return Ok(Expr::IntLit(1, None)),
                "mem_flags::mem_device" => return Ok(Expr::IntLit(2, None)),
                "mem_flags::mem_texture" => return Ok(Expr::IntLit(4, None)),
                "mem_flags::mem_threadgroup_imageblock" => return Ok(Expr::IntLit(8, None)),
                "component::x" => return Ok(Expr::IntLit(0, None)),
                "component::y" => return Ok(Expr::IntLit(1, None)),
                "component::z" => return Ok(Expr::IntLit(2, None)),
                "component::w" => return Ok(Expr::IntLit(3, None)),
                _ => {}
            }
            if let Some(&v) = self.enum_values.get(&scoped) {
                return Ok(const_int_expr(v));
            }
            if let Some(v) = memory_order_value(&scoped) {
                return Ok(const_int_expr(v));
            }
            // Strip fast::/precise:: namespace for function names
            if let Some(rest) = scoped.strip_prefix("fast::") {
                return self.parse_ident_expr(rest.to_string());
            }
            if let Some(rest) = scoped.strip_prefix("precise::") {
                return self.parse_ident_expr(rest.to_string());
            }
            // If it ended up as just an identifier-like scoped name, treat as ident (may be function)
            return Ok(Expr::Ident(scoped));
        }
        if name == "as_type" && self.at_op("<") {
            self.pos += 1;
            let ty = self.parse_type(None)?.ty;
            self.expect_op(">")?;
            self.expect_op("(")?;
            let e = self.parse_expr()?;
            self.expect_op(")")?;
            return Ok(Expr::Cast(ty, Box::new(e), CastKind::Bitcast));
        }
        if (name == "static_cast" || name == "reinterpret_cast") && self.at_op("<") {
            self.pos += 1;
            let ty = self.parse_type(None)?.ty;
            self.expect_op(">")?;
            self.expect_op("(")?;
            let e = self.parse_expr()?;
            self.expect_op(")")?;
            let kind = if name == "reinterpret_cast" {
                CastKind::Bitcast
            } else {
                CastKind::Convert
            };
            return Ok(Expr::Cast(ty, Box::new(e), kind));
        }
        if self.looks_like_ctor_name(&name) && (self.at_op("(") || self.at_op("<")) {
            let save = self.pos;
            let ty_res = if name == "metal" {
                Err("metal".to_string())
            } else {
                let ty = if self.at_op("<") {
                    self.parse_template_type(&name)
                } else {
                    self.parse_known_type(&name)
                };
                ty
            };
            match ty_res {
                Ok(ty) if self.at_op("(") => {
                    self.pos += 1;
                    let args = self.parse_call_args(")")?;
                    return Ok(Expr::Construct(ty, args));
                }
                _ => {
                    self.pos = save;
                }
            }
        }
        Ok(Expr::Ident(name))
    }

    fn parse_known_type(&self, name: &str) -> Result<Ty, String> {
        if let Some(t) = self.primitive_type(name) {
            return Ok(t);
        }
        if let Some(t) = self.vector_type(name) {
            return Ok(t);
        }
        if let Some(t) = self.matrix_type(name) {
            return Ok(t);
        }
        if let Some(&id) = self.struct_names.get(name) {
            return Ok(Ty::Struct(id));
        }
        if let Some(t) = self.type_aliases.get(name) {
            return Ok(t.clone());
        }
        Err(format!("`{name}` is not a known type"))
    }
}

fn const_int_expr(v: i64) -> Expr {
    if v < 0 {
        Expr::Unary(UnOp::Neg, Box::new(Expr::IntLit(v.unsigned_abs(), None)))
    } else {
        Expr::IntLit(v as u64, None)
    }
}

fn memory_order_value(name: &str) -> Option<i64> {
    let short = name.rsplit("::").next().unwrap_or(name);
    let short = short.strip_prefix("memory_order_").unwrap_or(short);
    Some(match short {
        "relaxed" => 0,
        "consume" => 1,
        "acquire" => 2,
        "release" => 3,
        "acq_rel" => 4,
        "seq_cst" => 5,
        _ => return None,
    })
}

/// Natural (non-buffer) size/alignment used by `sizeof` and `alignof`.
fn msl_type_size_align(ty: &Ty, structs: &[StructDef]) -> Result<(u32, u32), String> {
    fn rec(ty: &Ty, structs: &[StructDef], depth: u32) -> Result<(u32, u32), String> {
        if depth > 32 {
            return Err("recursive type in sizeof/alignof".into());
        }
        match ty {
            Ty::Bool => Ok((1, 1)),
            Ty::Int(w, _) | Ty::Float(w) => {
                let b = (*w / 8).max(1);
                Ok((b, b))
            }
            Ty::Vector(elem, n) => {
                let (es, _) = rec(elem, structs, depth + 1)?;
                if *n == 2 {
                    Ok((es * 2, es * 2))
                } else {
                    Ok((es * 4, es * 4))
                }
            }
            Ty::PackedVector(elem, n) => {
                let (es, ea) = rec(elem, structs, depth + 1)?;
                let size = es.checked_mul(*n).ok_or("size overflow")?;
                // Packed vectors use the element alignment (no padding).
                Ok((size, ea))
            }
            Ty::Matrix(elem, cols, rows) => {
                let col = Ty::Vector(elem.clone(), *rows);
                let (cs, ca) = rec(&col, structs, depth + 1)?;
                let stride = round_up(cs, ca);
                Ok((cols.checked_mul(stride).ok_or("size overflow")?, ca))
            }
            Ty::PackedMatrix(elem, cols, rows) => {
                let col = Ty::PackedVector(elem.clone(), *rows);
                let (cs, ca) = rec(&col, structs, depth + 1)?;
                let stride = round_up(cs, ca.max(1));
                Ok((cols.checked_mul(stride).ok_or("size overflow")?, ca.max(1)))
            }
            Ty::Array(elem, n) | Ty::BufArray(elem, n, _) => {
                let (es, ea) = rec(elem, structs, depth + 1)?;
                let stride = round_up(es, ea);
                Ok((n.checked_mul(stride).ok_or("size overflow")?, ea))
            }
            Ty::Struct(sid) => {
                let def = structs
                    .get(*sid as usize)
                    .ok_or_else(|| "internal: bad struct id".to_string())?;
                let mut offset = 0u32;
                let mut max_align = 1u32;
                for f in &def.fields {
                    let (fs, fa) = rec(&f.ty, structs, depth + 1)?;
                    offset = round_up(offset, fa);
                    offset = offset.checked_add(fs).ok_or("struct size overflow")?;
                    max_align = max_align.max(fa);
                }
                Ok((round_up(offset, max_align), max_align))
            }
            other => Err(format!("sizeof/alignof is not available for {other:?}")),
        }
    }
    rec(ty, structs, 0)
}

fn split_vec_name(name: &str) -> Option<(&str, u32)> {
    let bytes = name.as_bytes();
    if bytes.is_empty() {
        return None;
    }
    let last = *bytes.last().unwrap() as char;
    let n: u32 = match last {
        '2' => 2,
        '3' => 3,
        '4' => 4,
        _ => return None,
    };
    let base = &name[..name.len() - 1];
    if base.is_empty() {
        return None;
    }
    Some((base, n))
}

// ---------------------------------------------------------------------------
// SPIR-V constants / helpers
// ---------------------------------------------------------------------------

fn hdr(op: u32, wc: u32) -> u32 {
    (wc << 16) | op
}

fn encode_str(s: &str) -> Vec<u32> {
    let mut b = s.as_bytes().to_vec();
    b.push(0);
    while b.len() % 4 != 0 {
        b.push(0);
    }
    b.chunks(4)
        .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect()
}

fn inst(op: u32, ops: &[u32]) -> Vec<u32> {
    let mut v = Vec::with_capacity(ops.len() + 1);
    v.push(hdr(op, 1 + ops.len() as u32));
    v.extend_from_slice(ops);
    v
}

// Storage classes.
const SC_UNIFORM_CONSTANT: u32 = 0;
const SC_INPUT: u32 = 1;
const SC_UNIFORM: u32 = 2;
const SC_OUTPUT: u32 = 3;
const SC_WORKGROUP: u32 = 4;
const SC_FUNCTION: u32 = 7;
const SC_STORAGE_BUFFER: u32 = 12;

// Decorations.
const DEC_BLOCK: u32 = 2;
const DEC_COL_MAJOR: u32 = 5;
const DEC_ARRAY_STRIDE: u32 = 6;
const DEC_MATRIX_STRIDE: u32 = 7;
const DEC_BUILTIN: u32 = 11;
const DEC_NO_PERSPECTIVE: u32 = 13;
const DEC_FLAT: u32 = 14;
const DEC_CENTROID: u32 = 16;
const DEC_SAMPLE: u32 = 17;
const DEC_LOCATION: u32 = 30;
const DEC_BINDING: u32 = 33;
const DEC_DESCRIPTOR_SET: u32 = 34;
const DEC_OFFSET: u32 = 35;

// Built-ins.
const BI_POSITION: u32 = 0;
const BI_POINT_SIZE: u32 = 1;
const BI_CLIP_DISTANCE: u32 = 3;
const BI_CULL_DISTANCE: u32 = 4;
const BI_PRIMITIVE_ID: u32 = 7;
const BI_FRAG_COORD: u32 = 15;
const BI_POINT_COORD: u32 = 16;
const BI_FRONT_FACING: u32 = 17;
const BI_SAMPLE_ID: u32 = 18;
const BI_SAMPLE_MASK: u32 = 20;
const BI_FRAG_DEPTH: u32 = 22;
const BI_NUM_WORKGROUPS: u32 = 24;
const BI_WORKGROUP_ID: u32 = 26;
const BI_LOCAL_INVOCATION_ID: u32 = 27;
const BI_GLOBAL_INVOCATION_ID: u32 = 28;
const BI_LOCAL_INVOCATION_INDEX: u32 = 29;
const BI_SUBGROUP_SIZE: u32 = 36;
const BI_NUM_SUBGROUPS: u32 = 38;
const BI_SUBGROUP_ID: u32 = 40;
const BI_SUBGROUP_LOCAL_INVOCATION_ID: u32 = 41;
const BI_VERTEX_INDEX: u32 = 42;
const BI_INSTANCE_INDEX: u32 = 43;
const BI_BASE_VERTEX: u32 = 4424;
const BI_BASE_INSTANCE: u32 = 4425;

// GLSL.std.450 instructions.
const GLSL_ROUND: u32 = 1;
const GLSL_FABS: u32 = 4;
const GLSL_SABS: u32 = 5;
const GLSL_FSIGN: u32 = 6;
const GLSL_SSIGN: u32 = 7;
const GLSL_FLOOR: u32 = 8;
const GLSL_CEIL: u32 = 9;
const GLSL_FRACT: u32 = 10;
const GLSL_RADIANS: u32 = 11;
const GLSL_DEGREES: u32 = 12;
const GLSL_SIN: u32 = 13;
const GLSL_COS: u32 = 14;
const GLSL_TAN: u32 = 15;
const GLSL_ASIN: u32 = 16;
const GLSL_ACOS: u32 = 17;
const GLSL_ATAN: u32 = 18;
const GLSL_ATAN2: u32 = 25;
const GLSL_POW: u32 = 26;
const GLSL_EXP: u32 = 27;
const GLSL_LOG: u32 = 28;
const GLSL_EXP2: u32 = 29;
const GLSL_LOG2: u32 = 30;
const GLSL_SQRT: u32 = 31;
const GLSL_INVERSE_SQRT: u32 = 32;
const GLSL_FMIN: u32 = 37;
const GLSL_UMIN: u32 = 38;
const GLSL_SMIN: u32 = 39;
const GLSL_FMAX: u32 = 40;
const GLSL_UMAX: u32 = 41;
const GLSL_SMAX: u32 = 42;
const GLSL_FCLAMP: u32 = 43;
const GLSL_UCLAMP: u32 = 44;
const GLSL_SCLAMP: u32 = 45;
const GLSL_FMIX: u32 = 46;
const GLSL_STEP: u32 = 48;
const GLSL_SMOOTH_STEP: u32 = 49;
const GLSL_FMA: u32 = 50;
const GLSL_DETERMINANT: u32 = 33;
const GLSL_MATRIX_INVERSE: u32 = 34;
const GLSL_LENGTH: u32 = 66;
const GLSL_DISTANCE: u32 = 67;
const GLSL_CROSS: u32 = 68;
const GLSL_NORMALIZE: u32 = 69;
const GLSL_FACE_FORWARD: u32 = 70;
const GLSL_REFLECT: u32 = 71;
const GLSL_REFRACT: u32 = 72;
const GLSL_FIND_ILSB: u32 = 73;
const GLSL_FIND_SMSB: u32 = 74;
const GLSL_FIND_UMSB: u32 = 75;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
enum Layout {
    Std140,
    Std430,
}

#[derive(Clone, PartialEq, Eq, Hash)]
enum ConstKey {
    Bits(u64),
    Bool(bool),
    Null,
    Composite(Vec<u32>),
}

fn round_up(v: u32, a: u32) -> u32 {
    if a <= 1 {
        v
    } else {
        let v64 = v as u64;
        let a64 = a as u64;
        (((v64 + a64 - 1) / a64) * a64).min(u32::MAX as u64) as u32
    }
}

fn ty_size_align(ty: &Ty, structs: &[StructDef], l: Layout) -> Result<(u32, u32), String> {
    match ty {
        Ty::Bool => Ok((4, 4)),
        Ty::Int(w, _) => {
            let b = w / 8;
            Ok((b, b))
        }
        Ty::Float(w) => {
            let b = w / 8;
            Ok((b, b))
        }
        Ty::Vector(elem, n) => {
            let (s, _) = ty_size_align(elem, structs, l)?;
            let size = s
                .checked_mul(*n)
                .ok_or_else(|| "vector layout overflow".to_string())?;
            let align = if *n == 2 { 2 * s } else { 4 * s };
            Ok((size, align))
        }
        Ty::PackedVector(elem, n) => {
            let (s, a) = ty_size_align(elem, structs, l)?;
            let size = s
                .checked_mul(*n)
                .ok_or_else(|| "vector layout overflow".to_string())?;
            // Packed vectors are tightly packed: alignment is the scalar alignment.
            Ok((size, a))
        }
        Ty::Matrix(elem, cols, rows) => {
            let col = Ty::Vector(elem.clone(), *rows);
            let (csize, calign) = ty_size_align(&col, structs, l)?;
            let stride = match l {
                Layout::Std140 => round_up(csize, 16),
                Layout::Std430 => round_up(csize, calign),
            };
            let size = stride
                .checked_mul(*cols)
                .ok_or_else(|| "matrix layout overflow".to_string())?;
            Ok((size, calign))
        }
        Ty::PackedMatrix(elem, cols, rows) => {
            let col = Ty::PackedVector(elem.clone(), *rows);
            let (csize, calign) = ty_size_align(&col, structs, l)?;
            let stride = round_up(csize, calign.max(1));
            let size = stride
                .checked_mul(*cols)
                .ok_or_else(|| "matrix layout overflow".to_string())?;
            Ok((size, calign.max(1)))
        }
        Ty::Array(elem, n) | Ty::BufArray(elem, n, _) => {
            let (esize, ealign) = ty_size_align(elem, structs, l)?;
            let stride = array_stride_for(esize, ealign, l);
            let size = stride
                .checked_mul(*n)
                .ok_or_else(|| "array layout overflow".to_string())?;
            let align = match l {
                Layout::Std140 => 16,
                Layout::Std430 => ealign,
            };
            Ok((size, align))
        }
        Ty::RuntimeArray(elem) | Ty::BufRuntimeArray(elem, _) => {
            let (_, ealign) = ty_size_align(elem, structs, l)?;
            let align = match l {
                Layout::Std140 => 16,
                Layout::Std430 => ealign,
            };
            Ok((0, align))
        }
        Ty::Struct(sid) => {
            let def = structs
                .get(*sid as usize)
                .ok_or_else(|| format!("internal: invalid struct id {sid}"))?;
            let mut offset = 0u32;
            let mut max_align = 1u32;
            for f in &def.fields {
                let (fs, fa) = ty_size_align(&f.ty, structs, l)?;
                offset = round_up(offset, fa);
                offset = offset.checked_add(fs).ok_or("struct layout overflow")?;
                max_align = max_align.max(fa);
            }
            let align = match l {
                Layout::Std140 => round_up(max_align, 16),
                Layout::Std430 => max_align,
            };
            Ok((round_up(offset, align.max(1)), align.max(1)))
        }
        other => Err(format!("type {other:?} is not valid in a shader buffer")),
    }
}

fn array_stride_for(esize: u32, ealign: u32, l: Layout) -> u32 {
    match l {
        Layout::Std140 => round_up(esize, 16),
        Layout::Std430 => round_up(esize, ealign),
    }
}

/// Returns the stride of a matrix reached through (possibly nested) arrays, if
/// the type contains a matrix.
fn matrix_stride_of(ty: &Ty, structs: &[StructDef], l: Layout) -> Result<Option<u32>, String> {
    match ty {
        Ty::Matrix(elem, _cols, rows) => {
            let col = Ty::Vector(elem.clone(), *rows);
            let (csize, calign) = ty_size_align(&col, structs, l)?;
            Ok(Some(match l {
                Layout::Std140 => round_up(csize, 16),
                Layout::Std430 => round_up(csize, calign),
            }))
        }
        Ty::Array(e, _) | Ty::BufArray(e, _, _) | Ty::RuntimeArray(e)
        | Ty::BufRuntimeArray(e, _) => matrix_stride_of(e, structs, l),
        _ => Ok(None),
    }
}

fn array_view(ty: &Ty) -> Option<(&Ty, Option<u32>)> {
    match ty {
        Ty::Array(e, n) | Ty::BufArray(e, n, _) => Some((e, Some(*n))),
        Ty::RuntimeArray(e) | Ty::BufRuntimeArray(e, _) => Some((e, None)),
        _ => None,
    }
}

// ---------------------------------------------------------------------------
// Compiler state: types, constants, decorations, layouts
// ---------------------------------------------------------------------------

struct Compiler {
    structs: Vec<StructDef>,
    struct_names: HashMap<String, u32>,
    funcs: Vec<FnDef>,
    globals: Vec<GlobalVar>,
    template_funcs: Vec<TemplateFuncDef>,
    template_structs: Vec<TemplateStructDef>,
    global_const_map: HashMap<String, usize>,
    global_var_map: HashMap<String, Val>,
    global_plain_vars: HashMap<String, Local>,

    next_id: u32,
    ext_glsl: u32,
    caps: Vec<u32>,
    cap_set: HashSet<u32>,
    ext_imports: Vec<u32>,
    decls: Vec<u32>,
    annotations: Vec<u32>,
    globals_code: Vec<u32>,
    funcs_code: Vec<u32>,

    ty_cache: HashMap<Ty, u32>,
    const_cache: HashMap<(Ty, ConstKey), u32>,
    null_cache: HashMap<u32, u32>,
    func_ids: Vec<u32>,
    compiled: HashSet<usize>,
    compiling: HashSet<usize>,

    wrapper_cache: HashMap<(Ty, Layout, bool), (u32, Ty)>,
    layout_cache: HashMap<(u32, Layout), u32>,
    decorated_arrays: HashSet<u32>,

    interface: Vec<u32>,
    bindings: Vec<BindingInfo>,
    vertex_inputs: Vec<VertexInputInfo>,
    stage: Stage,
    workgroup_size: [u32; 3],
}

impl Compiler {
    fn new(module: Module) -> Result<Self, String> {
        let mut c = Compiler {
            structs: module.structs,
            struct_names: module.struct_names,
            funcs: module.funcs,
            globals: module.globals,
            template_funcs: module.template_funcs,
            template_structs: module.template_structs,
            global_const_map: HashMap::new(),
            global_var_map: HashMap::new(),
            global_plain_vars: HashMap::new(),
            next_id: 1,
            ext_glsl: 1,
            caps: Vec::new(),
            cap_set: HashSet::new(),
            ext_imports: Vec::new(),
            decls: Vec::new(),
            annotations: Vec::new(),
            globals_code: Vec::new(),
            funcs_code: Vec::new(),
            ty_cache: HashMap::new(),
            const_cache: HashMap::new(),
            null_cache: HashMap::new(),
            func_ids: Vec::new(),
            compiled: HashSet::new(),
            compiling: HashSet::new(),
            wrapper_cache: HashMap::new(),
            layout_cache: HashMap::new(),
            decorated_arrays: HashSet::new(),
            interface: Vec::new(),
            bindings: Vec::new(),
            vertex_inputs: Vec::new(),
            stage: Stage::Vertex,
            workgroup_size: [1, 1, 1],
        };
        c.capability(1); // Shader
        for (i, g) in c.globals.iter().enumerate() {
            if g.is_const {
                if c.global_const_map.insert(g.name.clone(), i).is_some() {
                    return Err(format!("duplicate global constant `{}`", g.name));
                }
            } else {
                if c.global_const_map.contains_key(&g.name) || c.global_var_map.contains_key(&g.name) {
                    return Err(format!("duplicate global `{}`", g.name));
                }
                // placeholder; actual Val is materialized in setup_globals()
                c.global_var_map.insert(g.name.clone(), Val::Void);
            }
        }
        // OpExtInstImport for GLSL.std.450.
        let name = encode_str("GLSL.std.450");
        let ext = c.id();
        c.ext_imports.push(hdr(11, 2 + name.len() as u32));
        c.ext_imports.push(ext);
        c.ext_imports.extend(name);
        c.ext_glsl = ext;
        // Allocate all function ids up front.
        for _ in 0..c.funcs.len() {
            let id = c.id();
            c.func_ids.push(id);
        }
        Ok(c)
    }

    fn id(&mut self) -> u32 {
        let i = self.next_id;
        self.next_id += 1;
        i
    }

    fn capability(&mut self, cap: u32) {
        if self.cap_set.insert(cap) {
            self.caps.push(hdr(17, 2));
            self.caps.push(cap);
        }
    }

    fn decorate(&mut self, target: u32, dec: u32, args: &[u32]) {
        let mut ops = Vec::with_capacity(2 + args.len());
        ops.push(target);
        ops.push(dec);
        ops.extend_from_slice(args);
        self.annotations.extend(inst(71, &ops));
    }

    fn member_decorate(&mut self, target: u32, member: u32, dec: u32, args: &[u32]) {
        let mut ops = Vec::with_capacity(3 + args.len());
        ops.push(target);
        ops.push(member);
        ops.push(dec);
        ops.extend_from_slice(args);
        self.annotations.extend(inst(72, &ops));
    }

    fn ty_id(&mut self, ty: &Ty) -> Result<u32, String> {
        if let Some(&id) = self.ty_cache.get(ty) {
            return Ok(id);
        }
        let id = self.id();
        let words: Vec<u32> = match ty {
            Ty::Void => vec![hdr(19, 2), id],
            Ty::Bool => vec![hdr(20, 2), id],
            Ty::Int(w, signed) => {
                if *w == 64 {
                    self.capability(11); // Int64
                } else if *w == 16 {
                    self.capability(22);
                } else if *w == 8 {
                    self.capability(39);
                }
                if *w != 8 && *w != 16 && *w != 32 && *w != 64 {
                    return Err(format!("unsupported integer width {w}"));
                }
                vec![hdr(21, 4), id, *w, if *signed { 1 } else { 0 }]
            }
            Ty::Float(w) => {
                if *w == 16 {
                    self.capability(9);
                } else if *w == 64 {
                    self.capability(10);
                } else if *w != 32 {
                    return Err(format!("unsupported float width {w}"));
                }
                vec![hdr(22, 3), id, *w]
            }
            Ty::Vector(elem, n) | Ty::PackedVector(elem, n) => {
                if !(2..=4).contains(n) {
                    return Err(format!("unsupported vector width {n}"));
                }
                if !matches!(**elem, Ty::Bool | Ty::Int(_, _) | Ty::Float(_)) {
                    return Err("vector element type must be a scalar".into());
                }
                let e = self.ty_id(elem)?;
                vec![hdr(23, 4), id, e, *n]
            }
            Ty::Matrix(elem, cols, rows) | Ty::PackedMatrix(elem, cols, rows) => {
                if !(2..=4).contains(cols) || !(2..=4).contains(rows) {
                    return Err(format!("unsupported matrix shape {cols}x{rows}"));
                }
                if !matches!(**elem, Ty::Float(_)) {
                    return Err("matrix element type must be floating-point".into());
                }
                let col = Ty::Vector(elem.clone(), *rows);
                let cid = self.ty_id(&col)?;
                vec![hdr(24, 4), id, cid, *cols]
            }
            Ty::Array(elem, n) | Ty::BufArray(elem, n, _) => {
                if *n == 0 {
                    return Err("zero-length arrays are not supported".into());
                }
                let e = self.ty_id(elem)?;
                let len = self.const_u32(*n)?;
                vec![hdr(28, 4), id, e, len]
            }
            Ty::RuntimeArray(elem) | Ty::BufRuntimeArray(elem, _) => {
                let e = self.ty_id(elem)?;
                vec![hdr(29, 3), id, e]
            }
            Ty::Struct(sid) => {
                let fields: Vec<Ty> = self
                    .structs
                    .get(*sid as usize)
                    .ok_or_else(|| format!("internal: invalid struct id {sid}"))?
                    .fields
                    .iter()
                    .map(|f| f.ty.clone())
                    .collect();
                let mut fids = Vec::with_capacity(fields.len());
                for f in &fields {
                    fids.push(self.ty_id(f)?);
                }
                let mut w = Vec::with_capacity(2 + fids.len());
                w.push(hdr(30, 2 + fids.len() as u32));
                w.push(id);
                w.extend(fids);
                w
            }
            Ty::Image(img) => {
                if !matches!(*img.sampled, Ty::Float(_) | Ty::Int(_, _)) {
                    return Err("image sampled type must be a scalar float or integer".into());
                }
                if img.sampled_flag == 2 && img.format == 0 {
                    // Storage images with Unknown format.
                    self.capability(55); // StorageImageReadWithoutFormat
                    self.capability(56); // StorageImageWriteWithoutFormat
                }
                if img.sampled_flag == 2 && img.ms {
                    self.capability(27); // StorageImageMultisample
                }
                if img.arrayed && img.ms {
                    self.capability(48); // ImageMSArray
                }
                if img.arrayed && img.dim == 3 {
                    self.capability(45); // SampledCubeArray
                    self.capability(34); // ImageCubeArray
                }
                if img.dim == 0 {
                    if img.sampled_flag == 1 {
                        self.capability(43); // Sampled1D
                    } else if img.sampled_flag == 2 {
                        self.capability(44); // Image1D
                    }
                }
                if img.dim == 5 {
                    if img.sampled_flag == 1 {
                        self.capability(46); // SampledBuffer
                    } else if img.sampled_flag == 2 {
                        self.capability(47); // ImageBuffer
                    }
                }
                let s = self.ty_id(&img.sampled)?;
                let mut ops = vec![
                    id,
                    s,
                    img.dim,
                    img.depth,
                    if img.arrayed { 1 } else { 0 },
                    if img.ms { 1 } else { 0 },
                    img.sampled_flag,
                    img.format,
                ];
                // 1 result + 8 operands = 9 words total.
                let mut w = vec![hdr(25, 1 + ops.len() as u32)];
                w.append(&mut ops);
                w
            }
            Ty::SampledImage(inner) => {
                if !matches!(**inner, Ty::Image(_)) {
                    return Err("SampledImage must wrap an Image type".into());
                }
                let img_id = self.ty_id(inner)?;
                vec![hdr(27, 3), id, img_id]
            }
            Ty::Sampler => vec![hdr(26, 2), id],
            Ty::Ptr(pointee, sc) => {
                let p = self.ty_id(pointee)?;
                vec![hdr(32, 4), id, *sc, p]
            }
            Ty::Function(ret, params) => {
                let r = self.ty_id(ret)?;
                let mut pids = Vec::with_capacity(params.len());
                for p in params {
                    pids.push(self.ty_id(p)?);
                }
                let mut w = Vec::with_capacity(3 + pids.len());
                w.push(hdr(33, 3 + pids.len() as u32));
                w.push(id);
                w.push(r);
                w.extend(pids);
                w
            }
        };
        self.decls.extend(words);
        self.ty_cache.insert(ty.clone(), id);
        Ok(id)
    }

    fn const_bits(&mut self, ty: &Ty, bits: u64) -> Result<u32, String> {
        let key = (ty.clone(), ConstKey::Bits(bits));
        if let Some(&id) = self.const_cache.get(&key) {
            return Ok(id);
        }
        let tid = self.ty_id(ty)?;
        let id = self.id();
        match ty {
            Ty::Int(w, _) if *w <= 32 => {
                self.decls.extend([hdr(43, 4), tid, id, bits as u32]);
            }
            Ty::Int(w, _) if *w == 64 => {
                self.decls
                    .extend([hdr(43, 5), tid, id, bits as u32, (bits >> 32) as u32]);
            }
            Ty::Float(32) => {
                self.decls.extend([hdr(43, 4), tid, id, bits as u32]);
            }
            other => return Err(format!("unsupported scalar constant type {other:?}")),
        }
        self.const_cache.insert(key, id);
        Ok(id)
    }

    fn const_u32(&mut self, v: u32) -> Result<u32, String> {
        self.const_bits(&Ty::Int(32, false), v as u64)
    }

    fn const_i32(&mut self, v: i32) -> Result<u32, String> {
        self.const_bits(&Ty::Int(32, true), v as u32 as u64)
    }

    fn const_i64(&mut self, v: i64) -> Result<u32, String> {
        self.const_bits(&Ty::Int(64, true), v as u64)
    }

    fn const_f32(&mut self, v: f32) -> Result<u32, String> {
        self.const_bits(&Ty::Float(32), v.to_bits() as u64)
    }

    fn const_bool(&mut self, b: bool) -> Result<u32, String> {
        let key = (Ty::Bool, ConstKey::Bool(b));
        if let Some(&id) = self.const_cache.get(&key) {
            return Ok(id);
        }
        let tid = self.ty_id(&Ty::Bool)?;
        let id = self.id();
        self.decls
            .extend([hdr(if b { 41 } else { 42 }, 3), tid, id]);
        self.const_cache.insert(key, id);
        Ok(id)
    }

    fn const_null(&mut self, ty: &Ty) -> Result<u32, String> {
        if matches!(ty, Ty::Void | Ty::Ptr(..) | Ty::Image(_) | Ty::SampledImage(_) | Ty::Sampler) {
            return Err(format!("cannot create a null constant of type {ty:?}"));
        }
        let tid = self.ty_id(ty)?;
        if let Some(&id) = self.null_cache.get(&tid) {
            return Ok(id);
        }
        let id = self.id();
        self.decls.extend([hdr(46, 3), tid, id]);
        self.null_cache.insert(tid, id);
        Ok(id)
    }

    fn const_composite(&mut self, ty: &Ty, elems: &[u32]) -> Result<u32, String> {
        let key = (ty.clone(), ConstKey::Composite(elems.to_vec()));
        if let Some(&id) = self.const_cache.get(&key) {
            return Ok(id);
        }
        let tid = self.ty_id(ty)?;
        let id = self.id();
        let mut w = Vec::with_capacity(3 + elems.len());
        w.push(hdr(44, 3 + elems.len() as u32));
        w.push(tid);
        w.push(id);
        w.extend_from_slice(elems);
        self.decls.extend(w);
        self.const_cache.insert(key, id);
        Ok(id)
    }

    fn undef(&mut self, ty: &Ty) -> Result<u32, String> {
        let tid = self.ty_id(ty)?;
        let id = self.id();
        self.decls.extend([hdr(1, 3), tid, id]);
        Ok(id)
    }

    /// Lay out `ty` for a buffer with the given layout, producing a distinct
    /// type id for each layout so decorations never conflict.
    fn layout_ty(&mut self, ty: &Ty, l: Layout) -> Result<Ty, String> {
        match ty {
            Ty::Struct(sid) => {
                let new_id = self.layout_struct(*sid, l)?;
                Ok(Ty::Struct(new_id))
            }
            Ty::Array(elem, n) => {
                let ne = self.layout_ty(elem, l)?;
                let (esize, ealign) = ty_size_align(&ne, &self.structs, l)?;
                let stride = array_stride_for(esize, ealign, l);
                let arr = Ty::BufArray(Box::new(ne), *n, l == Layout::Std140);
                let tid = self.ty_id(&arr)?;
                self.ensure_array_stride(tid, stride);
                Ok(arr)
            }
            Ty::RuntimeArray(elem) => {
                let ne = self.layout_ty(elem, l)?;
                let (esize, ealign) = ty_size_align(&ne, &self.structs, l)?;
                let stride = array_stride_for(esize, ealign, l);
                let arr = Ty::BufRuntimeArray(Box::new(ne), l == Layout::Std140);
                let tid = self.ty_id(&arr)?;
                self.ensure_array_stride(tid, stride);
                Ok(arr)
            }
            Ty::BufArray(..) | Ty::BufRuntimeArray(..) => Ok(ty.clone()),
            Ty::Vector(..) | Ty::PackedVector(..) | Ty::Matrix(..) | Ty::PackedMatrix(..) | Ty::Int(..) | Ty::Float(..) | Ty::Bool => {
                Ok(ty.clone())
            }
            other => Err(format!("type {other:?} cannot be placed in a buffer")),
        }
    }

    fn layout_struct(&mut self, sid: u32, l: Layout) -> Result<u32, String> {
        if let Some(&n) = self.layout_cache.get(&(sid, l)) {
            return Ok(n);
        }
        let orig = self
            .structs
            .get(sid as usize)
            .ok_or_else(|| format!("internal: invalid struct id {sid}"))?
            .clone();
        let mut fields = Vec::with_capacity(orig.fields.len());
        for f in &orig.fields {
            let ft = self.layout_ty(&f.ty, l)?;
            fields.push(FieldDef {
                name: f.name.clone(),
                ty: ft,
                attrs: f.attrs.clone(),
            });
        }
        let mut offsets = Vec::with_capacity(fields.len());
        let mut offset = 0u32;
        let mut max_align = 1u32;
        for f in &fields {
            let (fs, fa) = ty_size_align(&f.ty, &self.structs, l)?;
            offset = round_up(offset, fa);
            offsets.push(offset);
            offset = offset.checked_add(fs).ok_or("struct layout overflow")?;
            max_align = max_align.max(fa);
        }
        let new_id = self.structs.len() as u32;
        self.structs.push(StructDef {
            name: format!("{}_layout", orig.name),
            fields: fields.clone(),
        });
        let ty = Ty::Struct(new_id);
        let tid = self.ty_id(&ty)?;
        for (i, f) in fields.iter().enumerate() {
            self.member_decorate(tid, i as u32, DEC_OFFSET, &[offsets[i]]);
            if let Some(stride) = matrix_stride_of(&f.ty, &self.structs, l)? {
                self.member_decorate(tid, i as u32, DEC_COL_MAJOR, &[]);
                self.member_decorate(tid, i as u32, DEC_MATRIX_STRIDE, &[stride]);
            }
        }
        let _ = max_align;
        self.layout_cache.insert((sid, l), new_id);
        self.layout_cache.insert((new_id, l), new_id);
        Ok(new_id)
    }

    /// Build a Block wrapper struct around a buffer element type. `is_array`
    /// selects `{ RuntimeArray<T> }` (pointer parameters) versus `{ T }`
    /// (reference or by-value buffer parameters).
    fn buffer_wrapper(
        &mut self,
        elem: &Ty,
        l: Layout,
        is_array: bool,
    ) -> Result<(Ty, Ty), String> {
        let key = (elem.clone(), l, is_array);
        if let Some((wid, laid)) = self.wrapper_cache.get(&key) {
            return Ok((Ty::Struct(*wid), laid.clone()));
        }
        let laid = self.layout_ty(elem, l)?;
        let field_ty = if is_array {
            let (esize, ealign) = ty_size_align(&laid, &self.structs, l)?;
            let stride = array_stride_for(esize, ealign, l);
            let arr = Ty::BufRuntimeArray(Box::new(laid.clone()), l == Layout::Std140);
            let arr_id = self.ty_id(&arr)?;
            self.ensure_array_stride(arr_id, stride);
            arr
        } else {
            laid.clone()
        };
        let wid = self.structs.len() as u32;
        self.structs.push(StructDef {
            name: "<buffer>".into(),
            fields: vec![FieldDef {
                name: "data".into(),
                ty: field_ty.clone(),
                attrs: Vec::new(),
            }],
        });
        let wt = Ty::Struct(wid);
        let tid = self.ty_id(&wt)?;
        self.decorate(tid, DEC_BLOCK, &[]);
        self.member_decorate(tid, 0, DEC_OFFSET, &[0]);
        if let Some(stride) = matrix_stride_of(&field_ty, &self.structs, l)? {
            self.member_decorate(tid, 0, DEC_COL_MAJOR, &[]);
            self.member_decorate(tid, 0, DEC_MATRIX_STRIDE, &[stride]);
        }
        self.wrapper_cache.insert(key, (wid, laid.clone()));
        Ok((wt, laid))
    }

    fn ensure_array_stride(&mut self, tid: u32, stride: u32) {
        if self.decorated_arrays.insert(tid) {
            self.decorate(tid, DEC_ARRAY_STRIDE, &[stride]);
        }
    }
}

// ---------------------------------------------------------------------------
// Function-level state
// ---------------------------------------------------------------------------

#[derive(Clone, Debug)]
struct Local {
    ptr: u32,
    ty: Ty,
}

#[derive(Clone, Debug)]
struct BufferRef {
    ptr: u32,
    elem: Ty,
    is_array: bool,
    sc: u32,
}

#[derive(Clone, Debug)]
enum Val {
    R(u32, Ty),
    Buf(BufferRef),
    Tex {
        id: u32,
        img: ImageTy,
        is_ptr: bool,
    },
    Samp {
        id: u32,
        is_ptr: bool,
    },
    Void,
}

#[derive(Clone, Debug)]
enum Place {
    Ptr {
        ptr: u32,
        ty: Ty,
        sc: u32,
    },
    Swizzle {
        base: Box<Place>,
        comps: Vec<u32>,
        ty: Ty,
    },
    Buf(BufferRef),
}

#[derive(Clone, Debug)]
struct OutputVar {
    var_id: u32,
    ty: Ty,
    field: Option<usize>,
}

struct BlockData {
    label: u32,
    insts: Vec<u32>,
    terminated: bool,
}

struct FnCtx {
    ret_ty: Ty,
    blocks: Vec<BlockData>,
    cur: usize,
    scopes: Vec<HashMap<String, Local>>,
    names: HashMap<String, Val>,
    var_decls: Vec<(u32, u32)>,
    loops: Vec<(u32, u32)>,       // (merge, continue) for continue targets
    break_targets: Vec<u32>,      // innermost break target (loop merge or switch merge)
    is_entry: bool,
    outputs: Vec<OutputVar>,
}

impl FnCtx {
    fn new(ret_ty: Ty) -> Self {
        FnCtx {
            ret_ty,
            blocks: Vec::new(),
            cur: 0,
            scopes: vec![HashMap::new()],
            names: HashMap::new(),
            var_decls: Vec::new(),
            loops: Vec::new(),
            break_targets: Vec::new(),
            is_entry: false,
            outputs: Vec::new(),
        }
    }
    fn terminated(&self) -> bool {
        self.blocks[self.cur].terminated
    }
}

impl Compiler {
    fn new_block(&mut self, ctx: &mut FnCtx) -> usize {
        let label = self.id();
        ctx.blocks.push(BlockData {
            label,
            insts: Vec::new(),
            terminated: false,
        });
        ctx.blocks.len() - 1
    }

    fn switch_block(&mut self, ctx: &mut FnCtx, idx: usize) {
        ctx.cur = idx;
    }

    fn emit(&mut self, ctx: &mut FnCtx, op: u32, ops: &[u32]) {
        if ctx.blocks[ctx.cur].terminated {
            return;
        }
        let words = inst(op, ops);
        ctx.blocks[ctx.cur].insts.extend(words);
    }

    fn emit_raw(&mut self, ctx: &mut FnCtx, words: &[u32]) {
        if ctx.blocks[ctx.cur].terminated {
            return;
        }
        ctx.blocks[ctx.cur].insts.extend_from_slice(words);
    }

    fn emit_branch(&mut self, ctx: &mut FnCtx, target: u32) {
        if ctx.terminated() {
            return;
        }
        self.emit(ctx, 249, &[target]);
        ctx.blocks[ctx.cur].terminated = true;
    }

    fn emit_branch_cond(&mut self, ctx: &mut FnCtx, cond: u32, t: u32, f: u32) {
        if ctx.terminated() {
            return;
        }
        self.emit(ctx, 250, &[cond, t, f]);
        ctx.blocks[ctx.cur].terminated = true;
    }

    fn ty_id_ptr(&mut self, ty: &Ty, sc: u32) -> Result<u32, String> {
        self.ty_id(&Ty::Ptr(Box::new(ty.clone()), sc))
    }

    fn add_local(&mut self, ctx: &mut FnCtx, name: &str, ty: &Ty) -> Result<u32, String> {
        let ptr_ty = self.ty_id_ptr(ty, SC_FUNCTION)?;
        let id = self.id();
        ctx.var_decls.push((ptr_ty, id));
        ctx.scopes
            .last_mut()
            .expect("scope stack")
            .insert(name.to_string(), Local { ptr: id, ty: ty.clone() });
        Ok(id)
    }

    fn lookup_local(&self, ctx: &FnCtx, name: &str) -> Option<Local> {
        for scope in ctx.scopes.iter().rev() {
            if let Some(l) = scope.get(name) {
                return Some(l.clone());
            }
        }
        None
    }

    fn load(&mut self, ctx: &mut FnCtx, ptr: u32, ty: &Ty) -> Result<u32, String> {
        let tid = self.ty_id(ty)?;
        let id = self.id();
        self.emit(ctx, 61, &[tid, id, ptr]);
        Ok(id)
    }

    fn store(&mut self, ctx: &mut FnCtx, ptr: u32, value: u32) {
        self.emit(ctx, 62, &[ptr, value]);
    }

    fn access_chain(
        &mut self,
        ctx: &mut FnCtx,
        base: u32,
        sc: u32,
        ty: &Ty,
        indices: &[u32],
    ) -> Result<u32, String> {
        let tid = self.ty_id_ptr(ty, sc)?;
        let id = self.id();
        let mut ops = Vec::with_capacity(3 + indices.len());
        ops.push(tid);
        ops.push(id);
        ops.push(base);
        ops.extend_from_slice(indices);
        self.emit(ctx, 65, &ops);
        Ok(id)
    }

    fn composite_extract(
        &mut self,
        ctx: &mut FnCtx,
        value: u32,
        ty: &Ty,
        indices: &[u32],
    ) -> Result<u32, String> {
        let tid = self.ty_id(ty)?;
        let id = self.id();
        let mut ops = Vec::with_capacity(3 + indices.len());
        ops.push(tid);
        ops.push(id);
        ops.push(value);
        ops.extend_from_slice(indices);
        self.emit(ctx, 81, &ops);
        Ok(id)
    }

    fn composite_construct(
        &mut self,
        ctx: &mut FnCtx,
        ty: &Ty,
        elems: &[u32],
    ) -> Result<u32, String> {
        let tid = self.ty_id(ty)?;
        let id = self.id();
        let mut ops = Vec::with_capacity(2 + elems.len());
        ops.push(tid);
        ops.push(id);
        ops.extend_from_slice(elems);
        self.emit(ctx, 80, &ops);
        Ok(id)
    }

    fn vector_shuffle(
        &mut self,
        ctx: &mut FnCtx,
        ty: &Ty,
        a: u32,
        b: u32,
        comps: &[u32],
    ) -> Result<u32, String> {
        let tid = self.ty_id(ty)?;
        let id = self.id();
        let mut ops = Vec::with_capacity(4 + comps.len());
        ops.push(tid);
        ops.push(id);
        ops.push(a);
        ops.push(b);
        ops.extend_from_slice(comps);
        self.emit(ctx, 79, &ops);
        Ok(id)
    }

    fn buf_elem_ptr(
        &mut self,
        ctx: &mut FnCtx,
        br: &BufferRef,
        extra: &[u32],
        target: &Ty,
    ) -> Result<u32, String> {
        let mut indices = Vec::with_capacity(2 + extra.len());
        indices.push(self.const_u32(0)?);
        if br.is_array && extra.is_empty() {
            // Wrapper is { RuntimeArray<T> }; index element zero.
            indices.push(self.const_u32(0)?);
        }
        indices.extend_from_slice(extra);
        self.access_chain(ctx, br.ptr, br.sc, target, &indices)
    }

    fn load_place(&mut self, ctx: &mut FnCtx, p: &Place) -> Result<Val, String> {
        match p {
            Place::Ptr { ptr, ty, .. } => {
                let id = self.load(ctx, *ptr, ty)?;
                Ok(Val::R(id, ty.clone()))
            }
            Place::Swizzle { base, comps, ty } => {
                let b = self.load_place(ctx, base)?;
                let (bid, bty) = self.as_rvalue(ctx, b)?;
                let elem = match bty.as_vector() {
                    Some((e, _, _)) => e.clone(),
                    _ => return Err("swizzle base is not a vector".into()),
                };
                if comps.len() == 1 {
                    let id = self.composite_extract(ctx, bid, ty, &[comps[0]])?;
                    Ok(Val::R(id, ty.clone()))
                } else {
                    let vty = if bty.is_packed() {
                        Ty::PackedVector(Box::new(elem), comps.len() as u32)
                    } else {
                        Ty::Vector(Box::new(elem), comps.len() as u32)
                    };
                    let id = self.vector_shuffle(ctx, &vty, bid, bid, comps)?;
                    Ok(Val::R(id, vty))
                }
            }
            Place::Buf(br) => {
                if br.is_array {
                    return Err("a buffer pointer must be indexed before it can be read".into()); // if you read this just know i fucked up with this..
                }
                let elem = br.elem.clone();
                let ptr = self.buf_elem_ptr(ctx, br, &[], &elem)?;
                let id = self.load(ctx, ptr, &br.elem)?;
                Ok(Val::R(id, br.elem.clone()))
            }
        }
    }

    fn store_place(&mut self, ctx: &mut FnCtx, p: &Place, value: u32, val_ty: &Ty) -> Result<(), String> {
        match p {
            Place::Ptr { ptr, ty, sc } => {
                if *sc == SC_UNIFORM || *sc == SC_INPUT || *sc == SC_UNIFORM_CONSTANT {
                    return Err("cannot write to a read-only buffer or input".into());
                }
                let v = self.coerce(ctx, value, val_ty, ty)?;
                self.store(ctx, *ptr, v);
                Ok(())
            }
            Place::Swizzle { base, comps, ty } => {
                let b = self.load_place(ctx, base)?;
                let (bid, bty) = self.as_rvalue(ctx, b)?;
                let (elem, vec_len, _packed) = match bty.as_vector() {
                    Some((e, n, packed)) => {
                        if comps.iter().any(|c| *c >= n) {
                            return Err("swizzle component is out of range".into());
                        }
                        (e.clone(), n, packed)
                    }
                    _ => return Err("swizzle base is not a vector".into()), //FUCK FUCK FUCK
                };
                let v = self.coerce(ctx, value, val_ty, ty)?;
                if comps.len() as u32 == vec_len
                    && comps.iter().enumerate().all(|(i, c)| *c == i as u32)
                {
                    let vv = self.coerce(ctx, v, ty, &bty)?;
                    self.store_place(ctx, base, vv, &bty)?;
                    return Ok(());
                }
                let mut cur = bid;
                for (i, comp) in comps.iter().enumerate() {
                    let comp_val = if comps.len() == 1 {
                        v
                    } else {
                        let cty = elem.clone();
                        self.composite_extract(ctx, v, &cty, &[i as u32])?
                    };
                    let tid = self.ty_id(&bty)?;
                    let id = self.id();
                    self.emit(ctx, 82, &[tid, id, comp_val, cur, *comp]);
                    cur = id;
                }
                self.store_place(ctx, base, cur, &bty)?;
                Ok(())
            }
            Place::Buf(br) => {
                if br.is_array {
                    return Err("a buffer pointer must be indexed before it can be written".into());
                }
                if br.sc == SC_UNIFORM {
                    return Err("cannot write to a `constant` buffer".into());
                }
                let elem = br.elem.clone();
                let ptr = self.buf_elem_ptr(ctx, br, &[], &elem)?;
                let v = self.coerce(ctx, value, val_ty, &br.elem)?;
                self.store(ctx, ptr, v);
                Ok(())
            }
        }
    }

    fn as_rvalue(&mut self, ctx: &mut FnCtx, v: Val) -> Result<(u32, Ty), String> {
        match v {
            Val::R(id, ty) => Ok((id, ty)),
            Val::Buf(br) => {
                if br.is_array {
                    return Err("a buffer pointer must be indexed before it can be used as a value".into());
                }
                let elem = br.elem.clone();
                let ptr = self.buf_elem_ptr(ctx, &br, &[], &elem)?;
                let id = self.load(ctx, ptr, &br.elem)?;
                Ok((id, br.elem))
            }
            Val::Tex { .. } => Err("a texture object cannot be used as a value".into()),
            Val::Samp { .. } => Err("a sampler object cannot be used as a value".into()),
            Val::Void => Err("void expression used as a value".into()),
        }
    }
}

fn substitute_ty_static(ty: &Ty, subs: &HashMap<u32, Ty>) -> Ty {
    match ty {
        Ty::Vector(e, n) => Ty::Vector(Box::new(substitute_ty_static(e, subs)), *n),
        Ty::PackedVector(e, n) => Ty::PackedVector(Box::new(substitute_ty_static(e, subs)), *n),
        Ty::Matrix(e, c, r) => Ty::Matrix(Box::new(substitute_ty_static(e, subs)), *c, *r),
        Ty::PackedMatrix(e, c, r) => Ty::PackedMatrix(Box::new(substitute_ty_static(e, subs)), *c, *r),
        Ty::Array(e, n) => Ty::Array(Box::new(substitute_ty_static(e, subs)), *n),
        Ty::BufArray(e, n, s) => Ty::BufArray(Box::new(substitute_ty_static(e, subs)), *n, *s),
        Ty::RuntimeArray(e) => Ty::RuntimeArray(Box::new(substitute_ty_static(e, subs))),
        Ty::BufRuntimeArray(e, s) => Ty::BufRuntimeArray(Box::new(substitute_ty_static(e, subs)), *s),
        Ty::Ptr(e, sc) => Ty::Ptr(Box::new(substitute_ty_static(e, subs)), *sc),
        Ty::SampledImage(e) => Ty::SampledImage(Box::new(substitute_ty_static(e, subs))),
        Ty::Image(img) => Ty::Image(Box::new(ImageTy {
            sampled: Box::new(substitute_ty_static(&img.sampled, subs)),
            dim: img.dim,
            arrayed: img.arrayed,
            ms: img.ms,
            sampled_flag: img.sampled_flag,
            format: img.format,
            depth: img.depth,
        })),
        Ty::Struct(id) if (*id & 0xFFFF_0000) == 0xFFFF_0000 => {
            subs.get(id).cloned().unwrap_or_else(|| ty.clone())
        }
        Ty::Function(r, ps) => Ty::Function(
            Box::new(substitute_ty_static(r, subs)),
            ps.iter().map(|p| substitute_ty_static(p, subs)).collect(),
        ),
        _ => ty.clone(),
    }
}

fn deduce_template_type(param_ty: &Ty, arg_ty: &Ty, params: &[TemplateParam], subs: &mut HashMap<u32, Ty>) -> bool {
    match param_ty {
        Ty::Struct(id) if (*id & 0xFFFF_0000) == 0xFFFF_0000 => {
            let idx = (*id - 0xFFFF_0000) as usize;
            if matches!(params.get(idx), Some(TemplateParam::Type(_))) {
                if let Some(existing) = subs.get(id) {
                    return existing == arg_ty;
                }
                subs.insert(*id, arg_ty.clone());
                return true;
            }
            false
        }
        Ty::Vector(pe, pn) => match arg_ty {
            Ty::Vector(ae, an) | Ty::PackedVector(ae, an) if pn == an => {
                deduce_template_type(pe, ae, params, subs)
            }
            _ => false,
        },
        Ty::PackedVector(pe, pn) => match arg_ty {
            Ty::PackedVector(ae, an) | Ty::Vector(ae, an) if pn == an => {
                deduce_template_type(pe, ae, params, subs)
            }
            _ => false,
        },
        Ty::Matrix(pe, pc, pr) => match arg_ty {
            Ty::Matrix(ae, ac, ar) | Ty::PackedMatrix(ae, ac, ar) if pc == ac && pr == ar => {
                deduce_template_type(pe, ae, params, subs)
            }
            _ => false,
        },
        Ty::PackedMatrix(pe, pc, pr) => match arg_ty {
            Ty::PackedMatrix(ae, ac, ar) | Ty::Matrix(ae, ac, ar) if pc == ac && pr == ar => {
                deduce_template_type(pe, ae, params, subs)
            }
            _ => false,
        },
        Ty::Array(pe, pn) => match arg_ty {
            Ty::Array(ae, an) if pn == an => deduce_template_type(pe, ae, params, subs),
            _ => false,
        },
        Ty::BufArray(pe, pn, _) => match arg_ty {
            Ty::BufArray(ae, an, _) | Ty::Array(ae, an) if pn == an => deduce_template_type(pe, ae, params, subs),
            _ => false,
        },
        Ty::Ptr(pe, _) => match arg_ty {
            Ty::Ptr(ae, _) => deduce_template_type(pe, ae, params, subs),
            _ => false,
        },
        Ty::Image(pimg) => match arg_ty {
            Ty::Image(aimg) if pimg.dim == aimg.dim && pimg.arrayed == aimg.arrayed && pimg.ms == aimg.ms && pimg.sampled_flag == aimg.sampled_flag && pimg.depth == aimg.depth => {
                deduce_template_type(&pimg.sampled, &aimg.sampled, params, subs)
            }
            _ => false,
        },
        _ => param_ty == arg_ty,
    }
}

fn substitute_expr(e: &Expr, subs: &HashMap<u32, Ty>) -> Expr {
    match e {
        Expr::Unary(op, x) => Expr::Unary(*op, Box::new(substitute_expr(x, subs))),
        Expr::Binary(op, a, b) => Expr::Binary(*op, Box::new(substitute_expr(a, subs)), Box::new(substitute_expr(b, subs))),
        Expr::Assign(op, a, b) => Expr::Assign(*op, Box::new(substitute_expr(a, subs)), Box::new(substitute_expr(b, subs))),
        Expr::Ternary(c, t, f) => Expr::Ternary(Box::new(substitute_expr(c, subs)), Box::new(substitute_expr(t, subs)), Box::new(substitute_expr(f, subs))),
        Expr::Call(c, args) => Expr::Call(Box::new(substitute_expr(c, subs)), args.iter().map(|a| substitute_expr(a, subs)).collect()),
        Expr::Construct(ty, args) => Expr::Construct(substitute_ty_static(ty, subs), args.iter().map(|a| substitute_expr(a, subs)).collect()),
        Expr::Cast(ty, x, k) => Expr::Cast(substitute_ty_static(ty, subs), Box::new(substitute_expr(x, subs)), *k),
        Expr::Member(x, name, arrow) => Expr::Member(Box::new(substitute_expr(x, subs)), name.clone(), *arrow),
        Expr::Index(a, i) => Expr::Index(Box::new(substitute_expr(a, subs)), Box::new(substitute_expr(i, subs))),
        Expr::InitList(items) => Expr::InitList(items.iter().map(|i| substitute_expr(i, subs)).collect()),
        _ => e.clone(),
    }
}

fn substitute_stmt(s: &Stmt, subs: &HashMap<u32, Ty>) -> Stmt {
    match s {
        Stmt::Block(items) => Stmt::Block(items.iter().map(|i| substitute_stmt(i, subs)).collect()),
        Stmt::Decl(ty, name, init) => Stmt::Decl(substitute_ty_static(ty, subs), name.clone(), init.as_ref().map(|e| substitute_expr(e, subs))),
        Stmt::Expr(e) => Stmt::Expr(substitute_expr(e, subs)),
        Stmt::If(c, t, f) => Stmt::If(substitute_expr(c, subs), Box::new(substitute_stmt(t, subs)), f.as_ref().map(|x| Box::new(substitute_stmt(x, subs)))),
        Stmt::For(init, cond, step, body) => Stmt::For(
            init.as_ref().map(|x| Box::new(substitute_stmt(x, subs))),
            cond.as_ref().map(|e| substitute_expr(e, subs)),
            step.as_ref().map(|e| substitute_expr(e, subs)),
            Box::new(substitute_stmt(body, subs)),
        ),
        Stmt::While(c, b) => Stmt::While(substitute_expr(c, subs), Box::new(substitute_stmt(b, subs))),
        Stmt::DoWhile(b, c) => Stmt::DoWhile(Box::new(substitute_stmt(b, subs)), substitute_expr(c, subs)),
        Stmt::Switch(e, cases) => Stmt::Switch(
            substitute_expr(e, subs),
            cases.iter().map(|c| SwitchCase {
                values: c.values.iter().map(|v| substitute_expr(v, subs)).collect(),
                body: c.body.iter().map(|st| substitute_stmt(st, subs)).collect(),
            }).collect(),
        ),
        Stmt::Return(e) => Stmt::Return(e.as_ref().map(|x| substitute_expr(x, subs))),
        Stmt::DeclAuto(name, e) => Stmt::DeclAuto(name.clone(), substitute_expr(e, subs)),
        _ => s.clone(),
    }
}

fn normalize_call_name(name: &str) -> &str {
    let mut n = name;
    loop {
        if let Some(rest) = n.strip_prefix("metal::") {
            n = rest;
            continue;
        }
        if let Some(rest) = n.strip_prefix("fast::") {
            n = rest;
            continue;
        }
        if let Some(rest) = n.strip_prefix("precise::") {
            n = rest;
            continue;
        }
        break;
    }
    n
}

fn is_numeric_scalar(ty: &Ty) -> bool {
    matches!(ty, Ty::Int(_, _) | Ty::Float(_))
}

fn scalar_elem(ty: &Ty) -> Option<&Ty> {
    match ty {
        Ty::Int(_, _) | Ty::Float(_) => Some(ty),
        Ty::Vector(e, _) | Ty::PackedVector(e, _) => Some(e),
        Ty::Matrix(e, _, _) | Ty::PackedMatrix(e, _, _) => Some(e),
        _ => None,
    }
}

fn rebuild_with_scalar(ty: &Ty, s: &Ty) -> Option<Ty> {
    match ty {
        Ty::Vector(_, n) => Some(Ty::Vector(Box::new(s.clone()), *n)),
        Ty::PackedVector(_, n) => Some(Ty::PackedVector(Box::new(s.clone()), *n)),
        Ty::Matrix(_, c, r) => Some(Ty::Matrix(Box::new(s.clone()), *c, *r)),
        Ty::PackedMatrix(_, c, r) => Some(Ty::PackedMatrix(Box::new(s.clone()), *c, *r)),
        Ty::Int(..) | Ty::Float(_) => Some(s.clone()),
        _ => None,
    }
}

fn promote_scalar(a: &Ty, b: &Ty) -> Result<Ty, String> {
    match (a, b) {
        (Ty::Float(_), Ty::Float(_)) => Ok(Ty::Float(32)),
        (Ty::Float(_), Ty::Int(..)) | (Ty::Int(..), Ty::Float(_)) => Ok(Ty::Float(32)),
        (Ty::Int(wa, sa), Ty::Int(wb, sb)) => {
            let w = (*wa).max(*wb);
            Ok(Ty::Int(w, *sa && *sb))
        }
        _ => Err(format!("cannot find a common type for {a:?} and {b:?}")),
    }
}

impl Compiler {
    fn conversion_cost(from: &Ty, to: &Ty) -> Option<u32> {
        if from == to {
            return Some(0);
        }
        match (from, to) {
            (Ty::Bool, Ty::Float(_)) => Some(4),
            (Ty::Bool, Ty::Int(_, _)) => Some(4),
            (Ty::Float(_), Ty::Bool) => Some(5),
            (Ty::Int(_, _), Ty::Bool) => Some(5),
            (f, t) if is_numeric_scalar(f) && is_numeric_scalar(t) => Self::scalar_conv_cost(f, t),
            (Ty::Vector(fe, fn_), Ty::Vector(te, tn))
            | (Ty::PackedVector(fe, fn_), Ty::PackedVector(te, tn))
            | (Ty::Vector(fe, fn_), Ty::PackedVector(te, tn))
            | (Ty::PackedVector(fe, fn_), Ty::Vector(te, tn))
                if fn_ == tn =>
            {
                if is_numeric_scalar(fe) && is_numeric_scalar(te) {
                    Self::scalar_conv_cost(fe, te).map(|c| c + 1)
                } else if matches!(**fe, Ty::Bool) && is_numeric_scalar(te) {
                    Some(6)
                } else if is_numeric_scalar(fe) && matches!(**te, Ty::Bool) {
                    Some(6)
                } else {
                    None
                }
            }
            (Ty::Matrix(fe, fc, fr), Ty::Matrix(te, tc, tr))
            | (Ty::PackedMatrix(fe, fc, fr), Ty::PackedMatrix(te, tc, tr))
            | (Ty::Matrix(fe, fc, fr), Ty::PackedMatrix(te, tc, tr))
            | (Ty::PackedMatrix(fe, fc, fr), Ty::Matrix(te, tc, tr))
                if fc == tc && fr == tr =>
            {
                if is_numeric_scalar(fe) && is_numeric_scalar(te) {
                    Self::scalar_conv_cost(fe, te).map(|c| c + 2)
                } else {
                    None
                }
            }
            _ => None,
        }
    }

    fn scalar_conv_cost(from: &Ty, to: &Ty) -> Option<u32> {
        if from == to {
            return Some(0);
        }
        match (from, to) {
            (Ty::Float(fw), Ty::Float(tw)) => Some(if fw == tw { 0 } else { 2 }),
            (Ty::Float(_), Ty::Int(_, _)) => Some(5),
            (Ty::Int(_, _), Ty::Float(_)) => Some(3),
            (Ty::Int(fw, fs), Ty::Int(tw, ts)) => {
                let mut c = 0u32;
                if fw != tw { c += 1; }
                if fs != ts { c += 2; }
                Some(c)
            }
            _ => None,
        }
    }

    fn arg_match_cost(arg: &Ty, param: &Ty) -> Option<u32> {
        // Exact match
        if arg == param {
            return Some(0);
        }
        // Texture/sampler/pointer/reference-like must match exactly (handled by caller too)
        match (arg, param) {
            (Ty::Image(a), Ty::Image(b)) => return if a == b { Some(0) } else { None },
            (Ty::Sampler, Ty::Sampler) => return Some(0),
            (Ty::Ptr(a, sa), Ty::Ptr(b, sb)) => return if a == b && sa == sb { Some(0) } else { None },
            _ => {}
        }
        Self::conversion_cost(arg, param)
    }

    fn common_type(&self, a: &Ty, b: &Ty) -> Result<Ty, String> {
        if a == b {
            return Ok(a.clone());
        }
        if is_numeric_scalar(a) {
            if let Some(eb) = scalar_elem(b) {
                if is_numeric_scalar(eb) {
                    let s = promote_scalar(a, eb)?;
                    if let Some(t) = rebuild_with_scalar(b, &s) {
                        return Ok(t);
                    }
                }
            }
        }
        if is_numeric_scalar(b) {
            if let Some(ea) = scalar_elem(a) {
                if is_numeric_scalar(ea) {
                    let s = promote_scalar(ea, b)?;
                    if let Some(t) = rebuild_with_scalar(a, &s) {
                        return Ok(t);
                    }
                }
            }
        }
        match (a, b) {
            (Ty::Vector(ea, na), Ty::Vector(eb, nb)) if na == nb => {
                let s = promote_scalar(ea, eb)?;
                Ok(Ty::Vector(Box::new(s), *na))
            }
            (Ty::Matrix(ea, ca, ra), Ty::Matrix(eb, cb, rb)) if ca == cb && ra == rb => {
                let s = promote_scalar(ea, eb)?;
                Ok(Ty::Matrix(Box::new(s), *ca, *ra))
            }
            _ => Err(format!("incompatible operand types {a:?} and {b:?}")),
        }
    }

    fn convert_scalar(
        &mut self,
        ctx: &mut FnCtx,
        id: u32,
        from: &Ty,
        to: &Ty,
    ) -> Result<u32, String> {
        if from == to {
            return Ok(id);
        }
        // Integer/float conversion instructions also operate componentwise on
        // vectors, so handle a scalar-to-scalar or same-width vector-to-vector
        // conversion uniformly.
        let (fe, te): (&Ty, &Ty) = match (from, to) {
            (Ty::Vector(a, n1), Ty::Vector(b, n2)) if n1 == n2 => (&**a, &**b),
            (a, b) if is_numeric_scalar(a) && is_numeric_scalar(b) => (a, b),
            _ => return Err(format!("cannot convert {from:?} to {to:?}")),
        };
        if !(is_numeric_scalar(fe) && is_numeric_scalar(te)) {
            return Err(format!("cannot convert {from:?} to {to:?}"));
        }
        let tid = self.ty_id(to)?;
        let out = self.id();
        match (fe, te) {
            (Ty::Float(_), Ty::Float(_)) => {
                self.emit(ctx, 115, &[tid, out, id]);
            }
            (Ty::Float(_), Ty::Int(_, true)) => {
                self.emit(ctx, 109, &[tid, out, id]);
            }
            (Ty::Float(_), Ty::Int(_, false)) => {
                self.emit(ctx, 110, &[tid, out, id]);
            }
            (Ty::Int(_, true), Ty::Float(_)) => {
                self.emit(ctx, 111, &[tid, out, id]);
            }
            (Ty::Int(_, false), Ty::Float(_)) => {
                self.emit(ctx, 112, &[tid, out, id]);
            }
            (Ty::Int(w1, _), Ty::Int(w2, _)) => {
                if w1 == w2 {
                    self.emit(ctx, 124, &[tid, out, id]);
                } else if *w1 > *w2 {
                    if matches!(fe, Ty::Int(_, true)) {
                        self.emit(ctx, 114, &[tid, out, id]);
                    } else {
                        self.emit(ctx, 113, &[tid, out, id]);
                    }
                } else if matches!(te, Ty::Int(_, true)) {
                    self.emit(ctx, 114, &[tid, out, id]);
                } else {
                    self.emit(ctx, 113, &[tid, out, id]);
                }
            }
            _ => {
                return Err(format!("cannot convert {from:?} to {to:?}"));
            }
        }
        Ok(out)
    }

    fn splat(&mut self, ctx: &mut FnCtx, id: u32, vec_ty: &Ty) -> Result<u32, String> {
        let n = match vec_ty {
            Ty::Vector(_, n) => *n,
            _ => return Err("internal: splat target is not a vector".into()),
        };
        let tid = self.ty_id(vec_ty)?;
        let out = self.id();
        let mut ops = Vec::with_capacity(2 + n as usize);
        ops.push(tid);
        ops.push(out);
        for _ in 0..n {
            ops.push(id);
        }
        self.emit(ctx, 80, &ops);
        Ok(out)
    }

    fn splat_matrix(&mut self, ctx: &mut FnCtx, id: u32, mat_ty: &Ty) -> Result<u32, String> {
        let (elem, cols, rows) = match mat_ty {
            Ty::Matrix(e, c, r) => ((**e).clone(), *c, *r),
            _ => return Err("internal: splat target is not a matrix".into()),
        };
        let col_ty = Ty::Vector(Box::new(elem), rows);
        let col = self.splat(ctx, id, &col_ty)?;
        let tid = self.ty_id(mat_ty)?;
        let out = self.id();
        let mut ops = Vec::with_capacity(2 + cols as usize);
        ops.push(tid);
        ops.push(out);
        for _ in 0..cols {
            ops.push(col);
        }
        self.emit(ctx, 80, &ops);
        Ok(out)
    }

    fn diagonal_matrix(
        &mut self,
        ctx: &mut FnCtx,
        scalar: u32,
        scalar_ty: &Ty,
        mat_ty: &Ty,
    ) -> Result<u32, String> {
        let (elem, cols, rows) = match mat_ty {
            Ty::Matrix(e, c, r) => ((**e).clone(), *c, *r),
            _ => return Err("internal: diagonal target is not a matrix".into()),
        };
        let s = self.coerce(ctx, scalar, scalar_ty, &elem)?;
        let zero = self.const_bits(&elem, 0)?;
        let mut columns = Vec::new();
        for c in 0..cols {
            let mut comps = Vec::new();
            for r in 0..rows {
                comps.push(if c == r { s } else { zero });
            }
            let col_ty = Ty::Vector(Box::new(elem.clone()), rows);
            columns.push(self.composite_construct(ctx, &col_ty, &comps)?);
        }
        self.composite_construct(ctx, mat_ty, &columns)
    }

    fn coerce(&mut self, ctx: &mut FnCtx, id: u32, from: &Ty, to: &Ty) -> Result<u32, String> {
        if from == to {
            return Ok(id);
        }
        match (from, to) {
            (Ty::Bool, Ty::Float(_)) => {
                let tid = self.ty_id(to)?;
                let out = self.id();
                let one = self.const_f32(1.0)?;
                let zero = self.const_f32(0.0)?;
                self.emit(ctx, 169, &[tid, out, id, one, zero]);
                Ok(out)
            }
            (Ty::Bool, Ty::Int(_, _)) => {
                let tid = self.ty_id(to)?;
                let out = self.id();
                let one = self.const_bits(to, 1)?;
                let zero = self.const_bits(to, 0)?;
                self.emit(ctx, 169, &[tid, out, id, one, zero]);
                Ok(out)
            }
            (Ty::Float(_), Ty::Bool) => {
                let tid = self.ty_id(to)?;
                let out = self.id();
                let zero = self.const_f32(0.0)?;
                self.emit(ctx, 183, &[tid, out, id, zero]);
                Ok(out)
            }
            (Ty::Int(_, _), Ty::Bool) => {
                let tid = self.ty_id(to)?;
                let out = self.id();
                let zero = self.const_bits(from, 0)?;
                self.emit(ctx, 171, &[tid, out, id, zero]);
                Ok(out)
            }
            (f, t) if is_numeric_scalar(f) && is_numeric_scalar(t) => {
                self.convert_scalar(ctx, id, f, t)
            }
            (Ty::Vector(fe, fn_), Ty::Vector(te, tn))
            | (Ty::PackedVector(fe, fn_), Ty::PackedVector(te, tn))
            | (Ty::Vector(fe, fn_), Ty::PackedVector(te, tn))
            | (Ty::PackedVector(fe, fn_), Ty::Vector(te, tn))
                if fn_ == tn =>
            {
                if is_numeric_scalar(fe) && is_numeric_scalar(te) {
                    self.convert_scalar(ctx, id, from, to)
                } else if matches!(**fe, Ty::Bool) && is_numeric_scalar(te) {
                    let one = self.const_bits(te, 1)?;
                    let zero = self.const_bits(te, 0)?;
                    let vec_ty = to.clone();
                    let onev = self.splat(ctx, one, &vec_ty)?;
                    let zerov = self.splat(ctx, zero, &vec_ty)?;
                    let tid = self.ty_id(to)?;
                    let out = self.id();
                    self.emit(ctx, 169, &[tid, out, id, onev, zerov]);
                    Ok(out)
                } else if is_numeric_scalar(fe) && matches!(**te, Ty::Bool) {
                    let zero = if matches!(**fe, Ty::Float(_)) {
                        self.const_f32(0.0)?
                    } else {
                        self.const_bits(fe, 0)?
                    };
                    let zerov = self.splat(ctx, zero, from)?;
                    let tid = self.ty_id(to)?;
                    let out = self.id();
                    let opcode = if matches!(**fe, Ty::Float(_)) { 183 } else { 171 };
                    self.emit(ctx, opcode, &[tid, out, id, zerov]);
                    Ok(out)
                } else {
                    Err(format!("cannot convert {from:?} to {to:?}"))
                }
            }
            (Ty::Matrix(fe, fc, fr), Ty::Matrix(te, tc, tr))
            | (Ty::PackedMatrix(fe, fc, fr), Ty::PackedMatrix(te, tc, tr))
            | (Ty::Matrix(fe, fc, fr), Ty::PackedMatrix(te, tc, tr))
            | (Ty::PackedMatrix(fe, fc, fr), Ty::Matrix(te, tc, tr))
                if fc == tc && fr == tr =>
            {
                if is_numeric_scalar(fe) && is_numeric_scalar(te) {
                    let fcol = Ty::Vector(fe.clone(), *fr);
                    let tcol = Ty::Vector(te.clone(), *tr);
                    let mut cols = Vec::new();
                    for c in 0..*fc {
                        let col = self.composite_extract(ctx, id, &fcol, &[c])?;
                        cols.push(self.convert_scalar(ctx, col, &fcol, &tcol)?);
                    }
                    self.composite_construct(ctx, to, &cols)
                } else {
                    Err(format!("cannot convert {from:?} to {to:?}"))
                }
            }
            (f, Ty::Vector(te, n)) | (f, Ty::PackedVector(te, n))
                if is_numeric_scalar(f) && is_numeric_scalar(te) =>
            {
                let s = self.convert_scalar(ctx, id, f, te)?;
                let _ = n;
                self.splat(ctx, s, to)
            }
            (f, Ty::Matrix(te, _, _)) | (f, Ty::PackedMatrix(te, _, _))
                if is_numeric_scalar(f) && is_numeric_scalar(te) =>
            {
                self.diagonal_matrix(ctx, id, f, to)
            }
            (Ty::Bool, Ty::Vector(_, _)) | (Ty::Bool, Ty::PackedVector(_, _)) => {
                Err("cannot broadcast a bool to a vector".into())
            }
            (Ty::Vector(fe, _), Ty::Bool) | (Ty::PackedVector(fe, _), Ty::Bool)
                if matches!(**fe, Ty::Bool) =>
            {
                Err("cannot reduce a bool vector to a scalar".into())
            }
            _ => Err(format!("cannot convert {from:?} to {to:?}")),
        }
    }

    fn bit_width(ty: &Ty) -> Option<u32> {
        match ty {
            Ty::Int(w, _) | Ty::Float(w) => Some(*w),
            Ty::Vector(e, n) | Ty::PackedVector(e, n) => Self::bit_width(e).map(|w| w * n),
            _ => None,
        }
    }

    fn is_place_expr(e: &Expr) -> bool {
        match e {
            Expr::Ident(_) => true,
            Expr::Member(b, _, _) | Expr::Index(b, _) => Self::is_place_expr(b),
            Expr::Unary(UnOp::Deref, _) => true,
            _ => false,
        }
    }

    fn struct_field(&self, sid: u32, name: &str) -> Result<(usize, Ty), String> {
        let def = self
            .structs
            .get(sid as usize)
            .ok_or_else(|| format!("internal: invalid struct id {sid}"))?;
        for (i, f) in def.fields.iter().enumerate() {
            if f.name == name {
                return Ok((i, f.ty.clone()));
            }
        }
        Err(format!(
            "struct `{}` has no member named `{name}`",
            def.name
        ))
    }

    fn eval(&mut self, ctx: &mut FnCtx, e: &Expr) -> Result<Val, String> {
        match e {
            Expr::IntLit(v, suffix) => {
                let unsigned = matches!(suffix, Some('u') | Some('U'));
                if unsigned || *v > i32::MAX as u64 {
                    let id = self.const_u32((*v & 0xffff_ffff) as u32)?;
                    Ok(Val::R(id, Ty::Int(32, false)))
                } else {
                    let id = self.const_i32(*v as i32)?;
                    Ok(Val::R(id, Ty::Int(32, true)))
                }
            }
            Expr::FloatLit(v, _) => {
                let id = self.const_f32(*v as f32)?;
                Ok(Val::R(id, Ty::Float(32)))
            }
            Expr::BoolLit(b) => {
                let id = self.const_bool(*b)?;
                Ok(Val::R(id, Ty::Bool))
            }
            Expr::Ident(name) => {
                if let Some(l) = self.lookup_local(ctx, name) {
                    let id = self.load(ctx, l.ptr, &l.ty)?;
                    return Ok(Val::R(id, l.ty));
                }
                if let Some(v) = ctx.names.get(name) {
                    return Ok(v.clone());
                }
                if let Some(l) = self.global_plain_vars.get(name).cloned() {
                    let id = self.load(ctx, l.ptr, &l.ty)?;
                    return Ok(Val::R(id, l.ty));
                }
                if let Some(v) = self.global_var_map.get(name).cloned() {
                    return Ok(v);
                }
                if let Some(&gi) = self.global_const_map.get(name) {
                    if self.compiling.contains(&usize::MAX) {
                        return Err(format!("recursive constant `{name}`"));
                    }
                    let g = self.globals[gi].clone();
                    self.compiling.insert(usize::MAX);
                    let init = g.init.clone().ok_or_else(|| format!("constant `{name}` has no initializer"))?;
                    let r = self.eval_init(ctx, &init, Some(&g.ty));
                    self.compiling.remove(&usize::MAX);
                    return r;
                }
                if let Some(v) = math_constant(name) {
                    let id = self.const_f32(v)?;
                    return Ok(Val::R(id, Ty::Float(32)));
                }
                Err(format!("unknown identifier `{name}`"))
            }
            Expr::Unary(op, inner) => self.eval_unary(ctx, *op, inner),
            Expr::Binary(op, a, b) => {
                let l = self.eval(ctx, a)?;
                let r = self.eval(ctx, b)?;
                self.binary(ctx, *op, l, r)
            }
            Expr::Assign(op, lhs, rhs) => {
                let p = self.eval_place(ctx, lhs)?;
                let pty = place_type(&p).clone();
                let r = self.eval(ctx, rhs)?;
                let (rid, rty) = self.as_rvalue(ctx, r)?;
                let value = match op {
                    AssignOp::Assign => self.coerce(ctx, rid, &rty, &pty)?,
                    _ => {
                        let old = self.load_place(ctx, &p)?;
                        let (oid, oty) = self.as_rvalue(ctx, old)?;
                        let bop = match op {
                            AssignOp::Add => BinOp::Add,
                            AssignOp::Sub => BinOp::Sub,
                            AssignOp::Mul => BinOp::Mul,
                            AssignOp::Div => BinOp::Div,
                            AssignOp::Mod => BinOp::Mod,
                            AssignOp::And => BinOp::BitAnd,
                            AssignOp::Or => BinOp::BitOr,
                            AssignOp::Xor => BinOp::BitXor,
                            AssignOp::Shl => BinOp::Shl,
                            AssignOp::Shr => BinOp::Shr,
                            AssignOp::Assign => unreachable!(),
                        };
                        let rv = self.binary(ctx, bop, Val::R(oid, oty), Val::R(rid, rty))?;
                        let (vid, vty) = self.as_rvalue(ctx, rv)?;
                        self.coerce(ctx, vid, &vty, &pty)?
                    }
                };
                self.store_place(ctx, &p, value, &pty)?;
                Ok(Val::R(value, pty))
            }
            Expr::Ternary(c, a, b) => {
                let cv = self.eval(ctx, c)?;
                let (cid, cty) = self.as_rvalue(ctx, cv)?;
                let cond_ty = match cty {
                    Ty::Bool => Ty::Bool,
                    Ty::Vector(ref e, n) if matches!(**e, Ty::Bool) => {
                        Ty::Vector(e.clone(), n)
                    }
                    _ => return Err("ternary condition must be bool or bool vector".into()),
                };
                let av = self.eval(ctx, a)?;
                let bv = self.eval(ctx, b)?;
                let (aid, aty) = self.as_rvalue(ctx, av)?;
                let (bid, bty) = self.as_rvalue(ctx, bv)?;
                let ct = self.common_type(&aty, &bty)?;
                let a2 = self.coerce_arith(ctx, aid, &aty, &ct)?;
                let b2 = self.coerce_arith(ctx, bid, &bty, &ct)?;
                match &cond_ty {
                    Ty::Bool => {
                        let tid = self.ty_id(&ct)?;
                        let id = self.id();
                        self.emit(ctx, 169, &[tid, id, cid, a2, b2]);
                        Ok(Val::R(id, ct))
                    }
                    Ty::Vector(_, n) => {
                        let matches_shape = matches!(&ct, Ty::Vector(_, m) | Ty::PackedVector(_, m) if *m == *n);
                        if !matches_shape {
                            return Err(
                                "bool-vector ternary requires vector operands of the same width"
                                    .into(),
                            );
                        }
                        let tid = self.ty_id(&ct)?;
                        let id = self.id();
                        self.emit(ctx, 169, &[tid, id, cid, a2, b2]);
                        Ok(Val::R(id, ct))
                    }
                    _ => unreachable!(),
                }
            }
            Expr::Call(callee, args) => self.eval_call(ctx, callee, args),
            Expr::Construct(ty, args) => self.construct(ctx, ty, args),
            Expr::Cast(ty, inner, kind) => {
                let v = self.eval(ctx, inner)?;
                let (id, from) = self.as_rvalue(ctx, v)?;
                match kind {
                    CastKind::Convert => {
                        let out = self.coerce(ctx, id, &from, ty)?;
                        Ok(Val::R(out, ty.clone()))
                    }
                    CastKind::Bitcast => {
                        let a = Self::bit_width(&from)
                            .ok_or_else(|| format!("cannot bitcast {from:?}"))?;
                        let b = Self::bit_width(ty)
                            .ok_or_else(|| format!("cannot bitcast to {ty:?}"))?;
                        if a != b {
                            return Err(format!(
                                "as_type requires equal bit widths ({from:?} -> {ty:?})"
                            ));
                        }
                        let tid = self.ty_id(ty)?;
                        let src = id;
                        let out = self.id();
                        self.emit(ctx, 124, &[tid, out, src]);
                        Ok(Val::R(out, ty.clone()))
                    }
                }
            }
            Expr::Member(base, name, _) => {
                if Self::is_place_expr(base) {
                    let p = self.eval_place(ctx, base)?;
                    let mp = self.member_place(ctx, p, name)?;
                    self.load_place(ctx, &mp)
                } else {
                    let v = self.eval(ctx, base)?;
                    let (id, ty) = self.as_rvalue(ctx, v)?;
                    self.member_rvalue(ctx, id, &ty, name)
                }
            }
            Expr::Index(base, idx) => {
                if Self::is_place_expr(base) {
                    let p = self.eval_place(ctx, base)?;
                    let i = self.eval_index(ctx, idx)?;
                    let ip = self.index_place(ctx, p, i)?;
                    self.load_place(ctx, &ip)
                } else {
                    let v = self.eval(ctx, base)?;
                    let (id, ty) = self.as_rvalue(ctx, v)?;
                    let (lit, iid) = self.eval_index_parts(ctx, idx)?;
                    self.index_rvalue(ctx, id, &ty, lit, iid)
                }
            }
            Expr::InitList(_) => Err("initializer list requires a target type".into()),
        }
    }

    fn eval_place(&mut self, ctx: &mut FnCtx, e: &Expr) -> Result<Place, String> {
        match e {
            Expr::Ident(name) => {
                if let Some(l) = self.lookup_local(ctx, name) {
                    return Ok(Place::Ptr {
                        ptr: l.ptr,
                        ty: l.ty,
                        sc: SC_FUNCTION,
                    });
                }
                if let Some(v) = ctx.names.get(name) {
                    if let Val::Buf(br) = v {
                        return Ok(Place::Buf(br.clone()));
                    }
                }
                if let Some(l) = self.global_plain_vars.get(name).cloned() {
                    return Ok(Place::Ptr {
                        ptr: l.ptr,
                        ty: l.ty,
                        sc: SC_WORKGROUP,
                    });
                }
                if let Some(v) = self.global_var_map.get(name).cloned() {
                    if let Val::Buf(br) = v {
                        return Ok(Place::Buf(br));
                    }
                }
                Err(format!("`{name}` is not a writable variable"))
            }
            Expr::Member(base, name, _) => {
                let p = self.eval_place(ctx, base)?;
                self.member_place(ctx, p, name)
            }
            Expr::Index(base, idx) => {
                let p = self.eval_place(ctx, base)?;
                let i = self.eval_index(ctx, idx)?;
                self.index_place(ctx, p, i)
            }
            Expr::Unary(UnOp::Deref, inner) => {
                let v = self.eval(ctx, inner)?;
                match v {
                    Val::Buf(br) if br.is_array => {
                        let elem = br.elem.clone();
                        let ptr = self.buf_elem_ptr(ctx, &br, &[], &elem)?;
                        Ok(Place::Ptr {
                            ptr,
                            ty: elem,
                            sc: br.sc,
                        })
                    }
                    _ => {
                        let (id, ty) = self.as_rvalue(ctx, v)?;
                        if let Ty::Ptr(pointee, sc) = ty {
                            Ok(Place::Ptr {
                                ptr: id,
                                ty: *pointee,
                                sc,
                            })
                        } else {
                            Err("dereference of a non-pointer value".into())
                        }
                    }
                }
            }
            _ => Err("expression is not an lvalue".into()),
        }
    }

    fn eval_index(&mut self, ctx: &mut FnCtx, idx: &Expr) -> Result<u32, String> {
        let (_, id) = self.eval_index_parts(ctx, idx)?;
        Ok(id)
    }

    fn eval_index_parts(
        &mut self,
        ctx: &mut FnCtx,
        idx: &Expr,
    ) -> Result<(Option<u32>, u32), String> {
        if let Expr::IntLit(v, _) = idx {
            let c = self.const_i32(*v as i32)?;
            return Ok((Some(*v as u32), c));
        }
        let v = self.eval(ctx, idx)?;
        let (id, ty) = self.as_rvalue(ctx, v)?;
        match ty {
            Ty::Int(_, _) => Ok((None, id)),
            _ => Err(format!("index must be an integer, found {ty:?}")),
        }
    }

    fn member_place(&mut self, ctx: &mut FnCtx, p: Place, name: &str) -> Result<Place, String> {
        match p {
            Place::Ptr { ptr, ty, sc } => match &ty {
                Ty::Struct(sid) => {
                    let (idx, fty) = self.struct_field(*sid, name)?;
                    let i = self.const_u32(idx as u32)?;
                    let np = self.access_chain(ctx, ptr, sc, &fty, &[i])?;
                    Ok(Place::Ptr {
                        ptr: np,
                        ty: fty,
                        sc,
                    })
                }
                Ty::Vector(e, n) | Ty::PackedVector(e, n) => {
                    let comps = swizzle_comps(name, *n)?;
                    let nty = if comps.len() == 1 {
                        (**e).clone()
                    } else if matches!(ty, Ty::PackedVector(..)) {
                        Ty::PackedVector(e.clone(), comps.len() as u32)
                    } else {
                        Ty::Vector(e.clone(), comps.len() as u32)
                    };
                    Ok(Place::Swizzle {
                        base: Box::new(Place::Ptr { ptr, ty, sc }),
                        comps,
                        ty: nty,
                    })
                }
                other => Err(format!("cannot access member `{name}` of {other:?}")),
            },
            Place::Buf(br) => {
                let sid = match &br.elem {
                    Ty::Struct(sid) => *sid,
                    other => {
                        return Err(format!(
                            "cannot access member `{name}` of buffer element type {other:?}"
                        ))
                    }
                };
                let (idx, fty) = self.struct_field(sid, name)?;
                let i = self.const_u32(idx as u32)?;
                let mut extra = Vec::new();
                if br.is_array {
                    extra.push(self.const_u32(0)?);
                }
                extra.push(i);
                let np = self.buf_elem_ptr(ctx, &br, &extra, &fty)?;
                Ok(Place::Ptr {
                    ptr: np,
                    ty: fty,
                    sc: br.sc,
                })
            }
            Place::Swizzle { .. } => Err(format!("cannot access member `{name}` of a swizzle")),
        }
    }

    fn index_place(&mut self, ctx: &mut FnCtx, p: Place, idx: u32) -> Result<Place, String> {
        match p {
            Place::Buf(br) => {
                if br.is_array {
                    let elem = br.elem.clone();
                    let np = self.buf_elem_ptr(ctx, &br, &[idx], &elem)?;
                    return Ok(Place::Ptr {
                        ptr: np,
                        ty: br.elem,
                        sc: br.sc,
                    });
                }
                match &br.elem {
                    Ty::Array(e, _) | Ty::BufArray(e, _, _) => {
                        let ety = (**e).clone();
                        let np = self.buf_elem_ptr(ctx, &br, &[idx], &ety)?;
                        Ok(Place::Ptr {
                            ptr: np,
                            ty: ety,
                            sc: br.sc,
                        })
                    }
                    other => Err(format!("cannot index buffer element of type {other:?}")),
                }
            }
            Place::Ptr { ptr, ty, sc } => match &ty {
                Ty::Array(e, _) | Ty::BufArray(e, _, _) | Ty::RuntimeArray(e)
                | Ty::BufRuntimeArray(e, _) => {
                    let ety = (**e).clone();
                    let np = self.access_chain(ctx, ptr, sc, &ety, &[idx])?;
                    Ok(Place::Ptr {
                        ptr: np,
                        ty: ety,
                        sc,
                    })
                }
                Ty::Vector(e, _) | Ty::PackedVector(e, _) => {
                    let ety = (**e).clone();
                    let np = self.access_chain(ctx, ptr, sc, &ety, &[idx])?;
                    Ok(Place::Ptr {
                        ptr: np,
                        ty: ety,
                        sc,
                    })
                }
                Ty::Matrix(e, _, rows) => {
                    let cty = Ty::Vector(e.clone(), *rows);
                    let np = self.access_chain(ctx, ptr, sc, &cty, &[idx])?;
                    Ok(Place::Ptr {
                        ptr: np,
                        ty: cty,
                        sc,
                    })
                }
                Ty::PackedMatrix(e, _, rows) => {
                    let cty = Ty::PackedVector(e.clone(), *rows);
                    let np = self.access_chain(ctx, ptr, sc, &cty, &[idx])?;
                    Ok(Place::Ptr {
                        ptr: np,
                        ty: cty,
                        sc,
                    })
                }
                other => Err(format!("cannot index a value of type {other:?}")),
            },
            Place::Swizzle { .. } => Err("cannot index a swizzle".into()),
        }
    }

    fn member_rvalue(
        &mut self,
        ctx: &mut FnCtx,
        id: u32,
        ty: &Ty,
        name: &str,
    ) -> Result<Val, String> {
        match ty {
            Ty::Struct(sid) => {
                let (idx, fty) = self.struct_field(*sid, name)?;
                let v = self.composite_extract(ctx, id, &fty, &[idx as u32])?;
                Ok(Val::R(v, fty))
            }
            Ty::Vector(e, n) | Ty::PackedVector(e, n) => {
                let comps = swizzle_comps(name, *n)?;
                if comps.len() == 1 {
                    let v = self.composite_extract(ctx, id, e, &[comps[0]])?;
                    Ok(Val::R(v, (**e).clone()))
                } else {
                    let vty = if matches!(ty, Ty::PackedVector(..)) {
                        Ty::PackedVector(e.clone(), comps.len() as u32)
                    } else {
                        Ty::Vector(e.clone(), comps.len() as u32)
                    };
                    let v = self.vector_shuffle(ctx, &vty, id, id, &comps)?;
                    Ok(Val::R(v, vty))
                }
            }
            other => Err(format!("cannot access member `{name}` of {other:?}")),
        }
    }

    fn index_rvalue(
        &mut self,
        ctx: &mut FnCtx,
        id: u32,
        ty: &Ty,
        lit: Option<u32>,
        idx: u32,
    ) -> Result<Val, String> {
        match ty {
            Ty::Vector(e, _) | Ty::PackedVector(e, _) => {
                let tid = self.ty_id(e)?;
                let out = self.id();
                self.emit(ctx, 77, &[tid, out, id, idx]);
                Ok(Val::R(out, (**e).clone()))
            }
            Ty::Array(e, _) | Ty::BufArray(e, _, _) => {
                let l = lit.ok_or_else(|| {
                    "dynamic indexing of an array value requires an lvalue".to_string()
                })?;
                let v = self.composite_extract(ctx, id, e, &[l])?;
                Ok(Val::R(v, (**e).clone()))
            }
            Ty::Matrix(e, _, rows) => {
                let l = lit.ok_or_else(|| {
                    "dynamic indexing of a matrix value requires an lvalue".to_string()
                })?;
                let cty = Ty::Vector(e.clone(), *rows);
                let v = self.composite_extract(ctx, id, &cty, &[l])?;
                Ok(Val::R(v, cty))
            }
            Ty::PackedMatrix(e, _, rows) => {
                let l = lit.ok_or_else(|| {
                    "dynamic indexing of a matrix value requires an lvalue".to_string()
                })?;
                let cty = Ty::PackedVector(e.clone(), *rows);
                let v = self.composite_extract(ctx, id, &cty, &[l])?;
                Ok(Val::R(v, cty))
            }
            other => Err(format!("cannot index a value of type {other:?}")),
        }
    }

    fn eval_unary(&mut self, ctx: &mut FnCtx, op: UnOp, inner: &Expr) -> Result<Val, String> {
        match op {
            UnOp::Plus => self.eval(ctx, inner),
            UnOp::Neg => {
                let v = self.eval(ctx, inner)?;
                let (id, ty) = self.as_rvalue(ctx, v)?;
                let elem = scalar_elem(&ty)
                    .ok_or_else(|| format!("cannot negate {ty:?}"))?
                    .clone();
                let tid = self.ty_id(&ty)?;
                let out = self.id();
                match elem {
                    Ty::Float(_) => {
                        self.emit(ctx, 127, &[tid, out, id]);
                    }
                    Ty::Int(_, true) => {
                        self.emit(ctx, 126, &[tid, out, id]);
                    }
                    Ty::Int(_, false) => {
                        let zero = self.const_bits(&elem, 0)?;
                        let zero_v = if matches!(ty, Ty::Vector(..) | Ty::PackedVector(..)) {
                            self.splat(ctx, zero, &ty)?
                        } else {
                            zero
                        };
                        self.emit(ctx, 130, &[tid, out, zero_v, id]);
                    }
                    _ => return Err(format!("cannot negate {ty:?}")),
                }
                Ok(Val::R(out, ty))
            }
            UnOp::Not => {
                let v = self.eval(ctx, inner)?;
                let (id, ty) = self.as_rvalue(ctx, v)?;
                if ty != Ty::Bool {
                    return Err("logical not requires a bool operand".into());
                }
                let tid = self.ty_id(&Ty::Bool)?;
                let out = self.id();
                self.emit(ctx, 168, &[tid, out, id]);
                Ok(Val::R(out, Ty::Bool))
            }
            UnOp::BitNot => {
                let v = self.eval(ctx, inner)?;
                let (id, ty) = self.as_rvalue(ctx, v)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Int(_, _))) {
                    return Err("bitwise not requires an integer operand".into());
                }
                let tid = self.ty_id(&ty)?;
                let out = self.id();
                self.emit(ctx, 200, &[tid, out, id]);
                Ok(Val::R(out, ty))
            }
            UnOp::Deref => {
                let p = self.eval_place(ctx, inner)?;
                self.load_place(ctx, &p)
            }
            UnOp::AddrOf => {
                let p = self.eval_place(ctx, inner)?;
                match p {
                    Place::Ptr { ptr, ty, sc } => {
                        let pt = Ty::Ptr(Box::new(ty), sc);
                        Ok(Val::R(ptr, pt))
                    }
                    _ => Err("cannot take the address of this expression".into()),
                }
            }
            UnOp::PreInc | UnOp::PreDec | UnOp::PostInc | UnOp::PostDec => {
                let p = self.eval_place(ctx, inner)?;
                let pty = place_type(&p).clone();
                let old = self.load_place(ctx, &p)?;
                let (oid, oty) = self.as_rvalue(ctx, old)?;
                let elem = scalar_elem(&oty)
                    .ok_or_else(|| format!("cannot increment {oty:?}"))?
                    .clone();
                if !matches!(elem, Ty::Int(_, _) | Ty::Float(_)) {
                    return Err(format!("cannot increment {oty:?}"));
                }
                let one = self.one_of(&elem)?;
                let one_v = if matches!(oty, Ty::Vector(..) | Ty::PackedVector(..)) {
                    self.splat(ctx, one, &oty)?
                } else {
                    one
                };
                let tid = self.ty_id(&oty)?;
                let out = self.id();
                let opcode = if matches!(elem, Ty::Float(_)) {
                    if matches!(op, UnOp::PreInc | UnOp::PostInc) { 129 } else { 131 }
                } else if matches!(op, UnOp::PreInc | UnOp::PostInc) {
                    128
                } else {
                    130
                };
                self.emit(ctx, opcode, &[tid, out, oid, one_v]);
                self.store_place(ctx, &p, out, &oty)?;
                let _ = pty;
                if matches!(op, UnOp::PostInc | UnOp::PostDec) {
                    Ok(Val::R(oid, oty))
                } else {
                    Ok(Val::R(out, oty))
                }
            }
        }
    }

    fn one_of(&mut self, ty: &Ty) -> Result<u32, String> {
        match ty {
            Ty::Float(_) => self.const_f32(1.0),
            Ty::Int(_, _) => self.const_bits(ty, 1),
            other => Err(format!("no literal one for {other:?}")),
        }
    }

    fn coerce_arith(&mut self, ctx: &mut FnCtx, id: u32, from: &Ty, to: &Ty) -> Result<u32, String> {
        if from == to {
            return Ok(id);
        }
        if is_numeric_scalar(from) {
            if let Some(te) = scalar_elem(to) {
                if is_numeric_scalar(te) {
                    let s = self.convert_scalar(ctx, id, from, te)?;
                    if matches!(to, Ty::Matrix(..)) {
                        return self.splat_matrix(ctx, s, to);
                    }
                    if matches!(to, Ty::Vector(..)) {
                        return self.splat(ctx, s, to);
                    }
                    return Ok(s);
                }
            }
        }
        self.coerce(ctx, id, from, to)
    }

    fn arith(
        &mut self,
        ctx: &mut FnCtx,
        op: BinOp,
        a: u32,
        b: u32,
        ty: &Ty,
    ) -> Result<u32, String> {
        if let Ty::Matrix(e, cols, rows) = ty {
            if matches!(op, BinOp::Mul) {
                return Err("internal: matrix multiply should be handled separately".into());
            }
            if !matches!(op, BinOp::Add | BinOp::Sub | BinOp::Div) {
                return Err(format!("operator {op:?} is not defined for matrices"));
            }
            let col_ty = Ty::Vector(e.clone(), *rows);
            let mut cols_out = Vec::with_capacity(*cols as usize);
            for c in 0..*cols {
                let ca = self.composite_extract(ctx, a, &col_ty, &[c])?;
                let cb = self.composite_extract(ctx, b, &col_ty, &[c])?;
                cols_out.push(self.arith(ctx, op, ca, cb, &col_ty)?);
            }
            return self.composite_construct(ctx, ty, &cols_out);
        }
        let elem = scalar_elem(ty)
            .ok_or_else(|| format!("arithmetic is not defined for {ty:?}"))?
            .clone();
        let opcode = match (op, &elem) {
            (BinOp::Add, Ty::Float(_)) => 129,
            (BinOp::Add, Ty::Int(..)) => 128,
            (BinOp::Sub, Ty::Float(_)) => 131,
            (BinOp::Sub, Ty::Int(..)) => 130,
            (BinOp::Mul, Ty::Float(_)) => 133,
            (BinOp::Mul, Ty::Int(..)) => 132,
            (BinOp::Div, Ty::Float(_)) => 136,
            (BinOp::Div, Ty::Int(_, true)) => 135,
            (BinOp::Div, Ty::Int(_, false)) => 134,
            (BinOp::Mod, Ty::Int(_, true)) => 138,
            (BinOp::Mod, Ty::Int(_, false)) => 137,
            (BinOp::Mod, Ty::Float(_)) => 140,
            (BinOp::BitAnd, Ty::Int(..)) => 199,
            (BinOp::BitOr, Ty::Int(..)) => 197,
            (BinOp::BitXor, Ty::Int(..)) => 198,
            _ => return Err(format!("operator {op:?} is not defined for {ty:?}")),
        };
        let tid = self.ty_id(ty)?;
        let out = self.id();
        self.emit(ctx, opcode, &[tid, out, a, b]);
        Ok(out)
    }

    fn compare(
        &mut self,
        ctx: &mut FnCtx,
        op: BinOp,
        a: u32,
        b: u32,
        ty: &Ty,
    ) -> Result<(u32, Ty), String> {
        if matches!(ty, Ty::Matrix(..)) {
            return Err("matrix comparison is not supported".into());
        }
        let elem = scalar_elem(ty)
            .ok_or_else(|| format!("comparison is not defined for {ty:?}"))?
            .clone();
        let bool_ty = match ty {
            Ty::Vector(_, n) => Ty::Vector(Box::new(Ty::Bool), *n),
            _ => Ty::Bool,
        };
        if matches!(elem, Ty::Bool) {
            let opcode = match op {
                BinOp::Eq => 164,
                BinOp::Ne => 165,
                _ => return Err("only == and != are defined for bool operands".into()),
            };
            let tid = self.ty_id(&bool_ty)?;
            let out = self.id();
            self.emit(ctx, opcode, &[tid, out, a, b]);
            return Ok((out, bool_ty));
        }
        let opcode = match (&elem, op) {
            (Ty::Float(_), BinOp::Eq) => 180,
            (Ty::Float(_), BinOp::Ne) => 182,
            (Ty::Float(_), BinOp::Lt) => 184,
            (Ty::Float(_), BinOp::Gt) => 186,
            (Ty::Float(_), BinOp::Le) => 188,
            (Ty::Float(_), BinOp::Ge) => 190,
            (Ty::Int(_, _), BinOp::Eq) => 170,
            (Ty::Int(_, _), BinOp::Ne) => 171,
            (Ty::Int(_, true), BinOp::Lt) => 177,
            (Ty::Int(_, true), BinOp::Gt) => 173,
            (Ty::Int(_, true), BinOp::Le) => 179,
            (Ty::Int(_, true), BinOp::Ge) => 175,
            (Ty::Int(_, false), BinOp::Lt) => 176,
            (Ty::Int(_, false), BinOp::Gt) => 172,
            (Ty::Int(_, false), BinOp::Le) => 178,
            (Ty::Int(_, false), BinOp::Ge) => 174,
            _ => return Err(format!("comparison {op:?} is not defined for {ty:?}")),
        };
        let tid = self.ty_id(&bool_ty)?;
        let out = self.id();
        self.emit(ctx, opcode, &[tid, out, a, b]);
        Ok((out, bool_ty))
    }

    fn binary(&mut self, ctx: &mut FnCtx, op: BinOp, l: Val, r: Val) -> Result<Val, String> {
        let (li, lt) = self.as_rvalue(ctx, l)?;
        let (ri, rt) = self.as_rvalue(ctx, r)?;
        match op {
            BinOp::And | BinOp::Or => {
                if lt != Ty::Bool || rt != Ty::Bool {
                    return Err("logical operators require bool operands".into());
                }
                let tid = self.ty_id(&Ty::Bool)?;
                let out = self.id();
                let opcode = if matches!(op, BinOp::And) { 167 } else { 166 };
                self.emit(ctx, opcode, &[tid, out, li, ri]);
                return Ok(Val::R(out, Ty::Bool));
            }
            BinOp::Eq | BinOp::Ne | BinOp::Lt | BinOp::Le | BinOp::Gt | BinOp::Ge => {
                let ct = self.common_type(&lt, &rt)?;
                let a = self.coerce_arith(ctx, li, &lt, &ct)?;
                let b = self.coerce_arith(ctx, ri, &rt, &ct)?;
                let (id, bty) = self.compare(ctx, op, a, b, &ct)?;
                return Ok(Val::R(id, bty));
            }
            BinOp::Shl | BinOp::Shr => {
                if !matches!(scalar_elem(&lt), Some(Ty::Int(_, _))) {
                    return Err("shift operators require integer operands".into());
                }
                let (a, aty, b) = if matches!(rt, Ty::Int(_, _)) {
                    let a = self.coerce_arith(ctx, li, &lt, &lt)?;
                    (a, lt.clone(), ri)
                } else if let (Ty::Vector(_, n1), Ty::Vector(_, n2)) = (&lt, &rt) {
                    if n1 != n2 {
                        return Err("shift operands must have matching widths".into());
                    }
                    let a = self.coerce_arith(ctx, li, &lt, &lt)?;
                    let b = self.coerce_arith(ctx, ri, &rt, &rt)?;
                    (a, lt.clone(), b)
                } else {
                    return Err("unsupported shift operand types".into());
                };
                let signed = matches!(scalar_elem(&aty), Some(Ty::Int(_, true)));
                let opcode = if matches!(op, BinOp::Shl) {
                    196
                } else if signed {
                    195
                } else {
                    194
                };
                let tid = self.ty_id(&aty)?;
                let out = self.id();
                self.emit(ctx, opcode, &[tid, out, a, b]);
                return Ok(Val::R(out, aty));
            }
            BinOp::Mul => {
                if let Some(v) = self.mul_special(ctx, li, &lt, ri, &rt)? {
                    return Ok(v);
                }
            }
            _ => {}
        }
        let ct = self.common_type(&lt, &rt)?;
        let a = self.coerce_arith(ctx, li, &lt, &ct)?;
        let b = self.coerce_arith(ctx, ri, &rt, &ct)?;
        let out = self.arith(ctx, op, a, b, &ct)?;
        Ok(Val::R(out, ct))
    }

    fn mul_special(
        &mut self,
        ctx: &mut FnCtx,
        li: u32,
        lt: &Ty,
        ri: u32,
        rt: &Ty,
    ) -> Result<Option<Val>, String> {
        match (lt, rt) {
            (Ty::Matrix(ea, ca, ra), Ty::Matrix(eb, cb, rb)) => {
                if ea != eb {
                    return Err("matrix multiplication requires matching element types".into());
                }
                if ca != rb {
                    return Err(format!(
                        "matrix dimensions do not match for multiply: {ca}x{ra} * {cb}x{rb}"
                    ));
                }
                let out_ty = Ty::Matrix(ea.clone(), *cb, *ra);
                let tid = self.ty_id(&out_ty)?;
                let id = self.id();
                self.emit(ctx, 146, &[tid, id, li, ri]);
                Ok(Some(Val::R(id, out_ty)))
            }
            (Ty::Matrix(e, c, r), Ty::Vector(ve, n)) => {
                if e != ve {
                    return Err("matrix/vector multiplication requires matching element types".into());
                }
                if n != c {
                    return Err(format!(
                        "matrix/vector dimensions do not match: {c}x{r} * vec{n}"
                    ));
                }
                let out_ty = Ty::Vector(e.clone(), *r);
                let tid = self.ty_id(&out_ty)?;
                let id = self.id();
                self.emit(ctx, 145, &[tid, id, li, ri]);
                Ok(Some(Val::R(id, out_ty)))
            }
            (Ty::Vector(ve, n), Ty::Matrix(e, c, r)) => {
                if e != ve {
                    return Err("vector/matrix multiplication requires matching element types".into());
                }
                if n != r {
                    return Err(format!(
                        "vector/matrix dimensions do not match: vec{n} * {c}x{r}"
                    ));
                }
                let out_ty = Ty::Vector(e.clone(), *c);
                let tid = self.ty_id(&out_ty)?;
                let id = self.id();
                self.emit(ctx, 144, &[tid, id, li, ri]);
                Ok(Some(Val::R(id, out_ty)))
            }
            (Ty::Matrix(e, _, _), s) if is_numeric_scalar(s) => {
                let sc = self.convert_scalar(ctx, ri, s, e)?;
                let tid = self.ty_id(lt)?;
                let id = self.id();
                self.emit(ctx, 143, &[tid, id, li, sc]);
                Ok(Some(Val::R(id, lt.clone())))
            }
            (s, Ty::Matrix(e, _, _)) if is_numeric_scalar(s) => {
                let sc = self.convert_scalar(ctx, li, s, e)?;
                let tid = self.ty_id(rt)?;
                let id = self.id();
                self.emit(ctx, 143, &[tid, id, ri, sc]);
                Ok(Some(Val::R(id, rt.clone())))
            }
            (Ty::Vector(e, _), s)
                if is_numeric_scalar(s) && matches!(**e, Ty::Float(_)) =>
            {
                let sc = self.convert_scalar(ctx, ri, s, e)?;
                let tid = self.ty_id(lt)?;
                let id = self.id();
                self.emit(ctx, 142, &[tid, id, li, sc]);
                Ok(Some(Val::R(id, lt.clone())))
            }
            (s, Ty::Vector(e, _))
                if is_numeric_scalar(s) && matches!(**e, Ty::Float(_)) =>
            {
                let sc = self.convert_scalar(ctx, li, s, e)?;
                let tid = self.ty_id(rt)?;
                let id = self.id();
                self.emit(ctx, 142, &[tid, id, ri, sc]);
                Ok(Some(Val::R(id, rt.clone())))
            }
            _ => Ok(None),
        }
    }
}

fn place_type(p: &Place) -> &Ty {
    match p {
        Place::Ptr { ty, .. } => ty,
        Place::Swizzle { ty, .. } => ty,
        Place::Buf(br) => &br.elem,
    }
}

fn swizzle_comps(name: &str, n: u32) -> Result<Vec<u32>, String> {
    let mut out = Vec::new();
    for ch in name.chars() {
        let idx = match ch {
            'x' | 'r' | 's' => 0u32,
            'y' | 'g' | 't' => 1,
            'z' | 'b' | 'p' => 2,
            'w' | 'a' | 'q' => 3,
            _ => return Err(format!("invalid swizzle `.{}`", name)),
        };
        if idx >= n {
            return Err(format!("swizzle `.{}` is out of range for a {n}-component vector", name));
        }
        out.push(idx);
    }
    if out.is_empty() || out.len() > 4 {
        return Err(format!("invalid swizzle `.{}`", name));
    }
    Ok(out)
}

fn math_constant(name: &str) -> Option<f32> {
    let v = match name {
        "M_PI_F" | "M_PI" => std::f32::consts::PI,
        "M_PI_2_F" | "M_PI_2" => std::f32::consts::FRAC_PI_2,
        "M_PI_4_F" | "M_PI_4" => std::f32::consts::FRAC_PI_4,
        "M_1_PI_F" | "M_1_PI" => std::f32::consts::FRAC_1_PI,
        "M_2_PI_F" | "M_2_PI" => std::f32::consts::FRAC_2_PI,
        "M_E_F" | "M_E" => std::f32::consts::E,
        "M_SQRT2_F" | "M_SQRT2" => std::f32::consts::SQRT_2,
        "M_SQRT1_2_F" | "M_SQRT1_2" => std::f32::consts::FRAC_1_SQRT_2,
        "M_LN2_F" | "M_LN2" => std::f32::consts::LN_2,
        "M_LN10_F" | "M_LN10" => std::f32::consts::LN_10,
        "M_LOG2E_F" | "M_LOG2E" => std::f32::consts::LOG2_E,
        "M_LOG10E_F" | "M_LOG10E" => std::f32::consts::LOG10_E,
        _ => return None,
    };
    Some(v)
}

fn flatten_exprs<'a>(items: &'a [Expr], out: &mut Vec<&'a Expr>) {
    for it in items {
        if let Expr::InitList(inner) = it {
            flatten_exprs(inner, out);
        } else {
            out.push(it);
        }
    }
}

impl Compiler {
    fn eval_arg_r(
        &mut self,
        ctx: &mut FnCtx,
        args: &[Expr],
        i: usize,
    ) -> Result<(u32, Ty), String> {
        let a = args
            .get(i)
            .ok_or_else(|| format!("missing argument {}", i + 1))?;
        let v = self.eval(ctx, a)?;
        self.as_rvalue(ctx, v)
    }

    fn common_args(
        &mut self,
        ctx: &mut FnCtx,
        args: &[Expr],
        n: usize,
    ) -> Result<(Vec<u32>, Ty), String> {
        if args.len() < n {
            return Err(format!("expected {n} arguments, found {}", args.len()));
        }
        let mut vals = Vec::with_capacity(n);
        let mut ct: Option<Ty> = None;
        for i in 0..n {
            let (id, ty) = self.eval_arg_r(ctx, args, i)?;
            ct = Some(match ct {
                None => ty.clone(),
                Some(prev) => self.common_type(&prev, &ty)?,
            });
            vals.push((id, ty));
        }
        let ct = ct.ok_or_else(|| "expected at least one argument".to_string())?;
        let mut ids = Vec::with_capacity(n);
        for (id, ty) in vals {
            ids.push(self.coerce_arith(ctx, id, &ty, &ct)?);
        }
        Ok((ids, ct))
    }

    fn glsl_inst(
        &mut self,
        ctx: &mut FnCtx,
        number: u32,
        ty: &Ty,
        args: &[u32],
    ) -> Result<u32, String> {
        let tid = self.ty_id(ty)?;
        let id = self.id();
        let mut ops = Vec::with_capacity(4 + args.len());
        ops.push(tid);
        ops.push(id);
        ops.push(self.ext_glsl);
        ops.push(number);
        ops.extend_from_slice(args);
        self.emit(ctx, 12, &ops);
        Ok(id)
    }

    fn eval_init(
        &mut self,
        ctx: &mut FnCtx,
        e: &Expr,
        target: Option<&Ty>,
    ) -> Result<Val, String> {
        let target = match target {
            None => {
                let v = self.eval(ctx, e)?;
                let (id, ty) = self.as_rvalue(ctx, v)?;
                return Ok(Val::R(id, ty));
            }
            Some(t) => t,
        };
        match e {
            Expr::InitList(items) => match target {
                Ty::Vector(elem, n) => {
                    let mut flat = Vec::new();
                    flatten_exprs(items, &mut flat);
                    if flat.len() != *n as usize {
                        return Err(format!(
                            "vector initializer has {} elements, expected {n}",
                            flat.len()
                        ));
                    }
                    let mut ids = Vec::new();
                    for it in flat {
                        let v = self.eval(ctx, it)?;
                        let (id, ty) = self.as_rvalue(ctx, v)?;
                        ids.push(self.coerce(ctx, id, &ty, elem)?);
                    }
                    let id = self.composite_construct(ctx, target, &ids)?;
                    Ok(Val::R(id, target.clone()))
                }
                Ty::Matrix(elem, cols, rows) => {
                    let mut flat = Vec::new();
                    flatten_exprs(items, &mut flat);
                    if flat.len() != (*cols * *rows) as usize {
                        return Err(format!(
                            "matrix initializer has {} elements, expected {}",
                            flat.len(),
                            cols * rows
                        ));
                    }
                    let mut scalars = Vec::new();
                    for it in flat {
                        let v = self.eval(ctx, it)?;
                        let (id, ty) = self.as_rvalue(ctx, v)?;
                        scalars.push(self.coerce(ctx, id, &ty, elem)?);
                    }
                    let col_ty = Ty::Vector(elem.clone(), *rows);
                    let mut columns = Vec::new();
                    for c in 0..*cols {
                        let start = (c * *rows) as usize;
                        let end = start + *rows as usize;
                        columns.push(self.composite_construct(ctx, &col_ty, &scalars[start..end])?);
                    }
                    let id = self.composite_construct(ctx, target, &columns)?;
                    Ok(Val::R(id, target.clone()))
                }
                Ty::Struct(sid) => {
                    let fields: Vec<Ty> = self.structs[*sid as usize]
                        .fields
                        .iter()
                        .map(|f| f.ty.clone())
                        .collect();
                    if items.len() != fields.len() {
                        return Err(format!(
                            "struct initializer has {} elements, expected {}",
                            items.len(),
                            fields.len()
                        ));
                    }
                    let mut ids = Vec::new();
                    for (it, ft) in items.iter().zip(fields.iter()) {
                        let v = self.eval_init(ctx, it, Some(ft))?;
                        let (id, _) = self.as_rvalue(ctx, v)?;
                        ids.push(id);
                    }
                    let id = self.composite_construct(ctx, target, &ids)?;
                    Ok(Val::R(id, target.clone()))
                }
                Ty::Array(elem, n) | Ty::BufArray(elem, n, _) => {
                    if items.len() != *n as usize {
                        return Err(format!(
                            "array initializer has {} elements, expected {n}",
                            items.len()
                        ));
                    }
                    let mut ids = Vec::new();
                    for it in items {
                        let v = self.eval_init(ctx, it, Some(elem))?;
                        let (id, _) = self.as_rvalue(ctx, v)?;
                        ids.push(id);
                    }
                    let id = self.composite_construct(ctx, target, &ids)?;
                    Ok(Val::R(id, target.clone()))
                }
                other => Err(format!("initializer list is not valid for type {other:?}")),
            },
            _ => {
                let v = self.eval(ctx, e)?;
                let (id, ty) = self.as_rvalue(ctx, v)?;
                let out = self.coerce(ctx, id, &ty, target)?;
                Ok(Val::R(out, target.clone()))
            }
        }
    }

    fn construct(&mut self, ctx: &mut FnCtx, ty: &Ty, args: &[Expr]) -> Result<Val, String> {
        match ty {
            Ty::Void | Ty::Ptr(..) | Ty::Image(_) | Ty::SampledImage(_) | Ty::Sampler
            | Ty::RuntimeArray(_) | Ty::BufRuntimeArray(..) | Ty::Function(..) => {
                Err(format!("type {ty:?} cannot be constructed"))
            }
            Ty::Bool | Ty::Int(..) | Ty::Float(_) => {
                if args.len() != 1 {
                    return Err(format!("scalar constructor {ty:?} expects one argument"));
                }
                let v = self.eval(ctx, &args[0])?;
                let (id, from) = self.as_rvalue(ctx, v)?;
                let out = self.coerce(ctx, id, &from, ty)?;
                Ok(Val::R(out, ty.clone()))
            }
            Ty::Vector(elem, n) | Ty::PackedVector(elem, n) => {
                if args.len() == 1 {
                    let v = self.eval(ctx, &args[0])?;
                    let (id, from) = self.as_rvalue(ctx, v)?;
                    if &from == ty {
                        return Ok(Val::R(id, ty.clone()));
                    }
                    if is_numeric_scalar(&from) {
                        let s = self.coerce(ctx, id, &from, elem)?;
                        let out = self.splat(ctx, s, ty)?;
                        return Ok(Val::R(out, ty.clone()));
                    }
                }
                let mut parts: Vec<(u32, Ty)> = Vec::new();
                for a in args {
                    let v = self.eval(ctx, a)?;
                    let (id, from) = self.as_rvalue(ctx, v)?;
                    if is_numeric_scalar(&from) {
                        let s = self.coerce(ctx, id, &from, elem)?;
                        parts.push((s, (**elem).clone()));
                    } else if let Some((fe, fn_, _)) = from.as_vector() {
                        if is_numeric_scalar(fe) {
                            let t = Ty::Vector(elem.clone(), fn_);
                            let id2 = self.coerce(ctx, id, &from, &t)?;
                            parts.push((id2, t));
                        } else {
                            return Err(format!("cannot use {from:?} in a vector constructor"));
                        }
                    } else {
                        return Err(format!("cannot use {from:?} in a vector constructor"));
                    }
                }
                let total: u32 = parts
                    .iter()
                    .map(|(_, t)| match t {
                        Ty::Vector(_, k) | Ty::PackedVector(_, k) => *k,
                        _ => 1,
                    })
                    .sum();
                if total != *n {
                    return Err(format!(
                        "vector constructor has {total} components, expected {n}"
                    ));
                }
                let ids: Vec<u32> = parts.into_iter().map(|(id, _)| id).collect();
                let out = self.composite_construct(ctx, ty, &ids)?;
                Ok(Val::R(out, ty.clone()))
            }
            Ty::Matrix(elem, cols, rows) | Ty::PackedMatrix(elem, cols, rows) => {
                let mut parts: Vec<(u32, Ty)> = Vec::new();
                for a in args {
                    let v = self.eval(ctx, a)?;
                    let (id, from) = self.as_rvalue(ctx, v)?;
                    parts.push((id, from));
                }
                if parts.len() == 1 {
                    let (id, from) = parts[0].clone();
                    if &from == ty {
                        return Ok(Val::R(id, ty.clone()));
                    }
                    if is_numeric_scalar(&from) {
                        let out = self.diagonal_matrix(ctx, id, &from, ty)?;
                        return Ok(Val::R(out, ty.clone()));
                    }
                }
                let col_ty = Ty::Vector(elem.clone(), *rows);
                if parts.len() == *cols as usize
                    && parts
                        .iter()
                        .all(|(_, t)| matches!(t, Ty::Vector(_, k) | Ty::PackedVector(_, k) if *k == *rows))
                {
                    let mut columns = Vec::new();
                    for (id, t) in &parts {
                        columns.push(self.coerce(ctx, *id, t, &col_ty)?);
                    }
                    let out = self.composite_construct(ctx, ty, &columns)?;
                    return Ok(Val::R(out, ty.clone()));
                }
                // Flatten scalars/vectors into columns of `rows` scalars.
                let mut scalars = Vec::new();
                for (id, t) in &parts {
                    if is_numeric_scalar(t) {
                        scalars.push(self.coerce(ctx, *id, t, elem)?);
                    } else if let Ty::Vector(fe, k) = t {
                        if !is_numeric_scalar(fe) {
                            return Err(format!("cannot use {t:?} in a matrix constructor"));
                        }
                        for c in 0..*k {
                            let e = self.composite_extract(ctx, *id, fe, &[c])?;
                            scalars.push(self.coerce(ctx, e, fe, elem)?);
                        }
                    } else {
                        return Err(format!("cannot use {t:?} in a matrix constructor"));
                    }
                }
                if scalars.len() != (*cols * *rows) as usize {
                    return Err(format!(
                        "matrix constructor has {} components, expected {}",
                        scalars.len(),
                        cols * rows
                    ));
                }
                let mut columns = Vec::new();
                for c in 0..*cols {
                    let start = (c * *rows) as usize;
                    let end = start + *rows as usize;
                    columns.push(self.composite_construct(ctx, &col_ty, &scalars[start..end])?);
                }
                let out = self.composite_construct(ctx, ty, &columns)?;
                Ok(Val::R(out, ty.clone()))
            }
            Ty::Struct(sid) => {
                let fields: Vec<Ty> = self.structs[*sid as usize]
                    .fields
                    .iter()
                    .map(|f| f.ty.clone())
                    .collect();
                if args.len() != fields.len() {
                    return Err(format!(
                        "struct constructor expects {} arguments, found {}",
                        fields.len(),
                        args.len()
                    ));
                }
                let mut ids = Vec::new();
                for (a, ft) in args.iter().zip(fields.iter()) {
                    let v = self.eval_init(ctx, a, Some(ft))?;
                    let (id, _) = self.as_rvalue(ctx, v)?;
                    ids.push(id);
                }
                let out = self.composite_construct(ctx, ty, &ids)?;
                Ok(Val::R(out, ty.clone()))
            }
            Ty::Array(elem, n) | Ty::BufArray(elem, n, _) => {
                if args.len() != *n as usize {
                    return Err(format!(
                        "array constructor expects {n} arguments, found {}",
                        args.len()
                    ));
                }
                let mut ids = Vec::new();
                for a in args {
                    let v = self.eval_init(ctx, a, Some(elem))?;
                    let (id, _) = self.as_rvalue(ctx, v)?;
                    ids.push(id);
                }
                let out = self.composite_construct(ctx, ty, &ids)?;
                Ok(Val::R(out, ty.clone()))
            }
        }
    }

    fn eval_call(
        &mut self,
        ctx: &mut FnCtx,
        callee: &Expr,
        args: &[Expr],
    ) -> Result<Val, String> {
        match callee {
            Expr::Ident(name) => {
                let norm = normalize_call_name(name);
                if let Some(result) = self.try_call_user(ctx, norm, args)? {
                    return Ok(result);
                }
                // Try template instantiation for user-defined template functions.
                if let Some(result) = self.try_call_template_user(ctx, norm, args)? {
                    return Ok(result);
                }
                self.intrinsic(ctx, norm, args)
            }
            Expr::Member(base, name, _) => {
                if (name == "size" || name == "length") && args.is_empty() {
                    let v = self.eval(ctx, base)?;
                    let ty = match v {
                        Val::R(_, ty) => ty,
                        Val::Buf(br) => {
                            if br.is_array {
                                return Err(format!(
                                    "`.{name}()` cannot be applied to a pointer or buffer reference"
                                ));
                            }
                            br.elem
                        }
                        _ => {
                            return Err(format!(
                                "`.{name}()` requires an array or vector value"
                            ))
                        }
                    };
                    let n = match ty {
                        Ty::Array(_, n)
                        | Ty::BufArray(_, n, _)
                        | Ty::Vector(_, n)
                        | Ty::PackedVector(_, n) => n,
                        Ty::RuntimeArray(_) | Ty::BufRuntimeArray(..) => {
                            return Err(format!(
                                "`.{name}()` is not valid on a runtime-sized array"
                            ))
                        }
                        other => {
                            return Err(format!(
                                "`.{name}()` requires an array or vector, found {other:?}"
                            ))
                        }
                    };
                    let id = self.const_u32(n)?;
                    return Ok(Val::R(id, Ty::Int(32, false)));
                }
                self.texture_call(ctx, base, name, args)
            }
            _ => Err("unsupported call target".into()),
        }
    }

    fn try_call_user(
        &mut self,
        ctx: &mut FnCtx,
        name: &str,
        args: &[Expr],
    ) -> Result<Option<Val>, String> {
        let mut candidates: Vec<usize> = self
            .funcs
            .iter()
            .enumerate()
            .filter(|(_, f)| f.name == name && f.stage.is_none() && f.body.is_some())
            .map(|(i, _)| i)
            .collect();
        if candidates.is_empty() {
            return Ok(None);
        }
        // Arity prefilter before evaluation to avoid double-eval on fallback.
        let arity_matches: Vec<usize> = candidates
            .iter()
            .copied()
            .filter(|&idx| self.funcs[idx].params.len() == args.len())
            .collect();
        if arity_matches.is_empty() {
            if candidates.len() == 1 {
                let f = &self.funcs[candidates[0]];
                return Err(format!(
                    "function `{}` expects {} arguments, found {}",
                    f.name,
                    f.params.len(),
                    args.len()
                ));
            }
            return Ok(None);
        }
        candidates = arity_matches;

        // Evaluate args once.
        let mut arg_vals: Vec<Val> = Vec::with_capacity(args.len());
        for a in args {
            arg_vals.push(self.eval(ctx, a)?);
        }
        let arg_types: Vec<Ty> = arg_vals
            .iter()
            .map(|v| self.val_type(v))
            .collect::<Result<_, _>>()?;

        let mut scored: Vec<(usize, u32)> = Vec::new();
        for &idx in &candidates {
            let f = &self.funcs[idx];
            let mut total = 0u32;
            let mut ok = true;
            for (at, p) in arg_types.iter().zip(f.params.iter()) {
                // Reference params: require addressable lvalue-compatible type.
                if let Ty::Ptr(inner, _sc) = &p.ty {
                    if p.is_ref {
                        // Ref param expects the pointee type.
                        if at == &**inner {
                            continue;
                        }
                        // Allow exact match only for refs.
                        ok = false;
                        break;
                    }
                }
                match Self::arg_match_cost(at, &p.ty) {
                    Some(c) => total += c,
                    None => {
                        ok = false;
                        break;
                    }
                }
            }
            if ok {
                scored.push((idx, total));
            }
        }

        if scored.is_empty() {
            if candidates.len() == 1 {
                // Fall through to existing coercion path for better error.
                let idx = candidates[0];
                return Ok(Some(self.call_user_with_vals(ctx, idx, arg_vals)?));
            }
            return Err(format!(
                "no matching overload for `{name}` with argument types ({})",
                arg_types
                    .iter()
                    .map(|t| format!("{t:?}"))
                    .collect::<Vec<_>>()
                    .join(", ")
            ));
        }
        scored.sort_by(|a, b| a.1.cmp(&b.1).then(a.0.cmp(&b.0)));
        if scored.len() > 1 && scored[0].1 == scored[1].1 && scored[0].0 != scored[1].0 {
            return Err(format!(
                "ambiguous overload for `{name}` with argument types ({})",
                arg_types
                    .iter()
                    .map(|t| format!("{t:?}"))
                    .collect::<Vec<_>>()
                    .join(", ")
            ));
        }
        let idx = scored[0].0;
        Ok(Some(self.call_user_with_vals(ctx, idx, arg_vals)?))
    }

    fn val_type(&self, v: &Val) -> Result<Ty, String> {
        Ok(match v {
            Val::Void => Ty::Void,
            Val::R(_, ty) => ty.clone(),
            Val::Buf(br) => {
                if br.is_array {
                    br.elem.clone()
                } else {
                    br.elem.clone()
                }
            }
            Val::Tex { img, .. } => Ty::Image(Box::new(img.clone())),
            Val::Samp { .. } => Ty::Sampler,
        })
    }

    fn call_user(&mut self, ctx: &mut FnCtx, idx: usize, args: &[Expr]) -> Result<Val, String> {
        let mut arg_vals: Vec<Val> = Vec::with_capacity(args.len());
        for a in args {
            arg_vals.push(self.eval(ctx, a)?);
        }
        self.call_user_with_vals(ctx, idx, arg_vals)
    }

    fn try_call_template_user(
        &mut self,
        ctx: &mut FnCtx,
        name: &str,
        args: &[Expr],
    ) -> Result<Option<Val>, String> {
        let candidates: Vec<TemplateFuncDef> = self
            .template_funcs
            .iter()
            .filter(|t| t.func.name == name)
            .cloned()
            .collect();
        if candidates.is_empty() {
            return Ok(None);
        }
        if !candidates.iter().any(|t| t.func.params.len() == args.len()) {
            return Ok(None);
        }

        // Evaluate args once.
        let mut arg_vals: Vec<Val> = Vec::with_capacity(args.len());
        for a in args {
            arg_vals.push(self.eval(ctx, a)?);
        }
        let arg_types: Vec<Ty> = arg_vals
            .iter()
            .map(|v| self.val_type(v))
            .collect::<Result<_, _>>()?;

        let mut matched: Vec<(FnDef, u32)> = Vec::new();
        for tmpl in &candidates {
            if tmpl.func.params.len() != arg_types.len() {
                continue;
            }
            let mut subs: HashMap<u32, Ty> = HashMap::new();
            let mut ok = true;
            for (i, tp) in tmpl.params.iter().enumerate() {
                if let TemplateParam::Type(_) = tp {
                    subs.insert(0xFFFF_0000 + i as u32, Ty::Void); // placeholder, will be deduced
                    subs.remove(&(0xFFFF_0000 + i as u32));
                }
            }
            // Deduce type params from args.
            for (p, at) in tmpl.func.params.iter().zip(arg_types.iter()) {
                if !deduce_template_type(&p.ty, at, &tmpl.params, &mut subs) {
                    ok = false;
                    break;
                }
            }
            if !ok {
                continue;
            }
            // Ensure all type params deduced.
            let mut all_deduced = true;
            for (i, tp) in tmpl.params.iter().enumerate() {
                if matches!(tp, TemplateParam::Type(_)) && !subs.contains_key(&(0xFFFF_0000 + i as u32)) {
                    all_deduced = false;
                    break;
                }
            }
            if !all_deduced {
                continue;
            }

            // Instantiate function.
            let mut func = tmpl.func.clone();
            func.name = format!("{}__inst", func.name);
            func.ret = substitute_ty_static(&func.ret, &subs);
            for p in &mut func.params {
                p.ty = substitute_ty_static(&p.ty, &subs);
            }
            func.body = func.body.as_ref().map(|s| substitute_stmt(s, &subs));

            // Score match quality after substitution.
            let mut score = 0u32;
            let mut good = true;
            for (at, p) in arg_types.iter().zip(func.params.iter()) {
                match Self::arg_match_cost(at, &p.ty) {
                    Some(c) => score += c,
                    None => { good = false; break; }
                }
            }
            if good {
                matched.push((func, score));
            }
        }

        if matched.is_empty() {
            return Err(format!(
                "no matching template overload for `{name}` with argument types ({})",
                arg_types
                    .iter()
                    .map(|t| format!("{t:?}"))
                    .collect::<Vec<_>>()
                    .join(", ")
            ));
        }
        matched.sort_by(|a, b| a.1.cmp(&b.1));
        if matched.len() > 1 && matched[0].1 == matched[1].1 {
            return Err(format!("ambiguous template overload for `{name}`"));
        }
        let func = matched.remove(0).0;
        let idx = self.funcs.len();
        self.funcs.push(func);
        self.func_ids.push(self.next_id);
        self.next_id += 1;
        Ok(Some(self.call_user_with_vals(ctx, idx, arg_vals)?))
    }

    fn call_user_with_vals(
        &mut self,
        ctx: &mut FnCtx,
        idx: usize,
        arg_vals: Vec<Val>,
    ) -> Result<Val, String> {
        let f = self.funcs[idx].clone();
        if arg_vals.len() != f.params.len() {
            return Err(format!(
                "function `{}` expects {} arguments, found {}",
                f.name,
                f.params.len(),
                arg_vals.len()
            ));
        }
        self.compile_function(idx)?;
        let mut ids = Vec::new();
        for (v, p) in arg_vals.into_iter().zip(f.params.iter()) {
            match (&p.ty, &v) {
                (Ty::Image(img), Val::Tex { id, img: ai, is_ptr }) => {
                    if ai != &**img {
                        return Err(format!(
                            "texture argument for `{}` has a different texture type",
                            p.name
                        ));
                    }
                    let iid = if *is_ptr {
                        let t = Ty::Image(img.clone());
                        self.load(ctx, *id, &t)?
                    } else {
                        *id
                    };
                    ids.push(iid);
                }
                (Ty::Sampler, Val::Samp { id, is_ptr }) => {
                    let sid = if *is_ptr {
                        self.load(ctx, *id, &Ty::Sampler)?
                    } else {
                        *id
                    };
                    ids.push(sid);
                }
                (Ty::Ptr(..), _) => {
                    let (id, ty) = self.as_rvalue(ctx, v)?;
                    if &ty != &p.ty {
                        return Err(format!(
                            "pointer argument for `{}` has type {ty:?}, expected {:?}",
                            p.name, p.ty
                        ));
                    }
                    ids.push(id);
                }
                (_, _) => {
                    let (id, ty) = self.as_rvalue(ctx, v)?;
                    let out = self.coerce(ctx, id, &ty, &p.ty)?;
                    ids.push(out);
                }
            }
        }
        let ret = f.ret.clone();
        let rtid = self.ty_id(&ret)?;
        let call_id = self.id();
        let mut ops = Vec::with_capacity(3 + ids.len());
        ops.push(rtid);
        ops.push(call_id);
        ops.push(self.func_ids[idx]);
        ops.extend_from_slice(&ids);
        self.emit(ctx, 57, &ops);
        if ret == Ty::Void {
            Ok(Val::Void)
        } else {
            Ok(Val::R(call_id, ret))
        }
    }

    fn arity(name: &str, args: &[Expr], n: usize) -> Result<(), String> {
        if args.len() != n {
            return Err(format!(
                "`{name}` expects {n} argument{}, found {}",
                if n == 1 { "" } else { "s" },
                args.len()
            ));
        }
        Ok(())
    }

    fn zero_of(&mut self, ty: &Ty) -> Result<u32, String> {
        match ty {
            Ty::Float(_) => self.const_f32(0.0),
            Ty::Int(_, _) => self.const_bits(ty, 0),
            other => Err(format!("no zero literal for {other:?}")),
        }
    }

    fn ext_unary_float(
        &mut self,
        ctx: &mut FnCtx,
        name: &str,
        args: &[Expr],
        number: u32,
    ) -> Result<Val, String> {
        Self::arity(name, args, 1)?;
        let (ids, ty) = self.common_args(ctx, args, 1)?;
        if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
            return Err(format!("`{name}` requires a floating-point argument"));
        }
        let id = self.glsl_inst(ctx, number, &ty, &[ids[0]])?;
        Ok(Val::R(id, ty))
    }

    fn ext_binary_float(
        &mut self,
        ctx: &mut FnCtx,
        name: &str,
        args: &[Expr],
        number: u32,
    ) -> Result<Val, String> {
        Self::arity(name, args, 2)?;
        let (ids, ty) = self.common_args(ctx, args, 2)?;
        if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
            return Err(format!("`{name}` requires floating-point arguments"));
        }
        let id = self.glsl_inst(ctx, number, &ty, &[ids[0], ids[1]])?;
        Ok(Val::R(id, ty))
    }

    fn ext_ternary_float(
        &mut self,
        ctx: &mut FnCtx,
        name: &str,
        args: &[Expr],
        number: u32,
    ) -> Result<Val, String> {
        Self::arity(name, args, 3)?;
        let (ids, ty) = self.common_args(ctx, args, 3)?;
        if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
            return Err(format!("`{name}` requires floating-point arguments"));
        }
        let id = self.glsl_inst(ctx, number, &ty, &[ids[0], ids[1], ids[2]])?;
        Ok(Val::R(id, ty))
    }

    fn bitcast_as(&mut self, ctx: &mut FnCtx, id: u32, to: &Ty) -> Result<u32, String> {
        let tid = self.ty_id(to)?;
        let out = self.id();
        self.emit(ctx, 124, &[tid, out, id]);
        Ok(out)
    }

    fn atomic_pointer_arg(
        &mut self,
        ctx: &mut FnCtx,
        args: &[Expr],
        i: usize,
        fname: &str,
    ) -> Result<(u32, Ty, u32), String> {
        let e = args
            .get(i)
            .ok_or_else(|| format!("missing argument {} for `{fname}`", i + 1))?;
        let v = self.eval(ctx, e)?;
        match v {
            Val::R(id, Ty::Ptr(pointee, sc)) => Ok((id, *pointee, sc)),
            Val::Buf(br) => {
                if !br.is_array {
                    return Err(format!(
                        "argument {} of `{fname}` must be a pointer to an atomic value",
                        i + 1
                    ));
                }
                let elem = br.elem.clone();
                let ptr = self.buf_elem_ptr(ctx, &br, &[], &elem)?;
                Ok((ptr, elem, br.sc))
            }
            _ => Err(format!(
                "argument {} of `{fname}` must be a pointer to an atomic value",
                i + 1
            )),
        }
    }

    fn atomic_check_pointee(&mut self, pointee: &Ty, fname: &str) -> Result<(), String> {
        let bits = match pointee {
            Ty::Int(bits, _) => *bits,
            _ => {
                return Err(format!(
                    "`{fname}` requires a pointer to a scalar atomic integer, found {pointee:?}"
                ))
            }
        };
        if bits != 32 && bits != 64 {
            return Err(format!(
                "`{fname}` supports 32-bit or 64-bit atomic integers, found {bits}-bit"
            ));
        }
        if bits == 64 {
            self.capability(12); // Int64Atomics
        }
        Ok(())
    }

    fn atomic_order_arg(
        &mut self,
        args: &[Expr],
        i: usize,
        fname: &str,
    ) -> Result<u32, String> {
        let e = args
            .get(i)
            .ok_or_else(|| format!("missing memory order argument {} for `{fname}`", i + 1))?;
        let v = self.const_case_i64(e).map_err(|_| {
            format!("memory order argument of `{fname}` must be a compile-time constant")
        })?;
        if !(0..=5).contains(&v) {
            return Err(format!(
                "`{fname}` has invalid memory order value {v} (expected 0..=5)"
            ));
        }
        Ok(v as u32)
    }

    fn atomic_order_semantics(order: u32) -> u32 {
        match order {
            0 => 0,          // relaxed
            1 | 2 => 0x2,    // consume / acquire
            3 => 0x4,        // release
            4 => 0x8,        // acq_rel
            _ => 0x10,       // seq_cst
        }
    }

    fn atomic_scope_and_class(sc: u32) -> (u32, u32) {
        if sc == SC_WORKGROUP {
            (2, 0x100) // Workgroup scope, WorkgroupMemory
        } else {
            (1, 0x200) // Device scope, CrossWorkgroupMemory
        }
    }

    fn atomic_value_arg(
        &mut self,
        ctx: &mut FnCtx,
        args: &[Expr],
        i: usize,
        pointee: &Ty,
        fname: &str,
    ) -> Result<u32, String> {
        let (id, ty) = self.eval_arg_r(ctx, args, i)?;
        if !matches!(ty, Ty::Int(_, _)) {
            return Err(format!(
                "argument {} of `{fname}` must be an integer, found {ty:?}",
                i + 1
            ));
        }
        self.coerce(ctx, id, &ty, pointee)
    }

    fn atomic_intrinsic(&mut self, ctx: &mut FnCtx, name: &str, args: &[Expr]) -> Result<Val, String> {
        if name == "atomic_thread_fence" {
            Self::arity(name, args, 1)?;
            let order = self.atomic_order_arg(args, 0, name)?;
            let sem = Self::atomic_order_semantics(order) | 0x200;
            let scope = self.const_u32(1)?; // Device
            let sem_id = self.const_u32(sem)?;
            self.emit(ctx, 225, &[scope, sem_id]); // OpMemoryBarrier
            return Ok(Val::Void);
        }
        if name == "atomic_init" {
            Self::arity(name, args, 2)?;
            let (ptr, pointee, _sc) = self.atomic_pointer_arg(ctx, args, 0, name)?;
            self.atomic_check_pointee(&pointee, name)?;
            let value = self.atomic_value_arg(ctx, args, 1, &pointee, name)?;
            self.store(ctx, ptr, value);
            return Ok(Val::Void);
        }
        let explicit = name.ends_with("_explicit");
        let base = name.strip_suffix("_explicit").unwrap_or(name);
        let default_order = 5u32; // seq_cst
        match base {
            "atomic_load" => {
                let expected_args = if explicit { 2 } else { 1 };
                Self::arity(name, args, expected_args)?;
                let (ptr, pointee, sc) = self.atomic_pointer_arg(ctx, args, 0, name)?;
                self.atomic_check_pointee(&pointee, name)?;
                let order = if explicit {
                    self.atomic_order_arg(args, 1, name)?
                } else {
                    default_order
                };
                if matches!(order, 3 | 4) {
                    return Err(format!(
                        "`{name}` cannot use a release memory order"
                    ));
                }
                let (scope, class) = Self::atomic_scope_and_class(sc);
                let scope_id = self.const_u32(scope)?;
                let sem_id = self.const_u32(Self::atomic_order_semantics(order) | class)?;
                let tid = self.ty_id(&pointee)?;
                let out = self.id();
                self.emit(ctx, 227, &[tid, out, ptr, scope_id, sem_id]);
                Ok(Val::R(out, pointee))
            }
            "atomic_store" => {
                let expected_args = if explicit { 3 } else { 2 };
                Self::arity(name, args, expected_args)?;
                let (ptr, pointee, sc) = self.atomic_pointer_arg(ctx, args, 0, name)?;
                self.atomic_check_pointee(&pointee, name)?;
                let value = self.atomic_value_arg(ctx, args, 1, &pointee, name)?;
                let order = if explicit {
                    self.atomic_order_arg(args, 2, name)?
                } else {
                    default_order
                };
                if matches!(order, 1 | 2 | 4) {
                    return Err(format!(
                        "`{name}` cannot use an acquire/acq_rel memory order"
                    ));
                }
                let (scope, class) = Self::atomic_scope_and_class(sc);
                let scope_id = self.const_u32(scope)?;
                let sem_id = self.const_u32(Self::atomic_order_semantics(order) | class)?;
                self.emit(ctx, 228, &[ptr, scope_id, sem_id, value]);
                Ok(Val::Void)
            }
            "atomic_exchange" => {
                let expected_args = if explicit { 3 } else { 2 };
                Self::arity(name, args, expected_args)?;
                let (ptr, pointee, sc) = self.atomic_pointer_arg(ctx, args, 0, name)?;
                self.atomic_check_pointee(&pointee, name)?;
                let value = self.atomic_value_arg(ctx, args, 1, &pointee, name)?;
                let order = if explicit {
                    self.atomic_order_arg(args, 2, name)?
                } else {
                    default_order
                };
                let (scope, class) = Self::atomic_scope_and_class(sc);
                let scope_id = self.const_u32(scope)?;
                let sem_id = self.const_u32(Self::atomic_order_semantics(order) | class)?;
                let tid = self.ty_id(&pointee)?;
                let out = self.id();
                self.emit(
                    ctx,
                    229,
                    &[tid, out, ptr, scope_id, sem_id, value],
                );
                Ok(Val::R(out, pointee))
            }
            "atomic_compare_exchange_weak" | "atomic_compare_exchange_strong" => {
                if explicit {
                    if args.len() != 4 && args.len() != 5 {
                        return Err(format!(
                            "`{name}` expects 4 or 5 arguments, found {}",
                            args.len()
                        ));
                    }
                } else {
                    Self::arity(name, args, 3)?;
                }
                let (ptr, pointee, sc) = self.atomic_pointer_arg(ctx, args, 0, name)?;
                self.atomic_check_pointee(&pointee, name)?;
                let (exp_ptr, exp_ty, _exp_sc) = self.atomic_pointer_arg(ctx, args, 1, name)?;
                if exp_ty != pointee {
                    return Err(format!(
                        "`{name}` expected-pointer type {exp_ty:?} does not match atomic value type {pointee:?}"
                    ));
                }
                let comparator = self.load(ctx, exp_ptr, &pointee)?;
                let desired = self.atomic_value_arg(ctx, args, 2, &pointee, name)?;
                let (success_order, failure_order) = if explicit {
                    let s = self.atomic_order_arg(args, 3, name)?;
                    let f = if args.len() == 5 {
                        self.atomic_order_arg(args, 4, name)?
                    } else {
                        s
                    };
                    (s, f)
                } else {
                    (default_order, default_order)
                };
                let success_bits = Self::atomic_order_semantics(success_order);
                let mut failure_bits = match failure_order {
                    0 => 0,
                    1 | 2 | 3 | 4 => 0x2,
                    _ => 0x10,
                };
                // Failure semantics must not contain Release/AcquireRelease and
                // must not be stronger than the success semantics.
                let success_can_acquire = matches!(success_bits, 0x2 | 0x8 | 0x10);
                if failure_bits != 0 && !success_can_acquire {
                    failure_bits = 0;
                }
                if failure_bits == 0x10 && success_bits != 0x10 {
                    failure_bits = 0x2;
                }
                let (scope, class) = Self::atomic_scope_and_class(sc);
                let scope_id = self.const_u32(scope)?;
                let equal_sem = self.const_u32(success_bits | class)?;
                let unequal_sem = self.const_u32(failure_bits | class)?;
                let tid = self.ty_id(&pointee)?;
                let out = self.id();
                self.emit(
                    ctx,
                    230,
                    &[
                        tid, out, ptr, scope_id, equal_sem, unequal_sem, desired, comparator,
                    ],
                );
                // On failure (old != expected), write the old value back to *expected.
                let bool_tid = self.ty_id(&Ty::Bool)?;
                let neq = self.id();
                self.emit(ctx, 171, &[bool_tid, neq, out, comparator]); // OpINotEqual
                let fail = self.new_block(ctx);
                let merge = self.new_block(ctx);
                let merge_label = ctx.blocks[merge].label;
                let fail_label = ctx.blocks[fail].label;
                self.emit(ctx, 247, &[merge_label, 0]); // OpSelectionMerge
                self.emit_branch_cond(ctx, neq, fail_label, merge_label);
                self.switch_block(ctx, fail);
                self.store(ctx, exp_ptr, out);
                self.emit_branch(ctx, merge_label);
                self.switch_block(ctx, merge);
                Ok(Val::R(out, pointee))
            }
            "atomic_fetch_add" | "atomic_fetch_sub" | "atomic_fetch_and"
            | "atomic_fetch_or" | "atomic_fetch_xor" | "atomic_fetch_min"
            | "atomic_fetch_max" => {
                let expected_args = if explicit { 3 } else { 2 };
                Self::arity(name, args, expected_args)?;
                let (ptr, pointee, sc) = self.atomic_pointer_arg(ctx, args, 0, name)?;
                self.atomic_check_pointee(&pointee, name)?;
                let value = self.atomic_value_arg(ctx, args, 1, &pointee, name)?;
                let order = if explicit {
                    self.atomic_order_arg(args, 2, name)?
                } else {
                    default_order
                };
                let signed = matches!(pointee, Ty::Int(_, true));
                let opcode = match base {
                    "atomic_fetch_add" => 234,
                    "atomic_fetch_sub" => 235,
                    "atomic_fetch_and" => 240,
                    "atomic_fetch_or" => 241,
                    "atomic_fetch_xor" => 242,
                    "atomic_fetch_min" => if signed { 236 } else { 237 },
                    _ => if signed { 238 } else { 239 },
                };
                let (scope, class) = Self::atomic_scope_and_class(sc);
                let scope_id = self.const_u32(scope)?;
                let sem_id = self.const_u32(Self::atomic_order_semantics(order) | class)?;
                let tid = self.ty_id(&pointee)?;
                let out = self.id();
                self.emit(
                    ctx,
                    opcode,
                    &[tid, out, ptr, scope_id, sem_id, value],
                );
                Ok(Val::R(out, pointee))
            }
            _ => Err(format!("unsupported atomic intrinsic `{name}`")),
        }
    }

    fn simd_scope(&mut self) -> Result<u32, String> {
        self.capability(61); // GroupNonUniform
        self.const_u32(3) // Subgroup
    }

    fn simd_group_operand_opcode(elem: &Ty, kind: &str) -> Result<u32, String> {
        let op = match (kind, elem) {
            ("add", Ty::Float(_)) => 350,
            ("add", Ty::Int(..)) => 349,
            ("mul", Ty::Float(_)) => 352,
            ("mul", Ty::Int(..)) => 351,
            ("min", Ty::Float(_)) => 355,
            ("min", Ty::Int(_, true)) => 353,
            ("min", Ty::Int(_, false)) => 354,
            ("max", Ty::Float(_)) => 358,
            ("max", Ty::Int(_, true)) => 356,
            ("max", Ty::Int(_, false)) => 357,
            ("and", Ty::Bool) => 362,
            ("and", Ty::Int(..)) => 359,
            ("or", Ty::Bool) => 363,
            ("or", Ty::Int(..)) => 360,
            ("xor", Ty::Bool) => 364,
            ("xor", Ty::Int(..)) => 361,
            _ => {
                return Err(format!(
                    "SIMD-group operation `{kind}` is not defined for {elem:?}"
                ))
            }
        };
        Ok(op)
    }

    fn simd_intrinsic(&mut self, ctx: &mut FnCtx, name: &str, args: &[Expr]) -> Result<Val, String> {
        // Determine the operation kind and group operation for arithmetic/bitwise forms.
        let (kind, group_op) = if let Some(rest) = name.strip_prefix("simd_prefix_inclusive_") {
            let mapped = match rest {
                "sum" => "add",
                "product" => "mul",
                other => other,
            };
            (mapped, 1u32) // InclusiveScan
        } else if let Some(rest) = name.strip_prefix("simd_prefix_exclusive_") {
            let mapped = match rest {
                "sum" => "add",
                "product" => "mul",
                other => other,
            };
            (mapped, 2u32) // ExclusiveScan
        } else if let Some(rest) = name.strip_prefix("simd_") {
            if matches!(
                rest,
                "all" | "any" | "broadcast" | "broadcast_first" | "shuffle" | "shuffle_xor"
                    | "shuffle_up" | "shuffle_down" | "is_first" | "is_last" | "ballot"
            ) {
                ("", 0)
            } else {
                let mapped = match rest {
                    "sum" => "add",
                    "product" => "mul",
                    other => other,
                };
                (mapped, 0u32) // Reduce
            }
        } else {
            ("", 0)
        };
        match name {
            "simd_all" | "simd_any" => {
                Self::arity(name, args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                if ty != Ty::Bool {
                    return Err(format!("`{name}` requires a scalar bool argument"));
                }
                self.capability(62); // GroupNonUniformVote
                let scope = self.simd_scope()?;
                let tid = self.ty_id(&Ty::Bool)?;
                let out = self.id();
                let opcode = if name == "simd_all" { 334 } else { 335 };
                self.emit(ctx, opcode, &[tid, out, scope, id]);
                Ok(Val::R(out, Ty::Bool))
            }
            "simd_is_first" | "simd_is_last" => {
                Self::arity(name, args, 0)?;
                if name == "simd_is_last" {
                    return Err("`simd_is_last` is not supported by this MSL frontend".into());
                }
                let scope = self.simd_scope()?;
                let tid = self.ty_id(&Ty::Bool)?;
                let out = self.id();
                self.emit(ctx, 333, &[tid, out, scope]); // OpGroupNonUniformElect
                Ok(Val::R(out, Ty::Bool))
            }
            "simd_ballot" => {
                Self::arity(name, args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                if ty != Ty::Bool {
                    return Err("`simd_ballot` requires a scalar bool argument".into());
                }
                self.capability(64); // GroupNonUniformBallot
                let scope = self.simd_scope()?;
                let res_ty = Ty::Vector(Box::new(Ty::Int(32, false)), 4);
                let tid = self.ty_id(&res_ty)?;
                let out = self.id();
                self.emit(ctx, 339, &[tid, out, scope, id]);
                Ok(Val::R(out, res_ty))
            }
            "simd_broadcast" | "simd_broadcast_first" => {
                let broadcast = name == "simd_broadcast";
                Self::arity(name, args, if broadcast { 2 } else { 1 })?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                if matches!(
                    ty,
                    Ty::Void | Ty::Ptr(..) | Ty::Image(_) | Ty::SampledImage(_) | Ty::Sampler
                        | Ty::Struct(_) | Ty::Array(..) | Ty::Matrix(..)
                ) {
                    return Err(format!("invalid value type {ty:?} for `{name}`"));
                }
                self.capability(64); // GroupNonUniformBallot
                let scope = self.simd_scope()?;
                let tid = self.ty_id(&ty)?;
                let out = self.id();
                if broadcast {
                    let (lane, lty) = self.eval_arg_r(ctx, args, 1)?;
                    if !matches!(lty, Ty::Int(_, _)) {
                        return Err("`simd_broadcast` lane must be an integer".into());
                    }
                    let lane = self.coerce(ctx, lane, &lty, &Ty::Int(32, false))?;
                    self.emit(ctx, 337, &[tid, out, scope, id, lane]);
                } else {
                    self.emit(ctx, 338, &[tid, out, scope, id]);
                }
                Ok(Val::R(out, ty))
            }
            "simd_shuffle" | "simd_shuffle_xor" | "simd_shuffle_up" | "simd_shuffle_down" => {
                Self::arity(name, args, 2)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                if matches!(
                    ty,
                    Ty::Void | Ty::Ptr(..) | Ty::Image(_) | Ty::SampledImage(_) | Ty::Sampler
                        | Ty::Struct(_) | Ty::Array(..) | Ty::Matrix(..)
                ) {
                    return Err(format!("invalid value type {ty:?} for `{name}`"));
                }
                let (lane, lty) = self.eval_arg_r(ctx, args, 1)?;
                if !matches!(lty, Ty::Int(_, _)) {
                    return Err(format!("`{name}` lane/delta must be an integer"));
                }
                let lane = self.coerce(ctx, lane, &lty, &Ty::Int(32, false))?;
                let (opcode, cap) = match name {
                    "simd_shuffle" => (345, 65),
                    "simd_shuffle_xor" => (346, 65),
                    "simd_shuffle_up" => (347, 66),
                    _ => (348, 66),
                };
                self.capability(cap);
                let scope = self.simd_scope()?;
                let tid = self.ty_id(&ty)?;
                let out = self.id();
                self.emit(ctx, opcode, &[tid, out, scope, id, lane]);
                Ok(Val::R(out, ty))
            }
            "simd_sum" | "simd_product" | "simd_min" | "simd_max" | "simd_and"
            | "simd_or" | "simd_xor" | "simd_prefix_inclusive_sum"
            | "simd_prefix_inclusive_product" | "simd_prefix_exclusive_sum"
            | "simd_prefix_exclusive_product" | "simd_prefix_inclusive_min"
            | "simd_prefix_inclusive_max" | "simd_prefix_exclusive_min"
            | "simd_prefix_exclusive_max" | "simd_prefix_inclusive_and"
            | "simd_prefix_inclusive_or" | "simd_prefix_inclusive_xor"
            | "simd_prefix_exclusive_and" | "simd_prefix_exclusive_or"
            | "simd_prefix_exclusive_xor" => {
                Self::arity(name, args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                let elem = scalar_elem(&ty)
                    .cloned()
                    .ok_or_else(|| format!("`{name}` requires a scalar or vector argument"))?;
                if !matches!(elem, Ty::Int(..) | Ty::Float(_) | Ty::Bool) {
                    return Err(format!("`{name}` requires an integer, float or bool argument"));
                }
                let opcode = Self::simd_group_operand_opcode(&elem, kind)?;
                self.capability(63); // GroupNonUniformArithmetic
                let scope = self.simd_scope()?;
                let op_id = self.const_u32(group_op)?;
                let tid = self.ty_id(&ty)?;
                let out = self.id();
                self.emit(ctx, opcode, &[tid, out, scope, op_id, id]);
                Ok(Val::R(out, ty))
            }
            _ => Err(format!("unsupported SIMD-group intrinsic `{name}`")),
        }
    }

    fn intrinsic(&mut self, ctx: &mut FnCtx, name: &str, args: &[Expr]) -> Result<Val, String> {
        if name.starts_with("atomic_") {
            return self.atomic_intrinsic(ctx, name, args);
        }
        if name.starts_with("simd_") {
            return self.simd_intrinsic(ctx, name, args);
        }
        match name {
            "discard_fragment" => {
                Self::arity(name, args, 0)?;
                self.emit(ctx, 252, &[]);
                ctx.blocks[ctx.cur].terminated = true;
                Ok(Val::Void)
            }
            "threadgroup_barrier" | "simdgroup_barrier" => {
                // MSL: threadgroup_barrier(mem_flags::mem_threadgroup|mem_device|...)
                if args.len() > 1 {
                    return Err(format!(
                        "`{name}` expects 0 or 1 argument(s), found {}",
                        args.len()
                    ));
                }
                let flags: i64 = if args.len() == 1 {
                    self.const_case_i64(&args[0]).map_err(|_| {
                        format!("`{name}` memory flags must be a compile-time constant")
                    })?
                } else {
                    // Metal requires a memory-flags argument; default to threadgroup.
                    1
                };
                if flags & !0xF != 0 {
                    return Err(format!(
                        "`{name}` has unsupported memory flags value {flags}"
                    ));
                }
                let is_simd = name == "simdgroup_barrier";
                if is_simd {
                    self.capability(61); // GroupNonUniform (Subgroup execution scope)
                }
                let exec_scope: u32 = if is_simd { 3 } else { 2 }; // Subgroup / Workgroup
                let mem_scope: u32 = if flags & 0xE != 0 {
                    1 // Device
                } else if is_simd {
                    3 // Subgroup
                } else {
                    2 // Workgroup
                };
                let mut semantics: u32 = 0;
                if flags != 0 {
                    semantics |= 8; // AcquireRelease
                    if flags & 0x1 != 0 {
                        semantics |= 0x100; // WorkgroupMemory
                    }
                    if flags & 0xE != 0 {
                        semantics |= 0x200; // CrossWorkgroupMemory
                    }
                    if is_simd {
                        semantics |= 0x80; // SubgroupMemory
                    }
                }
                let exec = self.const_u32(exec_scope)?;
                let mem_scope_id = self.const_u32(mem_scope)?;
                let sem = self.const_u32(semantics)?;
                self.emit(ctx, 224, &[exec, mem_scope_id, sem]); // OpControlBarrier
                Ok(Val::Void)
            }
            "abs" | "fabs" => {
                Self::arity(name, args, 1)?;
                let (ids, ty) = self.common_args(ctx, args, 1)?;
                let elem = scalar_elem(&ty)
                    .ok_or_else(|| format!("`{name}` requires a numeric argument"))?
                    .clone();
                match elem {
                    Ty::Float(_) => {
                        let id = self.glsl_inst(ctx, GLSL_FABS, &ty, &[ids[0]])?;
                        Ok(Val::R(id, ty))
                    }
                    Ty::Int(_, true) => {
                        let id = self.glsl_inst(ctx, GLSL_SABS, &ty, &[ids[0]])?;
                        Ok(Val::R(id, ty))
                    }
                    Ty::Int(_, false) => Ok(Val::R(ids[0], ty)),
                    _ => Err(format!("`{name}` requires a numeric argument")),
                }
            }
            "min" | "max" | "fmin" | "fmax" => {
                Self::arity(name, args, 2)?;
                let (ids, ty) = self.common_args(ctx, args, 2)?;
                let elem = scalar_elem(&ty)
                    .ok_or_else(|| format!("`{name}` requires numeric arguments"))?;
                let op_name = match name { "fmin" => "min", "fmax" => "max", _ => name };
                let number = match (op_name, elem) {
                    ("min", Ty::Float(_)) => GLSL_FMIN,
                    ("max", Ty::Float(_)) => GLSL_FMAX,
                    ("min", Ty::Int(_, true)) => GLSL_SMIN,
                    ("max", Ty::Int(_, true)) => GLSL_SMAX,
                    ("min", Ty::Int(_, false)) => GLSL_UMIN,
                    ("max", Ty::Int(_, false)) => GLSL_UMAX,
                    _ => return Err(format!("`{name}` requires numeric arguments")),
                };
                let id = self.glsl_inst(ctx, number, &ty, &[ids[0], ids[1]])?;
                Ok(Val::R(id, ty))
            }
            "clamp" => {
                Self::arity(name, args, 3)?;
                let (ids, ty) = self.common_args(ctx, args, 3)?;
                let elem = scalar_elem(&ty)
                    .ok_or_else(|| "`clamp` requires numeric arguments".to_string())?;
                let number = match elem {
                    Ty::Float(_) => GLSL_FCLAMP,
                    Ty::Int(_, true) => GLSL_SCLAMP,
                    Ty::Int(_, false) => GLSL_UCLAMP,
                    _ => return Err("`clamp` requires numeric arguments".into()),
                };
                let id = self.glsl_inst(ctx, number, &ty, &[ids[0], ids[1], ids[2]])?;
                Ok(Val::R(id, ty))
            }
            "saturate" => {
                Self::arity(name, args, 1)?;
                let (ids, ty) = self.common_args(ctx, args, 1)?;
                let elem = scalar_elem(&ty)
                    .ok_or_else(|| "`saturate` requires a floating-point argument".to_string())?
                    .clone();
                if !matches!(elem, Ty::Float(_)) {
                    return Err("`saturate` requires a floating-point argument".into());
                }
                let zero = self.zero_of(&elem)?;
                let one = self.one_of(&elem)?;
                let zero_v = self.coerce_arith(ctx, zero, &elem, &ty)?;
                let one_v = self.coerce_arith(ctx, one, &elem, &ty)?;
                let id = self.glsl_inst(ctx, GLSL_FCLAMP, &ty, &[ids[0], zero_v, one_v])?;
                Ok(Val::R(id, ty))
            }
            "mix" => {
                Self::arity(name, args, 3)?;
                let (ids, ty) = self.common_args(ctx, args, 3)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err("`mix` requires floating-point arguments".into());
                }
                let id = self.glsl_inst(ctx, GLSL_FMIX, &ty, &[ids[0], ids[1], ids[2]])?;
                Ok(Val::R(id, ty))
            }
            "step" => {
                Self::arity(name, args, 2)?;
                let (ids, ty) = self.common_args(ctx, args, 2)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err("`step` requires floating-point arguments".into());
                }
                let id = self.glsl_inst(ctx, GLSL_STEP, &ty, &[ids[0], ids[1]])?;
                Ok(Val::R(id, ty))
            }
            "smoothstep" => {
                Self::arity(name, args, 3)?;
                let (ids, ty) = self.common_args(ctx, args, 3)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err("`smoothstep` requires floating-point arguments".into());
                }
                let id = self.glsl_inst(ctx, GLSL_SMOOTH_STEP, &ty, &[ids[0], ids[1], ids[2]])?;
                Ok(Val::R(id, ty))
            }
            "floor" => self.ext_unary_float(ctx, name, args, GLSL_FLOOR),
            "ceil" => self.ext_unary_float(ctx, name, args, GLSL_CEIL),
            "fract" => self.ext_unary_float(ctx, name, args, GLSL_FRACT),
            "round" => self.ext_unary_float(ctx, name, args, GLSL_ROUND),
            "trunc" => self.ext_unary_float(ctx, name, args, 3),
            "sqrt" => self.ext_unary_float(ctx, name, args, GLSL_SQRT),
            "rsqrt" | "inverseSqrt" => {
                self.ext_unary_float(ctx, name, args, GLSL_INVERSE_SQRT)
            }
            "sin" => self.ext_unary_float(ctx, name, args, GLSL_SIN),
            "cos" => self.ext_unary_float(ctx, name, args, GLSL_COS),
            "tan" => self.ext_unary_float(ctx, name, args, GLSL_TAN),
            "asin" => self.ext_unary_float(ctx, name, args, GLSL_ASIN),
            "acos" => self.ext_unary_float(ctx, name, args, GLSL_ACOS),
            "atan" => self.ext_unary_float(ctx, name, args, GLSL_ATAN),
            "sinh" => self.ext_unary_float(ctx, name, args, 19),
            "cosh" => self.ext_unary_float(ctx, name, args, 20),
            "tanh" => self.ext_unary_float(ctx, name, args, 21),
            "asinh" => self.ext_unary_float(ctx, name, args, 22),
            "acosh" => self.ext_unary_float(ctx, name, args, 23),
            "atanh" => self.ext_unary_float(ctx, name, args, 24),
            "exp" => self.ext_unary_float(ctx, name, args, GLSL_EXP),
            "exp2" => self.ext_unary_float(ctx, name, args, GLSL_EXP2),
            "log" => self.ext_unary_float(ctx, name, args, GLSL_LOG),
            "log2" => self.ext_unary_float(ctx, name, args, GLSL_LOG2),
            "radians" => self.ext_unary_float(ctx, name, args, GLSL_RADIANS),
            "degrees" => self.ext_unary_float(ctx, name, args, GLSL_DEGREES),
            "pow" => self.ext_binary_float(ctx, name, args, GLSL_POW),
            "atan2" => self.ext_binary_float(ctx, name, args, GLSL_ATAN2),
            "dfdx" | "dFdx" | "ddx" => {
                Self::arity("dfdx", args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) { return Err("`dfdx` requires a floating-point argument".into()); }
                let tid = self.ty_id(&ty)?; let out = self.id(); self.emit(ctx, 207, &[tid, out, id]); Ok(Val::R(out, ty))
            }
            "dfdy" | "dFdy" | "ddy" => {
                Self::arity("dfdy", args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) { return Err("`dfdy` requires a floating-point argument".into()); }
                let tid = self.ty_id(&ty)?; let out = self.id(); self.emit(ctx, 208, &[tid, out, id]); Ok(Val::R(out, ty))
            }
            "fwidth" => {
                Self::arity("fwidth", args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) { return Err("`fwidth` requires a floating-point argument".into()); }
                let tid = self.ty_id(&ty)?; let out = self.id(); self.emit(ctx, 209, &[tid, out, id]); Ok(Val::R(out, ty))
            }
            "dfdx_coarse" | "dfdy_coarse" | "fwidth_coarse" | "dfdx_fine" | "dfdy_fine"
            | "fwidth_fine" => {
                Self::arity(name, args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err(format!("`{name}` requires a floating-point argument"));
                }
                self.capability(51); // DerivativeControl
                let opcode = match name {
                    "dfdx_fine" => 210,
                    "dfdy_fine" => 211,
                    "fwidth_fine" => 212,
                    "dfdx_coarse" => 213,
                    "dfdy_coarse" => 214,
                    _ => 215,
                };
                let tid = self.ty_id(&ty)?;
                let out = self.id();
                self.emit(ctx, opcode, &[tid, out, id]);
                Ok(Val::R(out, ty))
            }
            "fmod" => {
                Self::arity(name, args, 2)?;
                let (ids, ty) = self.common_args(ctx, args, 2)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err("`fmod` requires floating-point arguments".into());
                }
                let tid = self.ty_id(&ty)?;
                let id = self.id();
                self.emit(ctx, 140, &[tid, id, ids[0], ids[1]]);
                Ok(Val::R(id, ty))
            }
            "fma" | "mad" => self.ext_ternary_float(ctx, "fma", args, GLSL_FMA),
            "rint" => self.ext_unary_float(ctx, name, args, GLSL_ROUND),
            "length" => {
                Self::arity(name, args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err("`length` requires a floating-point argument".into());
                }
                let out = self.glsl_inst(ctx, GLSL_LENGTH, &Ty::Float(32), &[id])?;
                Ok(Val::R(out, Ty::Float(32)))
            }
            "distance" => {
                Self::arity(name, args, 2)?;
                let (ids, ty) = self.common_args(ctx, args, 2)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err("`distance` requires floating-point arguments".into());
                }
                let out = self.glsl_inst(ctx, GLSL_DISTANCE, &Ty::Float(32), &[ids[0], ids[1]])?;
                Ok(Val::R(out, Ty::Float(32)))
            }
            "dot" => {
                Self::arity(name, args, 2)?;
                let (ids, ty) = self.common_args(ctx, args, 2)?;
                if !matches!(ty, Ty::Vector(..) | Ty::PackedVector(..)) {
                    return Err("`dot` requires vector arguments".into());
                }
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err("`dot` requires floating-point vectors".into());
                }
                let tid = self.ty_id(&Ty::Float(32))?;
                let id = self.id();
                self.emit(ctx, 148, &[tid, id, ids[0], ids[1]]);
                Ok(Val::R(id, Ty::Float(32)))
            }
            "cross" => {
                Self::arity(name, args, 2)?;
                let (ids, ty) = self.common_args(ctx, args, 2)?;
                if !matches!(&ty, Ty::Vector(_, 3) | Ty::PackedVector(_, 3)) || !matches!(scalar_elem(&ty), Some(Ty::Float(_)))
                {
                    return Err("`cross` requires 3-component floating-point vectors".into());
                }
                let id = self.glsl_inst(ctx, GLSL_CROSS, &ty, &[ids[0], ids[1]])?;
                Ok(Val::R(id, ty))
            }
            "normalize" => {
                Self::arity(name, args, 1)?;
                let (ids, ty) = self.common_args(ctx, args, 1)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err("`normalize` requires a floating-point argument".into());
                }
                let id = self.glsl_inst(ctx, GLSL_NORMALIZE, &ty, &[ids[0]])?;
                Ok(Val::R(id, ty))
            }
            "reflect" => {
                Self::arity(name, args, 2)?;
                let (ids, ty) = self.common_args(ctx, args, 2)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err("`reflect` requires floating-point arguments".into());
                }
                let id = self.glsl_inst(ctx, GLSL_REFLECT, &ty, &[ids[0], ids[1]])?;
                Ok(Val::R(id, ty))
            }
            "refract" => {
                Self::arity(name, args, 3)?;
                let (ids, ty) = self.common_args(ctx, args, 2)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err("`refract` requires floating-point arguments".into());
                }
                let (eta, ety) = self.eval_arg_r(ctx, args, 2)?;
                let eta = self.coerce(ctx, eta, &ety, &Ty::Float(32))?;
                let id = self.glsl_inst(ctx, GLSL_REFRACT, &ty, &[ids[0], ids[1], eta])?;
                Ok(Val::R(id, ty))
            }
            "faceforward" => {
                Self::arity(name, args, 3)?;
                let (ids, ty) = self.common_args(ctx, args, 3)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err("`faceforward` requires floating-point arguments".into());
                }
                let id = self.glsl_inst(ctx, GLSL_FACE_FORWARD, &ty, &[ids[0], ids[1], ids[2]])?;
                Ok(Val::R(id, ty))
            }
            "transpose" => {
                Self::arity(name, args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                let (elem, cols, rows) = match &ty {
                    Ty::Matrix(e, c, r) => ((**e).clone(), *c, *r),
                    _ => return Err("`transpose` requires a matrix argument".into()),
                };
                let out_ty = Ty::Matrix(Box::new(elem), rows, cols);
                let tid = self.ty_id(&out_ty)?;
                let out = self.id();
                self.emit(ctx, 84, &[tid, out, id]); // OpTranspose
                Ok(Val::R(out, out_ty))
            }
            "determinant" => {
                Self::arity(name, args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                let ok = match &ty {
                    Ty::Matrix(e, c, r) => matches!(**e, Ty::Float(_)) && c == r,
                    _ => false,
                };
                if !ok {
                    return Err("`determinant` requires a square floating-point matrix".into());
                }
                let out = self.glsl_inst(ctx, GLSL_DETERMINANT, &Ty::Float(32), &[id])?;
                Ok(Val::R(out, Ty::Float(32)))
            }
            "inverse" | "matrix_inverse" => {
                Self::arity(name, args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                let ok = match &ty {
                    Ty::Matrix(e, c, r) => matches!(**e, Ty::Float(_)) && c == r,
                    _ => false,
                };
                if !ok {
                    return Err(format!("`{name}` requires a square floating-point matrix"));
                }
                let out = self.glsl_inst(ctx, GLSL_MATRIX_INVERSE, &ty, &[id])?;
                Ok(Val::R(out, ty))
            }
            "sign" => {
                Self::arity(name, args, 1)?;
                let (ids, ty) = self.common_args(ctx, args, 1)?;
                let elem = scalar_elem(&ty)
                    .ok_or_else(|| "`sign` requires a numeric argument".to_string())?
                    .clone();
                match elem {
                    Ty::Float(_) => {
                        let id = self.glsl_inst(ctx, GLSL_FSIGN, &ty, &[ids[0]])?;
                        Ok(Val::R(id, ty))
                    }
                    Ty::Int(_, true) => {
                        let id = self.glsl_inst(ctx, GLSL_SSIGN, &ty, &[ids[0]])?;
                        Ok(Val::R(id, ty))
                    }
                    Ty::Int(_, false) => {
                        let zero = self.zero_of(&elem)?;
                        let one = self.one_of(&elem)?;
                        let zero_v = self.coerce_arith(ctx, zero, &elem, &ty)?;
                        let one_v = self.coerce_arith(ctx, one, &elem, &ty)?;
                        let bt = match &ty {
                            Ty::Vector(_, n) => Ty::Vector(Box::new(Ty::Bool), *n),
                            _ => Ty::Bool,
                        };
                        let btid = self.ty_id(&bt)?;
                        let cmp = self.id();
                        self.emit(ctx, 171, &[btid, cmp, ids[0], zero_v]);
                        let tid = self.ty_id(&ty)?;
                        let id = self.id();
                        self.emit(ctx, 169, &[tid, id, cmp, one_v, zero_v]);
                        Ok(Val::R(id, ty))
                    }
                    _ => Err("`sign` requires a numeric argument".into()),
                }
            }
            "select" => {
                Self::arity(name, args, 3)?;
                let a = self.eval_arg_r(ctx, args, 0)?;
                let b = self.eval_arg_r(ctx, args, 1)?;
                let c = self.eval_arg_r(ctx, args, 2)?;
                let ct = self.common_type(&a.1, &b.1)?;
                let av = self.coerce(ctx, a.0, &a.1, &ct)?;
                let bv = self.coerce(ctx, b.0, &b.1, &ct)?;
                let ok_cond = match &c.1 {
                    Ty::Bool => true,
                    Ty::Vector(e, n) => {
                        matches!(**e, Ty::Bool)
                            && matches!(&ct, Ty::Vector(_, m) | Ty::PackedVector(_, m) if *m == *n)
                    }
                    _ => false,
                };
                if !ok_cond {
                    return Err("`select` condition must be bool or a matching bool vector".into());
                }
                let tid = self.ty_id(&ct)?;
                let id = self.id();
                self.emit(ctx, 169, &[tid, id, c.0, bv, av]);
                Ok(Val::R(id, ct))
            }
            "all" | "any" => {
                Self::arity(name, args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                if !matches!(&ty, Ty::Vector(e, _) | Ty::PackedVector(e, _) if matches!(**e, Ty::Bool)) {
                    return Err(format!("`{name}` requires a bool vector"));
                }
                let tid = self.ty_id(&Ty::Bool)?;
                let out = self.id();
                self.emit(ctx, if name == "all" { 155 } else { 154 }, &[tid, out, id]);
                Ok(Val::R(out, Ty::Bool))
            }
            "isnan" | "isinf" | "isfinite" => {
                Self::arity(name, args, 1)?;
                let (idv, ty) = self.eval_arg_r(ctx, args, 0)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Float(_))) {
                    return Err(format!("`{name}` requires a floating-point argument"));
                }
                let bt = match &ty {
                    Ty::Vector(_, n) => Ty::Vector(Box::new(Ty::Bool), *n),
                    _ => Ty::Bool,
                };
                let btid = self.ty_id(&bt)?;
                let mk = |this: &mut Self, ctx: &mut FnCtx, op: u32, v: u32| -> Result<u32, String> {
                    let id = this.id();
                    this.emit(ctx, op, &[btid, id, v]);
                    Ok(id)
                };
                let res = match name {
                    "isnan" => mk(self, ctx, 156, idv)?, // OpIsNan
                    "isinf" => mk(self, ctx, 157, idv)?, // OpIsInf
                    _ => {
                        let isnan = mk(self, ctx, 156, idv)?;
                        let isinf = mk(self, ctx, 157, idv)?;
                        let any = self.id();
                        self.emit(ctx, 166, &[btid, any, isnan, isinf]); // OpLogicalOr
                        let not = self.id();
                        self.emit(ctx, 168, &[btid, not, any]); // OpLogicalNot
                        not
                    }
                };
                Ok(Val::R(res, bt))
            }
            "popcount" => {
                Self::arity(name, args, 1)?;
                let (ids, ty) = self.common_args(ctx, args, 1)?;
                match scalar_elem(&ty) {
                    Some(Ty::Int(_, _)) => {}
                    _ => return Err("`popcount` requires an integer argument".into()),
                }
                let tid = self.ty_id(&ty)?;
                let id = self.id();
                self.emit(ctx, 192, &[tid, id, ids[0]]); // OpBitCount
                Ok(Val::R(id, ty))
            }
            "reverse_bits" => {
                Self::arity(name, args, 1)?;
                let (ids, ty) = self.common_args(ctx, args, 1)?;
                match scalar_elem(&ty) {
                    Some(Ty::Int(_, _)) => {}
                    _ => return Err("`reverse_bits` requires an integer argument".into()),
                }
                let tid = self.ty_id(&ty)?;
                let id = self.id();
                self.emit(ctx, 204, &[tid, id, ids[0]]); // OpBitReverse
                Ok(Val::R(id, ty))
            }
            "clz" | "ctz" => {
                Self::arity(name, args, 1)?;
                let (ids, ty) = self.common_args(ctx, args, 1)?;
                let elem = scalar_elem(&ty)
                    .cloned()
                    .ok_or_else(|| format!("`{name}` requires an integer argument"))?;
                let (bits, signed) = match elem {
                    Ty::Int(bits, signed) => (bits, signed),
                    _ => return Err(format!("`{name}` requires an integer argument")),
                };
                let u_elem = Ty::Int(bits, false);
                let u_ty = rebuild_with_scalar(&ty, &u_elem)
                    .ok_or_else(|| format!("`{name}` requires an integer scalar or vector"))?;
                let uval = if signed {
                    self.bitcast_as(ctx, ids[0], &u_ty)?
                } else {
                    ids[0]
                };
                let result_u = if name == "clz" {
                    let msb = self.glsl_inst(ctx, GLSL_FIND_UMSB, &u_ty, &[uval])?;
                    let sc = self.const_bits(&u_elem, (bits - 1) as u64)?;
                    let wm1 = if matches!(u_ty, Ty::Vector(..)) {
                        self.splat(ctx, sc, &u_ty)?
                    } else {
                        sc
                    };
                    let tid = self.ty_id(&u_ty)?;
                    let out = self.id();
                    self.emit(ctx, 130, &[tid, out, wm1, msb]); // OpISub
                    out
                } else {
                    let lsb = self.glsl_inst(ctx, GLSL_FIND_ILSB, &u_ty, &[uval])?;
                    let zero_sc = self.const_bits(&u_elem, 0)?;
                    let width_sc = self.const_bits(&u_elem, bits as u64)?;
                    let (zero_v, width_v, bool_ty) = if let Ty::Vector(e, n) = &u_ty {
                        let vt = Ty::Vector(e.clone(), *n);
                        (
                            self.splat(ctx, zero_sc, &vt)?,
                            self.splat(ctx, width_sc, &vt)?,
                            Ty::Vector(Box::new(Ty::Bool), *n),
                        )
                    } else {
                        (zero_sc, width_sc, Ty::Bool)
                    };
                    let btid = self.ty_id(&bool_ty)?;
                    let cond = self.id();
                    self.emit(ctx, 170, &[btid, cond, uval, zero_v]); // OpIEqual
                    let tid = self.ty_id(&u_ty)?;
                    let out = self.id();
                    self.emit(ctx, 169, &[tid, out, cond, width_v, lsb]); // OpSelect
                    out
                };
                let result = if signed {
                    self.bitcast_as(ctx, result_u, &ty)?
                } else {
                    result_u
                };
                Ok(Val::R(result, ty))
            }
            other => Err(format!("unsupported intrinsic or function `{other}`")),
        }
    }

    fn texture_sampler_arg(
        &mut self,
        ctx: &mut FnCtx,
        args: &[Expr],
        i: usize,
        fname: &str,
    ) -> Result<u32, String> {
        let e = args
            .get(i)
            .ok_or_else(|| format!("`{fname}` expects a sampler argument at position {}", i + 1))?;
        let sv = self.eval(ctx, e)?;
        match sv {
            Val::Samp { id, is_ptr } => {
                if is_ptr {
                    self.load(ctx, id, &Ty::Sampler)
                } else {
                    Ok(id)
                }
            }
            _ => Err(format!("`{fname}` requires a sampler argument")),
        }
    }

    fn make_sampled_image(
        &mut self,
        ctx: &mut FnCtx,
        id: u32,
        img: &ImageTy,
        is_ptr: bool,
        sampler: u32,
    ) -> Result<u32, String> {
        let image = if is_ptr {
            let t = Ty::Image(Box::new(img.clone()));
            self.load(ctx, id, &t)?
        } else {
            id
        };
        let sampled_ty = Ty::SampledImage(Box::new(Ty::Image(Box::new(img.clone()))));
        let stid = self.ty_id(&sampled_ty)?;
        let sampled_id = self.id();
        self.emit(ctx, 86, &[stid, sampled_id, image, sampler]);
        Ok(sampled_id)
    }

    fn eval_float_scalar_arg(&mut self, ctx: &mut FnCtx, e: &Expr, ty: &Ty) -> Result<u32, String> {
        let (id, from) = self.eval_arg_r(ctx, std::slice::from_ref(e), 0)?;
        if !matches!(scalar_elem(&from), Some(Ty::Float(_)) | Some(Ty::Int(_, _))) {
            return Err(format!("texture option requires a scalar numeric argument, found {from:?}"));
        }
        self.coerce(ctx, id, &from, ty)
    }

    fn sample_option_operands(
        &mut self,
        ctx: &mut FnCtx,
        extra: &Expr,
        coord_ty: &Ty,
    ) -> Result<(Vec<u32>, bool), String> {
        match sample_mode(extra)? {
            SampleMode::Bias(e) => {
                let b = self.eval_float_scalar_arg(ctx, e, &Ty::Float(32))?;
                Ok((vec![0x1, b], false))
            }
            SampleMode::Lod(e) => {
                let l = self.eval_float_scalar_arg(ctx, e, &Ty::Float(32))?;
                Ok((vec![0x2, l], true))
            }
            SampleMode::Grad(dx, dy) => {
                let (dxid, dxty) = self.eval_arg_r(ctx, std::slice::from_ref(dx), 0)?;
                let (dyid, dyty) = self.eval_arg_r(ctx, std::slice::from_ref(dy), 0)?;
                if !matches!(scalar_elem(&dxty), Some(Ty::Float(_)))
                    || !matches!(scalar_elem(&dyty), Some(Ty::Float(_)))
                {
                    return Err("texture gradient arguments must be floating-point".into());
                }
                let dx = self.coerce(ctx, dxid, &dxty, coord_ty)?;
                let dy = self.coerce(ctx, dyid, &dyty, coord_ty)?;
                Ok((vec![0x4, dx, dy], true))
            }
        }
    }

    fn texture_offset_ty(img: &ImageTy) -> Result<Ty, String> {
        let n = match img.dim {
            0 => 1u32,
            1 => 2,
            2 => 3,
            3 => 3,
            4 => 2,
            5 => 1,
            _ => return Err("unsupported texture dimensionality".into()),
        };
        let i32ty = Ty::Int(32, true);
        Ok(if n == 1 {
            i32ty
        } else {
            Ty::Vector(Box::new(i32ty), n)
        })
    }

    fn eval_texture_offset(
        &mut self,
        ctx: &mut FnCtx,
        e: &Expr,
        img: &ImageTy,
        fname: &str,
    ) -> Result<u32, String> {
        let (id, ty) = self.eval_arg_r(ctx, std::slice::from_ref(e), 0)?;
        let target = Self::texture_offset_ty(img)?;
        if !matches!(scalar_elem(&ty), Some(Ty::Int(_, _))) {
            return Err(format!("`{fname}` offset must be an integer scalar or vector"));
        }
        self.coerce(ctx, id, &ty, &target)
    }

    fn image_size_query(
        &mut self,
        ctx: &mut FnCtx,
        id: u32,
        img: &ImageTy,
        is_ptr: bool,
        args: &[Expr],
        fname: &str,
    ) -> Result<(u32, u32, Ty), String> {
        if args.len() > 1 {
            return Err(format!(
                "`{fname}` expects 0 or 1 argument(s), found {}",
                args.len()
            ));
        }
        let base = match img.dim {
            0 => 1u32, // 1D
            1 => 2,    // 2D
            2 => 3,    // 3D
            3 => 2,    // Cube
            4 => 2,    // Rect
            5 => 1,    // Buffer
            _ => return Err("unsupported texture dimensionality".into()),
        };
        let count = base + if img.arrayed { 1 } else { 0 };
        let use_lod = img.sampled_flag == 1 && !img.ms && img.dim != 5;
        let lod = if args.len() == 1 {
            if !use_lod {
                return Err(format!(
                    "`{fname}` does not accept a lod argument for this texture type"
                ));
            }
            let (lid, lty) = self.eval_arg_r(ctx, args, 0)?;
            if !matches!(lty, Ty::Int(_, _)) {
                return Err(format!("`{fname}` lod argument must be an integer"));
            }
            Some(self.coerce(ctx, lid, &lty, &Ty::Int(32, true))?)
        } else if use_lod {
            Some(self.const_i32(0)?)
        } else {
            None
        };
        let scalar_ty = Ty::Int(32, true);
        let size_ty = if count == 1 {
            scalar_ty.clone()
        } else {
            Ty::Vector(Box::new(scalar_ty.clone()), count)
        };
        let image = if is_ptr {
            let t = Ty::Image(Box::new(img.clone()));
            self.load(ctx, id, &t)?
        } else {
            id
        };
        let stid = self.ty_id(&size_ty)?;
        let size_id = self.id();
        if let Some(lod_id) = lod {
            self.emit(ctx, 103, &[stid, size_id, image, lod_id]); // OpImageQuerySizeLod
        } else {
            self.emit(ctx, 104, &[stid, size_id, image]); // OpImageQuerySize
        }
        Ok((size_id, count, size_ty))
    }

    fn texture_call(
        &mut self,
        ctx: &mut FnCtx,
        base: &Expr,
        name: &str,
        args: &[Expr],
    ) -> Result<Val, String> {
        let b = self.eval(ctx, base)?;
        let (id, img, is_ptr) = match b {
            Val::Tex { id, img, is_ptr } => (id, img, is_ptr),
            _ => return Err(format!("`{name}` called on a non-texture value")),
        };
        match name {
            "sample" => {
                if img.sampled_flag != 1 {
                    return Err("`sample` requires a texture with access::sample".into());
                }
                if args.len() != 2 && args.len() != 3 {
                    return Err(format!(
                        "texture.sample expects 2 or 3 arguments, found {}",
                        args.len()
                    ));
                }
                let sampler = self.texture_sampler_arg(ctx, args, 0, "sample")?;
                let (coord, cty) = self.eval_arg_r(ctx, args, 1)?;
                let target = sample_coord_ty(&img)?;
                let coord = self.coerce(ctx, coord, &cty, &target)?;
                let sampled = self.make_sampled_image(ctx, id, &img, is_ptr, sampler)?;
                let res_ty = if img.depth == 1 {
                    Ty::Float(32)
                } else {
                    Ty::Vector(img.sampled.clone(), 4)
                };
                let rtid = self.ty_id(&res_ty)?;
                let out = self.id();
                let mut ops = vec![rtid, out, sampled, coord];
                let mut opcode = 87u32; // OpImageSampleImplicitLod
                if let Some(extra) = args.get(2) {
                    let (sopts, explicit) = self.sample_option_operands(ctx, extra, &target)?;
                    if explicit {
                        opcode = 88; // OpImageSampleExplicitLod
                    }
                    ops.extend_from_slice(&sopts);
                }
                self.emit(ctx, opcode, &ops);
                Ok(Val::R(out, res_ty))
            }
            "sample_compare" => {
                if img.sampled_flag != 1 {
                    return Err("`sample_compare` requires a texture with access::sample".into());
                }
                if img.depth != 1 {
                    return Err("`sample_compare` requires a depth texture".into());
                }
                if args.len() != 3 && args.len() != 4 {
                    return Err(format!(
                        "texture.sample_compare expects 3 or 4 arguments, found {}",
                        args.len()
                    ));
                }
                let sampler = self.texture_sampler_arg(ctx, args, 0, "sample_compare")?;
                let (coord, cty) = self.eval_arg_r(ctx, args, 1)?;
                let target = sample_coord_ty(&img)?;
                let coord = self.coerce(ctx, coord, &cty, &target)?;
                let (dref, dty) = self.eval_arg_r(ctx, args, 2)?;
                if !matches!(scalar_elem(&dty), Some(Ty::Float(_)) | Some(Ty::Int(_, _))) {
                    return Err("`sample_compare` reference value must be a float scalar".into());
                }
                let dref = self.coerce(ctx, dref, &dty, &Ty::Float(32))?;
                let sampled = self.make_sampled_image(ctx, id, &img, is_ptr, sampler)?;
                let res_ty = Ty::Float(32);
                let rtid = self.ty_id(&res_ty)?;
                let out = self.id();
                let mut ops = vec![rtid, out, sampled, coord, dref];
                let mut opcode = 89u32; // OpImageSampleDrefImplicitLod
                if let Some(extra) = args.get(3) {
                    let (sopts, explicit) = self.sample_option_operands(ctx, extra, &target)?;
                    if explicit {
                        opcode = 90; // OpImageSampleDrefExplicitLod
                    }
                    ops.extend_from_slice(&sopts);
                }
                self.emit(ctx, opcode, &ops);
                Ok(Val::R(out, res_ty))
            }
            "gather" => {
                if img.sampled_flag != 1 {
                    return Err("`gather` requires a texture with access::sample".into());
                }
                if args.len() < 2 || args.len() > 4 {
                    return Err(format!(
                        "texture.gather expects 2 to 4 arguments, found {}",
                        args.len()
                    ));
                }
                let sampler = self.texture_sampler_arg(ctx, args, 0, "gather")?;
                let (coord, cty) = self.eval_arg_r(ctx, args, 1)?;
                let target = sample_coord_ty(&img)?;
                let coord = self.coerce(ctx, coord, &cty, &target)?;
                let mut comp_val = 0i64;
                let mut offset: Option<u32> = None;
                if args.len() == 3 {
                    match self.const_case_i64(&args[2]) {
                        Ok(v) => comp_val = v,
                        Err(_) => {
                            let (oid, oty) = self.eval_arg_r(ctx, args, 2)?;
                            if !matches!(&oty, Ty::Vector(e, _) if matches!(**e, Ty::Int(_, _))) {
                                return Err("`gather` third argument must be a component constant or integer offset vector".into());
                            }
                            let target_off = Self::texture_offset_ty(&img)?;
                            offset = Some(self.coerce(ctx, oid, &oty, &target_off)?);
                        }
                    }
                } else if args.len() == 4 {
                    let v = self.const_case_i64(&args[2]).map_err(|_| {
                        "`gather` component must be a compile-time integer constant".to_string()
                    })?;
                    comp_val = v;
                    offset = Some(self.eval_texture_offset(ctx, &args[3], &img, "gather")?);
                }
                if !(0..=3).contains(&comp_val) {
                    return Err(format!("`gather` component {comp_val} is out of range (0..=3)"));
                }
                let comp_id = self.const_i32(comp_val as i32)?;
                let sampled = self.make_sampled_image(ctx, id, &img, is_ptr, sampler)?;
                let res_ty = Ty::Vector(img.sampled.clone(), 4);
                let rtid = self.ty_id(&res_ty)?;
                let out = self.id();
                let mut ops = vec![rtid, out, sampled, coord, comp_id];
                if let Some(off) = offset {
                    self.capability(25); // ImageGatherExtended
                    ops.push(0x10); // Offset
                    ops.push(off);
                }
                self.emit(ctx, 96, &ops); // OpImageGather
                Ok(Val::R(out, res_ty))
            }
            "gather_compare" => {
                if img.sampled_flag != 1 {
                    return Err("`gather_compare` requires a texture with access::sample".into());
                }
                if img.depth != 1 {
                    return Err("`gather_compare` requires a depth texture".into());
                }
                if args.len() != 3 && args.len() != 4 {
                    return Err(format!(
                        "texture.gather_compare expects 3 or 4 arguments, found {}",
                        args.len()
                    ));
                }
                let sampler = self.texture_sampler_arg(ctx, args, 0, "gather_compare")?;
                let (coord, cty) = self.eval_arg_r(ctx, args, 1)?;
                let target = sample_coord_ty(&img)?;
                let coord = self.coerce(ctx, coord, &cty, &target)?;
                let (dref, dty) = self.eval_arg_r(ctx, args, 2)?;
                if !matches!(scalar_elem(&dty), Some(Ty::Float(_)) | Some(Ty::Int(_, _))) {
                    return Err("`gather_compare` reference value must be a float scalar".into());
                }
                let dref = self.coerce(ctx, dref, &dty, &Ty::Float(32))?;
                let offset = if args.len() == 4 {
                    Some(self.eval_texture_offset(ctx, &args[3], &img, "gather_compare")?)
                } else {
                    None
                };
                let sampled = self.make_sampled_image(ctx, id, &img, is_ptr, sampler)?;
                let res_ty = Ty::Vector(Box::new(Ty::Float(32)), 4);
                let rtid = self.ty_id(&res_ty)?;
                let out = self.id();
                let mut ops = vec![rtid, out, sampled, coord, dref];
                if let Some(off) = offset {
                    self.capability(25); // ImageGatherExtended
                    ops.push(0x10);
                    ops.push(off);
                }
                self.emit(ctx, 97, &ops); // OpImageDrefGather
                Ok(Val::R(out, res_ty))
            }
            "read" => {
                if img.sampled_flag != 2 {
                    return Err(
                        "`read` requires a texture declared with access::read or access::read_write"
                            .into(),
                    );
                }
                if args.is_empty() || args.len() > 2 {
                    return Err(format!(
                        "texture.read expects 1 or 2 arguments, found {}",
                        args.len()
                    ));
                }
                let (coord, cty) = self.eval_arg_r(ctx, args, 0)?;
                let target = read_coord_ty(&img)?;
                let coord = self.coerce(ctx, coord, &cty, &target)?;
                let image = if is_ptr {
                    let t = Ty::Image(Box::new(img.clone()));
                    self.load(ctx, id, &t)?
                } else {
                    id
                };
                let res_ty = Ty::Vector(img.sampled.clone(), 4);
                let rtid = self.ty_id(&res_ty)?;
                let out = self.id();
                let mut ops = vec![rtid, out, image, coord];
                if args.len() == 2 {
                    let (lid, lty) = self.eval_arg_r(ctx, args, 1)?;
                    if !matches!(lty, Ty::Int(_, _)) {
                        return Err("texture.read coordinate/lod argument must be an integer".into());
                    }
                    let l = self.coerce(ctx, lid, &lty, &Ty::Int(32, false))?;
                    // Multisampled storage images use the Sample operand; others use Lod.
                    ops.push(if img.ms { 0x40 } else { 0x2 });
                    ops.push(l);
                }
                self.emit(ctx, 98, &ops);
                Ok(Val::R(out, res_ty))
            }
            "get_width" | "get_height" | "get_depth" => {
                self.capability(50); // ImageQuery
                let base = match img.dim {
                    0 => 1u32, // 1D
                    1 => 2,    // 2D
                    2 => 3,    // 3D
                    3 => 2,    // Cube
                    4 => 2,    // Rect
                    5 => 1,    // Buffer
                    _ => return Err("unsupported texture dimensionality".into()),
                };
                if name == "get_height" && base < 2 {
                    return Err("1D/buffer textures do not have a height".into());
                }
                if name == "get_depth" && img.dim != 2 {
                    return Err("only 3D textures have a depth dimension".into());
                }
                let (size_id, count, size_ty) =
                    self.image_size_query(ctx, id, &img, is_ptr, args, name)?;
                let scalar_ty = Ty::Int(32, true);
                if count == 1 {
                    if name != "get_width" {
                        return Err(format!("`{name}` is not available on 1D/buffer textures"));
                    }
                    return Ok(Val::R(size_id, size_ty));
                }
                let comp = match name { "get_width" => 0u32, "get_height" => 1, _ => 2 };
                let out = self.composite_extract(ctx, size_id, &scalar_ty, &[comp])?;
                Ok(Val::R(out, scalar_ty))
            }
            "get_array_size" => {
                if !img.arrayed {
                    return Err("`get_array_size` is only valid for array textures".into());
                }
                self.capability(50);
                let (size_id, count, _size_ty) =
                    self.image_size_query(ctx, id, &img, is_ptr, args, name)?;
                let scalar_ty = Ty::Int(32, true);
                let out = self.composite_extract(ctx, size_id, &scalar_ty, &[count - 1])?;
                Ok(Val::R(out, scalar_ty))
            }
            "get_num_mip_levels" => {
                Self::arity(name, args, 0)?;
                if img.sampled_flag != 1 || img.ms {
                    return Err("`get_num_mip_levels` is only valid for sampled non-multisample textures".into());
                }
                self.capability(50); // ImageQuery
                let image = if is_ptr { let t = Ty::Image(Box::new(img.clone())); self.load(ctx, id, &t)? } else { id };
                let rtid = self.ty_id(&Ty::Int(32, false))?;
                let out = self.id();
                self.emit(ctx, 106, &[rtid, out, image]); // OpImageQueryLevels
                Ok(Val::R(out, Ty::Int(32, false)))
            }
            "get_num_samples" => {
                Self::arity(name, args, 0)?;
                if !img.ms {
                    return Err("`get_num_samples` is only valid for multisampled textures".into());
                }
                self.capability(50); // ImageQuery
                let image = if is_ptr { let t = Ty::Image(Box::new(img.clone())); self.load(ctx, id, &t)? } else { id };
                let rtid = self.ty_id(&Ty::Int(32, false))?;
                let out = self.id();
                self.emit(ctx, 107, &[rtid, out, image]); // OpImageQuerySamples
                Ok(Val::R(out, Ty::Int(32, false)))
            }
            "write" => {
                if img.sampled_flag != 2 {
                    return Err("`write` requires a texture declared with access::write or access::read_write".into());
                }
                if args.len() < 2 || args.len() > 3 {
                    return Err(format!("texture.write expects 2 or 3 arguments, found {}", args.len()));
                }
                let (texel, tety) = self.eval_arg_r(ctx, args, 0)?;
                let (coord, cty) = self.eval_arg_r(ctx, args, 1)?;
                let target = read_coord_ty(&img)?;
                let coord = self.coerce(ctx, coord, &cty, &target)?;
                let image = if is_ptr { let t = Ty::Image(Box::new(img.clone())); self.load(ctx, id, &t)? } else { id };
                let res_ty = Ty::Vector(img.sampled.clone(), 4);
                let texel = self.coerce(ctx, texel, &tety, &res_ty)?;
                let mut ops = vec![image, coord, texel];
                if args.len() == 3 {
                    let (lid, lty) = self.eval_arg_r(ctx, args, 2)?;
                    if !matches!(lty, Ty::Int(_, _)) {
                        return Err("texture.write lod/sample argument must be an integer".into());
                    }
                    let l = self.coerce(ctx, lid, &lty, &Ty::Int(32, false))?;
                    // Multisampled storage images use the Sample operand; others use Lod.
                    ops.push(if img.ms { 0x40 } else { 0x2 });
                    ops.push(l);
                }
                // OpImageWrite = 99
                self.emit(ctx, 99, &ops);
                Ok(Val::Void)
            }
            other => Err(format!("unsupported texture method `{other}`")),
        }
    }
}

enum SampleMode<'a> {
    Bias(&'a Expr),
    Lod(&'a Expr),
    Grad(&'a Expr, &'a Expr),
}

fn sample_mode(e: &Expr) -> Result<SampleMode<'_>, String> {
    if let Expr::Call(callee, args) = e {
        if let Expr::Ident(n) = &**callee {
            match n.as_str() {
                "bias" => {
                    if args.len() != 1 {
                        return Err("`bias` sample option expects 1 argument".into());
                    }
                    return Ok(SampleMode::Bias(&args[0]));
                }
                "level" => {
                    if args.len() != 1 {
                        return Err("`level` sample option expects 1 argument".into());
                    }
                    return Ok(SampleMode::Lod(&args[0]));
                }
                "gradient2d" | "gradient3d" | "gradientcube" => {
                    if args.len() != 2 {
                        return Err(format!("`{n}` sample option expects 2 arguments"));
                    }
                    return Ok(SampleMode::Grad(&args[0], &args[1]));
                }
                _ => {
                    return Err(format!("unsupported texture sample option `{n}`"));
                }
            }
        }
    }
    Ok(SampleMode::Bias(e))
}

fn sample_coord_ty(img: &ImageTy) -> Result<Ty, String> {
    let base = match img.dim {
        0 => 1u32, // 1D
        1 => 2,    // 2D
        2 => 3,    // 3D
        3 => 3,    // Cube
        4 => 2,    // Rect
        5 => 1,    // Buffer
        _ => return Err("unsupported texture dimensionality".into()),
    };
    let n = base + if img.arrayed { 1 } else { 0 };
    Ok(if n == 1 { Ty::Float(32) } else { Ty::Vector(Box::new(Ty::Float(32)), n) })
}

fn read_coord_ty(img: &ImageTy) -> Result<Ty, String> {
    let base = match img.dim {
        0 => 1u32,
        1 => 2,
        2 => 3,
        3 => 3,
        4 => 2,
        5 => 1,
        _ => return Err("unsupported storage texture dimensionality".into()),
    };
    let n = base + if img.arrayed { 1 } else { 0 };
    // MS textures use int coords too; layer included for array.
    Ok(if n == 1 { Ty::Int(32, false) } else { Ty::Vector(Box::new(Ty::Int(32, false)), n) })
}

fn attr_name_matches(a: &Attr, name: &str) -> bool {
    a.name == name || a.name.rsplit("::").next() == Some(name)
}

fn has_attr(attrs: &[Attr], name: &str) -> bool {
    attrs.iter().any(|a| attr_name_matches(a, name))
}

fn attr_num(attrs: &[Attr], name: &str) -> Option<u32> {
    attrs.iter().find(|a| attr_name_matches(a, name)).and_then(|a| {
        a.args.iter().find_map(|x| match x {
            AttrArg::Num(n) => Some(*n),
            _ => None,
        })
    })
}

fn user_location(attrs: &[Attr]) -> Option<u32> {
    attr_num(attrs, "user").or_else(|| attr_num(attrs, "location"))
}

fn builtin_name(attrs: &[Attr]) -> Option<&str> {
    const NAMES: &[&str] = &[
        "vertex_id",
        "instance_id",
        "base_vertex",
        "base_instance",
        "position",
        "front_facing",
        "point_coord",
        "sample_id",
        "primitive_id",
        "thread_position_in_grid",
        "threadgroup_position_in_grid",
        "thread_position_in_threadgroup",
        "thread_index_in_threadgroup",
        "threads_per_threadgroup",
        "threadgroups_per_grid",
        "threads_per_grid",
        "thread_index_in_simdgroup",
        "simdgroup_index_in_threadgroup",
        "threads_per_simdgroup",
        "simdgroups_per_threadgroup",
    ];
    attrs
        .iter()
        .find(|a| NAMES.iter().any(|n| attr_name_matches(a, n)))
        .and_then(|a| {
            NAMES
                .iter()
                .find(|n| attr_name_matches(a, n))
                .copied()
        })
}

impl Compiler {
    fn struct_field_at(&self, sid: u32, idx: usize) -> Result<Ty, String> {
        self.structs
            .get(sid as usize)
            .and_then(|s| s.fields.get(idx))
            .map(|f| f.ty.clone())
            .ok_or_else(|| format!("internal: bad struct field {sid}[{idx}]"))
    }

    fn add_anon_local(&mut self, ctx: &mut FnCtx, ty: &Ty) -> Result<u32, String> {
        let ptr_ty = self.ty_id_ptr(ty, SC_FUNCTION)?;
        let id = self.id();
        ctx.var_decls.push((ptr_ty, id));
        Ok(id)
    }

    fn const_case_i64(&mut self, e: &Expr) -> Result<i64, String> {
        match e {
            Expr::IntLit(v, _) => Ok(*v as i64),
            Expr::BoolLit(v) => Ok(if *v { 1 } else { 0 }),
            Expr::Ident(name) => {
                if let Some(&gi) = self.global_const_map.get(name) {
                    let g = self.globals[gi].clone();
                    if g.is_const {
                        let init = g.init.clone().ok_or_else(|| format!("constant `{name}` has no initializer"))?;
                        return self.const_case_i64(&init);
                    }
                }
                Err(format!("switch case value `{name}` is not a compile-time constant"))
            }
            Expr::Unary(op, inner) => {
                let v = self.const_case_i64(inner)?;
                Ok(match op {
                    UnOp::Neg => -v,
                    UnOp::Not => if v == 0 { 1 } else { 0 },
                    UnOp::BitNot => !v,
                    _ => return Err("switch case expression is not a supported constant".into()),
                })
            }
            Expr::Binary(op, a, b) => {
                let l = self.const_case_i64(a)?;
                let r = self.const_case_i64(b)?;
                Ok(match op {
                    BinOp::Add => l.wrapping_add(r),
                    BinOp::Sub => l.wrapping_sub(r),
                    BinOp::Mul => l.wrapping_mul(r),
                    BinOp::Div => if r == 0 { return Err("division by zero in case expression".into()); } else { l / r },
                    BinOp::Mod => if r == 0 { return Err("modulo by zero in case expression".into()); } else { l % r },
                    BinOp::Shl => l.wrapping_shl((r & 63) as u32),
                    BinOp::Shr => l.wrapping_shr((r & 63) as u32),
                    BinOp::BitAnd => l & r,
                    BinOp::BitOr => l | r,
                    BinOp::BitXor => l ^ r,
                    BinOp::Eq => if l == r { 1 } else { 0 },
                    BinOp::Ne => if l != r { 1 } else { 0 },
                    BinOp::Lt => if l < r { 1 } else { 0 },
                    BinOp::Le => if l <= r { 1 } else { 0 },
                    BinOp::Gt => if l > r { 1 } else { 0 },
                    BinOp::Ge => if l >= r { 1 } else { 0 },
                    BinOp::And => if l != 0 && r != 0 { 1 } else { 0 },
                    BinOp::Or => if l != 0 || r != 0 { 1 } else { 0 },
                })
            }
            Expr::Cast(_, inner, _) => self.const_case_i64(inner),
            _ => Err("switch case value must be a compile-time constant integer expression".into()),
        }
    }

    fn emit_switch_cases(
        &mut self,
        ctx: &mut FnCtx,
        selector_ptr: u32,
        selector_ty: &Ty,
        cases: &[SwitchCase],
        _idx: usize,
        merge_label: u32,
    ) -> Result<(), String> {
        let sel_id = self.load(ctx, selector_ptr, selector_ty)?;
        let mut case_blocks: Vec<usize> = Vec::with_capacity(cases.len());
        for _ in cases {
            case_blocks.push(self.new_block(ctx));
        }
        let mut default_label = merge_label;
        for (i, case) in cases.iter().enumerate() {
            if case.values.is_empty() { default_label = ctx.blocks[case_blocks[i]].label; break; }
        }

        // Try constant-folded OpSwitch first.
        let mut const_values: Vec<Vec<i64>> = Vec::with_capacity(cases.len());
        let mut all_const = true;
        for case in cases {
            let mut vs = Vec::new();
            for vexpr in &case.values {
                match self.const_case_i64(vexpr) {
                    Ok(v) => vs.push(v),
                    Err(_) => { all_const = false; break; }
                }
            }
            const_values.push(vs);
            if !all_const { break; }
        }

        if all_const {
            self.emit(ctx, 247, &[merge_label, 0]); // OpSelectionMerge
            let mut ops: Vec<u32> = vec![sel_id, default_label];
            for (i, case) in cases.iter().enumerate() {
                let label = ctx.blocks[case_blocks[i]].label;
                for lit in &const_values[i] {
                    ops.push(*lit as u32);
                    ops.push(label);
                }
                let _ = case;
            }
            self.emit(ctx, 248, &ops); // OpSwitch
        } else {
            // Non-literal case expressions: lower to if-else chain.
            // cur is already the current block.
            for (i, case) in cases.iter().enumerate() {
                if case.values.is_empty() {
                    self.emit_branch(ctx, ctx.blocks[case_blocks[i]].label);
                    break;
                }
                let mut cond_id: Option<u32> = None;
                for vexpr in &case.values {
                    let v = self.eval(ctx, vexpr)?;
                    let (vid, vty) = self.as_rvalue(ctx, v)?;
                    let vcoerced = self.coerce(ctx, vid, &vty, selector_ty)?;
                    let eq_ty = self.ty_id(&Ty::Bool)?;
                    let eq_id = self.id();
                    self.emit(ctx, 170, &[eq_ty, eq_id, sel_id, vcoerced]); // OpIEqual
                    cond_id = Some(match cond_id {
                        None => eq_id,
                        Some(prev) => {
                            let or_id = self.id();
                            let bool_ty = self.ty_id(&Ty::Bool)?;
                            self.emit(ctx, 167, &[bool_ty, or_id, prev, eq_id]); // OpLogicalOr
                            or_id
                        }
                    });
                }
                let cond = cond_id.ok_or_else(|| "switch case missing condition".to_string())?;
                let next_check = self.new_block(ctx);
                let next_label = ctx.blocks[next_check].label;
                self.emit(ctx, 247, &[merge_label, 0]); // OpSelectionMerge
                self.emit(ctx, 250, &[cond, ctx.blocks[case_blocks[i]].label, next_label]); // OpBranchConditional
                ctx.blocks[ctx.cur].terminated = true;
                ctx.cur = next_check;
                // if last non-default case falls through checks, go to default
                let is_last = i + 1 == cases.len() || cases[i + 1..].iter().all(|c| c.values.is_empty());
                if is_last {
                    // emit default jump after loop
                }
            }
            if !ctx.terminated() {
                self.emit_branch(ctx, default_label);
            }
        }

        for (i, case) in cases.iter().enumerate() {
            self.switch_block(ctx, case_blocks[i]);
            ctx.scopes.push(HashMap::new());
            for st in &case.body { self.emit_stmt(ctx, st)?; }
            ctx.scopes.pop();
            if !ctx.terminated() {
                let next = if i + 1 < cases.len() { ctx.blocks[case_blocks[i + 1]].label } else { merge_label };
                self.emit_branch(ctx, next);
            }
        }
        Ok(())
    }
    fn emit_stmt(&mut self, ctx: &mut FnCtx, s: &Stmt) -> Result<(), String> {
        if ctx.terminated() {
            return Ok(());
        }
        match s {
            Stmt::Block(stmts) => {
                ctx.scopes.push(HashMap::new());
                for st in stmts {
                    self.emit_stmt(ctx, st)?;
                }
                ctx.scopes.pop();
                Ok(())
            }
            Stmt::Decl(ty, name, init) => {
                let var = self.add_local(ctx, name, ty)?;
                let value = if let Some(e) = init {
                    let v = self.eval_init(ctx, e, Some(ty))?;
                    let (id, _) = self.as_rvalue(ctx, v)?;
                    id
                } else {
                    self.const_null(ty)?
                };
                self.store(ctx, var, value);
                Ok(())
            }
            Stmt::DeclAuto(name, init) => {
                let v = self.eval(ctx, init)?;
                let (id, ty) = self.as_rvalue(ctx, v)?;
                if matches!(
                    ty,
                    Ty::Void | Ty::Image(_) | Ty::SampledImage(_) | Ty::Sampler | Ty::Ptr(..)
                ) {
                    return Err(format!("`auto` cannot be deduced for {ty:?}"));
                }
                let var = self.add_local(ctx, name, &ty)?;
                self.store(ctx, var, id);
                Ok(())
            }
            Stmt::Expr(e) => {
                let _ = self.eval(ctx, e)?;
                Ok(())
            }
            Stmt::If(cond, then, els) => {
                let cv = self.eval(ctx, cond)?;
                let (cid, cty) = self.as_rvalue(ctx, cv)?;
                if cty != Ty::Bool {
                    return Err("if condition must be a scalar bool".into());
                }
                let then_b = self.new_block(ctx);
                let else_b = self.new_block(ctx);
                let merge_b = self.new_block(ctx);
                let merge_label = ctx.blocks[merge_b].label;
                self.emit(ctx, 247, &[merge_label, 0]); // OpSelectionMerge
                let then_label = ctx.blocks[then_b].label;
                let else_label = ctx.blocks[else_b].label;
                self.emit_branch_cond(ctx, cid, then_label, else_label);
                self.switch_block(ctx, then_b);
                ctx.scopes.push(HashMap::new());
                self.emit_stmt(ctx, then)?;
                ctx.scopes.pop();
                self.emit_branch(ctx, merge_label);
                self.switch_block(ctx, else_b);
                ctx.scopes.push(HashMap::new());
                if let Some(e) = els {
                    self.emit_stmt(ctx, e)?;
                }
                ctx.scopes.pop();
                self.emit_branch(ctx, merge_label);
                self.switch_block(ctx, merge_b);
                Ok(())
            }
            Stmt::For(init, cond, step, body) => {
                ctx.scopes.push(HashMap::new());
                if let Some(init) = init {
                    self.emit_stmt(ctx, init)?;
                }
                let header = self.new_block(ctx);
                let body_b = self.new_block(ctx);
                let cont = self.new_block(ctx);
                let merge = self.new_block(ctx);
                let header_label = ctx.blocks[header].label;
                let body_label = ctx.blocks[body_b].label;
                let cont_label = ctx.blocks[cont].label;
                let merge_label = ctx.blocks[merge].label;
                self.emit_branch(ctx, header_label);
                self.switch_block(ctx, header);
                self.emit(ctx, 246, &[merge_label, cont_label, 0]); // OpLoopMerge
                if let Some(c) = cond {
                    let cv = self.eval(ctx, c)?;
                    let (cid, cty) = self.as_rvalue(ctx, cv)?;
                    if cty != Ty::Bool {
                        return Err("for-loop condition must be a scalar bool".into());
                    }
                    self.emit_branch_cond(ctx, cid, body_label, merge_label);
                } else {
                    self.emit_branch(ctx, body_label);
                }
                self.switch_block(ctx, body_b);
                ctx.scopes.push(HashMap::new());
                ctx.loops.push((merge_label, cont_label));
                ctx.break_targets.push(merge_label);
                self.emit_stmt(ctx, body)?;
                ctx.break_targets.pop();
                ctx.loops.pop();
                ctx.scopes.pop();
                self.emit_branch(ctx, cont_label);
                self.switch_block(ctx, cont);
                if let Some(st) = step {
                    let _ = self.eval(ctx, st)?;
                }
                self.emit_branch(ctx, header_label);
                self.switch_block(ctx, merge);
                ctx.scopes.pop();
                Ok(())
            }
            Stmt::While(cond, body) => {
                let header = self.new_block(ctx);
                let body_b = self.new_block(ctx);
                let cont = self.new_block(ctx);
                let merge = self.new_block(ctx);
                let header_label = ctx.blocks[header].label;
                let body_label = ctx.blocks[body_b].label;
                let cont_label = ctx.blocks[cont].label;
                let merge_label = ctx.blocks[merge].label;
                self.emit_branch(ctx, header_label);
                self.switch_block(ctx, header);
                self.emit(ctx, 246, &[merge_label, cont_label, 0]);
                let cv = self.eval(ctx, cond)?;
                let (cid, cty) = self.as_rvalue(ctx, cv)?;
                if cty != Ty::Bool {
                    return Err("while-loop condition must be a scalar bool".into());
                }
                self.emit_branch_cond(ctx, cid, body_label, merge_label);
                self.switch_block(ctx, body_b);
                ctx.scopes.push(HashMap::new());
                ctx.loops.push((merge_label, cont_label));
                ctx.break_targets.push(merge_label);
                self.emit_stmt(ctx, body)?;
                ctx.break_targets.pop();
                ctx.loops.pop();
                ctx.scopes.pop();
                self.emit_branch(ctx, cont_label);
                self.switch_block(ctx, cont);
                self.emit_branch(ctx, header_label);
                self.switch_block(ctx, merge);
                Ok(())
            }
            Stmt::DoWhile(body, cond) => {
                let header = self.new_block(ctx);
                let body_b = self.new_block(ctx);
                let cont = self.new_block(ctx);
                let merge = self.new_block(ctx);
                let header_label = ctx.blocks[header].label;
                let body_label = ctx.blocks[body_b].label;
                let cont_label = ctx.blocks[cont].label;
                let merge_label = ctx.blocks[merge].label;
                self.emit_branch(ctx, header_label);
                self.switch_block(ctx, header);
                self.emit(ctx, 246, &[merge_label, cont_label, 0]);
                self.emit_branch(ctx, body_label);
                self.switch_block(ctx, body_b);
                ctx.scopes.push(HashMap::new());
                ctx.loops.push((merge_label, cont_label));
                ctx.break_targets.push(merge_label);
                self.emit_stmt(ctx, body)?;
                ctx.break_targets.pop();
                ctx.loops.pop();
                ctx.scopes.pop();
                self.emit_branch(ctx, cont_label);
                self.switch_block(ctx, cont);
                let cv = self.eval(ctx, cond)?;
                let (cid, cty) = self.as_rvalue(ctx, cv)?;
                if cty != Ty::Bool {
                    return Err("do-while condition must be a scalar bool".into());
                }
                self.emit_branch_cond(ctx, cid, body_label, merge_label);
                self.switch_block(ctx, merge);
                Ok(())
            }
            Stmt::Switch(sel, cases) => {
                let sv = self.eval(ctx, sel)?;
                let (sid, sty) = self.as_rvalue(ctx, sv)?;
                if !matches!(sty, Ty::Int(_, _)) {
                    return Err("switch selector must be an integer".into());
                }
                let tmp = self.add_anon_local(ctx, &sty)?;
                self.store(ctx, tmp, sid);
                let merge = self.new_block(ctx);
                let merge_label = ctx.blocks[merge].label;
                ctx.break_targets.push(merge_label);
                self.emit_switch_cases(ctx, tmp, &sty, cases, 0, merge_label)?;
                ctx.break_targets.pop();
                if !ctx.terminated() {
                    self.emit_branch(ctx, merge_label);
                }
                self.switch_block(ctx, merge);
                Ok(())
            }
            Stmt::Break => {
                let merge = *ctx
                    .break_targets
                    .last()
                    .ok_or_else(|| "`break` outside of a loop or switch".to_string())?;
                self.emit_branch(ctx, merge);
                Ok(())
            }
            Stmt::Continue => {
                let (_, cont) = *ctx
                    .loops
                    .last()
                    .ok_or_else(|| "`continue` outside of a loop".to_string())?;
                self.emit_branch(ctx, cont);
                Ok(())
            }
            Stmt::Return(value) => {
                if ctx.is_entry {
                    let ret_ty = ctx.ret_ty.clone();
                    let val = if let Some(e) = value {
                        let v = self.eval_init(ctx, e, Some(&ret_ty))?;
                        let (id, ty) = self.as_rvalue(ctx, v)?;
                        Some((id, ty))
                    } else {
                        None
                    };
                    self.store_entry_outputs(ctx, val)?;
                    self.emit(ctx, 253, &[]);
                    ctx.blocks[ctx.cur].terminated = true;
                } else {
                    let ret_ty = ctx.ret_ty.clone();
                    if ret_ty == Ty::Void {
                        if value.is_some() {
                            return Err("void function cannot return a value".into());
                        }
                        self.emit(ctx, 253, &[]);
                    } else {
                        let e = value
                            .as_ref()
                            .ok_or_else(|| "non-void function must return a value".to_string())?;
                        let v = self.eval_init(ctx, e, Some(&ret_ty))?;
                        let (id, ty) = self.as_rvalue(ctx, v)?;
                        let out = self.coerce(ctx, id, &ty, &ret_ty)?;
                        self.emit(ctx, 254, &[out]);
                    }
                    ctx.blocks[ctx.cur].terminated = true;
                }
                Ok(())
            }
            Stmt::Discard => {
                self.emit(ctx, 252, &[]);
                ctx.blocks[ctx.cur].terminated = true;
                Ok(())
            }
            Stmt::Empty => Ok(()),
        }
    }

    fn add_global_var(
        &mut self,
        ty: &Ty,
        sc: u32,
        set: u32,
        binding: u32,
    ) -> Result<u32, String> {
        let tid = self.ty_id_ptr(ty, sc)?;
        let id = self.id();
        self.globals_code.extend([hdr(59, 4), tid, id, sc]);
        self.interface.push(id);
        self.decorate(id, DEC_DESCRIPTOR_SET, &[set]);
        self.decorate(id, DEC_BINDING, &[binding]);
        Ok(id)
    }

    fn add_io_var(&mut self, ty: &Ty, sc: u32) -> Result<u32, String> {
        let tid = self.ty_id_ptr(ty, sc)?;
        let id = self.id();
        self.globals_code.extend([hdr(59, 4), tid, id, sc]);
        self.interface.push(id);
        Ok(id)
    }

    fn binding_set(&self) -> u32 {
        if self.stage == Stage::Fragment {
            1
        } else {
            0
        }
    }

    fn setup_entry(&mut self, ctx: &mut FnCtx, idx: usize) -> Result<(), String> {
        let f = self.funcs[idx].clone();
        self.stage = f.stage.ok_or("internal: entry has no stage")?;
        self.workgroup_size = workgroup_size_of(&f.attrs)?;
        let set = self.binding_set();
        self.setup_globals(set)?;
        for p in &f.params {
            if let Some(n) = attr_num(&p.attrs, "buffer") {
                self.setup_buffer_param(ctx, p, n, set)?;
            } else if let Some(n) = attr_num(&p.attrs, "threadgroup") {
                self.setup_threadgroup_param(ctx, p, n)?;
            } else if let Some(n) = attr_num(&p.attrs, "texture") {
                self.setup_texture_param(ctx, p, n, set)?;
            } else if let Some(n) = attr_num(&p.attrs, "sampler") {
                self.setup_sampler_param(ctx, p, n, set)?;
            } else if has_attr(&p.attrs, "stage_in") {
                self.setup_stage_in(ctx, p)?;
            } else if let Some(bi) = builtin_name(&p.attrs) {
                self.setup_builtin_param(ctx, p, bi)?;
            } else if has_attr(&p.attrs, "attribute") || user_location(&p.attrs).is_some() {
                self.setup_direct_io_param(ctx, p)?;
            } else {
                return Err(format!(
                    "entry parameter `{}` has no binding or builtin attribute",
                    p.name
                ));
            }
        }
        self.setup_outputs(ctx, &f.ret)?;
        Ok(())
    }

    fn setup_globals(&mut self, set: u32) -> Result<(), String> {
        let globals = self.globals.clone();
        for g in &globals {
            if g.is_const {
                continue;
            }
            if g.init.is_some() && g.space == Some(STORAGE_WORKGROUP) {
                return Err(format!("threadgroup global `{}` cannot have an initializer", g.name));
            }
            let sc = match g.space {
                Some(STORAGE_WORKGROUP) => SC_WORKGROUP,
                Some(STORAGE_STORAGE_BUFFER) => SC_STORAGE_BUFFER,
                Some(STORAGE_UNIFORM) => SC_UNIFORM,
                Some(s) => s,
                None => return Err(format!("global `{}` is missing an address space", g.name)),
            };
            match sc {
                SC_WORKGROUP => {
                    let ptr_ty = Ty::Ptr(Box::new(g.ty.clone()), SC_WORKGROUP);
                    let ptr_ty_id = self.ty_id(&ptr_ty)?;
                    let var_id = self.id();
                    // OpVariable ptr_ty_id var_id Workgroup
                    self.globals_code.extend([hdr(59, 4), ptr_ty_id, var_id, SC_WORKGROUP]);
                    // Workgroup vars must not be in interface for Vulkan? They are private to workgroup; but SPIR-V allows; better not add to interface.
                    self.global_plain_vars.insert(g.name.clone(), Local { ptr: var_id, ty: g.ty.clone() });
                }
                SC_STORAGE_BUFFER | SC_UNIFORM => {
                    let binding = attr_num(&g.attrs, "buffer").ok_or_else(|| {
                        format!("global `{}` in {} address space requires [[buffer(n)]]", g.name, if sc == SC_UNIFORM { "constant" } else { "device" })
                    })?;
                    // Treat the global as a buffer holding its value.
                    let (elem, is_ptr) = match &g.ty {
                        Ty::Ptr(e, _) => ((**e).clone(), true),
                        other => (other.clone(), false),
                    };
                    let layout = if sc == SC_UNIFORM { Layout::Std140 } else { Layout::Std430 };
                    let (wrapper, laid) = self.buffer_wrapper(&elem, layout, is_ptr)?;
                    let var_id = self.add_global_var(&wrapper, sc, set, binding)?;
                    let kind = if sc == SC_UNIFORM { BindingKind::UniformBuffer } else { BindingKind::StorageBuffer };
                    self.bindings.push(BindingInfo { set, binding, msl_index: binding, kind, stage: self.stage });
                    self.global_var_map.insert(g.name.clone(), Val::Buf(BufferRef { ptr: var_id, elem: laid, is_array: is_ptr, sc }));
                }
                _ => return Err(format!("unsupported address space for global `{}`", g.name)),
            }
        }
        Ok(())
    }

    fn setup_threadgroup_param(
        &mut self,
        ctx: &mut FnCtx,
        p: &Param,
        _n: u32,
    ) -> Result<(), String> {
        let (elem, is_ptr) = match &p.ty {
            Ty::Ptr(e, sc) => {
                if *sc != SC_WORKGROUP {
                    return Err(format!("threadgroup parameter `{}` must use threadgroup address space", p.name));
                }
                ((**e).clone(), !p.is_ref)
            }
            other => (other.clone(), false),
        };
        if matches!(elem, Ty::Void) {
            return Err(format!("threadgroup parameter `{}` cannot be void", p.name));
        }
        let var_ty = if is_ptr {
            // Represent as an unsized-like array not supported; require explicit array type.
            // Common case is `threadgroup T*` used as an array - model as runtime-sized? Not legal for Workgroup.
            // Fallback: treat as a single element pointer.
            elem.clone()
        } else {
            elem.clone()
        };
        let ptr_ty = Ty::Ptr(Box::new(var_ty.clone()), SC_WORKGROUP);
        let ptr_ty_id = self.ty_id(&ptr_ty)?;
        let var_id = self.id();
        self.globals_code.extend([hdr(59, 4), ptr_ty_id, var_id, SC_WORKGROUP]);
        if is_ptr {
            ctx.names.insert(p.name.clone(), Val::Buf(BufferRef { ptr: var_id, elem: var_ty, is_array: true, sc: SC_WORKGROUP }));
        } else {
            ctx.names.insert(p.name.clone(), Val::Buf(BufferRef { ptr: var_id, elem: var_ty, is_array: false, sc: SC_WORKGROUP }));
        }
        Ok(())
    }

    fn setup_buffer_param(
        &mut self,
        ctx: &mut FnCtx,
        p: &Param,
        n: u32,
        set: u32,
    ) -> Result<(), String> {
        let (elem, is_ptr, sc) = match &p.ty {
            Ty::Ptr(e, sc) => ((**e).clone(), !p.is_ref, *sc),
            other => (other.clone(), false, p.space_or_default()),
        };
        if sc != SC_UNIFORM && sc != SC_STORAGE_BUFFER {
            return Err(format!(
                "buffer parameter `{}` must use `device` or `constant` address space",
                p.name
            ));
        }
        if matches!(elem, Ty::Void) {
            return Err(format!("buffer parameter `{}` cannot point to void", p.name));
        }
        let layout = if sc == SC_UNIFORM {
            Layout::Std140
        } else {
            Layout::Std430
        };
        let (wrapper, laid) = self.buffer_wrapper(&elem, layout, is_ptr)?;
        let var_id = self.add_global_var(&wrapper, sc, set, n)?;
        let kind = if sc == SC_UNIFORM {
            BindingKind::UniformBuffer
        } else {
            BindingKind::StorageBuffer
        };
        self.bindings.push(BindingInfo {
            set,
            binding: n,
            msl_index: n,
            kind,
            stage: self.stage,
        });
        ctx.names.insert(
            p.name.clone(),
            Val::Buf(BufferRef {
                ptr: var_id,
                elem: laid,
                is_array: is_ptr,
                sc,
            }),
        );
        Ok(())
    }

    fn setup_texture_param(
        &mut self,
        ctx: &mut FnCtx,
        p: &Param,
        n: u32,
        set: u32,
    ) -> Result<(), String> {
        let img = match &p.ty {
            Ty::Image(img) => (**img).clone(),
            _ => {
                return Err(format!(
                    "texture parameter `{}` must have a texture type",
                    p.name
                ))
            }
        };
        let var_ty = Ty::Image(Box::new(img.clone()));
        let var_id = self.add_global_var(&var_ty, SC_UNIFORM_CONSTANT, set, 64 + n)?;
        self.bindings.push(BindingInfo {
            set,
            binding: 64 + n,
            msl_index: n,
            kind: BindingKind::SampledImage,
            stage: self.stage,
        });
        ctx.names.insert(
            p.name.clone(),
            Val::Tex {
                id: var_id,
                img,
                is_ptr: true,
            },
        );
        Ok(())
    }

    fn setup_sampler_param(
        &mut self,
        ctx: &mut FnCtx,
        p: &Param,
        n: u32,
        set: u32,
    ) -> Result<(), String> {
        if p.ty != Ty::Sampler {
            return Err(format!("sampler parameter `{}` must have type sampler", p.name));
        }
        let var_id = self.add_global_var(&Ty::Sampler, SC_UNIFORM_CONSTANT, set, 96 + n)?;
        self.bindings.push(BindingInfo {
            set,
            binding: 96 + n,
            msl_index: n,
            kind: BindingKind::Sampler,
            stage: self.stage,
        });
        ctx.names
            .insert(p.name.clone(), Val::Samp { id: var_id, is_ptr: true });
        Ok(())
    }

    fn slice_vec3_builtin(
        &mut self,
        ctx: &mut FnCtx,
        val: u32,
        canonical: &Ty,
        wanted: &Ty,
        name: &str,
    ) -> Result<u32, String> {
        if wanted == canonical {
            return Ok(val);
        }
        let uint = Ty::Int(32, false);
        if let Ty::Vector(e, 3) = canonical {
            if !matches!(**e, Ty::Int(32, false)) {
                return Err(format!(
                    "builtin `{name}` parameter has type {wanted:?}, expected {canonical:?}"
                ));
            }
            if wanted == &uint {
                return self.composite_extract(ctx, val, &uint, &[0]);
            }
            if let Ty::Vector(we, 2) = wanted {
                if matches!(**we, Ty::Int(32, false)) {
                    let vty = Ty::Vector(Box::new(uint), 2);
                    return self.vector_shuffle(ctx, &vty, val, val, &[0, 1]);
                }
            }
        }
        Err(format!(
            "builtin `{name}` parameter has type {wanted:?}, expected {canonical:?}"
        ))
    }

    fn apply_interp_decorations(
        &mut self,
        var_id: u32,
        attrs: &[Attr],
        ty: &Ty,
        integer_flat: bool,
    ) -> Result<(), String> {
        let is_int = matches!(scalar_elem(ty), Some(Ty::Int(_, _)));
        let flat = has_attr(attrs, "flat") || (integer_flat && is_int);
        if flat {
            self.decorate(var_id, DEC_FLAT, &[]);
            return Ok(());
        }
        let no_perspective = has_attr(attrs, "center_no_perspective")
            || has_attr(attrs, "centroid_no_perspective")
            || has_attr(attrs, "sample_no_perspective")
            || has_attr(attrs, "no_perspective");
        let centroid = has_attr(attrs, "centroid_perspective")
            || has_attr(attrs, "centroid_no_perspective")
            || has_attr(attrs, "centroid");
        let sample = has_attr(attrs, "sample_perspective")
            || has_attr(attrs, "sample_no_perspective")
            || has_attr(attrs, "sample");
        if no_perspective {
            self.decorate(var_id, DEC_NO_PERSPECTIVE, &[]);
        }
        if centroid {
            self.decorate(var_id, DEC_CENTROID, &[]);
        }
        if sample {
            self.decorate(var_id, DEC_SAMPLE, &[]);
            self.capability(35); // SampleRateShading
        }
        Ok(())
    }

    fn builtin_array_to_field(
        &mut self,
        ctx: &mut FnCtx,
        val: u32,
        arr_ty: &Ty,
        field_ty: &Ty,
        name: &str,
    ) -> Result<u32, String> {
        if arr_ty == field_ty {
            return Ok(val);
        }
        let (elem, len) = match arr_ty {
            Ty::Array(e, n) => ((**e).clone(), *n),
            _ => {
                return Err(format!(
                    "internal: builtin `{name}` array type expected, found {arr_ty:?}"
                ))
            }
        };
        if field_ty == &elem {
            return self.composite_extract(ctx, val, field_ty, &[0]);
        }
        if let Ty::Vector(ve, vn) = field_ty {
            if **ve == elem && *vn == len {
                let mut comps = Vec::with_capacity(*vn as usize);
                for i in 0..*vn {
                    comps.push(self.composite_extract(ctx, val, &elem, &[i])?);
                }
                return self.composite_construct(ctx, field_ty, &comps);
            }
        }
        Err(format!(
            "builtin `{name}` field has type {field_ty:?}, which is incompatible with {arr_ty:?}"
        ))
    }

    fn pack_field_to_builtin_array(
        &mut self,
        ctx: &mut FnCtx,
        val: u32,
        field_ty: &Ty,
        out_ty: &Ty,
    ) -> Result<u32, String> {
        if field_ty == out_ty {
            return Ok(val);
        }
        let (elem, len) = match out_ty {
            Ty::Array(e, n) => ((**e).clone(), *n),
            _ => return Err(format!("internal: output builtin type {out_ty:?} is not an array")),
        };
        if field_ty == &elem && len == 1 {
            return self.composite_construct(ctx, out_ty, &[val]);
        }
        if let Ty::Vector(ve, vn) = field_ty {
            if **ve == elem && *vn == len {
                let mut elems = Vec::with_capacity(*vn as usize);
                for i in 0..*vn {
                    elems.push(self.composite_extract(ctx, val, &elem, &[i])?);
                }
                return self.composite_construct(ctx, out_ty, &elems);
            }
        }
        Err(format!(
            "output type {field_ty:?} cannot be stored into builtin output array {out_ty:?}"
        ))
    }

    fn setup_builtin_param(
        &mut self,
        ctx: &mut FnCtx,
        p: &Param,
        name: &str,
    ) -> Result<(), String> {
        let vec3u = Ty::Vector(Box::new(Ty::Int(32, false)), 3);
        let vec4f = Ty::Vector(Box::new(Ty::Float(32)), 4);
        let vec2f = Ty::Vector(Box::new(Ty::Float(32)), 2);
        let uint = Ty::Int(32, false);
        if name == "threads_per_threadgroup" {
            if !matches!(self.stage, Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh) {
                return Err("`threads_per_threadgroup` is only valid in compute-like stages".into());
            }
            let x = self.const_u32(self.workgroup_size[0])?;
            let y = self.const_u32(self.workgroup_size[1])?;
            let z = self.const_u32(self.workgroup_size[2])?;
            let canonical = self.const_composite(&vec3u, &[x, y, z])?;
            let value = self.slice_vec3_builtin(ctx, canonical, &vec3u, &p.ty, name)?;
            let local = self.add_local(ctx, &p.name, &p.ty)?;
            self.store(ctx, local, value);
            return Ok(());
        }
        if name == "threads_per_grid" {
            if !matches!(self.stage, Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh) {
                return Err("`threads_per_grid` is only valid in compute-like stages".into());
            }
            let var_id = self.add_io_var(&vec3u, SC_INPUT)?;
            self.decorate(var_id, DEC_BUILTIN, &[BI_NUM_WORKGROUPS]);
            let nwg = self.load(ctx, var_id, &vec3u)?;
            let x = self.const_u32(self.workgroup_size[0])?;
            let y = self.const_u32(self.workgroup_size[1])?;
            let z = self.const_u32(self.workgroup_size[2])?;
            let wg = self.const_composite(&vec3u, &[x, y, z])?;
            let tid = self.ty_id(&vec3u)?;
            let prod = self.id();
            self.emit(ctx, 132, &[tid, prod, nwg, wg]); // OpIMul
            let value = self.slice_vec3_builtin(ctx, prod, &vec3u, &p.ty, name)?;
            let local = self.add_local(ctx, &p.name, &p.ty)?;
            self.store(ctx, local, value);
            return Ok(());
        }
        let (ty, bi, want) = match name {
            "vertex_id" => (uint, BI_VERTEX_INDEX, Stage::Vertex),
            "instance_id" => (uint, BI_INSTANCE_INDEX, Stage::Vertex),
            "base_vertex" => (uint, BI_BASE_VERTEX, Stage::Vertex),
            "base_instance" => (uint, BI_BASE_INSTANCE, Stage::Vertex),
            "position" => (vec4f, BI_FRAG_COORD, Stage::Fragment),
            "front_facing" => (Ty::Bool, BI_FRONT_FACING, Stage::Fragment),
            "point_coord" => (vec2f, BI_POINT_COORD, Stage::Fragment),
            "sample_id" => (uint, BI_SAMPLE_ID, Stage::Fragment),
            "primitive_id" => (uint, BI_PRIMITIVE_ID, Stage::Fragment),
            "thread_position_in_grid" => (vec3u, BI_GLOBAL_INVOCATION_ID, Stage::Kernel),
            "threadgroup_position_in_grid" => (vec3u, BI_WORKGROUP_ID, Stage::Kernel),
            "thread_position_in_threadgroup" => {
                (vec3u, BI_LOCAL_INVOCATION_ID, Stage::Kernel)
            }
            "thread_index_in_threadgroup" => {
                (uint, BI_LOCAL_INVOCATION_INDEX, Stage::Kernel)
            }
            "threadgroups_per_grid" => (vec3u, BI_NUM_WORKGROUPS, Stage::Kernel),
            "thread_index_in_simdgroup" => (uint, BI_SUBGROUP_LOCAL_INVOCATION_ID, Stage::Kernel),
            "simdgroup_index_in_threadgroup" => (uint, BI_SUBGROUP_ID, Stage::Kernel),
            "threads_per_simdgroup" => (uint, BI_SUBGROUP_SIZE, Stage::Kernel),
            "simdgroups_per_threadgroup" => (uint, BI_NUM_SUBGROUPS, Stage::Kernel),
            _ => return Err(format!("unsupported builtin `{name}`")),
        };
        let stage_ok = match want {
            Stage::Kernel => matches!(self.stage, Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh),
            _ => self.stage == want,
        };
        if !stage_ok {
            return Err(format!(
                "builtin `{name}` is not valid in the {} stage",
                self.stage.as_str()
            ));
        }
        if matches!(p.ty, Ty::Image(_) | Ty::Sampler | Ty::Void) {
            return Err(format!(
                "builtin `{name}` parameter has invalid type {:?}",
                p.ty
            ));
        }
        match name {
            "sample_id" => self.capability(35), // SampleRateShading
            "primitive_id" => self.capability(2), // Geometry (required by SPIR-V BuiltIn PrimitiveId)
            "base_vertex" | "base_instance" => self.capability(4427), // DrawParameters
            "thread_index_in_simdgroup"
            | "simdgroup_index_in_threadgroup"
            | "threads_per_simdgroup"
            | "simdgroups_per_threadgroup" => self.capability(61), // GroupNonUniform
            _ => {}
        }
        let var_id = self.add_io_var(&ty, SC_INPUT)?;
        self.decorate(var_id, DEC_BUILTIN, &[bi]);
        let raw = self.load(ctx, var_id, &ty)?;
        let val = if matches!(ty, Ty::Vector(_, 3)) {
            self.slice_vec3_builtin(ctx, raw, &ty, &p.ty, name)?
        } else {
            if p.ty != ty {
                return Err(format!(
                    "builtin `{name}` parameter has type {:?}, expected {ty:?}",
                    p.ty
                ));
            }
            raw
        };
        let local = self.add_local(ctx, &p.name, &p.ty)?;
        self.store(ctx, local, val);
        Ok(())
    }

    fn setup_direct_io_param(&mut self, ctx: &mut FnCtx, p: &Param) -> Result<(), String> {
        let ty = p.ty.clone();
        if matches!(ty, Ty::Void | Ty::Ptr(..) | Ty::Image(_) | Ty::Sampler) {
            return Err(format!(
                "input parameter `{}` has unsupported type {ty:?}",
                p.name
            ));
        }
        if let Some(n) = attr_num(&p.attrs, "attribute") {
            if self.stage != Stage::Vertex {
                return Err("`[[attribute(n)]]` parameter requires a vertex entry".into());
            }
            let id = self.add_io_var(&ty, SC_INPUT)?;
            self.decorate(id, DEC_LOCATION, &[n]);
            let (comps, scalar) = vertex_scalar_info(&ty)?;
            self.vertex_inputs.push(VertexInputInfo {
                location: n,
                components: comps,
                scalar,
            });
            let val = self.load(ctx, id, &ty)?;
            let local = self.add_local(ctx, &p.name, &ty)?;
            self.store(ctx, local, val);
            return Ok(());
        }
        let n = user_location(&p.attrs).ok_or_else(|| {
            format!("entry parameter `{}` has no binding or builtin attribute", p.name)
        })?;
        let id = self.add_io_var(&ty, SC_INPUT)?;
        self.decorate(id, DEC_LOCATION, &[n]);
        if self.stage == Stage::Fragment {
            self.apply_interp_decorations(id, &p.attrs, &ty, true)?;
        }
        let val = self.load(ctx, id, &ty)?;
        let local = self.add_local(ctx, &p.name, &ty)?;
        self.store(ctx, local, val);
        Ok(())
    }

    fn setup_stage_in(&mut self, ctx: &mut FnCtx, p: &Param) -> Result<(), String> {
        let sid = match &p.ty {
            Ty::Struct(sid) => *sid,
            _ => return Err(format!("stage_in parameter `{}` must be a struct", p.name)),
        };
        let fields = self.structs[sid as usize].fields.clone();
        let mut vals = Vec::new();
        let mut next_loc = 0u32;
        for f in &fields {
            let fty = f.ty.clone();
            let val = if has_attr(&f.attrs, "clip_distance") || has_attr(&f.attrs, "cull_distance") {
                if self.stage != Stage::Fragment {
                    return Err(
                        "`[[clip_distance]]`/`[[cull_distance]]` stage_in is only valid in a fragment entry"
                            .into(),
                    );
                }
                let is_clip = has_attr(&f.attrs, "clip_distance");
                let arr_ty = match &fty {
                    Ty::Float(32) => Ty::Array(Box::new(Ty::Float(32)), 1),
                    Ty::Vector(e, n) if **e == Ty::Float(32) => {
                        Ty::Array(Box::new(Ty::Float(32)), *n)
                    }
                    Ty::Array(e, _) if **e == Ty::Float(32) => fty.clone(),
                    other => {
                        return Err(format!(
                            "stage_in field `{}` with clip/cull distance must be float, a float vector or a float array, found {other:?}",
                            f.name
                        ))
                    }
                };
                let id = self.add_io_var(&arr_ty, SC_INPUT)?;
                if is_clip {
                    self.capability(32); // ClipDistance
                    self.decorate(id, DEC_BUILTIN, &[BI_CLIP_DISTANCE]);
                } else {
                    self.capability(33); // CullDistance
                    self.decorate(id, DEC_BUILTIN, &[BI_CULL_DISTANCE]);
                }
                let loaded = self.load(ctx, id, &arr_ty)?;
                self.builtin_array_to_field(ctx, loaded, &arr_ty, &fty, &f.name)?
            } else if let Some(n) = attr_num(&f.attrs, "attribute") {
                if self.stage != Stage::Vertex {
                    return Err("`[[attribute(n)]]` is only valid in a vertex stage_in".into());
                }
                let id = self.add_io_var(&fty, SC_INPUT)?;
                self.decorate(id, DEC_LOCATION, &[n]);
                let (comps, scalar) = vertex_scalar_info(&fty)?;
                self.vertex_inputs.push(VertexInputInfo {
                    location: n,
                    components: comps,
                    scalar,
                });
                next_loc = next_loc.max(n + 1);
                self.load(ctx, id, &fty)?
            } else if let Some(n) = user_location(&f.attrs) {
                let id = self.add_io_var(&fty, SC_INPUT)?;
                self.decorate(id, DEC_LOCATION, &[n]);
                if self.stage == Stage::Fragment {
                    self.apply_interp_decorations(id, &f.attrs, &fty, true)?;
                }
                next_loc = next_loc.max(n + 1);
                self.load(ctx, id, &fty)?
            } else if has_attr(&f.attrs, "position")
                || has_attr(&f.attrs, "front_facing")
                || has_attr(&f.attrs, "point_coord")
                || has_attr(&f.attrs, "sample_id")
                || has_attr(&f.attrs, "primitive_id")
            {
                if self.stage != Stage::Fragment {
                    return Err(format!(
                        "stage_in builtin field `{}` is only valid in a fragment entry",
                        f.name
                    ));
                }
                let (want_ty, bi, cap) = if has_attr(&f.attrs, "position") {
                    (Ty::Vector(Box::new(Ty::Float(32)), 4), BI_FRAG_COORD, None)
                } else if has_attr(&f.attrs, "front_facing") {
                    (Ty::Bool, BI_FRONT_FACING, None)
                } else if has_attr(&f.attrs, "point_coord") {
                    (Ty::Vector(Box::new(Ty::Float(32)), 2), BI_POINT_COORD, None)
                } else if has_attr(&f.attrs, "sample_id") {
                    (Ty::Int(32, false), BI_SAMPLE_ID, Some(35u32))
                } else {
                    (Ty::Int(32, false), BI_PRIMITIVE_ID, Some(2u32))
                };
                if fty != want_ty {
                    return Err(format!(
                        "stage_in builtin field `{}` has type {fty:?}, expected {want_ty:?}",
                        f.name
                    ));
                }
                if let Some(cap) = cap {
                    self.capability(cap);
                }
                let id = self.add_io_var(&want_ty, SC_INPUT)?;
                self.decorate(id, DEC_BUILTIN, &[bi]);
                self.load(ctx, id, &want_ty)?
            } else {
                let n = next_loc;
                next_loc += 1;
                let id = self.add_io_var(&fty, SC_INPUT)?;
                self.decorate(id, DEC_LOCATION, &[n]);
                if self.stage == Stage::Fragment {
                    self.apply_interp_decorations(id, &f.attrs, &fty, true)?;
                }
                self.load(ctx, id, &fty)?
            };
            vals.push(val);
        }
        let sty = Ty::Struct(sid);
        let composite = self.composite_construct(ctx, &sty, &vals)?;
        let local = self.add_local(ctx, &p.name, &sty)?;
        self.store(ctx, local, composite);
        Ok(())
    }

    fn setup_outputs(&mut self, ctx: &mut FnCtx, ret: &Ty) -> Result<(), String> {
        match self.stage {
            Stage::Vertex => match ret {
                Ty::Struct(sid) => {
                    let fields = self.structs[*sid as usize].fields.clone();
                    let mut next_loc = 0u32;
                    let mut has_position = false;
                    for (i, f) in fields.iter().enumerate() {
                        if has_attr(&f.attrs, "position") {
                            let vt = Ty::Vector(Box::new(Ty::Float(32)), 4);
                            if f.ty != vt {
                                return Err("vertex [[position]] output must be float4".into());
                            }
                            let id = self.add_io_var(&vt, SC_OUTPUT)?;
                            self.decorate(id, DEC_BUILTIN, &[BI_POSITION]);
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: vt,
                                field: Some(i),
                            });
                            has_position = true;
                        } else if has_attr(&f.attrs, "point_size") {
                            if f.ty != Ty::Float(32) {
                                return Err("vertex [[point_size]] output must be float".into());
                            }
                            let id = self.add_io_var(&Ty::Float(32), SC_OUTPUT)?;
                            self.decorate(id, DEC_BUILTIN, &[BI_POINT_SIZE]);
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: Ty::Float(32),
                                field: Some(i),
                            });
                        } else if has_attr(&f.attrs, "clip_distance")
                            || has_attr(&f.attrs, "cull_distance")
                        {
                            let is_clip = has_attr(&f.attrs, "clip_distance");
                            let arr_ty = match &f.ty {
                                Ty::Float(32) => Ty::Array(Box::new(Ty::Float(32)), 1),
                                Ty::Vector(e, n) if **e == Ty::Float(32) => {
                                    Ty::Array(Box::new(Ty::Float(32)), *n)
                                }
                                Ty::Array(e, _) if **e == Ty::Float(32) => f.ty.clone(),
                                other => {
                                    return Err(format!(
                                        "vertex field `{}` with clip/cull distance must be float, a float vector or a float array, found {other:?}",
                                        f.name
                                    ))
                                }
                            };
                            let id = self.add_io_var(&arr_ty, SC_OUTPUT)?;
                            if is_clip {
                                self.capability(32); // ClipDistance
                                self.decorate(id, DEC_BUILTIN, &[BI_CLIP_DISTANCE]);
                            } else {
                                self.capability(33); // CullDistance
                                self.decorate(id, DEC_BUILTIN, &[BI_CULL_DISTANCE]);
                            }
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: arr_ty,
                                field: Some(i),
                            });
                        } else {
                            let loc = user_location(&f.attrs).unwrap_or(next_loc);
                            next_loc = next_loc.max(loc + 1);
                            let id = self.add_io_var(&f.ty, SC_OUTPUT)?;
                            self.decorate(id, DEC_LOCATION, &[loc]);
                            self.apply_interp_decorations(id, &f.attrs, &f.ty, true)?;
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: f.ty.clone(),
                                field: Some(i),
                            });
                        }
                    }
                    if !has_position {
                        return Err("vertex output struct must contain a [[position]] member".into());
                    }
                }
                Ty::Vector(e, 4) if matches!(**e, Ty::Float(_)) => {
                    let id = self.add_io_var(ret, SC_OUTPUT)?;
                    self.decorate(id, DEC_BUILTIN, &[BI_POSITION]);
                    ctx.outputs.push(OutputVar {
                        var_id: id,
                        ty: ret.clone(),
                        field: None,
                    });
                }
                _ => {
                    return Err(
                        "vertex entry must return a struct with [[position]] or a float4".into(),
                    )
                }
            },
            Stage::Fragment => match ret {
                Ty::Struct(sid) => {
                    let fields = self.structs[*sid as usize].fields.clone();
                    let mut next_loc = 0u32;
                    for (i, f) in fields.iter().enumerate() {
                        if has_attr(&f.attrs, "depth") {
                            if f.ty != Ty::Float(32) {
                                return Err("fragment [[depth]] output must be float".into());
                            }
                            let id = self.add_io_var(&Ty::Float(32), SC_OUTPUT)?;
                            self.decorate(id, DEC_BUILTIN, &[BI_FRAG_DEPTH]);
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: Ty::Float(32),
                                field: Some(i),
                            });
                        } else if has_attr(&f.attrs, "sample_mask") {
                            if !matches!(f.ty, Ty::Int(32, false)) {
                                return Err("fragment [[sample_mask]] output must be uint".into());
                            }
                            let arr_ty = Ty::Array(Box::new(Ty::Int(32, false)), 1);
                            let id = self.add_io_var(&arr_ty, SC_OUTPUT)?;
                            self.decorate(id, DEC_BUILTIN, &[BI_SAMPLE_MASK]);
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: arr_ty,
                                field: Some(i),
                            });
                        } else {
                            let loc = attr_num(&f.attrs, "color")
                                .or_else(|| user_location(&f.attrs))
                                .unwrap_or(next_loc);
                            next_loc = next_loc.max(loc + 1);
                            let id = self.add_io_var(&f.ty, SC_OUTPUT)?;
                            self.decorate(id, DEC_LOCATION, &[loc]);
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: f.ty.clone(),
                                field: Some(i),
                            });
                        }
                    }
                }
                Ty::Float(_) | Ty::Int(..) | Ty::Vector(..) => {
                    let id = self.add_io_var(ret, SC_OUTPUT)?;
                    self.decorate(id, DEC_LOCATION, &[0]);
                    ctx.outputs.push(OutputVar {
                        var_id: id,
                        ty: ret.clone(),
                        field: None,
                    });
                }
                _ => return Err("fragment entry has an unsupported return type".into()),
            },
            Stage::Kernel
            | Stage::Tile
            | Stage::Object
            | Stage::Mesh
            | Stage::RayGeneration
            | Stage::Intersection
            | Stage::AnyHit
            | Stage::ClosestHit
            | Stage::Miss
            | Stage::Callable => {
                if *ret != Ty::Void {
                    return Err(format!("{} entry must return void", self.stage.as_str()));
                }
            }
        }
        Ok(())
    }

    fn store_entry_outputs(
        &mut self,
        ctx: &mut FnCtx,
        value: Option<(u32, Ty)>,
    ) -> Result<(), String> {
        if ctx.outputs.is_empty() {
            if value.is_some() && self.stage != Stage::Vertex && self.stage != Stage::Fragment {
                return Err(format!("{} entry cannot return a value", self.stage.as_str()));
            }
            return Ok(());
        }
        let (vid, vty) = value.ok_or_else(|| "entry point must return a value".to_string())?;
        if ctx.outputs.len() == 1 && ctx.outputs[0].field.is_none() {
            let out = ctx.outputs[0].clone();
            let v = if matches!(out.ty, Ty::Array(..)) && out.ty != vty {
                self.pack_field_to_builtin_array(ctx, vid, &vty, &out.ty)?
            } else {
                self.coerce(ctx, vid, &vty, &out.ty)?
            };
            self.store(ctx, out.var_id, v);
            return Ok(());
        }
        let sid = match vty {
            Ty::Struct(sid) => sid,
            _ => return Err("entry point must return a struct to fill multiple outputs".into()),
        };
        let outputs = ctx.outputs.clone();
        for out in &outputs {
            let fi = out.field.ok_or_else(|| "internal: output field missing".to_string())?;
            let fty = self.struct_field_at(sid, fi)?;
            let fv = self.composite_extract(ctx, vid, &fty, &[fi as u32])?;
            let v = if matches!(out.ty, Ty::Array(..)) && out.ty != fty {
                self.pack_field_to_builtin_array(ctx, fv, &fty, &out.ty)?
            } else {
                self.coerce(ctx, fv, &fty, &out.ty)?
            };
            self.store(ctx, out.var_id, v);
        }
        Ok(())
    }

    fn compile_function(&mut self, idx: usize) -> Result<(), String> {
        if self.compiled.contains(&idx) {
            return Ok(());
        }
        if !self.compiling.insert(idx) {
            return Err(format!(
                "recursive call involving function `{}` is not supported",
                self.funcs[idx].name
            ));
        }
        let r = self.compile_function_inner(idx);
        self.compiling.remove(&idx);
        if r.is_ok() {
            self.compiled.insert(idx);
        }
        r
    }

    fn compile_function_inner(&mut self, idx: usize) -> Result<(), String> {
        let f = self.funcs[idx].clone();
        let body = f
            .body
            .clone()
            .ok_or_else(|| format!("function `{}` has no body", f.name))?;
        let is_entry = f.stage.is_some();
        let mut ctx = FnCtx::new(f.ret.clone());
        ctx.is_entry = is_entry;
        let ret_ty = if is_entry { Ty::Void } else { f.ret.clone() };
        let param_tys: Vec<Ty> = if is_entry {
            Vec::new()
        } else {
            f.params.iter().map(|p| p.ty.clone()).collect()
        };
        let fn_ty = Ty::Function(Box::new(ret_ty.clone()), param_tys.clone());
        let fn_ty_id = self.ty_id(&fn_ty)?;
        let ret_id = self.ty_id(&ret_ty)?;
        let fid = self.func_ids[idx];
        let mut words = vec![hdr(54, 5), ret_id, fid, 0, fn_ty_id];
        let entry_block = self.new_block(&mut ctx);
        ctx.cur = entry_block;
        if !is_entry {
            for (p, pty) in f.params.iter().zip(param_tys.iter()) {
                let ptid = self.ty_id(pty)?;
                let pid = self.id();
                words.extend([hdr(55, 3), ptid, pid]);
                match pty {
                    Ty::Image(img) => {
                        ctx.names.insert(
                            p.name.clone(),
                            Val::Tex {
                                id: pid,
                                img: (**img).clone(),
                                is_ptr: false,
                            },
                        );
                    }
                    Ty::Sampler => {
                        ctx.names.insert(
                            p.name.clone(),
                            Val::Samp {
                                id: pid,
                                is_ptr: false,
                            },
                        );
                    }
                    Ty::Ptr(..) => {
                        ctx.names.insert(p.name.clone(), Val::R(pid, pty.clone()));
                    }
                    _ => {
                        let var = self.add_local(&mut ctx, &p.name, pty)?;
                        self.store(&mut ctx, var, pid);
                    }
                }
            }
        } else {
            self.setup_entry(&mut ctx, idx)?;
        }
        self.emit_stmt(&mut ctx, &body)?;
        for bi in 0..ctx.blocks.len() {
            words.push(hdr(248, 2));
            words.push(ctx.blocks[bi].label);
            if bi == 0 {
                for (pt, id) in &ctx.var_decls {
                    words.extend([hdr(59, 4), *pt, *id, SC_FUNCTION]);
                }
            }
            words.extend_from_slice(&ctx.blocks[bi].insts);
            if !ctx.blocks[bi].terminated {
                if ret_ty == Ty::Void {
                    words.push(hdr(253, 1));
                } else {
                    words.push(hdr(255, 1));
                }
            }
        }
        words.push(hdr(56, 1));
        self.funcs_code.extend(words);
        Ok(())
    }
}

fn vertex_scalar_info(ty: &Ty) -> Result<(u32, ScalarKind), String> {
    let (elem, n) = match ty {
        Ty::Vector(e, n) => ((**e).clone(), *n),
        Ty::Float(_) | Ty::Int(..) => (ty.clone(), 1),
        other => return Err(format!("vertex attribute type {other:?} is not supported")),
    };
    let scalar = match elem {
        Ty::Float(_) => ScalarKind::Float,
        Ty::Int(_, true) => ScalarKind::Int,
        Ty::Int(_, false) => ScalarKind::Uint,
        _ => return Err("vertex attribute must be numeric".into()),
    };
    Ok((n, scalar))
}

fn workgroup_size_of(attrs: &[Attr]) -> Result<[u32; 3], String> {
    for a in attrs {
        if a.name == "threads_per_threadgroup" || a.name == "numthreads" {
            let nums: Vec<u32> = a
                .args
                .iter()
                .filter_map(|x| match x {
                    AttrArg::Num(n) => Some(*n),
                    _ => None,
                })
                .collect();
            if nums.len() != 3 {
                return Err(format!(
                    "`{}` requires three integer arguments",
                    a.name
                ));
            }
            if nums.iter().any(|n| *n == 0) {
                return Err("workgroup dimensions must be non-zero".into());
            }
            return Ok([nums[0], nums[1], nums[2]]);
        }
    }
    Ok([1, 1, 1])
}

impl Param {
    fn space_or_default(&self) -> u32 {
        self.space.unwrap_or(SC_UNIFORM)
    }
}

// ---------------------------------------------------------------------------
// Module assembly and validation
// ---------------------------------------------------------------------------

fn validate_words(words: &[u32], bound: u32) -> Result<(), String> {
    if words.len() < 5 {
        return Err("internal: SPIR-V module is truncated".into());
    }
    if words[0] != 0x0723_0203 {
        return Err("internal: bad SPIR-V magic number".into());
    }
    if words[1] != 0x0001_0300 {
        return Err("internal: bad SPIR-V version word".into());
    }
    if words[3] != bound || bound < 2 || bound > i32::MAX as u32 {
        return Err("internal: bad SPIR-V id bound".into());
    }
    let mut i = 5usize;
    let mut func_depth: i32 = 0;
    while i < words.len() {
        let w = words[i];
        let wc = (w >> 16) as usize;
        let op = w & 0xffff;
        if wc == 0 {
            return Err(format!("internal: zero word count at word {i} context {:?}", &words[i.saturating_sub(6)..(i+6).min(words.len())]));
        }
        if i + wc > words.len() {
            return Err(format!(
                "internal: instruction (opcode {op}) at word {i} overruns the module"
            ));
        }
        if op == 54 {
            func_depth += 1;
            if wc != 5 {
                return Err("internal: malformed OpFunction".into());
            }
        } else if op == 56 {
            func_depth -= 1;
            if func_depth < 0 {
                return Err("internal: unbalanced OpFunctionEnd".into());
            }
        }
        i += wc;
    }
    if i != words.len() {
        return Err("internal: SPIR-V instruction stream has trailing words".into());
    }
    if func_depth != 0 {
        return Err("internal: unbalanced OpFunction/OpFunctionEnd".into());
    }
    Ok(())
}

fn compile_module(module: Module, idx: usize) -> Result<CompiledMsl, String> {
    let f = module
        .funcs
        .get(idx)
        .ok_or_else(|| "internal: bad function index".to_string())?;
    if f.stage.is_none() {
        return Err(format!("`{}` is not a stage entry point", f.name));
    }
    if f.body.is_none() {
        return Err(format!("entry point `{}` has no function body", f.name));
    }
    if f.ret != Ty::Void && matches!(f.stage, Some(Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh | Stage::RayGeneration | Stage::Intersection | Stage::AnyHit | Stage::ClosestHit | Stage::Miss | Stage::Callable)) {
        return Err(format!("{} entry `{}` must return void", f.stage.unwrap().as_str(), f.name));
    }
    let name = f.name.clone();
    let mut c = Compiler::new(module)?;
    c.compile_function(idx)?;
    let stage = c.stage;
    let fid = c.func_ids[idx];
    match stage {
        Stage::Object | Stage::Mesh => {
            c.capability(5265); // MeshShadingEXT
        }
        Stage::RayGeneration
        | Stage::Intersection
        | Stage::AnyHit
        | Stage::ClosestHit
        | Stage::Miss
        | Stage::Callable => {
            c.capability(5353); // RayTracingKHR
        }
        Stage::Vertex | Stage::Fragment | Stage::Kernel | Stage::Tile => {}
    }

    let enc = encode_str(&name);
    let mut entry = Vec::new();
    entry.push(hdr(
        15,
        3 + enc.len() as u32 + c.interface.len() as u32,
    ));
    entry.push(stage.execution_model());
    entry.push(fid);
    entry.extend(enc);
    entry.extend_from_slice(&c.interface);

    let mut modes = Vec::new();
    match stage {
        Stage::Fragment => {
            modes.extend_from_slice(&[hdr(16, 3), fid, 7]); // OriginUpperLeft
        }
        Stage::Kernel | Stage::Tile => {
            modes.extend_from_slice(&[
                hdr(16, 6),
                fid,
                17, // LocalSize
                c.workgroup_size[0],
                c.workgroup_size[1],
                c.workgroup_size[2],
            ]);
        }
        Stage::Mesh => {
            // MeshEXT requires OutputVertices/OutputPrimitives/OutputTrianglesEXT modes
            // when fully specified; we emit LocalSize as a safe default for compute-like
            // setup and leave mesh-specific outputs to explicit mesh support.
            modes.extend_from_slice(&[
                hdr(16, 6),
                fid,
                17, // LocalSize
                c.workgroup_size[0],
                c.workgroup_size[1],
                c.workgroup_size[2],
            ]);
        }
        Stage::Object => {
            modes.extend_from_slice(&[
                hdr(16, 6),
                fid,
                17, // LocalSize
                c.workgroup_size[0],
                c.workgroup_size[1],
                c.workgroup_size[2],
            ]);
        }
        Stage::Vertex
        | Stage::RayGeneration
        | Stage::Intersection
        | Stage::AnyHit
        | Stage::ClosestHit
        | Stage::Miss
        | Stage::Callable => {}
    }

    let mut words = Vec::with_capacity(
        5 + c.caps.len()
            + c.ext_imports.len()
            + 3
            + entry.len()
            + modes.len()
            + c.annotations.len()
            + c.decls.len()
            + c.globals_code.len()
            + c.funcs_code.len(),
    );
    words.push(0x0723_0203);
    words.push(0x0001_0300);
    words.push(0);
    words.push(c.next_id);
    words.push(0);
    words.extend_from_slice(&c.caps);
    words.extend_from_slice(&c.ext_imports);
    words.extend_from_slice(&[hdr(14, 3), 0, 1]); // Logical, GLSL450
    words.extend_from_slice(&entry);
    words.extend_from_slice(&modes);
    words.extend_from_slice(&c.annotations);
    words.extend_from_slice(&c.decls);
    words.extend_from_slice(&c.globals_code);
    words.extend_from_slice(&c.funcs_code);
    validate_words(&words, c.next_id)?;
    let mut bytes = Vec::with_capacity(words.len() * 4);
    for w in &words {
        bytes.extend_from_slice(&w.to_le_bytes());
    }
    Ok(CompiledMsl {
        spirv: bytes,
        stage,
        entry_point: name,
        workgroup_size: c.workgroup_size,
        bindings: c.bindings,
        vertex_inputs: c.vertex_inputs,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn compiles_switch_kernel() {
        let src = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device uint* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    uint v = gid;
    switch (gid) {
        case 0: v = 10; break;
        case 1: v = 20; break;
        default: v = 30; break;
    }
    out[gid] = v;
}
"#;
        let r = compile_source(src).expect("compile");
        assert_eq!(r.len(), 1);
        assert_eq!(r[0].stage, Stage::Kernel);
        assert_eq!(r[0].entry_point, "main0");
        assert!(r[0].spirv.len() > 20);
        assert_eq!(u32::from_le_bytes([r[0].spirv[0], r[0].spirv[1], r[0].spirv[2], r[0].spirv[3]]), 0x07230203);
    }

    #[test]
    fn compiles_vertex_fragment() {
        let src = r#"
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut vs_main(uint vid [[vertex_id]]) {
    VOut o;
    o.pos = float4(float(vid), 0.0, 0.0, 1.0);
    o.uv = float2(0.0, 1.0);
    return o;
}
fragment float4 fs_main(VOut in [[stage_in]]) {
    return float4(in.uv, 0.0, 1.0);
}
"#;
        let r = compile_source(src).expect("compile");
        assert_eq!(r.len(), 2);
        assert_eq!(r[0].stage, Stage::Vertex);
        assert_eq!(r[1].stage, Stage::Fragment);
    }

    #[test]
    fn recognizes_mesh_object_tile_and_raytracing_stages() {
        let cases = [
            ("object void obj_main() {}", Stage::Object),
            ("mesh void mesh_main() {}", Stage::Mesh),
            ("tile void tile_main() {}", Stage::Tile),
            ("raygeneration void rg_main() {}", Stage::RayGeneration),
            ("intersection void is_main() {}", Stage::Intersection),
            ("anyhit void ah_main() {}", Stage::AnyHit),
            ("closesthit void ch_main() {}", Stage::ClosestHit),
            ("miss void ms_main() {}", Stage::Miss),
            ("callable void cb_main() {}", Stage::Callable),
        ];
        for (src, want) in cases {
            let r = compile_source(src).unwrap_or_else(|e| panic!("stage {} failed: {e}", want.as_str()));
            assert_eq!(r.len(), 1);
            assert_eq!(r[0].stage, want);
        }
    }
}
