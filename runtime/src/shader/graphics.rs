//! Lower acyclic, numeric-SSA AIR graphics functions through the MSL backend.
use super::{ir::split_top_level, msl};
use std::collections::HashMap;
type R<T> = Result<T, String>;
fn parts(s: &str) -> Vec<&str> {
    split_top_level(s, ',').into_iter().map(str::trim).collect()
}
fn num(s: &str) -> R<usize> {
    s.split_whitespace()
        .last()
        .unwrap_or("")
        .trim_start_matches('%')
        .parse()
        .map_err(|_| format!("expected index: {s}"))
}
fn ty(s: &str) -> R<(&'static str, &str)> {
    for (k, t) in [
        ("<4 x float>", "float4"),
        ("<3 x float>", "float3"),
        ("<2 x float>", "float2"),
        ("float", "float"),
        ("i1", "bool"),
        ("i8", "int"),
    ] {
        if let Some(v) = s.strip_prefix(k) {
            return Ok((t, v.trim()));
        }
    }
    Err(format!("unsupported AIR type {s}"))
}
fn val(s: &str, t: &str, vars: &HashMap<usize, String>) -> R<String> {
    let s = s.trim();
    if s.starts_with('%') {
        return vars
            .get(&num(s)?)
            .cloned()
            .ok_or_else(|| format!("unknown value {s}"));
    }
    if matches!(s, "true" | "false") {
        return Ok(s.into());
    }
    if matches!(s, "undef" | "poison" | "zeroinitializer") {
        return Ok(format!("{t}(0)"));
    }
    if let Some(x) = s
        .strip_prefix("splat (float ")
        .and_then(|v| v.strip_suffix(')'))
    {
        return Ok(format!("{t}({})", val(x, "float", vars)?));
    }
    if let Some(v) = s.strip_prefix('<').and_then(|v| v.strip_suffix('>')) {
        let a = parts(v)
            .into_iter()
            .map(|p| val(ty(p)?.1, "float", vars))
            .collect::<R<Vec<_>>>()?;
        return Ok(format!("{t}({})", a.join(",")));
    }
    if t == "int" {
        return Ok(num(s)?.to_string());
    }
    let f = if let Some(h) = s.strip_prefix("f0x") {
        f32::from_bits(u32::from_str_radix(h, 16).map_err(|e| e.to_string())?)
    } else if let Some(h) = s.strip_prefix("0x") {
        f64::from_bits(u64::from_str_radix(h, 16).map_err(|e| e.to_string())?) as f32
    } else {
        s.parse::<f32>()
            .map_err(|_| format!("bad AIR literal {s}"))?
    };
    if !f.is_finite() {
        return Err("nonfinite AIR constant".into());
    }
    Ok(format!("{f:?}"))
}
fn lane(i: usize) -> R<char> {
    "xyzw".chars().nth(i).ok_or_else(|| "invalid lane".into())
}

// Compute constant GEP offsets in 32-bit words. Metal float3 occupies four words.
fn layout(src: &str, t: &str, idx: &[usize], depth: usize) -> R<usize> {
    if depth > 16 {
        return Err("recursive AIR layout".into());
    }
    let sub = |t: &str, i: &[usize]| layout(src, t, i, depth + 1);
    if t.starts_with('%') {
        let def = src
            .lines()
            .find_map(|l| l.strip_prefix(t)?.strip_prefix(" = type "))
            .ok_or_else(|| format!("missing {t}"))?;
        return sub(def, idx);
    }
    if let Some(fields) = t.strip_prefix('{').and_then(|s| s.strip_suffix('}')) {
        let mut off = 0;
        for (i, f) in parts(fields).iter().enumerate() {
            let size = sub(f, &[])?;
            let align = size.clamp(1, 4);
            off = usize::checked_next_multiple_of(off, align).ok_or("layout overflow")?;
            if idx.first() == Some(&i) {
                return Ok(off
                    + if idx.len() == 1 {
                        0
                    } else {
                        sub(f, &idx[1..])?
                    });
            }
            off = off.checked_add(size).ok_or("layout overflow")?;
        }
        if idx.is_empty() {
            return Ok(off);
        }
    } else if let Some(a) = t.strip_prefix('[').and_then(|s| s.strip_suffix(']')) {
        let (n, f) = a.split_once(" x ").ok_or("bad array")?;
        let n = num(n)?;
        if !(1..=4096).contains(&n) {
            return Err("bad array length".into());
        }
        let stride = sub(f, &[])?;
        if idx.is_empty() {
            return stride.checked_mul(n).ok_or("layout overflow".into());
        }
        if idx[0] < n {
            return Ok(idx[0] * stride
                + if idx.len() == 1 {
                    0
                } else {
                    sub(f, &idx[1..])?
                });
        }
    } else if idx.is_empty() {
        return match t {
            "float" => Ok(1),
            "<3 x float>" | "<4 x float>" => Ok(4),
            _ => Err(format!("unsupported field {t}")),
        };
    } else {
        return Err(format!("invalid scalar GEP into {t}"));
    }
    Err(format!("invalid GEP into {t}"))
}

