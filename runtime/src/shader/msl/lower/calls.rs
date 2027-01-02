impl Compiler {
    /// Non-zero test used wherever C++ converts a scalar to `bool`.
    fn to_bool(&mut self, ctx: &mut FnCtx, id: u32, ty: &Ty) -> Result<u32, String> {
        let opcode = match ty {
            Ty::Bool => return Ok(id),
            Ty::Int(..) => 171,  // OpINotEqual
            Ty::Float(_) => 183, // OpFUnordNotEqual
            other => return Err(format!("cannot convert {other:?} to bool")),
        };
        let zero = self.const_bits(ty, 0)?;
        let tid = self.ty_id(&Ty::Bool)?;
        let out = self.id();
        self.emit(ctx, opcode, &[tid, out, id, zero]);
        Ok(out)
    }

    fn variable_pointer_ty(&mut self, elem: &Ty, sc: u32) -> Result<Ty, String> {
        let ty = Ty::Ptr(Box::new(elem.clone()), sc);
        let tid = self.ty_id(&ty)?;
        if sc == SC_STORAGE_BUFFER {
            self.capability(4441); // VariablePointersStorageBuffer
            let (size, align) = ty_size_align(elem, &self.structs, Layout::Std430)?;
            self.ensure_array_stride(tid, array_stride_for(size, align, Layout::Std430));
        } else {
            self.capability(4442); // VariablePointers
        }
        Ok(ty)
    }

    /// SPIR-V type used to pass `p` to a user function.
    fn param_abi(&mut self, p: &Param) -> Result<Ty, String> {
        let Ty::Ptr(inner, sc) = &p.ty else {
            return Ok(p.ty.clone());
        };
        match *sc {
            SC_STORAGE_BUFFER => {
                let laid = self.layout_ty(inner, Layout::Std430)?;
                self.variable_pointer_ty(&laid, SC_STORAGE_BUFFER)
            }
            SC_WORKGROUP => self.variable_pointer_ty(inner, SC_WORKGROUP),
            // `constant T&` is read-only and can be passed by value.
            SC_UNIFORM if p.is_ref => self.layout_ty(inner, Layout::Std140),
            // Preserve pointer semantics for constant-address-space pointers.
            // SPIR-V requires VariablePointers for this function parameter ABI.
            SC_UNIFORM => {
                let laid = self.layout_ty(inner, Layout::Std140)?;
                self.variable_pointer_ty(&laid, SC_UNIFORM)
            }
            _ => Ok(p.ty.clone()),
        }
    }

    /// `None` when `p` is an ordinary value parameter.
    fn indirect_arg_matches(&mut self, val: &Val, p: &Param) -> Result<Option<bool>, String> {
        let Ty::Ptr(_, sc) = &p.ty else {
            return Ok(None);
        };
        if *sc == SC_FUNCTION && !p.is_ref {
            return Ok(None);
        }
        let want = match self.param_abi(p)? {
            Ty::Ptr(e, _) => *e,
            other => other,
        };
        let have = match val {
            Val::Buf(br) => br.elem.clone(),
            Val::R(_, Ty::Ptr(e, _)) => (**e).clone(),
            Val::R(_, t) => t.clone(),
            _ => return Ok(Some(false)),
        };
        // `this` may come from a buffer, whose struct has its own layout type.
        if p.name == "this" {
            if let (Ty::Struct(a), Ty::Struct(b)) = (&have, &want) {
                return Ok(Some(self.struct_base_name(*a) == self.struct_base_name(*b)));
            }
        }
        Ok(Some(have == want))
    }

    /// Produce the operand for a reference or pointer parameter.
    fn pass_indirect(
        &mut self,
        ctx: &mut FnCtx,
        p: &Param,
        v: &Val,
        arg: &Expr,
        read_only: bool,
        copy_back: &mut Vec<(Place, u32, Ty)>,
    ) -> Result<Option<u32>, String> {
        let Ty::Ptr(inner, sc) = &p.ty else {
            return Ok(None);
        };
        let (inner, sc) = ((**inner).clone(), *sc);
        if sc == SC_FUNCTION {
            if !p.is_ref {
                return Ok(None);
            }
            // Copy-in / copy-out, valid for any lvalue including members and elements.
            let place = if read_only { None } else { self.eval_place(ctx, arg).ok() };
            let value = match &place {
                Some(pl) => self.load_place(ctx, pl)?,
                None => v.clone(),
            };
            let (id, ty) = self.as_rvalue(ctx, value)?;
            let id = self.coerce(ctx, id, &ty, &inner)?;
            let tmp = self.add_anon_local(ctx, &inner)?;
            self.store(ctx, tmp, id);
            if let Some(pl) = place {
                let uniform = match &pl {
                    Place::Ptr { sc, .. } => *sc == SC_UNIFORM || *sc == SC_INPUT,
                    Place::Buf(br) => br.sc == SC_UNIFORM,
                    Place::Swizzle { .. } => false,
                };
                if !read_only && !uniform {
                    copy_back.push((pl, tmp, inner));
                }
            }
            return Ok(Some(tmp));
        }
        if sc == SC_UNIFORM {
            if let (false, Val::Buf(br)) = (p.is_ref, v) {
                let Ty::Ptr(elem, _) = self.param_abi(p)? else {
                    return Err("internal: expected a constant pointer parameter".into());
                };
                if br.sc == sc && br.elem == *elem {
                    return Ok(Some(self.buf_elem_ptr(ctx, br, &[], &elem)?));
                }
                return Err(format!(
                    "argument for `{}` is in the wrong address space or has the wrong type",
                    p.name
                ));
            }
            let (id, ty) = self.as_rvalue(ctx, v.clone())?;
            let want = self.param_abi(p)?;
            return Ok(Some(self.coerce(ctx, id, &ty, &want)?));
        }
        let want = self.param_abi(p)?;
        let Ty::Ptr(elem, _) = &want else {
            return Err("internal: expected a pointer parameter".into());
        };
        let mismatch = || format!("argument for `{}` is in the wrong address space or has the wrong type", p.name);
        if p.is_ref {
            return match self.eval_place(ctx, arg)? {
                Place::Ptr { ptr, ty, sc: have } if have == sc && ty == **elem => Ok(Some(ptr)),
                Place::Buf(br) if br.sc == sc && br.elem == **elem => {
                    Ok(Some(self.buf_elem_ptr(ctx, &br, &[], elem)?))
                }
                _ => Err(mismatch()),
            };
        }
        match v {
            Val::Buf(br) if br.sc == sc && br.elem == **elem => Ok(Some(self.buf_elem_ptr(ctx, br, &[], elem)?)),
            Val::R(id, ty) if *ty == want => Ok(Some(*id)),
            _ => Err(mismatch()),
        }
    }

    /// Bind a reference or pointer parameter inside the callee.
    fn bind_indirect_param(&mut self, ctx: &mut FnCtx, p: &Param, abi: &Ty, pid: u32) -> Result<bool, String> {
        let Ty::Ptr(elem, sc) = abi else {
            return Ok(false);
        };
        if p.is_ref {
            let local = Local { ptr: pid, ty: (**elem).clone(), sc: *sc };
            ctx.scopes.last_mut().expect("scope stack").insert(p.name.clone(), local);
        } else if *sc == SC_STORAGE_BUFFER || *sc == SC_WORKGROUP || *sc == SC_UNIFORM {
            let br = BufferRef { ptr: pid, elem: (**elem).clone(), is_array: true, sc: *sc, raw: true };
            ctx.names.insert(p.name.clone(), Val::Buf(br));
        } else {
            return Ok(false);
        }
        Ok(true)
    }

    fn pointer_value(&mut self, ctx: &mut FnCtx, value: Val, expected: Option<&Ty>) -> Result<(u32, Ty), String> {
        let (ptr, elem, sc) = match value {
            Val::Buf(br) if br.is_array => (self.buf_elem_ptr(ctx, &br, &[], &br.elem)?, br.elem, br.sc),
            Val::R(id, Ty::Ptr(inner, sc)) => (id, *inner, sc),
            _ => return Err("pointer initializer requires a pointer".into()),
        };
        if !matches!(sc, SC_STORAGE_BUFFER | SC_WORKGROUP | SC_FUNCTION) {
            return Err("unsupported local pointer address space".into());
        }
        let ty = if sc == SC_FUNCTION { Ty::Ptr(Box::new(elem), sc) }
                 else { self.variable_pointer_ty(&elem, sc)? };
        if expected.is_some_and(|target| *target != ty) {
            return Err("incompatible pointer initializer".into());
        }
        Ok((ptr, ty))
    }

    fn bind_pointer(&mut self, ctx: &mut FnCtx, name: &str, ptr: u32, ty: Ty) -> Result<(), String> {
        if matches!(ty, Ty::Ptr(_, SC_FUNCTION)) {
            // Logical addressing cannot put a Function pointer in OpVariable.
            let scope = ctx.scopes.last_mut().ok_or("missing alias scope")?;
            scope.insert(name.into(), Local { ptr, ty, sc: SC_FUNCTION });
        } else {
            let slot = self.add_local(ctx, name, &ty)?;
            self.store(ctx, slot, ptr);
        }
        Ok(())
    }

    fn update_pointer(&mut self, ctx: &mut FnCtx, place: &Place, op: BinOp, delta: Val, post: bool) -> Result<Val, String> {
        let ty = place_type(place).clone();
        let Ty::Ptr(elem, sc @ (SC_STORAGE_BUFFER | SC_WORKGROUP)) = &ty else {
            return Err("pointer arithmetic requires device or threadgroup storage".into());
        };
        let Val::R(ptr, _) = self.load_place(ctx, place)? else {
            return Err("pointer update requires a local pointer variable".into());
        };
        let before = BufferRef { ptr, elem: (**elem).clone(), sc: *sc, is_array: true, raw: true };
        let after = self.offset_pointer(ctx, before.clone(), op, delta)?;
        let (id, _) = self.pointer_value(ctx, after.clone(), Some(&ty))?;
        self.store_place(ctx, place, id, &ty)?;
        Ok(if post { Val::Buf(before) } else { after })
    }

    fn offset_pointer(&mut self, ctx: &mut FnCtx, br: BufferRef, op: BinOp, r: Val) -> Result<Val, String> {
        let (mut idx, ty) = self.as_rvalue(ctx, r)?;
        if !matches!(ty, Ty::Int(..)) {
            return Err("pointer offset must be an integer".into());
        }
        if matches!(op, BinOp::Sub) {
            let tid = self.ty_id(&ty)?;
            let out = self.id();
            self.emit(ctx, 126, &[tid, out, idx]); // OpSNegate
            idx = out;
        }
        self.variable_pointer_ty(&br.elem, br.sc)?;
        let ptr = self.buf_elem_ptr(ctx, &br, &[idx], &br.elem.clone())?;
        Ok(Val::Buf(BufferRef { ptr, raw: true, ..br }))
    }

    fn struct_base_name(&self, sid: u32) -> String {
        self.structs
            .get(sid as usize)
            .map(|s| s.name.trim_end_matches("_layout").to_string())
            .unwrap_or_default()
    }

    fn has_function(&self, name: &str) -> bool {
        self.funcs.iter().any(|f| f.name == name)
    }

    /// A bare call inside a member function may name another member.
    fn sibling_method(&self, ctx: &FnCtx, name: &str) -> Option<String> {
        let this = self.lookup_local(ctx, "this")?;
        let Ty::Struct(sid) = this.ty else { return None };
        let full = format!("{}::{name}", self.struct_base_name(sid));
        self.has_function(&full).then_some(full)
    }

    fn method_of(&mut self, ctx: &mut FnCtx, base: &Expr, name: &str) -> Result<Option<String>, String> {
        if !self.funcs.iter().any(|f| f.name.ends_with(&format!("::{name}"))) {
            return Ok(None);
        }
        let sid = match self.eval(ctx, base)? {
            Val::R(_, Ty::Struct(sid)) => sid,
            Val::Buf(BufferRef { elem: Ty::Struct(sid), .. }) => sid,
            _ => return Ok(None),
        };
        let full = format!("{}::{name}", self.struct_base_name(sid));
        Ok(self.has_function(&full).then_some(full))
    }

    /// Make the fields of `this` visible as names inside a member function.
    fn bind_fields(&mut self, ctx: &mut FnCtx, f: &FnDef) -> Result<(), String> {
        let Some(p) = f.params.first().filter(|p| p.name == "this") else {
            return Ok(());
        };
        let Ty::Ptr(inner, _) = &p.ty else { return Ok(()) };
        let Ty::Struct(sid) = **inner else { return Ok(()) };
        let this = self.lookup_local(ctx, "this").ok_or("internal: missing `this`")?;
        let fields = self.structs[sid as usize].fields.clone();
        for (i, field) in fields.iter().enumerate() {
            let shadowed = f.params.iter().any(|p| p.name == field.name);
            if shadowed {
                continue;
            }
            let index = self.const_u32(i as u32)?;
            let ptr = self.access_chain(ctx, this.ptr, SC_FUNCTION, &field.ty, &[index])?;
            let local = Local { ptr, ty: field.ty.clone(), sc: SC_FUNCTION };
            ctx.scopes.last_mut().expect("scope stack").insert(field.name.clone(), local);
        }
        Ok(())
    }

    /// Library functions expressible through the core intrinsics.
    fn library_call(&mut self, ctx: &mut FnCtx, name: &str, args: &[Expr]) -> Result<Option<Val>, String> {
        let (arity, body) = match name {
            "log10" => (1, "log2(__a0) * 0.30102999566f"),
            "exp10" => (1, "exp2(__a0 * 3.32192809489f)"),
            "sinpi" => (1, "sin(__a0 * 3.14159265359f)"),
            "cospi" => (1, "cos(__a0 * 3.14159265359f)"),
            "tanpi" => (1, "tan(__a0 * 3.14159265359f)"),
            "asinpi" => (1, "asin(__a0) * 0.3183098861837907f"),
            "acospi" => (1, "acos(__a0) * 0.3183098861837907f"),
            "atanpi" => (1, "atan(__a0) * 0.3183098861837907f"),
            "atan2pi" => (2, "atan2(__a0, __a1) * 0.3183098861837907f"),
            "length_squared" => (1, "dot(__a0, __a0)"),
            "distance_squared" => (2, "dot(__a0 - __a1, __a0 - __a1)"),
            "powr" => (2, "pow(__a0, __a1)"),
            "fdim" => (2, "max(__a0 - __a1, __a0 - __a0)"),
            "max3" => (3, "max(__a0, max(__a1, __a2))"),
            "min3" => (3, "min(__a0, min(__a1, __a2))"),
            "median3" => (3, "max(min(__a0, __a1), min(max(__a0, __a1), __a2))"),
            _ => return Ok(None),
        };
        Self::arity(name, args, arity)?;
        // Evaluate each argument once, even if the expansion repeats it.
        let mut values = Vec::new();
        for a in args {
            let v = self.eval(ctx, a)?;
            let (id, ty) = self.as_rvalue(ctx, v)?;
            values.push(Val::R(id, ty));
        }
        self.expand_library_expr(ctx, body, values)
    }

    fn expand_library_expr(&mut self, ctx: &mut FnCtx, body: &str, values: Vec<Val>) -> Result<Option<Val>, String> {
        let expr = parse_snippet(body)?;
        let mut saved = Vec::new();
        for (i, v) in values.into_iter().enumerate() {
            let key = format!("__a{i}");
            let old = ctx.names.insert(key.clone(), v);
            saved.push((key, old));
        }
        let result = self.eval(ctx, &expr);
        for (key, old) in saved {
            if let Some(value) = old {
                ctx.names.insert(key, value);
            } else {
                ctx.names.remove(&key);
            }
        }
        result.map(Some)
    }

    /// `[[function_constant(n)]]` becomes a specialization constant with SpecId `n`.
    fn function_constant(&mut self, name: &str) -> Result<Option<Val>, String> {
        let Some(g) = self.globals.iter().find(|g| {
            g.name == name && g.attrs.iter().any(|a| a.name == "function_constant")
        }) else {
            return Ok(None);
        };
        let ty = g.ty.clone();
        let index = g
            .attrs
            .iter()
            .find(|a| a.name == "function_constant")
            .and_then(|a| match a.args.first() {
                Some(AttrArg::Num(n)) => Some(*n),
                _ => None,
            })
            .ok_or_else(|| format!("function constant `{name}` needs a numeric index"))?;
        if let Some(&id) = self.spec_constants.get(name) {
            return Ok(Some(Val::R(id, ty)));
        }
        let tid = self.ty_id(&ty)?;
        let id = self.id();
        match ty {
            Ty::Bool => {
                let op = if self.spec_defaults.get(&index) == Some(&1) { 48 } else { 49 };
                self.decls.extend([hdr(op, 3), tid, id]);
            }
            Ty::Int(32, _) | Ty::Float(32) => {
                let bits = self.spec_defaults.get(&index).copied().unwrap_or(0);
                self.decls.extend([hdr(50, 4), tid, id, bits]);
            }
            _ => return Err(format!("function constant `{name}` has an unsupported type")),
        }
        self.decorate(id, 1, &[index]); // SpecId
        self.spec_constants.insert(name.to_string(), id);
        Ok(Some(Val::R(id, ty)))
    }
}
