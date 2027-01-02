// Compiler state: types, constants, decorations, layouts
// ---------------------------------------------------------------------------

struct Compiler {
    structs: Vec<StructDef>,
    struct_names: HashMap<String, u32>,
    funcs: Vec<FnDef>,
    globals: Vec<GlobalVar>,
    template_funcs: Vec<TemplateFuncDef>,
    template_structs: Vec<TemplateStructDef>,
    global_const_map: HashMap<String, usize>,
    global_var_map: HashMap<String, Val>,
    global_plain_vars: HashMap<String, Local>,

    next_id: u32,
    ext_glsl: u32,
    caps: Vec<u32>,
    cap_set: HashSet<u32>,
    ext_imports: Vec<u32>,
    decls: Vec<u32>,
    annotations: Vec<u32>,
    globals_code: Vec<u32>,
    funcs_code: Vec<u32>,

    ty_cache: HashMap<Ty, u32>,
    const_cache: HashMap<(Ty, ConstKey), u32>,
    null_cache: HashMap<u32, u32>,
    func_ids: Vec<u32>,
    compiled: HashSet<usize>,
    compiling: HashSet<usize>,

    wrapper_cache: HashMap<(Ty, Layout, bool), (u32, Ty)>,
    layout_cache: HashMap<(u32, Layout), u32>,
    decorated_arrays: HashSet<u32>,

    spec_constants: HashMap<String, u32>,
    spec_defaults: HashMap<u32, u32>,
    threadgroup_slots: Vec<ThreadgroupSlot>,

    builtin_inputs: HashMap<u32, u32>,
    writes_depth: bool,
    interface: Vec<u32>,
    bindings: Vec<BindingInfo>,
    vertex_inputs: Vec<VertexInputInfo>,
    stage: Stage,
    workgroup_size: [u32; 3],
}

impl Compiler {
    fn new(module: Module) -> Result<Self, String> {
        let mut c = Compiler {
            structs: module.structs,
            struct_names: module.struct_names,
            funcs: module.funcs,
            globals: module.globals,
            template_funcs: module.template_funcs,
            template_structs: module.template_structs,
            global_const_map: HashMap::new(),
            global_var_map: HashMap::new(),
            global_plain_vars: HashMap::new(),
            next_id: 1,
            ext_glsl: 1,
            caps: Vec::new(),
            cap_set: HashSet::new(),
            ext_imports: Vec::new(),
            decls: Vec::new(),
            annotations: Vec::new(),
            globals_code: Vec::new(),
            funcs_code: Vec::new(),
            ty_cache: HashMap::new(),
            const_cache: HashMap::new(),
            null_cache: HashMap::new(),
            func_ids: Vec::new(),
            compiled: HashSet::new(),
            compiling: HashSet::new(),
            wrapper_cache: HashMap::new(),
            layout_cache: HashMap::new(),
            decorated_arrays: HashSet::new(),
            spec_constants: HashMap::new(),
            spec_defaults: HashMap::new(),
            threadgroup_slots: Vec::new(),
            builtin_inputs: HashMap::new(),
            writes_depth: false,
            interface: Vec::new(),
            bindings: Vec::new(),
            vertex_inputs: Vec::new(),
            stage: Stage::Vertex,
            workgroup_size: [1, 1, 1],
        };
        c.capability(1); // Shader
        for (i, g) in c.globals.iter().enumerate() {
            if g.attrs.iter().any(|a| a.name == "function_constant") {
                continue;
            }
            if g.is_const {
                if c.global_const_map.insert(g.name.clone(), i).is_some() {
                    return Err(format!("duplicate global constant `{}`", g.name));
                }
            } else {
                if c.global_const_map.contains_key(&g.name) || c.global_var_map.contains_key(&g.name) {
                    return Err(format!("duplicate global `{}`", g.name));
                }
                // placeholder; actual Val is materialized in setup_globals()
                c.global_var_map.insert(g.name.clone(), Val::Void);
            }
        }
        // OpExtInstImport for GLSL.std.450.
        let name = encode_str("GLSL.std.450");
        let ext = c.id();
        c.ext_imports.push(hdr(11, 2 + name.len() as u32));
        c.ext_imports.push(ext);
        c.ext_imports.extend(name);
        c.ext_glsl = ext;
        // Allocate all function ids up front.
        for _ in 0..c.funcs.len() {
            let id = c.id();
            c.func_ids.push(id);
        }
        Ok(c)
    }