fn lower(src: &str, name: &str, args: Vec<String>, prefix: &str) -> R<String> {
    let mut lines = src
        .lines()
        .skip_while(|l| !l.starts_with("define ") || !l.contains(&format!("@{name}(")));
    lines
        .next()
        .ok_or_else(|| format!("missing function {name}"))?;
    let mut block = args.len();
    let mut vars: HashMap<_, _> = args.into_iter().enumerate().collect();
    let mut decl = format!("int {prefix}pc={block}; int {prefix}prev=-1;");
    let mut code = String::from("{");
    let mut result = None;
    for line in lines {
        let l = line.split(';').next().unwrap_or("").trim();
        if l == "}" {
            break;
        }
        if l.is_empty() {
            continue;
        }
        if let Some(id) = l.strip_suffix(':') {
            let next = num(id)?;
            if next <= block {
                return Err("AIR blocks must be in forward order".into());
            }
            block = next;
            code += &format!("}} if({prefix}pc=={block}){{");
            continue;
        }
        if let Some(b) = l.strip_prefix("br ") {
            let p = parts(b);
            let target = |s: &str| -> R<usize> {
                let n = num(s)?;
                if n <= block {
                    return Err("AIR back edge".into());
                }
                Ok(n)
            };
            let v = match p.as_slice() {
                [a] => target(a)?.to_string(),
                [c, a, b] => format!(
                    "{}?{}:{}",
                    val(ty(c)?.1, "bool", &vars)?,
                    target(a)?,
                    target(b)?
                ),
                _ => return Err(l.into()),
            };
            code += &format!("{prefix}prev={block};{prefix}pc={v};");
            continue;
        }
        if l.starts_with("ret ") {
            if result.is_some() {
                return Err("multiple AIR returns".into());
            }
            result = Some(vars.get(&num(l)?).ok_or(l)?.clone());
            continue;
        }
        let (dst, rhs) = l.split_once(" = ").ok_or(l)?;
        let id = num(dst)?;
        let out = format!("{prefix}v{id}");
        let (op, rest) = rhs.split_once(' ').ok_or(l)?;
        let rest = rest.strip_prefix("fast ").unwrap_or(rest);
        let p = parts(rest);
        let v = |s: &str| -> R<String> {
            if s.starts_with("ptr ") {
                return vars.get(&num(s)?).cloned().ok_or(l.into());
            }
            let (t, x) = ty(s)?;
            val(x, t, &vars)
        };
        let mut extra = String::new();
        let (t, expr) = match op {
            "bitcast" => {
                let x = v(rest.split_once(" to ").ok_or(l)?.0)?;
                vars.insert(id, x);
                continue;
            }
            "getelementptr" if p.len() >= 4 => {
                let base = v(p[1])?;
                if num(p[2])? != 0 {
                    return Err(l.into());
                }
                let idx = p[3..].iter().map(|x| num(x)).collect::<R<Vec<_>>>()?;
                let off = layout(src, p[0].trim_start_matches("inbounds "), &idx, 0)?;
                vars.insert(id, format!("{base}.w{}:{}", off / 4, off % 4));
                continue;
            }
            "load" if p.len() >= 2 => {
                let a = v(p[1])?;
                let (base, i) = a
                    .split_once(':')
                    .map(|(s, i)| (s.to_owned(), i))
                    .unwrap_or((format!("{a}.w0"), "0"));
                match p[0] {
                    "float" => ("float", format!("{base}.{}", lane(num(i)?)?)),
                    "<4 x float>" if i == "0" => ("float4", base),
                    _ => return Err(l.into()),
                }
            }
            "fmul" | "fdiv" | "fadd" | "fsub" if p.len() == 2 => {
                let (t, x) = ty(p[0])?;
                let sign = match op {
                    "fmul" => "*",
                    "fdiv" => "/",
                    "fadd" => "+",
                    _ => "-",
                };
                (
                    t,
                    format!("{} {sign} {}", val(x, t, &vars)?, val(p[1], t, &vars)?),
                )
            }
            "icmp" | "fcmp" if p.len() == 2 => {
                let (pred, a) = p[0].split_once(' ').ok_or(l)?;
                let sign = match pred {
                    "eq" | "oeq" => "==",
                    "une" => "!=",
                    "ogt" => ">",
                    "ugt" => "<=",
                    _ => return Err(l.into()),
                };
                let cmp = format!("{} {sign} {}", v(a)?, val(p[1], ty(a)?.0, &vars)?);
                (
                    "bool",
                    if pred == "ugt" {
                        format!("!({cmp})")
                    } else {
                        cmp
                    },
                )
            }
            "select" if p.len() == 3 => ("bool", format!("{}?{}:{}", v(p[0])?, v(p[1])?, v(p[2])?)),
            "phi" => {
                let (t, inputs) = ty(rest)?;
                let mut choices = vec![];
                for pair in parts(inputs) {
                    let pair = parts(pair.trim_matches(['[', ']']));
                    let [x, b] = pair.as_slice() else {
                        return Err(l.into());
                    };
                    choices.push((num(b)?, val(x, t, &vars)?));
                }
                let (_, mut x) = choices.pop().ok_or(l)?;
                for (b, y) in choices {
                    x = format!("({prefix}prev=={b}?{y}:{x})")
                }
                (t, x)
            }
            "insertvalue" if p.len() == 3 => {
                let i = num(p[2])?;
                if i == 0 {
                    decl += "AirOut result;";
                }
                code += &format!("result.f{i}={};", v(p[1])?);
                vars.insert(id, "result".into());
                continue;
            }
            "extractelement" if p.len() == 2 => {
                ("float", format!("{}.{}", v(p[0])?, lane(num(p[1])?)?))
            }
            "insertelement" if p.len() == 3 => {
                extra = format!("{out}.{}={};", lane(num(p[2])?)?, v(p[1])?);
                (ty(p[0])?.0, v(p[0])?)
            }
            "shufflevector" if p.len() == 3 => {
                let width = num(p[0].get(1..2).ok_or(l)?)?;
                let n = num(p[2].get(1..2).ok_or(l)?)?;
                let mask = p[2].split_once("> ").ok_or(l)?.1;
                let indices = if mask == "zeroinitializer" {
                    vec!["0"; n]
                } else {
                    parts(mask.trim_matches(['<', '>']))
                };
                let mut fields = vec![];
                for x in indices {
                    if x.ends_with("poison") || x.ends_with("undef") {
                        fields.push("0.0".into());
                        continue;
                    }
                    let i = num(x)?;
                    fields.push(format!(
                        "{}.{}",
                        v(p.get(i / width).ok_or(l)?)?,
                        lane(i % width)?
                    ));
                }
                let t = match n {
                    2 => "float2",
                    3 => "float3",
                    4 => "float4",
                    _ => return Err(l.into()),
                };
                (t, format!("{t}({})", fields.join(",")))
            }

            "tail" | "call" => {
                let (ret, call) = rest.split_once('@').ok_or(l)?;
                let t = ty(ret
                    .trim_start_matches("call ")
                    .trim_start_matches("fastcc "))?
                .0;
                let (func, params) = call.split_once('(').ok_or(l)?;
                let params = parts(params.rsplit_once(')').ok_or(l)?.0);
                let arg = |i: usize| v(params.get(i).ok_or(l)?);
                let expr = if func.starts_with("air.sample_texture_2d") {
                    let opt = if func.contains("_grad.") {
                        format!(",gradient2d({},{})", arg(3)?, arg(4)?)
                    } else {
                        String::new()
                    };
                    format!("{}.sample({},{}{opt})", arg(0)?, arg(1)?, arg(2)?)
                } else {
                    let args = params.iter().map(|a| v(a)).collect::<R<Vec<_>>>()?;
                    if let Some(intr) = func.strip_prefix("air.") {
                        let m = intr
                            .split('.')
                            .next()
                            .unwrap_or("")
                            .trim_start_matches("fast_");
                        let m = match m {
                            "fabs" => "abs",
                            "fmax" => "max",
                            "dot" | "dfdx" | "dfdy" | "fwidth" | "mix" | "pow" | "clamp"
                            | "floor" | "fract" => m,
                            _ => return Err(l.into()),
                        };
                        format!("{m}({})", args.join(","))
                    } else if prefix == "e" {
                        let body = lower(src, func, args, &format!("h{id}"))?;
                        code += &format!("{{{body}}}");
                        format!("h{id}return")
                    } else {
                        return Err(l.into());
                    }
                };
                (t, expr)
            }
            _ => return Err(format!("unsupported AIR instruction {l}")),
        };
        decl += &format!("{t} {out};");
        if expr == format!("h{id}return") {
            decl += &format!("{t} {expr};");
        }
        code += &format!("{out}={expr};{extra}");
        vars.insert(id, out);
    }
    let ret = result.ok_or("missing AIR return")?;
    let end = if prefix == "e" {
        format!("return {ret};")
    } else {
        format!("{prefix}return={ret};")
    };
    Ok(format!("{decl}{code}}}{end}"))
}
fn property<'a>(line: &'a str, key: &str) -> R<&'a str> {
    line.split_once(&format!("!\"air.{key}\", !\""))
        .and_then(|(_, v)| v.split('"').next())
        .ok_or_else(|| format!("missing AIR {key}"))
}
pub fn compile(
    src: &str,
    stage: &str,
    name: &str,
    outputs: Vec<&str>,
    inputs: Vec<&str>,
) -> R<msl::CompiledMsl> {
    let mut types = String::new();
    let mut params = vec![];
    let mut args = vec![];
    let mut varying = 0;
    for (i, &line) in inputs.iter().enumerate() {
        let a = format!("a{i}");
        let loc = |key: &str| -> R<usize> {
            num(line
                .split_once(&format!("!\"air.{key}\", i32 "))
                .ok_or(line)?
                .1
                .split(',')
                .next()
                .ok_or(line)?)
        };
        let t = property(line, "arg_type_name")?;
        let field = if line.contains("\"air.buffer\"") {
            let size = loc("buffer_size")?;
            if size > 4096 || size % 16 != 0 {
                return Err(line.into());
            }
            types += &format!("struct B{i}{{");
            for n in 0..size / 16 {
                types += &format!("float4 w{n};")
            }
            types += "};";
            format!("constant B{i}& {a} [[buffer({})]]", loc("location_index")?)
        } else if line.contains("\"air.texture\"") && t.starts_with("texture2d<float") {
            format!(
                "texture2d<float> {a} [[texture({})]]",
                loc("location_index")?
            )
        } else if line.contains("\"air.sampler\"") {
            format!("sampler {a} [[sampler({})]]", loc("location_index")?)
        } else {
            if !matches!(t, "float" | "float2" | "float3" | "float4") {
                return Err(line.into());
            }
            let attr = if line.contains("\"air.vertex_input\"") {
                format!("attribute({})", loc("location_index")?)
            } else if line.contains("\"air.position\"") {
                "position".into()
            } else if line.contains("\"air.fragment_input\"") {
                if line.contains("generated(8positionDv2_f)")
                    && !src
                        .lines()
                        .skip_while(|l| !l.starts_with("define "))
                        .skip(1)
                        .take_while(|l| *l != "}")
                        .any(|l| {
                            l.split(|c: char| !c.is_ascii_digit() && c != '%')
                                .any(|x| x == format!("%{i}"))
                        })
                {
                    args.push(a);
                    continue;
                }
                let n = varying;
                varying += 1;
                format!("user(locn{n})")
            } else {
                return Err(line.into());
            };
            format!("{t} {a} [[{attr}]]")
        };
        args.push(a);
        params.push(field);
    }
    let ret = if stage == "vertex" {
        types += "struct AirOut{";
        for (i, &line) in outputs.iter().enumerate() {
            let attr = if line.contains("\"air.position\"") {
                " [[position]]"
            } else if line.contains("\"air.point_size\"") {
                " [[point_size]]"
            } else if line.contains("\"air.vertex_output\"") {
                ""
            } else {
                return Err(line.into());
            };
            let t = property(line, "arg_type_name")?;
            if !matches!(t, "float" | "float2" | "float3" | "float4") {
                return Err(line.into());
            }
            types += &format!("{t} f{i}{attr};");
        }
        types += "};";
        "AirOut"
    } else if outputs.len() == 1 && outputs[0].contains("\"air.render_target\", i32 0,") {
        "float4"
    } else {
        return Err("unsupported AIR outputs".into());
    };
    let body = lower(src, name, args, "e")?;
    let source = format!(
        "{types} {stage} {ret} {name}({}){{{body}}}",
        params.join(",")
    );
    msl::compile_entry(&source, name)
}
