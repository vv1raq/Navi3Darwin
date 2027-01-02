impl Compiler {
    fn struct_field_at(&self, sid: u32, idx: usize) -> Result<Ty, String> {
        self.structs
            .get(sid as usize)
            .and_then(|s| s.fields.get(idx))
            .map(|f| f.ty.clone())
            .ok_or_else(|| format!("internal: bad struct field {sid}[{idx}]"))
    }

    fn add_anon_local(&mut self, ctx: &mut FnCtx, ty: &Ty) -> Result<u32, String> {
        let ptr_ty = self.ty_id_ptr(ty, SC_FUNCTION)?;
        let id = self.id();
        ctx.var_decls.push((ptr_ty, id));
        Ok(id)
    }

    fn const_case_i64(&mut self, e: &Expr) -> Result<i64, String> {
        match e {
            Expr::IntLit(v, _) => Ok(*v as i64),
            Expr::BoolLit(v) => Ok(if *v { 1 } else { 0 }),
            Expr::Ident(name) => {
                if let Some(&gi) = self.global_const_map.get(name) {
                    let g = self.globals[gi].clone();
                    if g.is_const {
                        let init = g.init.clone().ok_or_else(|| format!("constant `{name}` has no initializer"))?;
                        return self.const_case_i64(&init);
                    }
                }
                Err(format!("switch case value `{name}` is not a compile-time constant"))
            }
            Expr::Unary(op, inner) => {
                let v = self.const_case_i64(inner)?;
                Ok(match op {
                    UnOp::Neg => -v,
                    UnOp::Not => if v == 0 { 1 } else { 0 },
                    UnOp::BitNot => !v,
                    _ => return Err("switch case expression is not a supported constant".into()),
                })
            }
            Expr::Binary(op, a, b) => {
                let l = self.const_case_i64(a)?;
                let r = self.const_case_i64(b)?;
                Ok(match op {
                    BinOp::Add => l.wrapping_add(r),
                    BinOp::Sub => l.wrapping_sub(r),
                    BinOp::Mul => l.wrapping_mul(r),
                    BinOp::Div => if r == 0 { return Err("division by zero in case expression".into()); } else { l / r },
                    BinOp::Mod => if r == 0 { return Err("modulo by zero in case expression".into()); } else { l % r },
                    BinOp::Shl => l.wrapping_shl((r & 63) as u32),
                    BinOp::Shr => l.wrapping_shr((r & 63) as u32),
                    BinOp::BitAnd => l & r,
                    BinOp::BitOr => l | r,
                    BinOp::BitXor => l ^ r,
                    BinOp::Eq => if l == r { 1 } else { 0 },
                    BinOp::Ne => if l != r { 1 } else { 0 },
                    BinOp::Lt => if l < r { 1 } else { 0 },
                    BinOp::Le => if l <= r { 1 } else { 0 },
                    BinOp::Gt => if l > r { 1 } else { 0 },
                    BinOp::Ge => if l >= r { 1 } else { 0 },
                    BinOp::And => if l != 0 && r != 0 { 1 } else { 0 },
                    BinOp::Or => if l != 0 || r != 0 { 1 } else { 0 },
                })
            }
            Expr::Cast(_, inner, _) => self.const_case_i64(inner),
            _ => Err("switch case value must be a compile-time constant integer expression".into()),
        }
    }

    fn emit_switch_cases(
        &mut self,
        ctx: &mut FnCtx,
        selector_ptr: u32,
        selector_ty: &Ty,
        cases: &[SwitchCase],
        _idx: usize,
        merge_label: u32,
    ) -> Result<(), String> {
        let sel_id = self.load(ctx, selector_ptr, selector_ty)?;
        let mut case_blocks: Vec<usize> = Vec::with_capacity(cases.len());
        for _ in cases {
            case_blocks.push(self.new_block(ctx));
        }
        let Ty::Int(width, _) = selector_ty else {
            return Err("switch selector must be an integer".into());
        };
        let mut seen = std::collections::HashSet::new();
        let mut default = None;
        let mut ops = vec![sel_id, merge_label];
        for (case, block) in cases.iter().zip(&case_blocks) {
            let label = ctx.blocks[*block].label;
            if case.values.is_empty() && default.replace(label).is_some() {
                return Err("duplicate default label".into());
            }
            for expr in &case.values {
                let value = self.const_case_i64(expr)?;
                let key = (value as u64) & (u64::MAX >> (64 - *width));
                if !seen.insert(key) {
                    return Err(format!("duplicate switch case {value}"));
                }
                ops.push(value as u32);
                if *width == 64 {
                    ops.push((value >> 32) as u32);
                }
                ops.push(label);
            }
        }
        ops[1] = default.unwrap_or(merge_label);
        self.emit(ctx, 247, &[merge_label, 0]);
        self.emit(ctx, 251, &ops);
        ctx.blocks[ctx.cur].terminated = true;

        for (i, case) in cases.iter().enumerate() {
            self.switch_block(ctx, case_blocks[i]);
            ctx.scopes.push(HashMap::new());
            for st in &case.body { self.emit_stmt(ctx, st)?; }
            ctx.scopes.pop();
            if !ctx.terminated() {
                let next = if i + 1 < cases.len() { ctx.blocks[case_blocks[i + 1]].label } else { merge_label };
                self.emit_branch(ctx, next);
            }
        }
        Ok(())
    }
    fn emit_stmt(&mut self, ctx: &mut FnCtx, s: &Stmt) -> Result<(), String> {
        if ctx.terminated() {
            return Ok(());
        }
        match s {
            Stmt::DeclGroup(decls) => {
                for st in decls {
                    self.emit_stmt(ctx, st)?;
                }
                Ok(())
            }
            Stmt::Block(stmts) => {
                ctx.scopes.push(HashMap::new());
                for st in stmts {
                    self.emit_stmt(ctx, st)?;
                }
                ctx.scopes.pop();
                Ok(())
            }
            Stmt::Decl(ty, name, init) => {
                if matches!(ty, Ty::Ptr(..)) {
                    let e = init.as_ref().ok_or("local pointer requires an initializer")?;
                    let v = self.eval(ctx, e)?;
                    let (ptr, ty) = self.pointer_value(ctx, v, Some(ty))?;
                    return self.bind_pointer(ctx, name, ptr, ty);
                }
                let var = self.add_local(ctx, name, ty)?;
                let value = if let Some(e) = init {
                    let v = self.eval_init(ctx, e, Some(ty))?;
                    let (id, _) = self.as_rvalue(ctx, v)?;
                    id
                } else {
                    self.const_null(ty)?
                };
                self.store(ctx, var, value);
                Ok(())
            }
            Stmt::DeclAuto(name, init) => {
                let v = self.eval(ctx, init)?;
                if matches!(&v, Val::Buf(br) if br.is_array) || matches!(v, Val::R(_, Ty::Ptr(..))) {
                    let (ptr, ty) = self.pointer_value(ctx, v, None)?;
                    return self.bind_pointer(ctx, name, ptr, ty);
                }
                let (id, ty) = self.as_rvalue(ctx, v)?;
                if matches!(
                    ty,
                    Ty::Void | Ty::Image(_) | Ty::SampledImage(_) | Ty::Sampler | Ty::Ptr(..)
                ) {
                    return Err(format!("`auto` cannot be deduced for {ty:?}"));
                }
                let var = self.add_local(ctx, name, &ty)?;
                self.store(ctx, var, id);
                Ok(())
            }
            Stmt::Expr(e) => {
                let _ = self.eval(ctx, e)?;
                Ok(())
            }
            Stmt::If(cond, then, els) => {
                let cv = self.eval(ctx, cond)?;
                let (cid, cty) = self.as_rvalue(ctx, cv)?;
                let cid = self.to_bool(ctx, cid, &cty)?;
                let then_b = self.new_block(ctx);
                let else_b = self.new_block(ctx);
                let merge_b = self.new_block(ctx);
                let merge_label = ctx.blocks[merge_b].label;
                self.emit(ctx, 247, &[merge_label, 0]); // OpSelectionMerge
                let then_label = ctx.blocks[then_b].label;
                let else_label = ctx.blocks[else_b].label;
                self.emit_branch_cond(ctx, cid, then_label, else_label);
                self.switch_block(ctx, then_b);
                ctx.scopes.push(HashMap::new());
                self.emit_stmt(ctx, then)?;
                ctx.scopes.pop();
                self.emit_branch(ctx, merge_label);
                self.switch_block(ctx, else_b);
                ctx.scopes.push(HashMap::new());
                if let Some(e) = els {
                    self.emit_stmt(ctx, e)?;
                }
                ctx.scopes.pop();
                self.emit_branch(ctx, merge_label);
                self.switch_block(ctx, merge_b);
                Ok(())
            }
            Stmt::For(init, cond, step, body) => {
                ctx.scopes.push(HashMap::new());
                if let Some(init) = init {
                    self.emit_stmt(ctx, init)?;
                }
                let header = self.new_block(ctx);
                let test = self.new_block(ctx);
                let test_label = ctx.blocks[test].label;
                let body_b = self.new_block(ctx);
                let cont = self.new_block(ctx);
                let merge = self.new_block(ctx);
                let header_label = ctx.blocks[header].label;
                let body_label = ctx.blocks[body_b].label;
                let cont_label = ctx.blocks[cont].label;
                let merge_label = ctx.blocks[merge].label;
                self.emit_branch(ctx, header_label);
                self.switch_block(ctx, header);
                self.emit(ctx, 246, &[merge_label, cont_label, 0]); // OpLoopMerge
                self.emit_branch(ctx, test_label);
                self.switch_block(ctx, test);
                if let Some(c) = cond {
                    let cv = self.eval(ctx, c)?;
                    let (cid, cty) = self.as_rvalue(ctx, cv)?;
                    let cid = self.to_bool(ctx, cid, &cty)?;
                    self.emit_branch_cond(ctx, cid, body_label, merge_label);
                } else {
                    self.emit_branch(ctx, body_label);
                }
                self.switch_block(ctx, body_b);
                ctx.scopes.push(HashMap::new());
                ctx.loops.push((merge_label, cont_label));
                ctx.break_targets.push(merge_label);
                self.emit_stmt(ctx, body)?;
                ctx.break_targets.pop();
                ctx.loops.pop();
                ctx.scopes.pop();
                self.emit_branch(ctx, cont_label);
                self.switch_block(ctx, cont);
                if let Some(st) = step {
                    let _ = self.eval(ctx, st)?;
                }
                self.emit_branch(ctx, header_label);
                self.switch_block(ctx, merge);
                ctx.scopes.pop();
                Ok(())
            }
            Stmt::While(cond, body) => {
                let header = self.new_block(ctx);
                let test = self.new_block(ctx);
                let test_label = ctx.blocks[test].label;
                let body_b = self.new_block(ctx);
                let cont = self.new_block(ctx);
                let merge = self.new_block(ctx);
                let header_label = ctx.blocks[header].label;
                let body_label = ctx.blocks[body_b].label;
                let cont_label = ctx.blocks[cont].label;
                let merge_label = ctx.blocks[merge].label;
                self.emit_branch(ctx, header_label);
                self.switch_block(ctx, header);
                self.emit(ctx, 246, &[merge_label, cont_label, 0]);
                self.emit_branch(ctx, test_label);
                self.switch_block(ctx, test);
                let cv = self.eval(ctx, cond)?;
                let (cid, cty) = self.as_rvalue(ctx, cv)?;
                let cid = self.to_bool(ctx, cid, &cty)?;
                self.emit_branch_cond(ctx, cid, body_label, merge_label);
                self.switch_block(ctx, body_b);
                ctx.scopes.push(HashMap::new());
                ctx.loops.push((merge_label, cont_label));
                ctx.break_targets.push(merge_label);
                self.emit_stmt(ctx, body)?;
                ctx.break_targets.pop();
                ctx.loops.pop();
                ctx.scopes.pop();
                self.emit_branch(ctx, cont_label);
                self.switch_block(ctx, cont);
                self.emit_branch(ctx, header_label);
                self.switch_block(ctx, merge);
                Ok(())
            }
            Stmt::DoWhile(body, cond) => {
                let header = self.new_block(ctx);
                let body_b = self.new_block(ctx);
                let cont = self.new_block(ctx);
                let merge = self.new_block(ctx);
                let header_label = ctx.blocks[header].label;
                let body_label = ctx.blocks[body_b].label;
                let cont_label = ctx.blocks[cont].label;
                let merge_label = ctx.blocks[merge].label;
                self.emit_branch(ctx, header_label);
                self.switch_block(ctx, header);
                self.emit(ctx, 246, &[merge_label, cont_label, 0]);
                self.emit_branch(ctx, body_label);
                self.switch_block(ctx, body_b);
                ctx.scopes.push(HashMap::new());
                ctx.loops.push((merge_label, cont_label));
                ctx.break_targets.push(merge_label);
                self.emit_stmt(ctx, body)?;
                ctx.break_targets.pop();
                ctx.loops.pop();
                ctx.scopes.pop();
                self.emit_branch(ctx, cont_label);
                self.switch_block(ctx, cont);
                let cv = self.eval(ctx, cond)?;
                let (cid, cty) = self.as_rvalue(ctx, cv)?;
                let cid = self.to_bool(ctx, cid, &cty)?;
                self.emit_branch_cond(ctx, cid, header_label, merge_label);
                self.switch_block(ctx, merge);
                Ok(())
            }
            Stmt::Switch(sel, cases) => {
                let sv = self.eval(ctx, sel)?;
                let (sid, sty) = self.as_rvalue(ctx, sv)?;
                if !matches!(sty, Ty::Int(_, _)) {
                    return Err("switch selector must be an integer".into());
                }
                let tmp = self.add_anon_local(ctx, &sty)?;
                self.store(ctx, tmp, sid);
                let merge = self.new_block(ctx);
                let merge_label = ctx.blocks[merge].label;
                ctx.break_targets.push(merge_label);
                self.emit_switch_cases(ctx, tmp, &sty, cases, 0, merge_label)?;
                ctx.break_targets.pop();
                if !ctx.terminated() {
                    self.emit_branch(ctx, merge_label);
                }
                self.switch_block(ctx, merge);
                Ok(())
            }
            Stmt::Break => {
                let merge = *ctx
                    .break_targets
                    .last()
                    .ok_or_else(|| "`break` outside of a loop or switch".to_string())?;
                self.emit_branch(ctx, merge);
                Ok(())
            }
            Stmt::Continue => {
                let (_, cont) = *ctx
                    .loops
                    .last()
                    .ok_or_else(|| "`continue` outside of a loop".to_string())?;
                self.emit_branch(ctx, cont);
                Ok(())
            }
            Stmt::Return(value) => {
                if ctx.is_entry {
                    let ret_ty = ctx.ret_ty.clone();
                    let val = if let Some(e) = value {
                        let v = self.eval_init(ctx, e, Some(&ret_ty))?;
                        let (id, ty) = self.as_rvalue(ctx, v)?;
                        Some((id, ty))
                    } else {
                        None
                    };
                    self.store_entry_outputs(ctx, val)?;
                    self.emit(ctx, 253, &[]);
                    ctx.blocks[ctx.cur].terminated = true;
                } else {
                    let ret_ty = ctx.ret_ty.clone();
                    if ret_ty == Ty::Void {
                        if value.is_some() {
                            return Err("void function cannot return a value".into());
                        }
                        self.emit(ctx, 253, &[]);
                    } else {
                        let e = value
                            .as_ref()
                            .ok_or_else(|| "non-void function must return a value".to_string())?;
                        let v = self.eval_init(ctx, e, Some(&ret_ty))?;
                        let (id, ty) = self.as_rvalue(ctx, v)?;
                        let out = self.coerce(ctx, id, &ty, &ret_ty)?;
                        self.emit(ctx, 254, &[out]);
                    }
                    ctx.blocks[ctx.cur].terminated = true;
                }
                Ok(())
            }
            Stmt::Discard => {
                self.emit(ctx, 252, &[]);
                ctx.blocks[ctx.cur].terminated = true;
                Ok(())
            }
            Stmt::Empty => Ok(()),
        }
    }

    fn add_global_var(
        &mut self,
        ty: &Ty,
        sc: u32,
        set: u32,
        binding: u32,
    ) -> Result<u32, String> {
        let tid = self.ty_id_ptr(ty, sc)?;
        let id = self.id();
        self.globals_code.extend([hdr(59, 4), tid, id, sc]);
        // SPIR-V 1.3 lists only Input and Output variables in OpEntryPoint.
        self.decorate(id, DEC_DESCRIPTOR_SET, &[set]);
        self.decorate(id, DEC_BINDING, &[binding]);
        Ok(id)
    }

    fn add_io_var(&mut self, ty: &Ty, sc: u32) -> Result<u32, String> {
        let tid = self.ty_id_ptr(ty, sc)?;
        let id = self.id();
        self.globals_code.extend([hdr(59, 4), tid, id, sc]);
        if matches!(sc, SC_INPUT | SC_OUTPUT) {
            self.interface.push(id);
        }
        Ok(id)
    }

    fn binding_set(&self) -> u32 {
        if self.stage == Stage::Fragment {
            1
        } else {
            0
        }
    }

    fn setup_entry(&mut self, ctx: &mut FnCtx, idx: usize) -> Result<(), String> {
        let f = self.funcs[idx].clone();
        self.stage = f.stage.ok_or("internal: entry has no stage")?;
        self.workgroup_size = workgroup_size_of(&f.attrs)?;
        let set = self.binding_set();
        self.setup_globals(set)?;
        for p in &f.params {
            if let Some(n) = attr_num(&p.attrs, "buffer") {
                if !self.setup_argument_buffer(ctx, p, n, set)? {
                    self.setup_buffer_param(ctx, p, n, set, n)?;
                }
            } else if let Some(n) = attr_num(&p.attrs, "threadgroup") {
                self.setup_threadgroup_param(ctx, p, n)?;
            } else if let Some(n) = attr_num(&p.attrs, "texture") {
                self.setup_texture_param(ctx, p, n, set, n.checked_add(64).ok_or("texture index overflow")?)?;
            } else if let Some(n) = attr_num(&p.attrs, "sampler") {
                self.setup_sampler_param(ctx, p, n, set, n.checked_add(96).ok_or("sampler index overflow")?)?;
            } else if has_attr(&p.attrs, "stage_in") {
                self.setup_stage_in(ctx, p)?;
            } else if let Some(bi) = builtin_name(&p.attrs) {
                self.setup_builtin_param(ctx, p, bi)?;
            } else if has_attr(&p.attrs, "attribute") || user_location(&p.attrs).is_some() {
                self.setup_direct_io_param(ctx, p)?;
            } else {
                return Err(format!(
                    "entry parameter `{}` has no binding or builtin attribute",
                    p.name
                ));
            }
        }
        let mut occupied = HashSet::new();
        for b in &self.bindings {
            if !occupied.insert((b.set,b.binding)) {
                return Err(format!("duplicate descriptor at set {} binding {}",b.set,b.binding));
            }
        }
        self.setup_outputs(ctx, &f.ret)?;
        Ok(())
    }

    fn setup_globals(&mut self, set: u32) -> Result<(), String> {
        let globals = self.globals.clone();
        for g in &globals {
            if g.attrs.iter().any(|a| a.name == "function_constant") {
                continue;
            }
            if g.is_const {
                continue;
            }
            if g.init.is_some() && g.space == Some(STORAGE_WORKGROUP) {
                return Err(format!("threadgroup global `{}` cannot have an initializer", g.name));
            }
            let sc = match g.space {
                Some(STORAGE_WORKGROUP) => SC_WORKGROUP,
                Some(STORAGE_STORAGE_BUFFER) => SC_STORAGE_BUFFER,
                Some(STORAGE_UNIFORM) => SC_UNIFORM,
                Some(s) => s,
                None => return Err(format!("global `{}` is missing an address space", g.name)),
            };
            match sc {
                SC_WORKGROUP => {
                    let ptr_ty = Ty::Ptr(Box::new(g.ty.clone()), SC_WORKGROUP);
                    let ptr_ty_id = self.ty_id(&ptr_ty)?;
                    let var_id = self.id();
                    // OpVariable ptr_ty_id var_id Workgroup
                    self.globals_code.extend([hdr(59, 4), ptr_ty_id, var_id, SC_WORKGROUP]);
                    // Workgroup vars must not be in interface for Vulkan? They are private to workgroup; but SPIR-V allows; better not add to interface.
                    self.global_plain_vars.insert(g.name.clone(), Local { ptr: var_id, ty: g.ty.clone(), sc: SC_WORKGROUP });
                }
                SC_STORAGE_BUFFER | SC_UNIFORM => {
                    let binding = attr_num(&g.attrs, "buffer").ok_or_else(|| {
                        format!("global `{}` in {} address space requires [[buffer(n)]]", g.name, if sc == SC_UNIFORM { "constant" } else { "device" })
                    })?;
                    // Treat the global as a buffer holding its value.
                    let (elem, is_ptr) = match &g.ty {
                        Ty::Ptr(e, _) => ((**e).clone(), true),
                        other => (other.clone(), false),
                    };
                    let layout = if sc == SC_UNIFORM { Layout::Std140 } else { Layout::Std430 };
                    let (wrapper, laid) = self.buffer_wrapper(&elem, layout, is_ptr)?;
                    let var_id = self.add_global_var(&wrapper, sc, set, binding)?;
                    let kind = if sc == SC_UNIFORM { BindingKind::UniformBuffer } else { BindingKind::StorageBuffer };
                    self.bindings.push(BindingInfo { argument_buffer: None, set, binding, msl_index: binding, kind, stage: self.stage });
                    self.global_var_map.insert(g.name.clone(), Val::Buf(BufferRef { ptr: var_id, elem: laid, is_array: is_ptr, sc, raw: false }));
                }
                _ => return Err(format!("unsupported address space for global `{}`", g.name)),
            }
        }
        Ok(())
    }

    fn setup_threadgroup_param(
        &mut self,
        ctx: &mut FnCtx,
        p: &Param,
        n: u32,
    ) -> Result<(), String> {
        let (elem, is_ptr) = match &p.ty {
            Ty::Ptr(e, sc) => {
                if *sc != SC_WORKGROUP {
                    return Err(format!("threadgroup parameter `{}` must use threadgroup address space", p.name));
                }
                ((**e).clone(), !p.is_ref)
            }
            other => (other.clone(), false),
        };
        if matches!(elem, Ty::Void) {
            return Err(format!("threadgroup parameter `{}` cannot be void", p.name));
        }
        if !matches!(self.stage, Stage::Kernel | Stage::Tile) {
            return Err("dynamic threadgroup arguments require a compute or tile entry".into());
        }
        let ptr_ty_id = if is_ptr {
            if self.threadgroup_slots.iter().any(|slot|slot.index==n) {
                return Err(format!("duplicate threadgroup({n})"));
            }
            let (size,align) = ty_size_align(&elem,&self.structs,Layout::Std430)?;
            let stride = array_stride_for(size,align,Layout::Std430);
            let spec_id = 65536u32.checked_add(n).ok_or("threadgroup index overflow")?;
            let uint = self.ty_id(&Ty::Int(32,false))?;
            let count = self.id();
            self.decls.extend([hdr(50,4),uint,count,1]); // OpSpecConstant
            self.decorate(count,1,&[spec_id]);
            self.threadgroup_slots.push(ThreadgroupSlot{index:n,stride,spec_id});
            let element = self.ty_id(&elem)?;
            let array = self.id();
            self.decls.extend([hdr(28,4),array,element,count]);
            let ptr = self.id();
            self.decls.extend([hdr(32,4),ptr,SC_WORKGROUP,array]);
            ptr
        } else {
            self.ty_id_ptr(&elem,SC_WORKGROUP)?
        };
        let var_id = self.id();
        self.globals_code.extend([hdr(59, 4), ptr_ty_id, var_id, SC_WORKGROUP]);
        ctx.names.insert(p.name.clone(), Val::Buf(BufferRef { ptr: var_id, elem, is_array: is_ptr, sc: SC_WORKGROUP, raw: false }));
        Ok(())
    }

    fn setup_argument_buffer(&mut self, ctx: &mut FnCtx, p: &Param, parent: u32, set: u32) -> Result<bool, String> {
        let Ty::Ptr(inner, SC_UNIFORM) = &p.ty else { return Ok(false) };
        let Ty::Struct(sid) = **inner else { return Ok(false) };
        let fields = self.structs[sid as usize].fields.clone();
        if !fields.iter().any(|f| has_attr(&f.attrs,"id")) { return Ok(false); }
        if !p.is_ref { return Err("argument buffers require a constant struct reference".into()); }
        let mut used = HashSet::new();
        for field in fields {
            let slot = attr_num(&field.attrs,"id")
                .ok_or_else(||format!("argument buffer member {} requires [[id]]",field.name))?;
            if slot >= 256 || !used.insert(slot) {
                return Err(format!("invalid or duplicate argument buffer id {slot}"));
            }
            // Each outer buffer has a separate 256-slot range above direct bindings.
            let binding = parent.checked_mul(256).and_then(|v|v.checked_add(256+slot))
                .ok_or("argument buffer index overflow")?;
            let member = Param {
                name: format!("{}.{}",p.name,field.name), ty:field.ty,
                is_ref:false, space:None, attrs:Vec::new(),
            };
            match member.ty {
                Ty::Ptr(_,SC_STORAGE_BUFFER) => self.setup_buffer_param(ctx,&member,slot,set,binding)?,
                Ty::Image(_) => self.setup_texture_param(ctx,&member,slot,set,binding)?,
                Ty::Sampler => self.setup_sampler_param(ctx,&member,slot,set,binding)?,
                _ => return Err(format!("unsupported argument buffer member {}",member.name)),
            }
            self.bindings.last_mut().ok_or("missing argument descriptor")?.argument_buffer=Some(parent);
        }
        Ok(true)
    }

    fn setup_buffer_param(
        &mut self,
        ctx: &mut FnCtx,
        p: &Param,
        n: u32,
        set: u32,
        binding: u32,
    ) -> Result<(), String> {
        let (elem, is_ptr, sc) = match &p.ty {
            Ty::Ptr(e, sc) => ((**e).clone(), !p.is_ref, *sc),
            other => (other.clone(), false, p.space_or_default()),
        };
        if sc != SC_UNIFORM && sc != SC_STORAGE_BUFFER {
            return Err(format!(
                "buffer parameter `{}` must use `device` or `constant` address space",
                p.name
            ));
        }
        if matches!(elem, Ty::Void) {
            return Err(format!("buffer parameter `{}` cannot point to void", p.name));
        }
        let layout = if sc == SC_UNIFORM {
            Layout::Std140
        } else {
            Layout::Std430
        };
        let (wrapper, laid) = self.buffer_wrapper(&elem, layout, is_ptr)?;
        let var_id = self.add_global_var(&wrapper, sc, set, binding)?;
        let kind = if sc == SC_UNIFORM {
            BindingKind::UniformBuffer
        } else {
            BindingKind::StorageBuffer
        };
        self.bindings.push(BindingInfo {
            set,
            argument_buffer: None,
            binding,
            msl_index: n,
            kind,
            stage: self.stage,
        });
        ctx.names.insert(
            p.name.clone(),
            Val::Buf(BufferRef {
                ptr: var_id,
                elem: laid,
                is_array: is_ptr,
                sc,
                raw: false,
            }),
        );
        Ok(())
    }

    fn setup_texture_param(
        &mut self,
        ctx: &mut FnCtx,
        p: &Param,
        n: u32,
        set: u32,
        binding: u32,
    ) -> Result<(), String> {
        let img = match &p.ty {
            Ty::Image(img) => (**img).clone(),
            _ => {
                return Err(format!(
                    "texture parameter `{}` must have a texture type",
                    p.name
                ))
            }
        };
        let var_ty = Ty::Image(Box::new(img.clone()));
        let var_id = self.add_global_var(&var_ty, SC_UNIFORM_CONSTANT, set, binding)?;
        self.bindings.push(BindingInfo {
            set,
            argument_buffer: None,
            binding,
            msl_index: n,
            kind: if img.sampled_flag == 2 {
                BindingKind::StorageImage
            } else {
                BindingKind::SampledImage
            },
            stage: self.stage,
        });
        ctx.names.insert(
            p.name.clone(),
            Val::Tex {
                id: var_id,
                img,
                is_ptr: true,
            },
        );
        Ok(())
    }

    fn setup_sampler_param(
        &mut self,
        ctx: &mut FnCtx,
        p: &Param,
        n: u32,
        set: u32,
        binding: u32,
    ) -> Result<(), String> {
        if p.ty != Ty::Sampler {
            return Err(format!("sampler parameter `{}` must have type sampler", p.name));
        }
        let var_id = self.add_global_var(&Ty::Sampler, SC_UNIFORM_CONSTANT, set, binding)?;
        self.bindings.push(BindingInfo {
            set,
            argument_buffer: None,
            binding,
            msl_index: n,
            kind: BindingKind::Sampler,
            stage: self.stage,
        });
        ctx.names
            .insert(p.name.clone(), Val::Samp { id: var_id, is_ptr: true });
        Ok(())
    }

    fn slice_vec3_builtin(
        &mut self,
        ctx: &mut FnCtx,
        val: u32,
        canonical: &Ty,
        wanted: &Ty,
        name: &str,
    ) -> Result<u32, String> {
        if wanted == canonical {
            return Ok(val);
        }
        let uint = Ty::Int(32, false);
        if let Ty::Vector(e, 3) = canonical {
            if !matches!(**e, Ty::Int(32, false)) {
                return Err(format!(
                    "builtin `{name}` parameter has type {wanted:?}, expected {canonical:?}"
                ));
            }
            if wanted == &uint {
                return self.composite_extract(ctx, val, &uint, &[0]);
            }
            if let Ty::Vector(we, 2) = wanted {
                if matches!(**we, Ty::Int(32, false)) {
                    let vty = Ty::Vector(Box::new(uint), 2);
                    return self.vector_shuffle(ctx, &vty, val, val, &[0, 1]);
                }
            }
        }
        Err(format!(
            "builtin `{name}` parameter has type {wanted:?}, expected {canonical:?}"
        ))
    }

    fn apply_interp_decorations(
        &mut self,
        var_id: u32,
        attrs: &[Attr],
        ty: &Ty,
        integer_flat: bool,
    ) -> Result<(), String> {
        let is_int = matches!(scalar_elem(ty), Some(Ty::Int(_, _)));
        let flat = has_attr(attrs, "flat") || (integer_flat && is_int);
        if flat {
            self.decorate(var_id, DEC_FLAT, &[]);
            return Ok(());
        }
        let no_perspective = has_attr(attrs, "center_no_perspective")
            || has_attr(attrs, "centroid_no_perspective")
            || has_attr(attrs, "sample_no_perspective")
            || has_attr(attrs, "no_perspective");
        let centroid = has_attr(attrs, "centroid_perspective")
            || has_attr(attrs, "centroid_no_perspective")
            || has_attr(attrs, "centroid");
        let sample = has_attr(attrs, "sample_perspective")
            || has_attr(attrs, "sample_no_perspective")
            || has_attr(attrs, "sample");
        if no_perspective {
            self.decorate(var_id, DEC_NO_PERSPECTIVE, &[]);
        }
        if centroid {
            self.decorate(var_id, DEC_CENTROID, &[]);
        }
        if sample {
            self.decorate(var_id, DEC_SAMPLE, &[]);
            self.capability(35); // SampleRateShading
        }
        Ok(())
    }

    fn builtin_array_to_field(
        &mut self,
        ctx: &mut FnCtx,
        val: u32,
        arr_ty: &Ty,
        field_ty: &Ty,
        name: &str,
    ) -> Result<u32, String> {
        if arr_ty == field_ty {
            return Ok(val);
        }
        let (elem, len) = match arr_ty {
            Ty::Array(e, n) => ((**e).clone(), *n),
            _ => {
                return Err(format!(
                    "internal: builtin `{name}` array type expected, found {arr_ty:?}"
                ))
            }
        };
        if field_ty == &elem {
            return self.composite_extract(ctx, val, field_ty, &[0]);
        }
        if let Ty::Vector(ve, vn) = field_ty {
            if **ve == elem && *vn == len {
                let mut comps = Vec::with_capacity(*vn as usize);
                for i in 0..*vn {
                    comps.push(self.composite_extract(ctx, val, &elem, &[i])?);
                }
                return self.composite_construct(ctx, field_ty, &comps);
            }
        }
        Err(format!(
            "builtin `{name}` field has type {field_ty:?}, which is incompatible with {arr_ty:?}"
        ))
    }

    fn pack_field_to_builtin_array(
        &mut self,
        ctx: &mut FnCtx,
        val: u32,
        field_ty: &Ty,
        out_ty: &Ty,
    ) -> Result<u32, String> {
        if field_ty == out_ty {
            return Ok(val);
        }
        let (elem, len) = match out_ty {
            Ty::Array(e, n) => ((**e).clone(), *n),
            _ => return Err(format!("internal: output builtin type {out_ty:?} is not an array")),
        };
        if field_ty == &elem && len == 1 {
            return self.composite_construct(ctx, out_ty, &[val]);
        }
        if let Ty::Vector(ve, vn) = field_ty {
            if **ve == elem && *vn == len {
                let mut elems = Vec::with_capacity(*vn as usize);
                for i in 0..*vn {
                    elems.push(self.composite_extract(ctx, val, &elem, &[i])?);
                }
                return self.composite_construct(ctx, out_ty, &elems);
            }
        }
        Err(format!(
            "output type {field_ty:?} cannot be stored into builtin output array {out_ty:?}"
        ))
    }

    fn builtin_input(&mut self, ty: &Ty, bi: u32) -> Result<u32, String> {
        if let Some(&id) = self.builtin_inputs.get(&bi) {
            return Ok(id);
        }
        let id = self.add_io_var(ty, SC_INPUT)?;
        self.decorate(id, DEC_BUILTIN, &[bi]);
        if matches!(bi, BI_SAMPLE_ID | BI_PRIMITIVE_ID) {
            self.decorate(id, DEC_FLAT, &[]);
        }
        self.builtin_inputs.insert(bi, id);
        Ok(id)
    }

    fn setup_builtin_param(
        &mut self,
        ctx: &mut FnCtx,
        p: &Param,
        name: &str,
    ) -> Result<(), String> {
        let vec3u = Ty::Vector(Box::new(Ty::Int(32, false)), 3);
        let vec4f = Ty::Vector(Box::new(Ty::Float(32)), 4);
        let vec2f = Ty::Vector(Box::new(Ty::Float(32)), 2);
        let uint = Ty::Int(32, false);
        if name == "threads_per_threadgroup" {
            if !matches!(self.stage, Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh) {
                return Err("`threads_per_threadgroup` is only valid in compute-like stages".into());
            }
            let x = self.const_u32(self.workgroup_size[0])?;
            let y = self.const_u32(self.workgroup_size[1])?;
            let z = self.const_u32(self.workgroup_size[2])?;
            let canonical = self.const_composite(&vec3u, &[x, y, z])?;
            let value = self.slice_vec3_builtin(ctx, canonical, &vec3u, &p.ty, name)?;
            let local = self.add_local(ctx, &p.name, &p.ty)?;
            self.store(ctx, local, value);
            return Ok(());
        }
        if name == "threads_per_grid" {
            if !matches!(self.stage, Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh) {
                return Err("`threads_per_grid` is only valid in compute-like stages".into());
            }
            let var_id = self.builtin_input(&vec3u, BI_NUM_WORKGROUPS)?;
            let nwg = self.load(ctx, var_id, &vec3u)?;
            let x = self.const_u32(self.workgroup_size[0])?;
            let y = self.const_u32(self.workgroup_size[1])?;
            let z = self.const_u32(self.workgroup_size[2])?;
            let wg = self.const_composite(&vec3u, &[x, y, z])?;
            let tid = self.ty_id(&vec3u)?;
            let prod = self.id();
            self.emit(ctx, 132, &[tid, prod, nwg, wg]); // OpIMul
            let value = self.slice_vec3_builtin(ctx, prod, &vec3u, &p.ty, name)?;
            let local = self.add_local(ctx, &p.name, &p.ty)?;
            self.store(ctx, local, value);
            return Ok(());
        }
        let (ty, bi, want) = match name {
            "vertex_id" => (uint, BI_VERTEX_INDEX, Stage::Vertex),
            "instance_id" => (uint, BI_INSTANCE_INDEX, Stage::Vertex),
            "base_vertex" => (uint, BI_BASE_VERTEX, Stage::Vertex),
            "base_instance" => (uint, BI_BASE_INSTANCE, Stage::Vertex),
            "position" => (vec4f, BI_FRAG_COORD, Stage::Fragment),
            "front_facing" => (Ty::Bool, BI_FRONT_FACING, Stage::Fragment),
            "point_coord" => (vec2f, BI_POINT_COORD, Stage::Fragment),
            "sample_id" => (uint, BI_SAMPLE_ID, Stage::Fragment),
            "primitive_id" => (uint, BI_PRIMITIVE_ID, Stage::Fragment),
            "thread_position_in_grid" => (vec3u, BI_GLOBAL_INVOCATION_ID, Stage::Kernel),
            "threadgroup_position_in_grid" => (vec3u, BI_WORKGROUP_ID, Stage::Kernel),
            "thread_position_in_threadgroup" => {
                (vec3u, BI_LOCAL_INVOCATION_ID, Stage::Kernel)
            }
            "thread_index_in_threadgroup" => {
                (uint, BI_LOCAL_INVOCATION_INDEX, Stage::Kernel)
            }
            "threadgroups_per_grid" => (vec3u, BI_NUM_WORKGROUPS, Stage::Kernel),
            "thread_index_in_simdgroup" => (uint, BI_SUBGROUP_LOCAL_INVOCATION_ID, Stage::Kernel),
            "simdgroup_index_in_threadgroup" => (uint, BI_SUBGROUP_ID, Stage::Kernel),
            "threads_per_simdgroup" => (uint, BI_SUBGROUP_SIZE, Stage::Kernel),
            "simdgroups_per_threadgroup" => (uint, BI_NUM_SUBGROUPS, Stage::Kernel),
            _ => return Err(format!("unsupported builtin `{name}`")),
        };
        let stage_ok = match want {
            Stage::Kernel => matches!(self.stage, Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh),
            _ => self.stage == want,
        };
        if !stage_ok {
            return Err(format!(
                "builtin `{name}` is not valid in the {} stage",
                self.stage.as_str()
            ));
        }
        if matches!(p.ty, Ty::Image(_) | Ty::Sampler | Ty::Void) {
            return Err(format!(
                "builtin `{name}` parameter has invalid type {:?}",
                p.ty
            ));
        }
        match name {
            "sample_id" => self.capability(35), // SampleRateShading
            "primitive_id" => self.capability(2), // Geometry (required by SPIR-V BuiltIn PrimitiveId)
            "base_vertex" | "base_instance" => self.capability(4427), // DrawParameters
            "thread_index_in_simdgroup"
            | "simdgroup_index_in_threadgroup"
            | "threads_per_simdgroup"
            | "simdgroups_per_threadgroup" => self.capability(61), // GroupNonUniform
            _ => {}
        }
        let var_id = self.builtin_input(&ty, bi)?;
        let raw = self.load(ctx, var_id, &ty)?;
        let val = if matches!(ty, Ty::Vector(_, 3)) {
            self.slice_vec3_builtin(ctx, raw, &ty, &p.ty, name)?
        } else {
            if p.ty != ty {
                return Err(format!(
                    "builtin `{name}` parameter has type {:?}, expected {ty:?}",
                    p.ty
                ));
            }
            raw
        };
        let local = self.add_local(ctx, &p.name, &p.ty)?;
        self.store(ctx, local, val);
        Ok(())
    }

    fn setup_direct_io_param(&mut self, ctx: &mut FnCtx, p: &Param) -> Result<(), String> {
        let ty = p.ty.clone();
        if matches!(ty, Ty::Void | Ty::Ptr(..) | Ty::Image(_) | Ty::Sampler) {
            return Err(format!(
                "input parameter `{}` has unsupported type {ty:?}",
                p.name
            ));
        }
        if let Some(n) = attr_num(&p.attrs, "attribute") {
            if self.stage != Stage::Vertex {
                return Err("`[[attribute(n)]]` parameter requires a vertex entry".into());
            }
            let id = self.add_io_var(&ty, SC_INPUT)?;
            self.decorate(id, DEC_LOCATION, &[n]);
            let (comps, scalar) = vertex_scalar_info(&ty)?;
            self.vertex_inputs.push(VertexInputInfo {
                location: n,
                components: comps,
                scalar,
            });
            let val = self.load(ctx, id, &ty)?;
            let local = self.add_local(ctx, &p.name, &ty)?;
            self.store(ctx, local, val);
            return Ok(());
        }
        let n = user_location(&p.attrs).ok_or_else(|| {
            format!("entry parameter `{}` has no binding or builtin attribute", p.name)
        })?;
        let id = self.add_io_var(&ty, SC_INPUT)?;
        self.decorate(id, DEC_LOCATION, &[n]);
        if self.stage == Stage::Fragment {
            self.apply_interp_decorations(id, &p.attrs, &ty, true)?;
        }
        let val = self.load(ctx, id, &ty)?;
        let local = self.add_local(ctx, &p.name, &ty)?;
        self.store(ctx, local, val);
        Ok(())
    }

    fn setup_stage_in(&mut self, ctx: &mut FnCtx, p: &Param) -> Result<(), String> {
        let sid = match &p.ty {
            Ty::Struct(sid) => *sid,
            _ => return Err(format!("stage_in parameter `{}` must be a struct", p.name)),
        };
        let fields = self.structs[sid as usize].fields.clone();
        let mut vals = Vec::new();
        let mut next_loc = 0u32;
        for f in &fields {
            let fty = f.ty.clone();
            let val = if has_attr(&f.attrs, "clip_distance") || has_attr(&f.attrs, "cull_distance") {
                if self.stage != Stage::Fragment {
                    return Err(
                        "`[[clip_distance]]`/`[[cull_distance]]` stage_in is only valid in a fragment entry"
                            .into(),
                    );
                }
                let is_clip = has_attr(&f.attrs, "clip_distance");
                let arr_ty = match &fty {
                    Ty::Float(32) => Ty::Array(Box::new(Ty::Float(32)), 1),
                    Ty::Vector(e, n) if **e == Ty::Float(32) => {
                        Ty::Array(Box::new(Ty::Float(32)), *n)
                    }
                    Ty::Array(e, _) if **e == Ty::Float(32) => fty.clone(),
                    other => {
                        return Err(format!(
                            "stage_in field `{}` with clip/cull distance must be float, a float vector or a float array, found {other:?}",
                            f.name
                        ))
                    }
                };
                let id = self.add_io_var(&arr_ty, SC_INPUT)?;
                if is_clip {
                    self.capability(32); // ClipDistance
                    self.decorate(id, DEC_BUILTIN, &[BI_CLIP_DISTANCE]);
                } else {
                    self.capability(33); // CullDistance
                    self.decorate(id, DEC_BUILTIN, &[BI_CULL_DISTANCE]);
                }
                let loaded = self.load(ctx, id, &arr_ty)?;
                self.builtin_array_to_field(ctx, loaded, &arr_ty, &fty, &f.name)?
            } else if let Some(n) = attr_num(&f.attrs, "attribute") {
                if self.stage != Stage::Vertex {
                    return Err("`[[attribute(n)]]` is only valid in a vertex stage_in".into());
                }
                let id = self.add_io_var(&fty, SC_INPUT)?;
                self.decorate(id, DEC_LOCATION, &[n]);
                let (comps, scalar) = vertex_scalar_info(&fty)?;
                self.vertex_inputs.push(VertexInputInfo {
                    location: n,
                    components: comps,
                    scalar,
                });
                next_loc = next_loc.max(n + 1);
                self.load(ctx, id, &fty)?
            } else if let Some(n) = user_location(&f.attrs) {
                let id = self.add_io_var(&fty, SC_INPUT)?;
                self.decorate(id, DEC_LOCATION, &[n]);
                if self.stage == Stage::Fragment {
                    self.apply_interp_decorations(id, &f.attrs, &fty, true)?;
                }
                next_loc = next_loc.max(n + 1);
                self.load(ctx, id, &fty)?
            } else if has_attr(&f.attrs, "position")
                || has_attr(&f.attrs, "front_facing")
                || has_attr(&f.attrs, "point_coord")
                || has_attr(&f.attrs, "sample_id")
                || has_attr(&f.attrs, "primitive_id")
            {
                if self.stage != Stage::Fragment {
                    return Err(format!(
                        "stage_in builtin field `{}` is only valid in a fragment entry",
                        f.name
                    ));
                }
                let (want_ty, bi, cap) = if has_attr(&f.attrs, "position") {
                    (Ty::Vector(Box::new(Ty::Float(32)), 4), BI_FRAG_COORD, None)
                } else if has_attr(&f.attrs, "front_facing") {
                    (Ty::Bool, BI_FRONT_FACING, None)
                } else if has_attr(&f.attrs, "point_coord") {
                    (Ty::Vector(Box::new(Ty::Float(32)), 2), BI_POINT_COORD, None)
                } else if has_attr(&f.attrs, "sample_id") {
                    (Ty::Int(32, false), BI_SAMPLE_ID, Some(35u32))
                } else {
                    (Ty::Int(32, false), BI_PRIMITIVE_ID, Some(2u32))
                };
                if fty != want_ty {
                    return Err(format!(
                        "stage_in builtin field `{}` has type {fty:?}, expected {want_ty:?}",
                        f.name
                    ));
                }
                if let Some(cap) = cap {
                    self.capability(cap);
                }
                let id = self.builtin_input(&want_ty, bi)?;
                self.load(ctx, id, &want_ty)?
            } else {
                let n = next_loc;
                next_loc += 1;
                let id = self.add_io_var(&fty, SC_INPUT)?;
                self.decorate(id, DEC_LOCATION, &[n]);
                if self.stage == Stage::Fragment {
                    self.apply_interp_decorations(id, &f.attrs, &fty, true)?;
                }
                self.load(ctx, id, &fty)?
            };
            vals.push(val);
        }
        let sty = Ty::Struct(sid);
        let composite = self.composite_construct(ctx, &sty, &vals)?;
        let local = self.add_local(ctx, &p.name, &sty)?;
        self.store(ctx, local, composite);
        Ok(())
    }

    fn setup_outputs(&mut self, ctx: &mut FnCtx, ret: &Ty) -> Result<(), String> {
        match self.stage {
            Stage::Vertex => match ret {
                Ty::Struct(sid) => {
                    let fields = self.structs[*sid as usize].fields.clone();
                    let mut next_loc = 0u32;
                    let mut has_position = false;
                    for (i, f) in fields.iter().enumerate() {
                        if has_attr(&f.attrs, "position") {
                            let vt = Ty::Vector(Box::new(Ty::Float(32)), 4);
                            if f.ty != vt {
                                return Err("vertex [[position]] output must be float4".into());
                            }
                            let id = self.add_io_var(&vt, SC_OUTPUT)?;
                            self.decorate(id, DEC_BUILTIN, &[BI_POSITION]);
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: vt,
                                field: Some(i),
                            });
                            has_position = true;
                        } else if has_attr(&f.attrs, "point_size") {
                            if f.ty != Ty::Float(32) {
                                return Err("vertex [[point_size]] output must be float".into());
                            }
                            let id = self.add_io_var(&Ty::Float(32), SC_OUTPUT)?;
                            self.decorate(id, DEC_BUILTIN, &[BI_POINT_SIZE]);
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: Ty::Float(32),
                                field: Some(i),
                            });
                        } else if has_attr(&f.attrs, "clip_distance")
                            || has_attr(&f.attrs, "cull_distance")
                        {
                            let is_clip = has_attr(&f.attrs, "clip_distance");
                            let arr_ty = match &f.ty {
                                Ty::Float(32) => Ty::Array(Box::new(Ty::Float(32)), 1),
                                Ty::Vector(e, n) if **e == Ty::Float(32) => {
                                    Ty::Array(Box::new(Ty::Float(32)), *n)
                                }
                                Ty::Array(e, _) if **e == Ty::Float(32) => f.ty.clone(),
                                other => {
                                    return Err(format!(
                                        "vertex field `{}` with clip/cull distance must be float, a float vector or a float array, found {other:?}",
                                        f.name
                                    ))
                                }
                            };
                            let id = self.add_io_var(&arr_ty, SC_OUTPUT)?;
                            if is_clip {
                                self.capability(32); // ClipDistance
                                self.decorate(id, DEC_BUILTIN, &[BI_CLIP_DISTANCE]);
                            } else {
                                self.capability(33); // CullDistance
                                self.decorate(id, DEC_BUILTIN, &[BI_CULL_DISTANCE]);
                            }
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: arr_ty,
                                field: Some(i),
                            });
                        } else {
                            let loc = user_location(&f.attrs).unwrap_or(next_loc);
                            next_loc = next_loc.max(loc + 1);
                            let id = self.add_io_var(&f.ty, SC_OUTPUT)?;
                            self.decorate(id, DEC_LOCATION, &[loc]);
                            self.apply_interp_decorations(id, &f.attrs, &f.ty, true)?;
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: f.ty.clone(),
                                field: Some(i),
                            });
                        }
                    }
                    if !has_position {
                        return Err("vertex output struct must contain a [[position]] member".into());
                    }
                }
                Ty::Vector(e, 4) if matches!(**e, Ty::Float(_)) => {
                    let id = self.add_io_var(ret, SC_OUTPUT)?;
                    self.decorate(id, DEC_BUILTIN, &[BI_POSITION]);
                    ctx.outputs.push(OutputVar {
                        var_id: id,
                        ty: ret.clone(),
                        field: None,
                    });
                }
                _ => {
                    return Err(
                        "vertex entry must return a struct with [[position]] or a float4".into(),
                    )
                }
            },
            Stage::Fragment => match ret {
                Ty::Struct(sid) => {
                    let fields = self.structs[*sid as usize].fields.clone();
                    let mut next_loc = 0u32;
                    for (i, f) in fields.iter().enumerate() {
                        if has_attr(&f.attrs, "depth") {
                            if f.ty != Ty::Float(32) {
                                return Err("fragment [[depth]] output must be float".into());
                            }
                            let id = self.add_io_var(&Ty::Float(32), SC_OUTPUT)?;
                            self.decorate(id, DEC_BUILTIN, &[BI_FRAG_DEPTH]);
                            self.writes_depth = true;
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: Ty::Float(32),
                                field: Some(i),
                            });
                        } else if has_attr(&f.attrs, "sample_mask") {
                            if !matches!(f.ty, Ty::Int(32, false)) {
                                return Err("fragment [[sample_mask]] output must be uint".into());
                            }
                            let arr_ty = Ty::Array(Box::new(Ty::Int(32, false)), 1);
                            let id = self.add_io_var(&arr_ty, SC_OUTPUT)?;
                            self.decorate(id, DEC_BUILTIN, &[BI_SAMPLE_MASK]);
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: arr_ty,
                                field: Some(i),
                            });
                        } else {
                            let loc = attr_num(&f.attrs, "color")
                                .or_else(|| user_location(&f.attrs))
                                .unwrap_or(next_loc);
                            next_loc = next_loc.max(loc + 1);
                            let id = self.add_io_var(&f.ty, SC_OUTPUT)?;
                            self.decorate(id, DEC_LOCATION, &[loc]);
                            ctx.outputs.push(OutputVar {
                                var_id: id,
                                ty: f.ty.clone(),
                                field: Some(i),
                            });
                        }
                    }
                }
                Ty::Float(_) | Ty::Int(..) | Ty::Vector(..) => {
                    let id = self.add_io_var(ret, SC_OUTPUT)?;
                    self.decorate(id, DEC_LOCATION, &[0]);
                    ctx.outputs.push(OutputVar {
                        var_id: id,
                        ty: ret.clone(),
                        field: None,
                    });
                }
                _ => return Err("fragment entry has an unsupported return type".into()),
            },
            Stage::Kernel
            | Stage::Tile
            | Stage::Object
            | Stage::Mesh
            | Stage::RayGeneration
            | Stage::Intersection
            | Stage::AnyHit
            | Stage::ClosestHit
            | Stage::Miss
            | Stage::Callable => {
                if *ret != Ty::Void {
                    return Err(format!("{} entry must return void", self.stage.as_str()));
                }
            }
        }
        Ok(())
    }

    fn store_entry_outputs(
        &mut self,
        ctx: &mut FnCtx,
        value: Option<(u32, Ty)>,
    ) -> Result<(), String> {
        if ctx.outputs.is_empty() {
            if value.is_some() && self.stage != Stage::Vertex && self.stage != Stage::Fragment {
                return Err(format!("{} entry cannot return a value", self.stage.as_str()));
            }
            return Ok(());
        }
        let (vid, vty) = value.ok_or_else(|| "entry point must return a value".to_string())?;
        if ctx.outputs.len() == 1 && ctx.outputs[0].field.is_none() {
            let out = ctx.outputs[0].clone();
            let v = if matches!(out.ty, Ty::Array(..)) && out.ty != vty {
                self.pack_field_to_builtin_array(ctx, vid, &vty, &out.ty)?
            } else {
                self.coerce(ctx, vid, &vty, &out.ty)?
            };
            self.store(ctx, out.var_id, v);
            return Ok(());
        }
        let sid = match vty {
            Ty::Struct(sid) => sid,
            _ => return Err("entry point must return a struct to fill multiple outputs".into()),
        };
        let outputs = ctx.outputs.clone();
        for out in &outputs {
            let fi = out.field.ok_or_else(|| "internal: output field missing".to_string())?;
            let fty = self.struct_field_at(sid, fi)?;
            let fv = self.composite_extract(ctx, vid, &fty, &[fi as u32])?;
            let v = if matches!(out.ty, Ty::Array(..)) && out.ty != fty {
                self.pack_field_to_builtin_array(ctx, fv, &fty, &out.ty)?
            } else {
                self.coerce(ctx, fv, &fty, &out.ty)?
            };
            self.store(ctx, out.var_id, v);
        }
        Ok(())
    }

    fn compile_function(&mut self, idx: usize) -> Result<(), String> {
        if self.compiled.contains(&idx) {
            return Ok(());
        }
        if !self.compiling.insert(idx) {
            return Err(format!(
                "recursive call involving function `{}` is not supported",
                self.funcs[idx].name
            ));
        }
        let r = self.compile_function_inner(idx);
        self.compiling.remove(&idx);
        if r.is_ok() {
            self.compiled.insert(idx);
        }
        r
    }

    fn compile_function_inner(&mut self, idx: usize) -> Result<(), String> {
        let f = self.funcs[idx].clone();
        let body = f
            .body
            .clone()
            .ok_or_else(|| format!("function `{}` has no body", f.name))?;
        let is_entry = f.stage.is_some();
        let mut ctx = FnCtx::new(f.ret.clone());
        ctx.is_entry = is_entry;
        let ret_ty = if is_entry { Ty::Void } else { f.ret.clone() };
        let param_tys: Vec<Ty> = if is_entry {
            Vec::new()
        } else {
            let mut tys = Vec::new();
            for p in &f.params {
                tys.push(self.param_abi(p)?);
            }
            tys
        };
        let fn_ty = Ty::Function(Box::new(ret_ty.clone()), param_tys.clone());
        let fn_ty_id = self.ty_id(&fn_ty)?;
        let ret_id = self.ty_id(&ret_ty)?;
        let fid = self.func_ids[idx];
        let mut words = vec![hdr(54, 5), ret_id, fid, 0, fn_ty_id];
        let entry_block = self.new_block(&mut ctx);
        ctx.cur = entry_block;
        if !is_entry {
            for (p, pty) in f.params.iter().zip(param_tys.iter()) {
                let ptid = self.ty_id(pty)?;
                let pid = self.id();
                words.extend([hdr(55, 3), ptid, pid]);
                if self.bind_indirect_param(&mut ctx, p, pty, pid)? {
                    continue;
                }
                match pty {
                    Ty::Image(img) => {
                        ctx.names.insert(
                            p.name.clone(),
                            Val::Tex {
                                id: pid,
                                img: (**img).clone(),
                                is_ptr: false,
                            },
                        );
                    }
                    Ty::Sampler => {
                        ctx.names.insert(
                            p.name.clone(),
                            Val::Samp {
                                id: pid,
                                is_ptr: false,
                            },
                        );
                    }
                    Ty::Ptr(..) => {
                        ctx.names.insert(p.name.clone(), Val::R(pid, pty.clone()));
                    }
                    _ => {
                        let var = self.add_local(&mut ctx, &p.name, pty)?;
                        self.store(&mut ctx, var, pid);
                    }
                }
            }
        } else {
            self.setup_entry(&mut ctx, idx)?;
        }
        if !is_entry {
            self.bind_fields(&mut ctx, &f)?;
        }
        self.emit_stmt(&mut ctx, &body)?;
        let mut order = vec![entry_block];
        for bi in ctx.order.iter().copied().chain(0..ctx.blocks.len()) {
            if !order.contains(&bi) {
                order.push(bi);
            }
        }
        for bi in order {
            words.push(hdr(248, 2));
            words.push(ctx.blocks[bi].label);
            if bi == 0 {
                for (pt, id) in &ctx.var_decls {
                    words.extend([hdr(59, 4), *pt, *id, SC_FUNCTION]);
                }
            }
            words.extend_from_slice(&ctx.blocks[bi].insts);
            if !ctx.blocks[bi].terminated {
                if ret_ty == Ty::Void {
                    words.push(hdr(253, 1));
                } else {
                    words.push(hdr(255, 1));
                }
            }
        }
        words.push(hdr(56, 1));
        self.funcs_code.extend(words);
        Ok(())
    }
}

