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
            "signbit" => {
                Self::arity(name, args, 1)?;
                let (id, ty) = self.eval_arg_r(ctx, args, 0)?;
                let (bits, result) = match &ty {
                    Ty::Float(32) => (uint.clone(), Ty::Bool),
                    Ty::Vector(e, n) if **e == f32_ty => (
                        Ty::Vector(Box::new(uint.clone()), *n),
                        Ty::Vector(Box::new(Ty::Bool), *n),
                    ),
                    _ => return Err("`signbit` requires a float argument".into()),
                };
                let raw = self.bitcast_as(ctx, id, &bits)?;
                // The sign bit is set exactly when the signed view is negative.
                let signed = match &bits {
                    Ty::Vector(_, n) => Ty::Vector(Box::new(Ty::Int(32, true)), *n),
                    _ => Ty::Int(32, true),
                };
                let raw = self.bitcast_as(ctx, raw, &signed)?;
                let zero = match &signed {
                    Ty::Vector(e, _) => {
                        let z = self.const_bits(e, 0)?;
                        self.splat(ctx, z, &signed)?
                    }
                    _ => self.const_bits(&signed, 0)?,
                };
                let tid = self.ty_id(&result)?;
                let out = self.id();
                self.emit(ctx, 177, &[tid, out, raw, zero]); // OpSLessThan
                Ok(Some(Val::R(out, result)))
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
            "rotate" => {
                Self::arity(name, args, 2)?;
                let (ids, ty) = self.common_args(ctx, args, 2)?;
                if !matches!(scalar_elem(&ty), Some(Ty::Int(32, _))) {
                    return Err("`rotate` supports 32-bit integers only".into());
                }
                for (i, id) in ids.iter().enumerate() {
                    ctx.names.insert(format!("__a{i}"), Val::R(*id, ty.clone()));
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
                let expr = parse_snippet(&body)?;
                self.eval(ctx, &expr).map(Some)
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
                let Some(Ty::Int(32, signed)) = scalar_elem(&ty).cloned() else {
                    return Err(format!("`{name}` supports 32-bit integers only"));
                };
                if signed && matches!(name, "addsat" | "subsat") {
                    return Err(format!("signed `{name}` is not supported"));
                }
                for (i, id) in ids.iter().enumerate() {
                    ctx.names.insert(format!("__a{i}"), Val::R(*id, ty.clone()));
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
                    "addsat" => "__a0 + min(__a1, ~__a0)".into(),
                    "subsat" => "__a0 - min(__a0, __a1)".into(),
                    "mul24" => "__a0 * __a1".into(),
                    _ => "__a0 * __a1 + __a2".into(),
                };
                let expr = parse_snippet(&body)?;
                self.eval(ctx, &expr).map(Some)
            }
            _ => Ok(None),
        }
    }
}