    fn id(&mut self) -> u32 {
        let i = self.next_id;
        self.next_id += 1;
        i
    }

    fn capability(&mut self, cap: u32) {
        if self.cap_set.insert(cap) {
            self.caps.push(hdr(17, 2));
            self.caps.push(cap);
        }
    }

    fn decorate(&mut self, target: u32, dec: u32, args: &[u32]) {
        let mut ops = Vec::with_capacity(2 + args.len());
        ops.push(target);
        ops.push(dec);
        ops.extend_from_slice(args);
        self.annotations.extend(inst(71, &ops));
    }

    fn member_decorate(&mut self, target: u32, member: u32, dec: u32, args: &[u32]) {
        let mut ops = Vec::with_capacity(3 + args.len());
        ops.push(target);
        ops.push(member);
        ops.push(dec);
        ops.extend_from_slice(args);
        self.annotations.extend(inst(72, &ops));
    }

    fn ty_id(&mut self, ty: &Ty) -> Result<u32, String> {
        if let Some(&id) = self.ty_cache.get(ty) {
            return Ok(id);
        }
        // SPIR-V forbids declaring the same vector type twice.
        if let Ty::PackedVector(elem, n) = ty {
            let id = self.ty_id(&Ty::Vector(elem.clone(), *n))?;
            self.ty_cache.insert(ty.clone(), id);
            return Ok(id);
        }
        let id = self.id();
        let words: Vec<u32> = match ty {
            Ty::Void => vec![hdr(19, 2), id],
            Ty::Bool => vec![hdr(20, 2), id],
            Ty::Int(w, signed) => {
                if *w == 64 {
                    self.capability(11); // Int64
                } else if *w == 16 {
                    self.capability(22);
                } else if *w == 8 {
                    self.capability(39);
                }
                if *w != 8 && *w != 16 && *w != 32 && *w != 64 {
                    return Err(format!("unsupported integer width {w}"));
                }
                vec![hdr(21, 4), id, *w, if *signed { 1 } else { 0 }]
            }
            Ty::Float(w) => {
                if *w == 16 {
                    self.capability(9);
                } else if *w == 64 {
                    self.capability(10);
                } else if *w != 32 {
                    return Err(format!("unsupported float width {w}"));
                }
                vec![hdr(22, 3), id, *w]
            }
            Ty::Vector(elem, n) | Ty::PackedVector(elem, n) => {
                if !(2..=4).contains(n) {
                    return Err(format!("unsupported vector width {n}"));
                }
                if !matches!(**elem, Ty::Bool | Ty::Int(_, _) | Ty::Float(_)) {
                    return Err("vector element type must be a scalar".into());
                }
                let e = self.ty_id(elem)?;
                vec![hdr(23, 4), id, e, *n]
            }
            Ty::Matrix(elem, cols, rows) | Ty::PackedMatrix(elem, cols, rows) => {
                if !(2..=4).contains(cols) || !(2..=4).contains(rows) {
                    return Err(format!("unsupported matrix shape {cols}x{rows}"));
                }
                if !matches!(**elem, Ty::Float(_)) {
                    return Err("matrix element type must be floating-point".into());
                }
                let col = Ty::Vector(elem.clone(), *rows);
                let cid = self.ty_id(&col)?;
                vec![hdr(24, 4), id, cid, *cols]
            }
            Ty::Array(elem, n) | Ty::BufArray(elem, n, _) => {
                if *n == 0 {
                    return Err("zero-length arrays are not supported".into());
                }
                let e = self.ty_id(elem)?;
                let len = self.const_u32(*n)?;
                vec![hdr(28, 4), id, e, len]
            }
            Ty::RuntimeArray(elem) | Ty::BufRuntimeArray(elem, _) => {
                let e = self.ty_id(elem)?;
                vec![hdr(29, 3), id, e]
            }
            Ty::Struct(sid) => {
                let fields: Vec<Ty> = self
                    .structs
                    .get(*sid as usize)
                    .ok_or_else(|| format!("internal: invalid struct id {sid}"))?
                    .fields
                    .iter()
                    .map(|f| f.ty.clone())
                    .collect();
                let mut fids = Vec::with_capacity(fields.len());
                for f in &fields {
                    fids.push(self.ty_id(f)?);
                }
                let mut w = Vec::with_capacity(2 + fids.len());
                w.push(hdr(30, 2 + fids.len() as u32));
                w.push(id);
                w.extend(fids);
                w
            }
            Ty::Image(img) => {
                if !matches!(*img.sampled, Ty::Float(_) | Ty::Int(_, _)) {
                    return Err("image sampled type must be a scalar float or integer".into());
                }
                if img.sampled_flag == 2 && img.format == 0 {
                    // Storage images with Unknown format.
                    self.capability(55); // StorageImageReadWithoutFormat
                    self.capability(56); // StorageImageWriteWithoutFormat
                }
                if img.sampled_flag == 2 && img.ms {
                    self.capability(27); // StorageImageMultisample
                }
                if img.arrayed && img.ms {
                    self.capability(48); // ImageMSArray
                }
                if img.arrayed && img.dim == 3 {
                    self.capability(45); // SampledCubeArray
                    self.capability(34); // ImageCubeArray
                }
                if img.dim == 0 {
                    if img.sampled_flag == 1 {
                        self.capability(43); // Sampled1D
                    } else if img.sampled_flag == 2 {
                        self.capability(44); // Image1D
                    }
                }
                if img.dim == 5 {
                    if img.sampled_flag == 1 {
                        self.capability(46); // SampledBuffer
                    } else if img.sampled_flag == 2 {
                        self.capability(47); // ImageBuffer
                    }
                }
                let s = self.ty_id(&img.sampled)?;
                let mut ops = vec![
                    id,
                    s,
                    img.dim,
                    img.depth,
                    if img.arrayed { 1 } else { 0 },
                    if img.ms { 1 } else { 0 },
                    img.sampled_flag,
                    img.format,
                ];
                // 1 result + 8 operands = 9 words total.
                let mut w = vec![hdr(25, 1 + ops.len() as u32)];
                w.append(&mut ops);
                w
            }
            Ty::SampledImage(inner) => {
                if !matches!(**inner, Ty::Image(_)) {
                    return Err("SampledImage must wrap an Image type".into());
                }
                let img_id = self.ty_id(inner)?;
                vec![hdr(27, 3), id, img_id]
            }
            Ty::Sampler => vec![hdr(26, 2), id],
            Ty::Ptr(pointee, sc) => {
                let p = self.ty_id(pointee)?;
                vec![hdr(32, 4), id, *sc, p]
            }
            Ty::Function(ret, params) => {
                let r = self.ty_id(ret)?;
                let mut pids = Vec::with_capacity(params.len());
                for p in params {
                    pids.push(self.ty_id(p)?);
                }
                let mut w = Vec::with_capacity(3 + pids.len());
                w.push(hdr(33, 3 + pids.len() as u32));
                w.push(id);
                w.push(r);
                w.extend(pids);
                w
            }
        };
        self.decls.extend(words);
        self.ty_cache.insert(ty.clone(), id);
        Ok(id)
    }

