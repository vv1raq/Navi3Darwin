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
    if !matches!(words[1], 0x0001_0300 | 0x0001_0400) {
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

