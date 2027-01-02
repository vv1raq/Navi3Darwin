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
        Ty::Ptr(pe, ps) => match arg_ty {
            Ty::Ptr(ae, address_space) if ps == address_space => deduce_template_type(pe, ae, params, subs),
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
        Expr::Comma(items) => Expr::Comma(items.iter().map(|i| substitute_expr(i, subs)).collect()),
        Expr::TemplateCall(name, types, args) => Expr::TemplateCall(
            name.clone(),
            types.iter().map(|t| substitute_ty_static(t, subs)).collect(),
            args.iter().map(|a| substitute_expr(a, subs)).collect(),
        ),
        Expr::InitList(items) => Expr::InitList(items.iter().map(|i| substitute_expr(i, subs)).collect()),
        _ => e.clone(),
    }
}

fn substitute_stmt(s: &Stmt, subs: &HashMap<u32, Ty>) -> Stmt {
    match s {
        Stmt::DeclGroup(items) => Stmt::DeclGroup(items.iter().map(|i| substitute_stmt(i, subs)).collect()),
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