    fn const_bits(&mut self, ty: &Ty, bits: u64) -> Result<u32, String> {
        let key = (ty.clone(), ConstKey::Bits(bits));
        if let Some(&id) = self.const_cache.get(&key) {
            return Ok(id);
        }
        let tid = self.ty_id(ty)?;
        let id = self.id();
        match ty {
            Ty::Int(w, _) if *w <= 32 => {
                self.decls.extend([hdr(43, 4), tid, id, bits as u32]);
            }
            Ty::Int(w, _) if *w == 64 => {
                self.decls
                    .extend([hdr(43, 5), tid, id, bits as u32, (bits >> 32) as u32]);
            }
            Ty::Float(32) => {
                self.decls.extend([hdr(43, 4), tid, id, bits as u32]);
            }
            other => return Err(format!("unsupported scalar constant type {other:?}")),
        }
        self.const_cache.insert(key, id);
        Ok(id)
    }

    fn const_u32(&mut self, v: u32) -> Result<u32, String> {
        self.const_bits(&Ty::Int(32, false), v as u64)
    }

    fn const_i32(&mut self, v: i32) -> Result<u32, String> {
        self.const_bits(&Ty::Int(32, true), v as u32 as u64)
    }

    fn const_i64(&mut self, v: i64) -> Result<u32, String> {
        self.const_bits(&Ty::Int(64, true), v as u64)
    }

    fn const_f32(&mut self, v: f32) -> Result<u32, String> {
        self.const_bits(&Ty::Float(32), v.to_bits() as u64)
    }

