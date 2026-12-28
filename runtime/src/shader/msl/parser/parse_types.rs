impl Parser {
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

}
