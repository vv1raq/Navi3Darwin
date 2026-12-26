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