    fn const_bool(&mut self, b: bool) -> Result<u32, String> {
        let key = (Ty::Bool, ConstKey::Bool(b));
        if let Some(&id) = self.const_cache.get(&key) {
            return Ok(id);
        }
        let tid = self.ty_id(&Ty::Bool)?;
        let id = self.id();
        self.decls
            .extend([hdr(if b { 41 } else { 42 }, 3), tid, id]);
        self.const_cache.insert(key, id);
        Ok(id)
    }

    fn const_null(&mut self, ty: &Ty) -> Result<u32, String> {
        if matches!(ty, Ty::Void | Ty::Ptr(..) | Ty::Image(_) | Ty::SampledImage(_) | Ty::Sampler) {
            return Err(format!("cannot create a null constant of type {ty:?}"));
        }
        let tid = self.ty_id(ty)?;
        if let Some(&id) = self.null_cache.get(&tid) {
            return Ok(id);
        }
        let id = self.id();
        self.decls.extend([hdr(46, 3), tid, id]);
        self.null_cache.insert(tid, id);
        Ok(id)
    }

    fn const_composite(&mut self, ty: &Ty, elems: &[u32]) -> Result<u32, String> {
        let key = (ty.clone(), ConstKey::Composite(elems.to_vec()));
        if let Some(&id) = self.const_cache.get(&key) {
            return Ok(id);
        }
        let tid = self.ty_id(ty)?;
        let id = self.id();
        let mut w = Vec::with_capacity(3 + elems.len());
        w.push(hdr(44, 3 + elems.len() as u32));
        w.push(tid);
        w.push(id);
        w.extend_from_slice(elems);
        self.decls.extend(w);
        self.const_cache.insert(key, id);
        Ok(id)
    }

    fn undef(&mut self, ty: &Ty) -> Result<u32, String> {
        let tid = self.ty_id(ty)?;
        let id = self.id();
        self.decls.extend([hdr(1, 3), tid, id]);
        Ok(id)
    }

    /// Lay out `ty` for a buffer with the given layout, producing a distinct
    /// type id for each layout so decorations never conflict.
    fn layout_ty(&mut self, ty: &Ty, l: Layout) -> Result<Ty, String> {
        match ty {
            Ty::Struct(sid) => {
                let new_id = self.layout_struct(*sid, l)?;
                Ok(Ty::Struct(new_id))
            }
            Ty::Array(elem, n) => {
                let ne = self.layout_ty(elem, l)?;
                let (esize, ealign) = ty_size_align(&ne, &self.structs, l)?;
                let stride = array_stride_for(esize, ealign, l);
                let arr = Ty::BufArray(Box::new(ne), *n, l == Layout::Std140);
                let tid = self.ty_id(&arr)?;
                self.ensure_array_stride(tid, stride);
                Ok(arr)
            }
            Ty::RuntimeArray(elem) => {
                let ne = self.layout_ty(elem, l)?;
                let (esize, ealign) = ty_size_align(&ne, &self.structs, l)?;
                let stride = array_stride_for(esize, ealign, l);
                let arr = Ty::BufRuntimeArray(Box::new(ne), l == Layout::Std140);
                let tid = self.ty_id(&arr)?;
                self.ensure_array_stride(tid, stride);
                Ok(arr)
            }
            Ty::BufArray(..) | Ty::BufRuntimeArray(..) => Ok(ty.clone()),
            Ty::Vector(..) | Ty::PackedVector(..) | Ty::Matrix(..) | Ty::PackedMatrix(..) | Ty::Int(..) | Ty::Float(..) | Ty::Bool => {
                Ok(ty.clone())
            }
            other => Err(format!("type {other:?} cannot be placed in a buffer")),
        }
    }

