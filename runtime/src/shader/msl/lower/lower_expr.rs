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
                    if items.len() > *n as usize {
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
                    // C++ zero-initializes the elements left out.
                    if ids.len() < *n as usize {
                        let zero = self.const_null(elem)?;
                        ids.resize(*n as usize, zero);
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
                // `uint3(int3_value)`: the single part is already the result,
                // and OpCompositeConstruct needs at least two constituents.
                if let [only] = ids[..] {
                    return Ok(Val::R(only, ty.clone()));
                }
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
                if let Some(Local { ty: Ty::Struct(sid), .. }) = self.lookup_local(ctx, name) {
                    let method = format!("{}::operator()", self.struct_base_name(sid));
                    let mut all = vec![callee.clone()];
                    all.extend_from_slice(args);
                    return self.try_call_user(ctx, &method, &all)?
                        .ok_or_else(|| format!("{name} has no matching call operator"));
                }
                let norm = normalize_call_name(name);
                if let Some(result) = self.try_call_user(ctx, norm, args)? {
                    return Ok(result);
                }
                // Try template instantiation for user-defined template functions.
                if let Some(result) = self.try_call_template_user(ctx, norm, &[], args)? {
                    return Ok(result);
                }
                if let Some(result) = self.library_call(ctx, norm, args)? {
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
                if let Some(method) = self.method_of(ctx, base, name)? {
                    let mut all = vec![(**base).clone()];
                    all.extend_from_slice(args);
                    return self
                        .try_call_user(ctx, &method, &all)?
                        .ok_or_else(|| format!("no matching overload for method `{name}`"));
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
        if !name.contains("::") {
            if let Some(method) = self.sibling_method(ctx, name) {
                let mut all = vec![Expr::Ident("this".into())];
                all.extend_from_slice(args);
                return self.try_call_user(ctx, &method, &all);
            }
        }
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
        self.resolve_evaluated_call(ctx, name, args, candidates, arg_vals)
    }

    fn operator_call(&mut self, ctx: &mut FnCtx, symbol: &str, operands: &[(&Expr, &Val)]) -> Result<Option<Val>, String> {
        let mut names = vec![format!("operator{symbol}")];
        let mut user_type = false;
        for (i, (_, value)) in operands.iter().enumerate() {
            if let Ty::Struct(sid) = self.val_type(value)? {
                user_type = true;
                let owner = self.struct_base_name(sid);
                if i == 0 { names.push(format!("{owner}::operator{symbol}")); }
                if let Some((ns, _)) = owner.rsplit_once("::") {
                    names.push(format!("{ns}::operator{symbol}"));
                }
            }
        }
        if !user_type { return Ok(None); }
        let candidates: Vec<_> = self.funcs.iter().enumerate().filter(|(_, f)|
            names.contains(&f.name) && f.params.len() == operands.len() && f.stage.is_none()
                && f.body.is_some()).map(|(i, _)| i).collect();
        let templates: Vec<_> = self.template_funcs.iter().filter(|t|
            names.contains(&t.func.name) && t.func.params.len() == operands.len()).cloned().collect();
        if candidates.is_empty() && templates.is_empty() { return Ok(None); }
        let args: Vec<_> = operands.iter().map(|(e, _)| (*e).clone()).collect();
        let values = operands.iter().map(|(_, v)| (*v).clone()).collect();
        if candidates.is_empty() {
            return self.resolve_template_values(ctx, &names[0], &[], &args, templates, values);
        }
        self.resolve_evaluated_call(ctx, &names[0], &args, candidates, values)
    }

    fn resolve_evaluated_call(&mut self, ctx: &mut FnCtx, name: &str, args: &[Expr],
                              candidates: Vec<usize>, arg_vals: Vec<Val>) -> Result<Option<Val>, String> {
        let arg_types: Vec<Ty> = arg_vals
            .iter()
            .map(|v| self.val_type(v))
            .collect::<Result<_, _>>()?;

        let mut scored: Vec<(usize, u32)> = Vec::new();
        for &idx in &candidates {
            let f = &self.funcs[idx];
            let mut total = 0u32;
            let mut ok = true;
            let params = f.params.clone();
            for ((at, val), p) in arg_types.iter().zip(arg_vals.iter()).zip(params.iter()) {
                if let Some(matches) = self.indirect_arg_matches(val, p)? {
                    if matches {
                        continue;
                    }
                    ok = false;
                    break;
                }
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
                return Ok(Some(self.call_user_with_vals(ctx, idx, arg_vals, args)?));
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
        Ok(Some(self.call_user_with_vals(ctx, idx, arg_vals, args)?))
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
        self.call_user_with_vals(ctx, idx, arg_vals, args)
    }

    fn try_call_template_user(
        &mut self,
        ctx: &mut FnCtx,
        name: &str,
        explicit: &[Ty],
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
        self.resolve_template_values(ctx, name, explicit, args, candidates, arg_vals)
    }

    fn resolve_template_values(&mut self, ctx: &mut FnCtx, name: &str, explicit: &[Ty],
                               args: &[Expr], candidates: Vec<TemplateFuncDef>,
                               arg_vals: Vec<Val>) -> Result<Option<Val>, String> {
        let arg_types: Vec<Ty> = arg_vals.iter().map(|v| self.val_type(v)).collect::<Result<_, _>>()?;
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
            if explicit.len() > tmpl.params.len() {
                continue;
            }
            for (i, ty) in explicit.iter().enumerate() {
                if !matches!(tmpl.params[i], TemplateParam::Type(_)) {
                    ok = false;
                }
                subs.insert(0xFFFF_0000 + i as u32, ty.clone());
            }
            // Deduce the remaining type params from args. With every parameter
            // given explicitly, arguments just convert to the declared types.
            let deduce = explicit.len() < tmpl.params.len();
            for (p, at) in tmpl.func.params.iter().zip(arg_types.iter()).filter(|_| deduce) {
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
            let specialization_args: Option<Vec<TemplateArg>> = tmpl.params.iter().enumerate()
                .map(|(i, parameter)| match parameter {
                    TemplateParam::Type(_) => subs.get(&(0xFFFF_0000 + i as u32)).cloned().map(TemplateArg::Type),
                    _ => None,
                }).collect();
            if let Some(arguments) = specialization_args {
                let specialized_name = Parser::mangle_template_name(name, &arguments);
                if let Some(specialization) = self.funcs.iter().find(|f| f.name == specialized_name) {
                    func = specialization.clone();
                }
            }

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
        Ok(Some(self.call_user_with_vals(ctx, idx, arg_vals, args)?))
    }

    fn call_user_with_vals(
        &mut self,
        ctx: &mut FnCtx,
        idx: usize,
        arg_vals: Vec<Val>,
        args: &[Expr],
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
        let mut copy_back = Vec::new();
        let const_method = f.attrs.iter().any(|a| a.name == "const_method");
        for (i, (v, p)) in arg_vals.into_iter().zip(f.params.iter()).enumerate() {
            if let Some(id) = self.pass_indirect(ctx, p, &v, &args[i], const_method && i == 0, &mut copy_back)? {
                ids.push(id);
                continue;
            }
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
        for (place, tmp, ty) in copy_back {
            let value = self.load(ctx, tmp, &ty)?;
            self.store_place(ctx, &place, value, &ty)?;
        }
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
            _ => 0x8,        // Vulkan has no SequentiallyConsistent operand
        }
    }

    fn memory_bits(bits: u32, class: u32) -> u32 {
        if bits == 0 { 0 } else { bits | class }
    }

    fn atomic_scope_and_class(sc: u32) -> (u32, u32) {
        if sc == SC_WORKGROUP {
            (2, 0x100) // Workgroup scope, WorkgroupMemory
        } else {
            (1, 0x40) // Device scope, UniformMemory includes StorageBuffer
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
            let sem = Self::atomic_order_semantics(order) | 0x140;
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
                let sem_id = self.const_u32(if order == 0 { 0 } else { class | 2 })?;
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
                let sem_id = self.const_u32(if order == 0 { 0 } else { class | 4 })?;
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
                let sem_id = self.const_u32(Self::memory_bits(Self::atomic_order_semantics(order), class))?;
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
                    _ => 0x2,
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
                let equal_sem = self.const_u32(Self::memory_bits(success_bits, class))?;
                let unequal_sem = self.const_u32(Self::memory_bits(failure_bits, class))?;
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
                let success = self.id();
                self.emit(ctx, 168, &[bool_tid, success, neq]);
                Ok(Val::R(success, Ty::Bool))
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
                let sem_id = self.const_u32(Self::memory_bits(Self::atomic_order_semantics(order), class))?;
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
                if name == "simd_is_first" {
                    let scope = self.simd_scope()?;
                    let tid = self.ty_id(&Ty::Bool)?;
                    let out = self.id();
                    self.emit(ctx, 333, &[tid, out, scope]); // OpGroupNonUniformElect
                    return Ok(Val::R(out, Ty::Bool));
                }

                // Metal's last SIMD lane is the lane immediately before the
                // subgroup size. Use the same execution-scope built-ins as
                // `threads_per_simdgroup` and `thread_index_in_simdgroup`.
                let uint = Ty::Int(32, false);
                let lane_ptr = self.builtin_input(&uint, BI_SUBGROUP_LOCAL_INVOCATION_ID)?;
                let size_ptr = self.builtin_input(&uint, BI_SUBGROUP_SIZE)?;
                let lane = self.load(ctx, lane_ptr, &uint)?;
                let size = self.load(ctx, size_ptr, &uint)?;
                let one = self.const_u32(1)?;
                let last = self.id();
                let uint_id = self.ty_id(&uint)?;
                self.emit(ctx, 130, &[uint_id, last, size, one]); // OpISub
                let result = self.id();
                let bool_id = self.ty_id(&Ty::Bool)?;
                self.emit(ctx, 170, &[bool_id, result, lane, last]); // OpIEqual
                Ok(Val::R(result, Ty::Bool))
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
            "quad_sum" | "quad_product" | "quad_min" | "quad_max" | "quad_and"
            | "quad_or" | "quad_xor" | "quad_all" | "quad_any" => {
                Self::arity(name, args, 1)?;
                let (value, ty) = self.eval_arg_r(ctx, args, 0)?;
                let elem = match &ty {
                    Ty::Vector(e, _) => e.as_ref(),
                    _ => &ty,
                };
                let kind = match name {
                    "quad_sum" => "add",
                    "quad_product" => "mul",
                    "quad_all" | "quad_any" if ty != Ty::Bool =>
                        return Err(format!("{name} expects bool")),
                    "quad_all" => "and",
                    "quad_any" => "or",
                    _ => &name[5..],
                };
                let opcode = Self::simd_group_operand_opcode(elem, kind)?;
                self.capability(63); // GroupNonUniformArithmetic
                self.capability(67); // GroupNonUniformClustered
                let scope = self.simd_scope()?;
                let four = self.const_u32(4)?;
                let tid = self.ty_id(&ty)?;
                let out = self.id();
                self.emit(ctx, opcode, &[tid, out, scope, 3, value, four]);
                Ok(Val::R(out, ty))
            }
            "quad_broadcast" | "quad_shuffle" | "quad_shuffle_xor" => {
                Self::arity(name, args, 2)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                if !matches!(ty, Ty::Int(..) | Ty::Float(_) | Ty::Bool | Ty::Vector(..)) {
                    return Err(format!("invalid value type {ty:?} for {name}"));
                }
                let scope = self.simd_scope()?;
                let tid = self.ty_id(&ty)?;
                let out = self.id();
                if let Ok(index) = self.const_case_i64(&args[1]) {
                    if !(0..4).contains(&index) {
                        return Err(format!("{name} index must be in 0..4"));
                    }
                    let swap = name == "quad_shuffle_xor";
                    if swap && index == 0 { return Ok(Val::R(id, ty)); }
                    // QuadSwap directions horizontal, vertical and diagonal map
                    // to lane XOR masks 1, 2 and 3 respectively.
                    let lane = self.const_u32(index as u32 - u32::from(swap))?;
                    self.capability(68);
                    self.emit(ctx, if swap { 366 } else { 365 }, &[tid, out, scope, id, lane]);
                } else {
                    // SPIR-V 1.3 QuadBroadcast requires a constant index.
                    // Dynamic indices use subgroup shuffle within the same quad.
                    let (index, it) = self.eval_arg_r(ctx, args, 1)?;
                    if !matches!(it, Ty::Int(..)) { return Err(format!("{name} requires an integer index")); }
                    let uint = Ty::Int(32, false);
                    let u = self.ty_id(&uint)?;
                    let index = self.coerce(ctx, index, &it, &uint)?;
                    let three = self.const_u32(3)?;
                    let low = self.id();
                    self.emit(ctx, 199, &[u, low, index, three]);
                    self.capability(65);
                    if name == "quad_shuffle_xor" {
                        self.emit(ctx, 346, &[tid, out, scope, id, low]);
                    } else {
                        let input = self.builtin_input(&uint, BI_SUBGROUP_LOCAL_INVOCATION_ID)?;
                        let lane = self.load(ctx, input, &uint)?;
                        let mask = self.const_u32(!3)?;
                        let base = self.id();
                        self.emit(ctx, 199, &[u, base, lane, mask]);
                        let source = self.id();
                        self.emit(ctx, 197, &[u, source, base, low]);
                        self.emit(ctx, 345, &[tid, out, scope, id, source]);
                    }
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
                let tid = self.ty_id(&ty)?;
                let out = self.id();
                self.emit(ctx, opcode, &[tid, out, scope, group_op, id]);
                Ok(Val::R(out, ty))
            }
            _ => Err(format!("unsupported SIMD-group intrinsic `{name}`")),
        }
    }

    fn intrinsic(&mut self, ctx: &mut FnCtx, name: &str, args: &[Expr]) -> Result<Val, String> {
        if name.starts_with("atomic_") {
            return self.atomic_intrinsic(ctx, name, args);
        }
        if name.starts_with("simd_") || name.starts_with("quad_") {
            return self.simd_intrinsic(ctx, name, args);
        }
        if let Some(v) = self.extra_builtin(ctx, name, args)? {
            return Ok(v);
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
                    if flags & 2 != 0 { semantics |= 0x40; } // UniformMemory
                    if flags & 12 != 0 { semantics |= 0x800; } // ImageMemory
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
            "rint" => self.ext_unary_float(ctx, name, args, 2), // RoundEven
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
                self.emit(ctx, 205, &[tid, id, ids[0]]); // OpBitCount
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

    // Metal takes the slice separately. SPIR-V appends it to the coordinate,
    // while gradient operands retain the spatial dimensions only.
    fn image_coordinate(
        &mut self, ctx: &mut FnCtx, img: &ImageTy, args: &[Expr], index: usize, sample: bool,
    ) -> Result<(u32, Ty, usize), String> {
        let target = if sample { sample_coord_ty(img)? } else { read_coord_ty(img)? };
        let (coord, ty) = self.eval_arg_r(ctx, args, index)?;
        if !img.arrayed {
            return Ok((self.coerce(ctx, coord, &ty, &target)?, target, index + 1));
        }
        let Ty::Vector(elem, n) = &target else { return Err("invalid array coordinate".into()) };
        let spatial = if *n == 2 { (**elem).clone() } else { Ty::Vector(elem.clone(), n-1) };
        if matches!(&ty, Ty::Vector(_, width) if width == n) {
            return Ok((self.coerce(ctx, coord, &ty, &target)?, spatial, index + 1));
        }
        if args.len() <= index + 1 { return Err("texture array requires a slice index".into()); }
        let coord = self.coerce(ctx, coord, &ty, &spatial)?;
        let (slice, slice_ty) = self.eval_arg_r(ctx, args, index + 1)?;
        if !matches!(slice_ty, Ty::Int(..)) { return Err("texture array slice must be an integer".into()); }
        let slice = self.coerce(ctx, slice, &slice_ty, elem)?;
        let id = self.composite_construct(ctx, &target, &[coord, slice])?;
        Ok((id, spatial, index + 2))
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
                if args.len() < 2 {
                    return Err(format!(
                        "texture.sample requires sampler and coordinates, found {} arguments",
                        args.len()
                    ));
                }
                let sampler = self.texture_sampler_arg(ctx, args, 0, "sample")?;
                let (coord, target, next) = self.image_coordinate(ctx, &img, args, 1, true)?;
                if args.len() > next + 1 { return Err("too many texture.sample arguments".into()); }
                let sampled = self.make_sampled_image(ctx, id, &img, is_ptr, sampler)?;
                let res_ty = Ty::Vector(img.sampled.clone(), 4);
                let rtid = self.ty_id(&res_ty)?;
                let out = self.id();
                let mut ops = vec![rtid, out, sampled, coord];
                let mut opcode = 87u32; // OpImageSampleImplicitLod
                if let Some(extra) = args.get(next) {
                    let (sopts, explicit) = self.sample_option_operands(ctx, extra, &target)?;
                    if explicit {
                        opcode = 88; // OpImageSampleExplicitLod
                    }
                    ops.extend_from_slice(&sopts);
                }
                if opcode == 87 && self.stage != Stage::Fragment {
                    if args.len() > next {
                        return Err("implicit sampling options require a fragment shader".into());
                    }
                    opcode = 88;
                    ops.extend_from_slice(&[2, self.const_f32(0.0)?]);
                }
                self.emit(ctx, opcode, &ops);
                if img.depth == 1 {
                    let depth = self.composite_extract(ctx, out, &img.sampled, &[0])?;
                    return Ok(Val::R(depth, (*img.sampled).clone()));
                }
                Ok(Val::R(out, res_ty))
            }
            "sample_compare" => {
                if img.sampled_flag != 1 {
                    return Err("`sample_compare` requires a texture with access::sample".into());
                }
                if img.depth != 1 {
                    return Err("`sample_compare` requires a depth texture".into());
                }
                if args.len() < 2 { return Err("texture.sample_compare requires a sampler and coordinates".into()); }
                let sampler = self.texture_sampler_arg(ctx, args, 0, "sample_compare")?;
                let (coord, target, next) = self.image_coordinate(ctx, &img, args, 1, true)?;
                if args.len() <= next || args.len() > next + 2 {
                    return Err("invalid texture.sample_compare argument count".into());
                }
                let (dref, dty) = self.eval_arg_r(ctx, args, next)?;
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
                if let Some(extra) = args.get(next + 1) {
                    let (sopts, explicit) = self.sample_option_operands(ctx, extra, &target)?;
                    if explicit {
                        opcode = 90; // OpImageSampleDrefExplicitLod
                    }
                    ops.extend_from_slice(&sopts);
                }
                if opcode == 89 && self.stage != Stage::Fragment {
                    if args.len() > next + 1 {
                        return Err("implicit sampling options require a fragment shader".into());
                    }
                    opcode = 90;
                    ops.extend_from_slice(&[2, self.const_f32(0.0)?]);
                }
                self.emit(ctx, opcode, &ops);
                Ok(Val::R(out, res_ty))
            }
            "gather" => {
                if img.sampled_flag != 1 {
                    return Err("`gather` requires a texture with access::sample".into());
                }
                if args.len() < 2 { return Err("texture.gather requires a sampler and coordinates".into()); }
                let sampler = self.texture_sampler_arg(ctx, args, 0, "gather")?;
                let (coord, _, next) = self.image_coordinate(ctx, &img, args, 1, true)?;
                if args.len() > next + 2 {
                    return Err("invalid texture.gather argument count".into());
                }
                let mut comp_val = 0i64;
                let mut offset: Option<u32> = None;
                if args.len() == next + 1 {
                    match self.const_case_i64(&args[next]) {
                        Ok(v) => comp_val = v,
                        Err(_) => {
                            let (oid, oty) = self.eval_arg_r(ctx, args, next)?;
                            if !matches!(&oty, Ty::Vector(e, _) if matches!(**e, Ty::Int(_, _))) {
                                return Err("`gather` third argument must be a component constant or integer offset vector".into());
                            }
                            let target_off = Self::texture_offset_ty(&img)?;
                            offset = Some(self.coerce(ctx, oid, &oty, &target_off)?);
                        }
                    }
                } else if args.len() == next + 2 {
                    let v = self.const_case_i64(&args[next]).map_err(|_| {
                        "`gather` component must be a compile-time integer constant".to_string()
                    })?;
                    comp_val = v;
                    offset = Some(self.eval_texture_offset(ctx, &args[next + 1], &img, "gather")?);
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
                if args.len() < 2 { return Err("texture.gather_compare requires a sampler and coordinates".into()); }
                let sampler = self.texture_sampler_arg(ctx, args, 0, "gather_compare")?;
                let (coord, _, next) = self.image_coordinate(ctx, &img, args, 1, true)?;
                if args.len() <= next || args.len() > next + 2 {
                    return Err("invalid texture.gather_compare argument count".into());
                }
                let (dref, dty) = self.eval_arg_r(ctx, args, next)?;
                if !matches!(scalar_elem(&dty), Some(Ty::Float(_)) | Some(Ty::Int(_, _))) {
                    return Err("`gather_compare` reference value must be a float scalar".into());
                }
                let dref = self.coerce(ctx, dref, &dty, &Ty::Float(32))?;
                let offset = if args.len() == next + 2 {
                    Some(self.eval_texture_offset(ctx, &args[next + 1], &img, "gather_compare")?)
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
                if args.is_empty() { return Err("texture.read requires coordinates".into()); }
                let (coord, _, next) = self.image_coordinate(ctx, &img, args, 0, false)?;
                if img.ms && args.len() != next + 1 {
                    return Err("multisample read requires a sample index".into());
                }
                if img.sampled_flag == 2 && !img.ms && args.len() > next {
                    return Err("storage image reads cannot select a mip level".into());
                }
                if args.len() > next + 1 { return Err("too many texture.read arguments".into()); }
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
                if args.len() > next {
                    let (lid, lty) = self.eval_arg_r(ctx, args, next)?;
                    if !matches!(lty, Ty::Int(_, _)) {
                        return Err("texture.read coordinate/lod argument must be an integer".into());
                    }
                    let l = self.coerce(ctx, lid, &lty, &Ty::Int(32, false))?;
                    // Multisampled storage images use the Sample operand; others use Lod.
                    ops.push(if img.ms { 0x40 } else { 0x2 });
                    ops.push(l);
                }
                if img.sampled_flag == 1 && args.len() == next {
                    ops.extend_from_slice(&[2, self.const_u32(0)?]);
                }
                self.emit(ctx, if img.sampled_flag == 1 { 95 } else { 98 }, &ops);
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
                if args.len() < 2 { return Err("texture.write requires texel and coordinates".into()); }
                let (texel, tety) = self.eval_arg_r(ctx, args, 0)?;
                let (coord, _, next) = self.image_coordinate(ctx, &img, args, 1, false)?;
                if args.len() != next + usize::from(img.ms) {
                    return Err("texture.write expects a sample index only for multisampled textures".into());
                }
                let image = if is_ptr { let t = Ty::Image(Box::new(img.clone())); self.load(ctx, id, &t)? } else { id };
                let res_ty = Ty::Vector(img.sampled.clone(), 4);
                let texel = self.coerce(ctx, texel, &tety, &res_ty)?;
                let mut ops = vec![image, coord, texel];
                if img.ms {
                    let (lid, lty) = self.eval_arg_r(ctx, args, next)?;
                    if !matches!(lty, Ty::Int(_, _)) {
                        return Err("texture.write lod/sample argument must be an integer".into());
                    }
                    let l = self.coerce(ctx, lid, &lty, &Ty::Int(32, false))?;
                    ops.push(0x40); // Sample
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

