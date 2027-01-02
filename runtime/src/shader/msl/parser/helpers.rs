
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
            Ty::Ptr(..) => Ok((8, 8)),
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