    fn layout_struct(&mut self, sid: u32, l: Layout) -> Result<u32, String> {
        if let Some(&n) = self.layout_cache.get(&(sid, l)) {
            return Ok(n);
        }
        let orig = self
            .structs
            .get(sid as usize)
            .ok_or_else(|| format!("internal: invalid struct id {sid}"))?
            .clone();
        let mut fields = Vec::with_capacity(orig.fields.len());
        for f in &orig.fields {
            let ft = self.layout_ty(&f.ty, l)?;
            fields.push(FieldDef {
                name: f.name.clone(),
                ty: ft,
                attrs: f.attrs.clone(),
            });
        }
        let mut offsets = Vec::with_capacity(fields.len());
        let mut offset = 0u32;
        let mut max_align = 1u32;
        for f in &fields {
            let (fs, fa) = ty_size_align(&f.ty, &self.structs, l)?;
            offset = round_up(offset, fa);
            offsets.push(offset);
            offset = offset.checked_add(fs).ok_or("struct layout overflow")?;
            max_align = max_align.max(fa);
        }
        let new_id = self.structs.len() as u32;
        self.structs.push(StructDef {
            name: format!("{}_layout", orig.name),
            fields: fields.clone(),
        });
        let ty = Ty::Struct(new_id);
        let tid = self.ty_id(&ty)?;
        for (i, f) in fields.iter().enumerate() {
            self.member_decorate(tid, i as u32, DEC_OFFSET, &[offsets[i]]);
            if let Some(stride) = matrix_stride_of(&f.ty, &self.structs, l)? {
                self.member_decorate(tid, i as u32, DEC_COL_MAJOR, &[]);
                self.member_decorate(tid, i as u32, DEC_MATRIX_STRIDE, &[stride]);
            }
        }
        let _ = max_align;
        self.layout_cache.insert((sid, l), new_id);
        self.layout_cache.insert((new_id, l), new_id);
        Ok(new_id)
    }

    /// Build a Block wrapper struct around a buffer element type. `is_array`
    /// selects `{ RuntimeArray<T> }` (pointer parameters) versus `{ T }`
    /// (reference or by-value buffer parameters).
    fn buffer_wrapper(
        &mut self,
        elem: &Ty,
        l: Layout,
        is_array: bool,
    ) -> Result<(Ty, Ty), String> {
        let key = (elem.clone(), l, is_array);
        if let Some((wid, laid)) = self.wrapper_cache.get(&key) {
            return Ok((Ty::Struct(*wid), laid.clone()));
        }
        let laid = self.layout_ty(elem, l)?;
        let field_ty = if is_array {
            let (esize, ealign) = ty_size_align(&laid, &self.structs, l)?;
            let stride = array_stride_for(esize, ealign, l);
            let arr = Ty::BufRuntimeArray(Box::new(laid.clone()), l == Layout::Std140);
            let arr_id = self.ty_id(&arr)?;
            self.ensure_array_stride(arr_id, stride);
            arr
        } else {
            laid.clone()
        };
        let wid = self.structs.len() as u32;
        self.structs.push(StructDef {
            name: "<buffer>".into(),
            fields: vec![FieldDef {
                name: "data".into(),
                ty: field_ty.clone(),
                attrs: Vec::new(),
            }],
        });
        let wt = Ty::Struct(wid);
        let tid = self.ty_id(&wt)?;
        self.decorate(tid, DEC_BLOCK, &[]);
        self.member_decorate(tid, 0, DEC_OFFSET, &[0]);
        if let Some(stride) = matrix_stride_of(&field_ty, &self.structs, l)? {
            self.member_decorate(tid, 0, DEC_COL_MAJOR, &[]);
            self.member_decorate(tid, 0, DEC_MATRIX_STRIDE, &[stride]);
        }
        self.wrapper_cache.insert(key, (wid, laid.clone()));
        Ok((wt, laid))
    }

    fn ensure_array_stride(&mut self, tid: u32, stride: u32) {
        if self.decorated_arrays.insert(tid) {
            self.decorate(tid, DEC_ARRAY_STRIDE, &[stride]);
        }
    }
}

// ---------------------------------------------------------------------------
// Function-level state
// ---------------------------------------------------------------------------

#[derive(Clone, Debug)]
struct Local {
    ptr: u32,
    ty: Ty,
    sc: u32,
}

#[derive(Clone, Debug)]
struct BufferRef {
    ptr: u32,
    elem: Ty,
    is_array: bool,
    sc: u32,
    /// `ptr` is already an element pointer (variable pointer), not a Block wrapper.
    raw: bool,
}

#[derive(Clone, Debug)]
enum Val {
    R(u32, Ty),
    Buf(BufferRef),
    Tex {
        id: u32,
        img: ImageTy,
        is_ptr: bool,
    },
    Samp {
        id: u32,
        is_ptr: bool,
    },
    Void,
}

