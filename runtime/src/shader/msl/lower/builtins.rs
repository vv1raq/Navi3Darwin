impl Compiler {
    /// Pack/unpack, out-parameter math and bit helpers. `None` if `name` is
    /// not one of them.
    fn extra_builtin(&mut self, ctx: &mut FnCtx, name: &str, args: &[Expr]) -> Result<Option<Val>, String> {
        let f32_ty = Ty::Float(32);
        let uint = Ty::Int(32, false);
        let vec = |n| Ty::Vector(Box::new(Ty::Float(32)), n);

        // (GLSL.std.450 number, operand type, result type)
        let packing = match name {
            "pack_float_to_snorm4x8" => Some((54, vec(4), uint.clone())),
            "pack_float_to_unorm4x8" => Some((55, vec(4), uint.clone())),
            "pack_float_to_snorm2x16" => Some((56, vec(2), uint.clone())),
            "pack_float_to_unorm2x16" => Some((57, vec(2), uint.clone())),
            "unpack_snorm2x16_to_float" => Some((60, uint.clone(), vec(2))),
            "unpack_unorm2x16_to_float" => Some((61, uint.clone(), vec(2))),
            "unpack_snorm4x8_to_float" => Some((63, uint.clone(), vec(4))),
            "unpack_unorm4x8_to_float" => Some((64, uint.clone(), vec(4))),
            _ => None,
        };
        if let Some((number, from, to)) = packing {
            Self::arity(name, args, 1)?;
            let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
            let id = self.coerce(ctx, id, &ty, &from)?;
            let out = self.glsl_inst(ctx, number, &to, &[id])?;
            return Ok(Some(Val::R(out, to)));
        }

        match name {
            "signbit" | "isnormal" | "copysign" | "isequal" | "isnotequal"
            | "isless" | "islessequal" | "isgreater" | "isgreaterequal"
            | "islessgreater" | "isordered" | "isunordered" => {
                let count = if matches!(name, "signbit" | "isnormal") { 1 } else { 2 };
                Self::arity(name, args, count)?;
                let (ids, ty) = self.common_args(ctx, args, count)?;
                if matches!(ty, Ty::Matrix(..) | Ty::PackedMatrix(..)) {
                    return Err(format!("{name} requires a scalar or vector"));
                }
                let width = match scalar_elem(&ty) {
                    Some(Ty::Float(w)) => *w,
                    _ => return Err(format!("{name} requires floating-point operands")),
                };
                let shape = |elem| match &ty {
                    Ty::Vector(_, n) | Ty::PackedVector(_, n) => Ty::Vector(Box::new(elem), *n),
                    _ => elem,
                };
                let pred = shape(Ty::Bool);
                let bool_id = self.ty_id(&pred)?;
                let binary = |this: &mut Self, ctx: &mut FnCtx, op, tid, a, b| {
                    let result = this.id();
                    this.emit(ctx, op, &[tid, result, a, b]);
                    result
                };
                let x = ids[0];
                if matches!(name, "isordered" | "isunordered") {
                    let a = self.id();
                    let b = self.id();
                    self.emit(ctx, 156, &[bool_id, a, x]);
                    self.emit(ctx, 156, &[bool_id, b, ids[1]]);
                    let either = binary(self, ctx, 166, bool_id, a, b);
                    if name == "isunordered" { return Ok(Some(Val::R(either, pred))); }
                    let out = self.id();
                    self.emit(ctx, 168, &[bool_id, out, either]);
                    return Ok(Some(Val::R(out, pred)));
                }
                let op = match name {
                    "isequal" => 180, "isnotequal" => 183, "islessgreater" => 182,
                    "isless" => 184, "isgreater" => 186,
                    "islessequal" => 188, "isgreaterequal" => 190,
                    _ => 0,
                };
                if op != 0 {
                    let out = binary(self, ctx, op, bool_id, x, ids[1]);
                    return Ok(Some(Val::R(out, pred)));
                }

                // Preserve NaN payloads and signed zero by manipulating IEEE bits.
                let elem = Ty::Int(width, false);
                let bits = shape(elem.clone());
                let tid = self.ty_id(&bits)?;
                let mask = |this: &mut Self, ctx: &mut FnCtx, value| -> Result<u32, String> {
                    let scalar = this.const_bits(&elem, value)?;
                    if bits == elem { Ok(scalar) } else { this.splat(ctx, scalar, &bits) }
                };
                let raw = self.bitcast_as(ctx, x, &bits)?;
                let sign = 1u64 << (width - 1);
                if name == "isnormal" {
                    let exp = match width {
                        16 => 0x7c00, 32 => 0x7f800000, 64 => 0x7ff0000000000000,
                        _ => return Err("unsupported exponent width".into()),
                    };
                    let all = mask(self, ctx, exp)?;
                    let zero = mask(self, ctx, 0)?;
                    let field = binary(self, ctx, 199, tid, raw, all);
                    let nonzero = binary(self, ctx, 171, bool_id, field, zero);
                    let finite = binary(self, ctx, 171, bool_id, field, all);
                    let out = binary(self, ctx, 167, bool_id, nonzero, finite);
                    return Ok(Some(Val::R(out, pred)));
                }
                let high = mask(self, ctx, sign)?;
                if name == "signbit" {
                    let out = binary(self, ctx, 174, bool_id, raw, high);
                    return Ok(Some(Val::R(out, pred)));
                }
                let low = mask(self, ctx, sign - 1)?;
                let y = self.bitcast_as(ctx, ids[1], &bits)?;
                let magnitude = binary(self, ctx, 199, tid, raw, low);
                let polarity = binary(self, ctx, 199, tid, y, high);
                let out = binary(self, ctx, 197, tid, magnitude, polarity);
                Ok(Some(Val::R(self.bitcast_as(ctx, out, &ty)?, ty)))
            }
            "ldexp" => {
                Self::arity(name, args, 2)?;
                let (x, xty) = self.eval_arg_r(ctx, args, 0)?;
                let (e, ety) = self.eval_arg_r(ctx, args, 1)?;
                let want = match &xty {
                    Ty::Float(32) => Ty::Int(32, true),
                    Ty::Vector(el, n) if **el == f32_ty => Ty::Vector(Box::new(Ty::Int(32, true)), *n),
                    _ => return Err("`ldexp` requires a float argument".into()),
                };
                let e = self.coerce(ctx, e, &ety, &want)?;
                let out = self.glsl_inst(ctx, 53, &xty, &[x, e])?;
                Ok(Some(Val::R(out, xty)))
            }
            "modf" | "frexp" | "sincos" => {
                Self::arity(name, args, 2)?;
                let (x, ty) = self.eval_arg_r(ctx, args, 0)?;
                let int_ty = match &ty {
                    Ty::Float(32) => Ty::Int(32, true),
                    Ty::Vector(el, n) if **el == f32_ty => Ty::Vector(Box::new(Ty::Int(32, true)), *n),
                    _ => return Err(format!("`{name}` requires a float argument")),
                };
                let place = self.eval_place(ctx, &args[1])?;
                let (result, second, second_ty) = match name {
                    "sincos" => (
                        self.glsl_inst(ctx, 13, &ty, &[x])?, // Sin
                        self.glsl_inst(ctx, 14, &ty, &[x])?, // Cos
                        ty.clone(),
                    ),
                    _ => {
                        // Modf and Frexp write their second result through a pointer.
                        let (number, out_ty) = if name == "modf" {
                            (35, ty.clone())
                        } else {
                            (51, int_ty)
                        };
                        let tmp = self.add_anon_local(ctx, &out_ty)?;
                        let result = self.glsl_inst(ctx, number, &ty, &[x, tmp])?;
                        let second = self.load(ctx, tmp, &out_ty)?;
                        (result, second, out_ty)
                    }
                };
                self.store_place(ctx, &place, second, &second_ty)?;
                Ok(Some(Val::R(result, ty)))
            }
            "mulhi" | "madhi" => {
                let count = if name == "madhi" { 3 } else { 2 };
                Self::arity(name, args, count)?;
                let (ids, ty) = self.common_args(ctx, args, count)?;
                let Some(Ty::Int(_, signed)) = scalar_elem(&ty) else {
                    return Err(format!("{name} requires integers"));
                };
                let op = if *signed { 152 } else { 151 };
                let tid = self.ty_id(&ty)?;
                // OpSMulExtended / OpUMulExtended return {low, high}.
                let pair = self.id();
                self.decls.extend([hdr(30, 4), pair, tid, tid]);
                let product = self.id();
                self.emit(ctx, op, &[pair, product, ids[0], ids[1]]);
                let high = self.id();
                self.emit(ctx, 81, &[tid, high, product, 1]);
                if name == "mulhi" { return Ok(Some(Val::R(high, ty))); }
                let sum = self.id();
                self.emit(ctx, 128, &[tid, sum, high, ids[2]]);
                Ok(Some(Val::R(sum, ty)))
            }
            "rotate" => {
                Self::arity(name, args, 2)?;
                let (ids, ty) = self.common_args(ctx, args, 2)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Int(32, _))) {
                    return Err("`rotate` supports 32-bit integers only".into());
                }
                // Unsigned shifts; masking keeps a zero rotation defined.
                let u = match &ty {
                    Ty::Vector(_, n) => format!("uint{n}"),
                    _ => "uint".to_string(),
                };
                let back = match &ty {
                    Ty::Vector(e, n) if matches!(**e, Ty::Int(_, true)) => format!("int{n}"),
                    Ty::Int(_, true) => "int".to_string(),
                    _ => u.clone(),
                };
                let body = format!(
                    "{back}(({u}(__a0) << ({u}(__a1) & 31u)) | ({u}(__a0) >> ((32u - ({u}(__a1) & 31u)) & 31u)))"
                );
                let values = ids.into_iter().map(|id| Val::R(id, ty.clone())).collect();
                self.expand_library_expr(ctx, &body, values)
            }
            "extract_bits" | "insert_bits" => {
                let insert = name == "insert_bits";
                Self::arity(name, args, if insert { 4 } else { 3 })?;
                let values = if insert { 2 } else { 1 };
                let (ids, ty) = self.common_args(ctx, args, values)?;
                let Some(Ty::Int(32, signed)) = scalar_elem(&ty).cloned() else {
                    return Err(format!("`{name}` supports 32-bit integers only"));
                };
                let mut operands = ids;
                for i in values..values + 2 {
                    let (id, from) = self.eval_arg_r(ctx, args, i)?;
                    operands.push(self.coerce(ctx, id, &from, &uint)?);
                }
                let opcode = if insert { 201 } else if signed { 202 } else { 203 };
                let tid = self.ty_id(&ty)?;
                let out = self.id();
                let mut words = vec![tid, out];
                words.extend(operands);
                self.emit(ctx, opcode, &words);
                Ok(Some(Val::R(out, ty)))
            }
            "absdiff" | "hadd" | "rhadd" | "addsat" | "subsat" | "mul24" | "mad24" => {
                let n = if name == "mad24" { 3 } else { 2 };
                Self::arity(name, args, n)?;
                let (ids, ty) = self.common_args(ctx, args, n)?;
                let Some(Ty::Int(width, signed)) = scalar_elem(&ty).cloned() else {
                    return Err(format!("{name} requires integers"));
                };
                if matches!(name, "addsat" | "subsat") {
                    let tid = self.ty_id(&ty)?;
                    let pred = match &ty {
                        Ty::Vector(_, n) | Ty::PackedVector(_, n) => Ty::Vector(Box::new(Ty::Bool), *n),
                        _ => Ty::Bool,
                    };
                    let bid = self.ty_id(&pred)?;
                    let mut constant = |v| {
                        let id = self.const_bits(&Ty::Int(width, signed), v)?;
                        if matches!(ty, Ty::Int(..)) { Ok(id) } else { self.splat(ctx, id, &ty) }
                    };
                    let zero = constant(0)?;
                    let (a, b) = (ids[0], ids[1]);
                    let sub = name == "subsat";
                    let high = 1u64 << (width - 1);
                    let min = if signed { constant((0u64).wrapping_sub(high))? } else { zero };
                    let max = constant(if signed { high - 1 } else { high | (high - 1) })?;
                    let result = self.id();
                    self.emit(ctx, if sub { 130 } else { 128 }, &[tid, result, a, b]);
                    if !signed {
                        let overflow = self.id();
                        let out = self.id();
                        let (left, right, limit) = if sub { (a, b, min) } else { (result, a, max) };
                        self.emit(ctx, 176, &[bid, overflow, left, right]);
                        self.emit(ctx, 169, &[tid, out, overflow, limit, result]);
                        return Ok(Some(Val::R(out, ty)));
                    }
                    // Addition overflows when both signs differ from the sum.
                    // Subtraction requires opposite input signs and a sign change.
                    let lhs = self.id();
                    let rhs = self.id();
                    let flags = self.id();
                    self.emit(ctx, 198, &[tid, lhs, a, result]);
                    self.emit(ctx, 198, &[tid, rhs, b, if sub { a } else { result }]);
                    self.emit(ctx, 199, &[tid, flags, lhs, rhs]);
                    let overflow = self.id();
                    let negative = self.id();
                    self.emit(ctx, 177, &[bid, overflow, flags, zero]);
                    self.emit(ctx, 177, &[bid, negative, a, zero]);
                    let limit = self.id();
                    let out = self.id();
                    self.emit(ctx, 169, &[tid, limit, negative, min, max]);
                    self.emit(ctx, 169, &[tid, out, overflow, limit, result]);
                    return Ok(Some(Val::R(out, ty)));
                }
                if width != 32 {
                    return Err(format!("{name} requires 32-bit integers"));
                }
                let unsigned = match &ty {
                    Ty::Vector(_, n) => format!("uint{n}"),
                    _ => "uint".to_string(),
                };
                let body = match name {
                    // The difference of two ints can exceed INT_MAX.
                    "absdiff" => format!("{unsigned}(max(__a0, __a1)) - {unsigned}(min(__a0, __a1))"),
                    "hadd" => "(__a0 >> 1) + (__a1 >> 1) + (__a0 & __a1 & 1)".into(),
                    "rhadd" => "(__a0 >> 1) + (__a1 >> 1) + ((__a0 | __a1) & 1)".into(),
                    "mul24" => "__a0 * __a1".into(),
                    _ => "__a0 * __a1 + __a2".into(),
                };
                let values = ids.into_iter().map(|id| Val::R(id, ty.clone())).collect();
                self.expand_library_expr(ctx, &body, values)
            }
            _ => Ok(None),
        }
    }
}
