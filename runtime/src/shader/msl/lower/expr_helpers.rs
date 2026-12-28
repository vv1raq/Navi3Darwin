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