#[derive(Clone, Debug)]
enum Place {
    Ptr {
        ptr: u32,
        ty: Ty,
        sc: u32,
    },
    Swizzle {
        base: Box<Place>,
        comps: Vec<u32>,
        ty: Ty,
    },
    Buf(BufferRef),
}

#[derive(Clone, Debug)]
struct OutputVar {
    var_id: u32,
    ty: Ty,
    field: Option<usize>,
}

struct BlockData {
    label: u32,
    insts: Vec<u32>,
    terminated: bool,
}

struct FnCtx {
    order: Vec<usize>,
    ret_ty: Ty,
    blocks: Vec<BlockData>,
    cur: usize,
    scopes: Vec<HashMap<String, Local>>,
    names: HashMap<String, Val>,
    var_decls: Vec<(u32, u32)>,
    loops: Vec<(u32, u32)>,       // (merge, continue) for continue targets
    break_targets: Vec<u32>,      // innermost break target (loop merge or switch merge)
    is_entry: bool,
    outputs: Vec<OutputVar>,
}

impl FnCtx {
    fn new(ret_ty: Ty) -> Self {
        FnCtx {
            order: Vec::new(),
            ret_ty,
            blocks: Vec::new(),
            cur: 0,
            scopes: vec![HashMap::new()],
            names: HashMap::new(),
            var_decls: Vec::new(),
            loops: Vec::new(),
            break_targets: Vec::new(),
            is_entry: false,
            outputs: Vec::new(),
        }
    }
    fn terminated(&self) -> bool {
        self.blocks[self.cur].terminated
    }
}

impl Compiler {
    fn new_block(&mut self, ctx: &mut FnCtx) -> usize {
        let label = self.id();
        ctx.blocks.push(BlockData {
            label,
            insts: Vec::new(),
            terminated: false,
        });
        ctx.blocks.len() - 1
    }

    fn switch_block(&mut self, ctx: &mut FnCtx, idx: usize) {
        ctx.cur = idx;
        ctx.order.push(idx);
    }

    fn emit(&mut self, ctx: &mut FnCtx, op: u32, ops: &[u32]) {
        if ctx.blocks[ctx.cur].terminated {
            return;
        }
        let words = inst(op, ops);
        ctx.blocks[ctx.cur].insts.extend(words);
    }

    fn emit_raw(&mut self, ctx: &mut FnCtx, words: &[u32]) {
        if ctx.blocks[ctx.cur].terminated {
            return;
        }
        ctx.blocks[ctx.cur].insts.extend_from_slice(words);
    }

    fn emit_branch(&mut self, ctx: &mut FnCtx, target: u32) {
        if ctx.terminated() {
            return;
        }
        self.emit(ctx, 249, &[target]);
        ctx.blocks[ctx.cur].terminated = true;
    }

    fn emit_branch_cond(&mut self, ctx: &mut FnCtx, cond: u32, t: u32, f: u32) {
        if ctx.terminated() {
            return;
        }
        self.emit(ctx, 250, &[cond, t, f]);
        ctx.blocks[ctx.cur].terminated = true;
    }

    fn ty_id_ptr(&mut self, ty: &Ty, sc: u32) -> Result<u32, String> {
        self.ty_id(&Ty::Ptr(Box::new(ty.clone()), sc))
    }

    fn add_local(&mut self, ctx: &mut FnCtx, name: &str, ty: &Ty) -> Result<u32, String> {
        let ptr_ty = self.ty_id_ptr(ty, SC_FUNCTION)?;
        let id = self.id();
        ctx.var_decls.push((ptr_ty, id));
        ctx.scopes
            .last_mut()
            .expect("scope stack")
            .insert(name.to_string(), Local { ptr: id, ty: ty.clone(), sc: SC_FUNCTION });
        Ok(id)
    }

    fn lookup_local(&self, ctx: &FnCtx, name: &str) -> Option<Local> {
        for scope in ctx.scopes.iter().rev() {
            if let Some(l) = scope.get(name) {
                return Some(l.clone());
            }
        }
        None
    }

    fn load(&mut self, ctx: &mut FnCtx, ptr: u32, ty: &Ty) -> Result<u32, String> {
        let tid = self.ty_id(ty)?;
        let id = self.id();
        self.emit(ctx, 61, &[tid, id, ptr]);
        Ok(id)
    }

    fn store(&mut self, ctx: &mut FnCtx, ptr: u32, value: u32) {
        self.emit(ctx, 62, &[ptr, value]);
    }

