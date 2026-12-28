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

