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
        Self::arithmetic_type(a, b)
    }

    fn arithmetic_type(a: &Ty, b: &Ty) -> Result<Ty, String> {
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
            (Ty::Float(_), Ty::Int(_, false)) => {
                self.emit(ctx, 109, &[tid, out, id]);
            }
            (Ty::Float(_), Ty::Int(_, true)) => {
                self.emit(ctx, 110, &[tid, out, id]);
            }
            (Ty::Int(_, true), Ty::Float(_)) => {
                self.emit(ctx, 111, &[tid, out, id]);
            }
            (Ty::Int(_, false), Ty::Float(_)) => {
                self.emit(ctx, 112, &[tid, out, id]);
            }
            (Ty::Int(w1, src_signed), Ty::Int(w2, dst_signed)) => {
                if w1 == w2 {
                    self.emit(ctx, 124, &[tid, out, id]);
                } else {
                    // Extend according to the source sign before reinterpreting the result.
                    let op = if *src_signed { 114 } else { 113 };
                    if src_signed == dst_signed {
                        self.emit(ctx, op, &[tid, out, id]);
                    } else {
                        let scalar = Ty::Int(*w2, *src_signed);
                        let intermediate = match to {
                            Ty::Vector(_, n) => Ty::Vector(Box::new(scalar), *n),
                            _ => scalar,
                        };
                        let mid = self.ty_id(&intermediate)?;
                        let converted = self.id();
                        self.emit(ctx, op, &[mid, converted, id]);
                        self.emit(ctx, 124, &[tid, out, converted]);
                    }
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
        if let (Ty::Struct(a), Ty::Struct(b)) = (from, to) {
            if a != b && self.struct_base_name(*a) == self.struct_base_name(*b) {
                let source = self.structs[*a as usize].fields.clone();
                let target = self.structs[*b as usize].fields.clone();
                let mut parts = Vec::with_capacity(source.len());
                for (i, (f, t)) in source.iter().zip(target.iter()).enumerate() {
                    let part = self.composite_extract(ctx, id, &f.ty, &[i as u32])?;
                    parts.push(self.coerce(ctx, part, &f.ty, &t.ty)?);
                }
                return self.composite_construct(ctx, to, &parts);
            }
        }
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
                if fe == te && self.ty_id(from)? == self.ty_id(to)? {
                    // packed_float3 <-> float3: one SPIR-V vector type.
                    Ok(id)
                } else if is_numeric_scalar(fe) && is_numeric_scalar(te) {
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
            Expr::Unary(UnOp::Deref, _) | Expr::Cast(Ty::Ptr(..), ..) => true,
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
                    if matches!(l.ty, Ty::Ptr(_, SC_FUNCTION)) {
                        return Ok(Val::R(l.ptr, l.ty));
                    }
                    let id = self.load(ctx, l.ptr, &l.ty)?;
                    if let Ty::Ptr(elem, sc @ (SC_STORAGE_BUFFER | SC_WORKGROUP)) = &l.ty {
                        return Ok(Val::Buf(BufferRef { ptr: id, elem: (**elem).clone(), sc: *sc, raw: true, is_array: true }));
                    }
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
                if let Some(v) = self.function_constant(name)? {
                    return Ok(v);
                }
                if let Some(v) = math_constant(name) {
                    let id = self.const_f32(v)?;
                    return Ok(Val::R(id, Ty::Float(32)));
                }
                Err(format!("unknown identifier `{name}`"))
            }
            Expr::Unary(op, inner) => self.eval_unary(ctx, *op, inner),
            Expr::Binary(op @ (BinOp::And | BinOp::Or), a, b) => {
                let left = self.eval(ctx, a)?;
                let (cond, ty) = self.as_rvalue(ctx, left)?;
                let cond = self.to_bool(ctx, cond, &ty)?;
                let origin = ctx.blocks[ctx.cur].label;
                let rhs = self.new_block(ctx);
                let merge = self.new_block(ctx);
                let r = ctx.blocks[rhs].label;
                let end = ctx.blocks[merge].label;
                let (yes, no) = if matches!(op, BinOp::And) { (r, end) } else { (end, r) };
                self.emit(ctx, 247, &[end, 0]);
                self.emit(ctx, 250, &[cond, yes, no]);
                ctx.blocks[ctx.cur].terminated = true;
                self.switch_block(ctx, rhs);
                let right = self.eval(ctx, b)?;
                let (value, ty) = self.as_rvalue(ctx, right)?;
                let value = self.to_bool(ctx, value, &ty)?;
                let from = ctx.blocks[ctx.cur].label;
                self.emit_branch(ctx, end);
                self.switch_block(ctx, merge);
                let tid = self.ty_id(&ty)?;
                let result = self.id();
                self.emit(ctx, 245, &[tid, result, cond, origin, value, from]); // OpPhi
                Ok(Val::R(result, ty))
            }
            Expr::Binary(op, a, b) => {
                let l = self.eval(ctx, a)?;
                let r = self.eval(ctx, b)?;
                let symbol = match op {
                    BinOp::Add => "+", BinOp::Sub => "-", BinOp::Mul => "*", BinOp::Div => "/",
                    BinOp::Mod => "%", BinOp::Eq => "==", BinOp::Ne => "!=", BinOp::Lt => "<",
                    BinOp::Le => "<=", BinOp::Gt => ">", BinOp::Ge => ">=", BinOp::BitAnd => "&",
                    BinOp::BitOr => "|", BinOp::BitXor => "^", BinOp::Shl => "<<", BinOp::Shr => ">>",
                    BinOp::And | BinOp::Or => return self.binary(ctx, *op, l, r),
                };
                if let Some(v) = self.operator_call(ctx, symbol, &[(a, &l), (b, &r)])? { return Ok(v); }
                self.binary(ctx, *op, l, r)
            }
            Expr::Assign(op, lhs, rhs) => {
                let p = self.eval_place(ctx, lhs)?;
                let pty = place_type(&p).clone();
                let r = self.eval(ctx, rhs)?;
                if matches!(pty, Ty::Ptr(..)) && matches!(op, AssignOp::Add | AssignOp::Sub) {
                    let bop = if *op == AssignOp::Add { BinOp::Add } else { BinOp::Sub };
                    return self.update_pointer(ctx, &p, bop, r, false);
                }
                if matches!(pty, Ty::Ptr(..)) && *op == AssignOp::Assign {
                    let (id, ty) = self.pointer_value(ctx, r, Some(&pty))?;
                    self.store_place(ctx, &p, id, &ty)?;
                    return Ok(Val::R(id, ty));
                }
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
                if cty == Ty::Bool {
                    let yes = self.new_block(ctx);
                    let no = self.new_block(ctx);
                    let merge = self.new_block(ctx);
                    let end = ctx.blocks[merge].label;
                    let labels = [cid, ctx.blocks[yes].label, ctx.blocks[no].label];
                    self.emit(ctx, 247, &[end, 0]);
                    self.emit(ctx, 250, &labels);
                    ctx.blocks[ctx.cur].terminated = true;
                    self.switch_block(ctx, yes);
                    let av = self.eval(ctx, a)?;
                    let (aid, aty) = self.as_rvalue(ctx, av)?;
                    let a_end = ctx.cur;
                    self.switch_block(ctx, no);
                    let bv = self.eval(ctx, b)?;
                    let (bid, bty) = self.as_rvalue(ctx, bv)?;
                    let b_end = ctx.cur;
                    let ct = if aty == bty { aty.clone() } else { self.common_type(&aty, &bty)? };
                    // Conversions must dominate the corresponding incoming edge.
                    let b2 = self.coerce_arith(ctx, bid, &bty, &ct)?;
                    self.emit_branch(ctx, end);
                    self.switch_block(ctx, a_end);
                    let a2 = self.coerce_arith(ctx, aid, &aty, &ct)?;
                    self.emit_branch(ctx, end);
                    self.switch_block(ctx, merge);
                    let tid = self.ty_id(&ct)?;
                    let id = self.id();
                    let incoming = [tid, id, a2, ctx.blocks[a_end].label, b2, ctx.blocks[b_end].label];
                    self.emit(ctx, 245, &incoming); // OpPhi
                    return Ok(Val::R(id, ct));
                }
                let Ty::Vector(elem, n) = cty else {
                    return Err("ternary condition must be bool or bool vector".into());
                };
                let av = self.eval(ctx, a)?;
                let (aid, aty) = self.as_rvalue(ctx, av)?;
                let bv = self.eval(ctx, b)?;
                let (bid, bty) = self.as_rvalue(ctx, bv)?;
                let ct = self.common_type(&aty, &bty)?;
                if *elem != Ty::Bool || !matches!(&ct, Ty::Vector(_, m) | Ty::PackedVector(_, m) if *m == n) {
                    return Err("bool-vector ternary requires vector operands of the same width".into());
                }
                let a2 = self.coerce_arith(ctx, aid, &aty, &ct)?;
                let b2 = self.coerce_arith(ctx, bid, &bty, &ct)?;
                let tid = self.ty_id(&ct)?;
                let id = self.id();
                self.emit(ctx, 169, &[tid, id, cid, a2, b2]);
                Ok(Val::R(id, ct))
            }
            Expr::Call(callee, args) => self.eval_call(ctx, callee, args),
            Expr::Construct(ty, args) => self.construct(ctx, ty, args),
            Expr::Cast(ty, inner, kind) => {
                let v = self.eval(ctx, inner)?;
                if let Ty::Ptr(elem, space) = ty {
                    let compatible = match &v {
                        Val::Buf(br) => br.is_array && br.sc == *space && br.elem == **elem,
                        Val::R(_, from) => from == ty,
                        _ => false,
                    };
                    if compatible { return Ok(v); }
                    return Err("pointer cast changes address space or pointee type".into());
                }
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
                if let Expr::Ident(root) = base.as_ref() {
                    if self.lookup_local(ctx,root).is_none() {
                        if let Some(value) = ctx.names.get(&format!("{root}.{name}")) {
                            return Ok(value.clone());
                        }
                    }
                }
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
                if let Expr::Ident(n) = base.as_ref() {
                    if let Some(Local { ty: Ty::Struct(sid), .. }) = self.lookup_local(ctx, n) {
                        let method = format!("{}::operator[]", self.struct_base_name(sid));
                        return self.try_call_user(ctx, &method, &[(**base).clone(), (**idx).clone()])?
                            .ok_or_else(|| format!("{n} has no matching subscript operator"));
                    }
                }
                let constant = matches!(&**base, Expr::Ident(n)
                    if self.lookup_local(ctx, n).is_none() && self.global_const_map.contains_key(n));
                if constant {
                    // Copy to a variable so the index may be computed at run time.
                    let v = self.eval(ctx, base)?;
                    let (id, ty) = self.as_rvalue(ctx, v)?;
                    let ptr = self.add_anon_local(ctx, &ty)?;
                    self.store(ctx, ptr, id);
                    let i = self.eval_index(ctx, idx)?;
                    let ip = self.index_place(ctx, Place::Ptr { ptr, ty, sc: SC_FUNCTION }, i)?;
                    self.load_place(ctx, &ip)
                } else if Self::is_place_expr(base) {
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
            Expr::Comma(items) => {
                let mut last = Val::Void;
                for item in items {
                    last = self.eval(ctx, item)?;
                }
                Ok(last)
            }
            Expr::TemplateCall(name, types, args) => self
                .try_call_template_user(ctx, name, types, args)?
                .ok_or_else(|| format!("no matching template `{name}`")),
            Expr::InitList(_) => Err("initializer list requires a target type".into()),
        }
    }

    fn eval_place(&mut self, ctx: &mut FnCtx, e: &Expr) -> Result<Place, String> {
        match e {
            Expr::Ident(name) => {
                if let Some(l) = self.lookup_local(ctx, name) {
                    if matches!(l.ty, Ty::Ptr(_, SC_FUNCTION)) {
                        return Err("cannot rebind a thread pointer in logical addressing".into());
                    }
                    return Ok(Place::Ptr {
                        ptr: l.ptr,
                        ty: l.ty,
                        sc: l.sc,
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
                if let Expr::Ident(root) = base.as_ref() {
                    if self.lookup_local(ctx,root).is_none() {
                        if let Some(Val::Buf(br)) = ctx.names.get(&format!("{root}.{name}")) {
                            return Ok(Place::Buf(br.clone()));
                        }
                    }
                }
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
            Expr::Cast(Ty::Ptr(..), ..) | Expr::Binary(BinOp::Add | BinOp::Sub, _, _) => match self.eval(ctx, e)? {
                Val::Buf(br) => Ok(Place::Buf(br)),
                _ => Err("expression is not an lvalue".into()),
            },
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
            Place::Swizzle { base, comps, ty } => {
                let (elem, len) = match ty.as_vector() {
                    Some((e, n, _)) => (e.clone(), n),
                    None => return Err(format!("cannot access member `{name}` of a scalar")),
                };
                let comps: Vec<u32> = swizzle_comps(name, len)?.iter().map(|&c| comps[c as usize]).collect();
                let ty = if comps.len() == 1 { elem } else { Ty::Vector(Box::new(elem), comps.len() as u32) };
                Ok(Place::Swizzle { base, comps, ty })
            }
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
                Ty::Ptr(e, space @ (SC_STORAGE_BUFFER | SC_WORKGROUP)) => {
                    let value = self.load(ctx, ptr, &ty)?;
                    let br = BufferRef { ptr: value, elem: (**e).clone(), sc: *space, raw: true, is_array: true };
                    self.index_place(ctx, Place::Buf(br), idx)
                }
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
            UnOp::Plus => {
                let v = self.eval(ctx, inner)?;
                Ok(self.operator_call(ctx, "+", &[(inner, &v)])?.unwrap_or(v))
            }
            UnOp::Neg => {
                let v = self.eval(ctx, inner)?;
                if let Some(result) = self.operator_call(ctx, "-", &[(inner, &v)])? { return Ok(result); }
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
                if let Some(result) = self.operator_call(ctx, "!", &[(inner, &v)])? { return Ok(result); }
                let (id, ty) = self.as_rvalue(ctx, v)?;
                // `!` on a boolean vector is component-wise.
                let (id, ty) = match ty {
                    Ty::Vector(ref elem, _) if **elem == Ty::Bool => (id, ty),
                    _ => (self.to_bool(ctx, id, &ty)?, Ty::Bool),
                };
                let tid = self.ty_id(&ty)?;
                let out = self.id();
                self.emit(ctx, 168, &[tid, out, id]);
                Ok(Val::R(out, ty))
            }
            UnOp::BitNot => {
                let v = self.eval(ctx, inner)?;
                if let Some(result) = self.operator_call(ctx, "~", &[(inner, &v)])? { return Ok(result); }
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
                let p = self.eval_place(ctx, &Expr::Unary(UnOp::Deref, Box::new(inner.clone())))?;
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
                if matches!(pty, Ty::Ptr(..)) {
                    let bop = if matches!(op, UnOp::PreInc | UnOp::PostInc) { BinOp::Add } else { BinOp::Sub };
                    let delta = Val::R(self.const_i32(1)?, Ty::Int(32, true));
                    return self.update_pointer(ctx, &p, bop, delta, matches!(op, UnOp::PostInc | UnOp::PostDec));
                }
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
        if matches!(op, BinOp::Add) {
            if let Val::Buf(br) = &r {
                if br.is_array { return self.offset_pointer(ctx, br.clone(), op, l); }
            }
        }
        if matches!(op, BinOp::Add | BinOp::Sub) {
            if let Val::Buf(br) = &l {
                if br.is_array {
                    return self.offset_pointer(ctx, br.clone(), op, r);
                }
            }
        }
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