    fn access_chain(
        &mut self,
        ctx: &mut FnCtx,
        base: u32,
        sc: u32,
        ty: &Ty,
        indices: &[u32],
    ) -> Result<u32, String> {
        let tid = self.ty_id_ptr(ty, sc)?;
        let id = self.id();
        let mut ops = Vec::with_capacity(3 + indices.len());
        ops.push(tid);
        ops.push(id);
        ops.push(base);
        ops.extend_from_slice(indices);
        self.emit(ctx, 65, &ops);
        Ok(id)
    }

    fn composite_extract(
        &mut self,
        ctx: &mut FnCtx,
        value: u32,
        ty: &Ty,
        indices: &[u32],
    ) -> Result<u32, String> {
        let tid = self.ty_id(ty)?;
        let id = self.id();
        let mut ops = Vec::with_capacity(3 + indices.len());
        ops.push(tid);
        ops.push(id);
        ops.push(value);
        ops.extend_from_slice(indices);
        self.emit(ctx, 81, &ops);
        Ok(id)
    }

    fn composite_construct(
        &mut self,
        ctx: &mut FnCtx,
        ty: &Ty,
        elems: &[u32],
    ) -> Result<u32, String> {
        let tid = self.ty_id(ty)?;
        let id = self.id();
        let mut ops = Vec::with_capacity(2 + elems.len());
        ops.push(tid);
        ops.push(id);
        ops.extend_from_slice(elems);
        self.emit(ctx, 80, &ops);
        Ok(id)
    }

    fn vector_shuffle(
        &mut self,
        ctx: &mut FnCtx,
        ty: &Ty,
        a: u32,
        b: u32,
        comps: &[u32],
    ) -> Result<u32, String> {
        let tid = self.ty_id(ty)?;
        let id = self.id();
        let mut ops = Vec::with_capacity(4 + comps.len());
        ops.push(tid);
        ops.push(id);
        ops.push(a);
        ops.push(b);
        ops.extend_from_slice(comps);
        self.emit(ctx, 79, &ops);
        Ok(id)
    }

    fn buf_elem_ptr(
        &mut self,
        ctx: &mut FnCtx,
        br: &BufferRef,
        extra: &[u32],
        target: &Ty,
    ) -> Result<u32, String> {
        if br.sc == SC_WORKGROUP && !br.raw {
            if extra.is_empty() && !br.is_array { return Ok(br.ptr); }
            if extra.is_empty() {
                let zero = self.const_u32(0)?;
                return self.access_chain(ctx,br.ptr,br.sc,target,&[zero]);
            }
            return self.access_chain(ctx,br.ptr,br.sc,target,extra);
        }
        if br.raw {
            if extra.is_empty() {
                return Ok(br.ptr);
            }
            let ptr_ty = self.ty_id_ptr(target, br.sc)?;
            let out = self.id();
            let mut ops = vec![ptr_ty, out, br.ptr];
            ops.extend_from_slice(extra);
            self.emit(ctx, 67, &ops); // OpPtrAccessChain
            return Ok(out);
        }
        let mut indices = Vec::with_capacity(2 + extra.len());
        indices.push(self.const_u32(0)?);
        if br.is_array && extra.is_empty() {
            // Wrapper is { RuntimeArray<T> }; index element zero.
            indices.push(self.const_u32(0)?);
        }
        indices.extend_from_slice(extra);
        self.access_chain(ctx, br.ptr, br.sc, target, &indices)
    }

    fn load_place(&mut self, ctx: &mut FnCtx, p: &Place) -> Result<Val, String> {
        match p {
            Place::Ptr { ptr, ty, .. } => {
                let id = self.load(ctx, *ptr, ty)?;
                Ok(Val::R(id, ty.clone()))
            }
            Place::Swizzle { base, comps, ty } => {
                let b = self.load_place(ctx, base)?;
                let (bid, bty) = self.as_rvalue(ctx, b)?;
                let elem = match bty.as_vector() {
                    Some((e, _, _)) => e.clone(),
                    _ => return Err("swizzle base is not a vector".into()),
                };
                if comps.len() == 1 {
                    let id = self.composite_extract(ctx, bid, ty, &[comps[0]])?;
                    Ok(Val::R(id, ty.clone()))
                } else {
                    let vty = if bty.is_packed() {
                        Ty::PackedVector(Box::new(elem), comps.len() as u32)
                    } else {
                        Ty::Vector(Box::new(elem), comps.len() as u32)
                    };
                    let id = self.vector_shuffle(ctx, &vty, bid, bid, comps)?;
                    Ok(Val::R(id, vty))
                }
            }
            Place::Buf(br) => {
                if br.is_array {
                    return Err("a buffer pointer must be indexed before it can be read".into()); // if you read this just know i fucked up with this..
                }
                let elem = br.elem.clone();
                let ptr = self.buf_elem_ptr(ctx, br, &[], &elem)?;
                let id = self.load(ctx, ptr, &br.elem)?;
                Ok(Val::R(id, br.elem.clone()))
            }
        }
    }

    fn store_place(&mut self, ctx: &mut FnCtx, p: &Place, value: u32, val_ty: &Ty) -> Result<(), String> {
        match p {
            Place::Ptr { ptr, ty, sc } => {
                if *sc == SC_UNIFORM || *sc == SC_INPUT || *sc == SC_UNIFORM_CONSTANT {
                    return Err("cannot write to a read-only buffer or input".into());
                }
                let v = self.coerce(ctx, value, val_ty, ty)?;
                self.store(ctx, *ptr, v);
                Ok(())
            }
            Place::Swizzle { base, comps, ty } => {
                let b = self.load_place(ctx, base)?;
                let (bid, bty) = self.as_rvalue(ctx, b)?;
                let (elem, vec_len, _packed) = match bty.as_vector() {
                    Some((e, n, packed)) => {
                        if comps.iter().any(|c| *c >= n) {
                            return Err("swizzle component is out of range".into());
                        }
                        (e.clone(), n, packed)
                    }
                    _ => return Err("swizzle base is not a vector".into()), //FUCK FUCK FUCK
                };
                let v = self.coerce(ctx, value, val_ty, ty)?;
                if comps.len() as u32 == vec_len
                    && comps.iter().enumerate().all(|(i, c)| *c == i as u32)
                {
                    let vv = self.coerce(ctx, v, ty, &bty)?;
                    self.store_place(ctx, base, vv, &bty)?;
                    return Ok(());
                }
                let mut cur = bid;
                for (i, comp) in comps.iter().enumerate() {
                    let comp_val = if comps.len() == 1 {
                        v
                    } else {
                        let cty = elem.clone();
                        self.composite_extract(ctx, v, &cty, &[i as u32])?
                    };
                    let tid = self.ty_id(&bty)?;
                    let id = self.id();
                    self.emit(ctx, 82, &[tid, id, comp_val, cur, *comp]);
                    cur = id;
                }
                self.store_place(ctx, base, cur, &bty)?;
                Ok(())
            }
            Place::Buf(br) => {
                if br.is_array {
                    return Err("a buffer pointer must be indexed before it can be written".into());
                }
                if br.sc == SC_UNIFORM {
                    return Err("cannot write to a `constant` buffer".into());
                }
                let elem = br.elem.clone();
                let ptr = self.buf_elem_ptr(ctx, br, &[], &elem)?;
                let v = self.coerce(ctx, value, val_ty, &br.elem)?;
                self.store(ctx, ptr, v);
                Ok(())
            }
        }
    }

    fn as_rvalue(&mut self, ctx: &mut FnCtx, v: Val) -> Result<(u32, Ty), String> {
        match v {
            Val::R(id, ty) => Ok((id, ty)),
            Val::Buf(br) => {
                if br.is_array {
                    return Err("a buffer pointer must be indexed before it can be used as a value".into());
                }
                let elem = br.elem.clone();
                let ptr = self.buf_elem_ptr(ctx, &br, &[], &elem)?;
                let id = self.load(ctx, ptr, &br.elem)?;
                Ok((id, br.elem))
            }
            Val::Tex { .. } => Err("a texture object cannot be used as a value".into()),
            Val::Samp { .. } => Err("a sampler object cannot be used as a value".into()),
            Val::Void => Err("void expression used as a value".into()),
        }
    }
}


include!("subst.rs");
include!("lower_ops.rs");
include!("expr_helpers.rs");
include!("lower_expr.rs");
include!("sample_helpers.rs");
include!("lower_stmt.rs");
include!("calls.rs");
include!("builtins.rs");
include!("entry_helpers.rs");
include!("entry.rs");
