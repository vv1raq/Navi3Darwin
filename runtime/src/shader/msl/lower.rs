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
            interface: Vec::new(),
            bindings: Vec::new(),
            vertex_inputs: Vec::new(),
            stage: Stage::Vertex,
            workgroup_size: [1, 1, 1],
        };
        c.capability(1); // Shader
        for (i, g) in c.globals.iter().enumerate() {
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
}

#[derive(Clone, Debug)]
struct BufferRef {
    ptr: u32,
    elem: Ty,
    is_array: bool,
    sc: u32,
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
            .insert(name.to_string(), Local { ptr: id, ty: ty.clone() });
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
        Ty::Ptr(pe, _) => match arg_ty {
            Ty::Ptr(ae, _) => deduce_template_type(pe, ae, params, subs),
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
        Expr::InitList(items) => Expr::InitList(items.iter().map(|i| substitute_expr(i, subs)).collect()),
        _ => e.clone(),
    }
}

fn substitute_stmt(s: &Stmt, subs: &HashMap<u32, Ty>) -> Stmt {
    match s {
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
            (Ty::Float(_), Ty::Int(_, true)) => {
                self.emit(ctx, 109, &[tid, out, id]);
            }
            (Ty::Float(_), Ty::Int(_, false)) => {
                self.emit(ctx, 110, &[tid, out, id]);
            }
            (Ty::Int(_, true), Ty::Float(_)) => {
                self.emit(ctx, 111, &[tid, out, id]);
            }
            (Ty::Int(_, false), Ty::Float(_)) => {
                self.emit(ctx, 112, &[tid, out, id]);
            }
            (Ty::Int(w1, _), Ty::Int(w2, _)) => {
                if w1 == w2 {
                    self.emit(ctx, 124, &[tid, out, id]);
                } else if *w1 > *w2 {
                    if matches!(fe, Ty::Int(_, true)) {
                        self.emit(ctx, 114, &[tid, out, id]);
                    } else {
                        self.emit(ctx, 113, &[tid, out, id]);
                    }
                } else if matches!(te, Ty::Int(_, true)) {
                    self.emit(ctx, 114, &[tid, out, id]);
                } else {
                    self.emit(ctx, 113, &[tid, out, id]);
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
                if is_numeric_scalar(fe) && is_numeric_scalar(te) {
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
            Expr::Unary(UnOp::Deref, _) => true,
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
                    let id = self.load(ctx, l.ptr, &l.ty)?;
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
                if let Some(v) = math_constant(name) {
                    let id = self.const_f32(v)?;
                    return Ok(Val::R(id, Ty::Float(32)));
                }
                Err(format!("unknown identifier `{name}`"))
            }
            Expr::Unary(op, inner) => self.eval_unary(ctx, *op, inner),
            Expr::Binary(op, a, b) => {
                let l = self.eval(ctx, a)?;
                let r = self.eval(ctx, b)?;
                self.binary(ctx, *op, l, r)
            }
            Expr::Assign(op, lhs, rhs) => {
                let p = self.eval_place(ctx, lhs)?;
                let pty = place_type(&p).clone();
                let r = self.eval(ctx, rhs)?;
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
                let cond_ty = match cty {
                    Ty::Bool => Ty::Bool,
                    Ty::Vector(ref e, n) if matches!(**e, Ty::Bool) => {
                        Ty::Vector(e.clone(), n)
                    }
                    _ => return Err("ternary condition must be bool or bool vector".into()),
                };
                let av = self.eval(ctx, a)?;
                let bv = self.eval(ctx, b)?;
                let (aid, aty) = self.as_rvalue(ctx, av)?;
                let (bid, bty) = self.as_rvalue(ctx, bv)?;
                let ct = self.common_type(&aty, &bty)?;
                let a2 = self.coerce_arith(ctx, aid, &aty, &ct)?;
                let b2 = self.coerce_arith(ctx, bid, &bty, &ct)?;
                match &cond_ty {
                    Ty::Bool => {
                        let tid = self.ty_id(&ct)?;
                        let id = self.id();
                        self.emit(ctx, 169, &[tid, id, cid, a2, b2]);
                        Ok(Val::R(id, ct))
                    }
                    Ty::Vector(_, n) => {
                        let matches_shape = matches!(&ct, Ty::Vector(_, m) | Ty::PackedVector(_, m) if *m == *n);
                        if !matches_shape {
                            return Err(
                                "bool-vector ternary requires vector operands of the same width"
                                    .into(),
                            );
                        }
                        let tid = self.ty_id(&ct)?;
                        let id = self.id();
                        self.emit(ctx, 169, &[tid, id, cid, a2, b2]);
                        Ok(Val::R(id, ct))
                    }
                    _ => unreachable!(),
                }
            }
            Expr::Call(callee, args) => self.eval_call(ctx, callee, args),
            Expr::Construct(ty, args) => self.construct(ctx, ty, args),
            Expr::Cast(ty, inner, kind) => {
                let v = self.eval(ctx, inner)?;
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
                if Self::is_place_expr(base) {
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
            Expr::InitList(_) => Err("initializer list requires a target type".into()),
        }
    }

    fn eval_place(&mut self, ctx: &mut FnCtx, e: &Expr) -> Result<Place, String> {
        match e {
            Expr::Ident(name) => {
                if let Some(l) = self.lookup_local(ctx, name) {
                    return Ok(Place::Ptr {
                        ptr: l.ptr,
                        ty: l.ty,
                        sc: SC_FUNCTION,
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
            Place::Swizzle { .. } => Err(format!("cannot access member `{name}` of a swizzle")),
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
            UnOp::Plus => self.eval(ctx, inner),
            UnOp::Neg => {
                let v = self.eval(ctx, inner)?;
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
                let (id, ty) = self.as_rvalue(ctx, v)?;
                if ty != Ty::Bool {
                    return Err("logical not requires a bool operand".into());
                }
                let tid = self.ty_id(&Ty::Bool)?;
                let out = self.id();
                self.emit(ctx, 168, &[tid, out, id]);
                Ok(Val::R(out, Ty::Bool))
            }
            UnOp::BitNot => {
                let v = self.eval(ctx, inner)?;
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
                let p = self.eval_place(ctx, inner)?;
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

fn place_type(p: &Place) -> &Ty {
    match p {
        Place::Ptr { ty, .. } => ty,
        Place::Swizzle { ty, .. } => ty,
        Place::Buf(br) => &br.elem,
    }
}

fn swizzle_comps(name: &str, n: u32) -> Result<Vec<u32>, String> {
    let mut out = Vec::new();
    for ch in name.chars() {
        let idx = match ch {
            'x' | 'r' | 's' => 0u32,
            'y' | 'g' | 't' => 1,
            'z' | 'b' | 'p' => 2,
            'w' | 'a' | 'q' => 3,
            _ => return Err(format!("invalid swizzle `.{}`", name)),
        };
        if idx >= n {
            return Err(format!("swizzle `.{}` is out of range for a {n}-component vector", name));
        }
        out.push(idx);
    }
    if out.is_empty() || out.len() > 4 {
        return Err(format!("invalid swizzle `.{}`", name));
    }
    Ok(out)
}

fn math_constant(name: &str) -> Option<f32> {
    let v = match name {
        "M_PI_F" | "M_PI" => std::f32::consts::PI,
        "M_PI_2_F" | "M_PI_2" => std::f32::consts::FRAC_PI_2,
        "M_PI_4_F" | "M_PI_4" => std::f32::consts::FRAC_PI_4,
        "M_1_PI_F" | "M_1_PI" => std::f32::consts::FRAC_1_PI,
        "M_2_PI_F" | "M_2_PI" => std::f32::consts::FRAC_2_PI,
        "M_E_F" | "M_E" => std::f32::consts::E,
        "M_SQRT2_F" | "M_SQRT2" => std::f32::consts::SQRT_2,
        "M_SQRT1_2_F" | "M_SQRT1_2" => std::f32::consts::FRAC_1_SQRT_2,
        "M_LN2_F" | "M_LN2" => std::f32::consts::LN_2,
        "M_LN10_F" | "M_LN10" => std::f32::consts::LN_10,
        "M_LOG2E_F" | "M_LOG2E" => std::f32::consts::LOG2_E,
        "M_LOG10E_F" | "M_LOG10E" => std::f32::consts::LOG10_E,
        _ => return None,
    };
    Some(v)
}

fn flatten_exprs<'a>(items: &'a [Expr], out: &mut Vec<&'a Expr>) {
    for it in items {
        if let Expr::InitList(inner) = it {
            flatten_exprs(inner, out);
        } else {
            out.push(it);
        }
    }
}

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
                    if items.len() != *n as usize {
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
                let norm = normalize_call_name(name);
                if let Some(result) = self.try_call_user(ctx, norm, args)? {
                    return Ok(result);
                }
                // Try template instantiation for user-defined template functions.
                if let Some(result) = self.try_call_template_user(ctx, norm, args)? {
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
        let arg_types: Vec<Ty> = arg_vals
            .iter()
            .map(|v| self.val_type(v))
            .collect::<Result<_, _>>()?;

        let mut scored: Vec<(usize, u32)> = Vec::new();
        for &idx in &candidates {
            let f = &self.funcs[idx];
            let mut total = 0u32;
            let mut ok = true;
            for (at, p) in arg_types.iter().zip(f.params.iter()) {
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
                return Ok(Some(self.call_user_with_vals(ctx, idx, arg_vals)?));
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
        Ok(Some(self.call_user_with_vals(ctx, idx, arg_vals)?))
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
        self.call_user_with_vals(ctx, idx, arg_vals)
    }

    fn try_call_template_user(
        &mut self,
        ctx: &mut FnCtx,
        name: &str,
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
        let arg_types: Vec<Ty> = arg_vals
            .iter()
            .map(|v| self.val_type(v))
            .collect::<Result<_, _>>()?;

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
            // Deduce type params from args.
            for (p, at) in tmpl.func.params.iter().zip(arg_types.iter()) {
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
        Ok(Some(self.call_user_with_vals(ctx, idx, arg_vals)?))
    }

    fn call_user_with_vals(
        &mut self,
        ctx: &mut FnCtx,
        idx: usize,
        arg_vals: Vec<Val>,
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
        for (v, p) in arg_vals.into_iter().zip(f.params.iter()) {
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
            _ => 0x10,       // seq_cst
        }
    }

    fn atomic_scope_and_class(sc: u32) -> (u32, u32) {
        if sc == SC_WORKGROUP {
            (2, 0x100) // Workgroup scope, WorkgroupMemory
        } else {
            (1, 0x200) // Device scope, CrossWorkgroupMemory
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
            let sem = Self::atomic_order_semantics(order) | 0x200;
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
                let sem_id = self.const_u32(Self::atomic_order_semantics(order) | class)?;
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
                let sem_id = self.const_u32(Self::atomic_order_semantics(order) | class)?;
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
                let sem_id = self.const_u32(Self::atomic_order_semantics(order) | class)?;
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
                    _ => 0x10,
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
                let equal_sem = self.const_u32(success_bits | class)?;
                let unequal_sem = self.const_u32(failure_bits | class)?;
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
                Ok(Val::R(out, pointee))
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
                let sem_id = self.const_u32(Self::atomic_order_semantics(order) | class)?;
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
                if name == "simd_is_last" {
                    return Err("`simd_is_last` is not supported by this MSL frontend".into());
                }
                let scope = self.simd_scope()?;
                let tid = self.ty_id(&Ty::Bool)?;
                let out = self.id();
                self.emit(ctx, 333, &[tid, out, scope]); // OpGroupNonUniformElect
                Ok(Val::R(out, Ty::Bool))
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
                let op_id = self.const_u32(group_op)?;
                let tid = self.ty_id(&ty)?;
                let out = self.id();
                self.emit(ctx, opcode, &[tid, out, scope, op_id, id]);
                Ok(Val::R(out, ty))
            }
            _ => Err(format!("unsupported SIMD-group intrinsic `{name}`")),
        }
    }

    fn intrinsic(&mut self, ctx: &mut FnCtx, name: &str, args: &[Expr]) -> Result<Val, String> {
        if name.starts_with("atomic_") {
            return self.atomic_intrinsic(ctx, name, args);
        }
        if name.starts_with("simd_") {
            return self.simd_intrinsic(ctx, name, args);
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
                    if flags & 0xE != 0 {
                        semantics |= 0x200; // CrossWorkgroupMemory
                    }
                    if is_simd {
                        semantics |= 0x80; // SubgroupMemory
                    }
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
            "rint" => self.ext_unary_float(ctx, name, args, GLSL_ROUND),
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
                self.emit(ctx, 192, &[tid, id, ids[0]]); // OpBitCount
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
                if args.len() != 2 && args.len() != 3 {
                    return Err(format!(
                        "texture.sample expects 2 or 3 arguments, found {}",
                        args.len()
                    ));
                }
                let sampler = self.texture_sampler_arg(ctx, args, 0, "sample")?;
                let (coord, cty) = self.eval_arg_r(ctx, args, 1)?;
                let target = sample_coord_ty(&img)?;
                let coord = self.coerce(ctx, coord, &cty, &target)?;
                let sampled = self.make_sampled_image(ctx, id, &img, is_ptr, sampler)?;
                let res_ty = if img.depth == 1 {
                    Ty::Float(32)
                } else {
                    Ty::Vector(img.sampled.clone(), 4)
                };
                let rtid = self.ty_id(&res_ty)?;
                let out = self.id();
                let mut ops = vec![rtid, out, sampled, coord];
                let mut opcode = 87u32; // OpImageSampleImplicitLod
                if let Some(extra) = args.get(2) {
                    let (sopts, explicit) = self.sample_option_operands(ctx, extra, &target)?;
                    if explicit {
                        opcode = 88; // OpImageSampleExplicitLod
                    }
                    ops.extend_from_slice(&sopts);
                }
                self.emit(ctx, opcode, &ops);
                Ok(Val::R(out, res_ty))
            }
            "sample_compare" => {
                if img.sampled_flag != 1 {
                    return Err("`sample_compare` requires a texture with access::sample".into());
                }
                if img.depth != 1 {
                    return Err("`sample_compare` requires a depth texture".into());
                }
                if args.len() != 3 && args.len() != 4 {
                    return Err(format!(
                        "texture.sample_compare expects 3 or 4 arguments, found {}",
                        args.len()
                    ));
                }
                let sampler = self.texture_sampler_arg(ctx, args, 0, "sample_compare")?;
                let (coord, cty) = self.eval_arg_r(ctx, args, 1)?;
                let target = sample_coord_ty(&img)?;
                let coord = self.coerce(ctx, coord, &cty, &target)?;
                let (dref, dty) = self.eval_arg_r(ctx, args, 2)?;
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
                if let Some(extra) = args.get(3) {
                    let (sopts, explicit) = self.sample_option_operands(ctx, extra, &target)?;
                    if explicit {
                        opcode = 90; // OpImageSampleDrefExplicitLod
                    }
                    ops.extend_from_slice(&sopts);
                }
                self.emit(ctx, opcode, &ops);
                Ok(Val::R(out, res_ty))
            }
            "gather" => {
                if img.sampled_flag != 1 {
                    return Err("`gather` requires a texture with access::sample".into());
                }
                if args.len() < 2 || args.len() > 4 {
                    return Err(format!(
                        "texture.gather expects 2 to 4 arguments, found {}",
                        args.len()
                    ));
                }
                let sampler = self.texture_sampler_arg(ctx, args, 0, "gather")?;
                let (coord, cty) = self.eval_arg_r(ctx, args, 1)?;
                let target = sample_coord_ty(&img)?;
                let coord = self.coerce(ctx, coord, &cty, &target)?;
                let mut comp_val = 0i64;
                let mut offset: Option<u32> = None;
                if args.len() == 3 {
                    match self.const_case_i64(&args[2]) {
                        Ok(v) => comp_val = v,
                        Err(_) => {
                            let (oid, oty) = self.eval_arg_r(ctx, args, 2)?;
                            if !matches!(&oty, Ty::Vector(e, _) if matches!(**e, Ty::Int(_, _))) {
                                return Err("`gather` third argument must be a component constant or integer offset vector".into());
                            }
                            let target_off = Self::texture_offset_ty(&img)?;
                            offset = Some(self.coerce(ctx, oid, &oty, &target_off)?);
                        }
                    }
                } else if args.len() == 4 {
                    let v = self.const_case_i64(&args[2]).map_err(|_| {
                        "`gather` component must be a compile-time integer constant".to_string()
                    })?;
                    comp_val = v;
                    offset = Some(self.eval_texture_offset(ctx, &args[3], &img, "gather")?);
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
                if args.len() != 3 && args.len() != 4 {
                    return Err(format!(
                        "texture.gather_compare expects 3 or 4 arguments, found {}",
                        args.len()
                    ));
                }
                let sampler = self.texture_sampler_arg(ctx, args, 0, "gather_compare")?;
                let (coord, cty) = self.eval_arg_r(ctx, args, 1)?;
                let target = sample_coord_ty(&img)?;
                let coord = self.coerce(ctx, coord, &cty, &target)?;
                let (dref, dty) = self.eval_arg_r(ctx, args, 2)?;
                if !matches!(scalar_elem(&dty), Some(Ty::Float(_)) | Some(Ty::Int(_, _))) {
                    return Err("`gather_compare` reference value must be a float scalar".into());
                }
                let dref = self.coerce(ctx, dref, &dty, &Ty::Float(32))?;
                let offset = if args.len() == 4 {
                    Some(self.eval_texture_offset(ctx, &args[3], &img, "gather_compare")?)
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
                if img.sampled_flag != 2 {
                    return Err(
                        "`read` requires a texture declared with access::read or access::read_write"
                            .into(),
                    );
                }
                if args.is_empty() || args.len() > 2 {
                    return Err(format!(
                        "texture.read expects 1 or 2 arguments, found {}",
                        args.len()
                    ));
                }
                let (coord, cty) = self.eval_arg_r(ctx, args, 0)?;
                let target = read_coord_ty(&img)?;
                let coord = self.coerce(ctx, coord, &cty, &target)?;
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
                if args.len() == 2 {
                    let (lid, lty) = self.eval_arg_r(ctx, args, 1)?;
                    if !matches!(lty, Ty::Int(_, _)) {
                        return Err("texture.read coordinate/lod argument must be an integer".into());
                    }
                    let l = self.coerce(ctx, lid, &lty, &Ty::Int(32, false))?;
                    // Multisampled storage images use the Sample operand; others use Lod.
                    ops.push(if img.ms { 0x40 } else { 0x2 });
                    ops.push(l);
                }
                self.emit(ctx, 98, &ops);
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
                if args.len() < 2 || args.len() > 3 {
                    return Err(format!("texture.write expects 2 or 3 arguments, found {}", args.len()));
                }
                let (texel, tety) = self.eval_arg_r(ctx, args, 0)?;
                let (coord, cty) = self.eval_arg_r(ctx, args, 1)?;
                let target = read_coord_ty(&img)?;
                let coord = self.coerce(ctx, coord, &cty, &target)?;
                let image = if is_ptr { let t = Ty::Image(Box::new(img.clone())); self.load(ctx, id, &t)? } else { id };
                let res_ty = Ty::Vector(img.sampled.clone(), 4);
                let texel = self.coerce(ctx, texel, &tety, &res_ty)?;
                let mut ops = vec![image, coord, texel];
                if args.len() == 3 {
                    let (lid, lty) = self.eval_arg_r(ctx, args, 2)?;
                    if !matches!(lty, Ty::Int(_, _)) {
                        return Err("texture.write lod/sample argument must be an integer".into());
                    }
                    let l = self.coerce(ctx, lid, &lty, &Ty::Int(32, false))?;
                    // Multisampled storage images use the Sample operand; others use Lod.
                    ops.push(if img.ms { 0x40 } else { 0x2 });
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
        let mut default_label = merge_label;
        for (i, case) in cases.iter().enumerate() {
            if case.values.is_empty() { default_label = ctx.blocks[case_blocks[i]].label; break; }
        }

        // Try constant-folded OpSwitch first.
        let mut const_values: Vec<Vec<i64>> = Vec::with_capacity(cases.len());
        let mut all_const = true;
        for case in cases {
            let mut vs = Vec::new();
            for vexpr in &case.values {
                match self.const_case_i64(vexpr) {
                    Ok(v) => vs.push(v),
                    Err(_) => { all_const = false; break; }
                }
            }
            const_values.push(vs);
            if !all_const { break; }
        }

        if all_const {
            self.emit(ctx, 247, &[merge_label, 0]); // OpSelectionMerge
            let mut ops: Vec<u32> = vec![sel_id, default_label];
            for (i, case) in cases.iter().enumerate() {
                let label = ctx.blocks[case_blocks[i]].label;
                for lit in &const_values[i] {
                    ops.push(*lit as u32);
                    ops.push(label);
                }
                let _ = case;
            }
            self.emit(ctx, 248, &ops); // OpSwitch
        } else {
            // Non-literal case expressions: lower to if-else chain.
            // cur is already the current block.
            for (i, case) in cases.iter().enumerate() {
                if case.values.is_empty() {
                    self.emit_branch(ctx, ctx.blocks[case_blocks[i]].label);
                    break;
                }
                let mut cond_id: Option<u32> = None;
                for vexpr in &case.values {
                    let v = self.eval(ctx, vexpr)?;
                    let (vid, vty) = self.as_rvalue(ctx, v)?;
                    let vcoerced = self.coerce(ctx, vid, &vty, selector_ty)?;
                    let eq_ty = self.ty_id(&Ty::Bool)?;
                    let eq_id = self.id();
                    self.emit(ctx, 170, &[eq_ty, eq_id, sel_id, vcoerced]); // OpIEqual
                    cond_id = Some(match cond_id {
                        None => eq_id,
                        Some(prev) => {
                            let or_id = self.id();
                            let bool_ty = self.ty_id(&Ty::Bool)?;
                            self.emit(ctx, 167, &[bool_ty, or_id, prev, eq_id]); // OpLogicalOr
                            or_id
                        }
                    });
                }
                let cond = cond_id.ok_or_else(|| "switch case missing condition".to_string())?;
                let next_check = self.new_block(ctx);
                let next_label = ctx.blocks[next_check].label;
                self.emit(ctx, 247, &[merge_label, 0]); // OpSelectionMerge
                self.emit(ctx, 250, &[cond, ctx.blocks[case_blocks[i]].label, next_label]); // OpBranchConditional
                ctx.blocks[ctx.cur].terminated = true;
                ctx.cur = next_check;
                // if last non-default case falls through checks, go to default
                let is_last = i + 1 == cases.len() || cases[i + 1..].iter().all(|c| c.values.is_empty());
                if is_last {
                    // emit default jump after loop
                }
            }
            if !ctx.terminated() {
                self.emit_branch(ctx, default_label);
            }
        }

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
            Stmt::Block(stmts) => {
                ctx.scopes.push(HashMap::new());
                for st in stmts {
                    self.emit_stmt(ctx, st)?;
                }
                ctx.scopes.pop();
                Ok(())
            }
            Stmt::Decl(ty, name, init) => {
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
                if cty != Ty::Bool {
                    return Err("if condition must be a scalar bool".into());
                }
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
                if let Some(c) = cond {
                    let cv = self.eval(ctx, c)?;
                    let (cid, cty) = self.as_rvalue(ctx, cv)?;
                    if cty != Ty::Bool {
                        return Err("for-loop condition must be a scalar bool".into());
                    }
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
                let cv = self.eval(ctx, cond)?;
                let (cid, cty) = self.as_rvalue(ctx, cv)?;
                if cty != Ty::Bool {
                    return Err("while-loop condition must be a scalar bool".into());
                }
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
                if cty != Ty::Bool {
                    return Err("do-while condition must be a scalar bool".into());
                }
                self.emit_branch_cond(ctx, cid, body_label, merge_label);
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
        self.interface.push(id);
        self.decorate(id, DEC_DESCRIPTOR_SET, &[set]);
        self.decorate(id, DEC_BINDING, &[binding]);
        Ok(id)
    }

    fn add_io_var(&mut self, ty: &Ty, sc: u32) -> Result<u32, String> {
        let tid = self.ty_id_ptr(ty, sc)?;
        let id = self.id();
        self.globals_code.extend([hdr(59, 4), tid, id, sc]);
        self.interface.push(id);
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
                self.setup_buffer_param(ctx, p, n, set)?;
            } else if let Some(n) = attr_num(&p.attrs, "threadgroup") {
                self.setup_threadgroup_param(ctx, p, n)?;
            } else if let Some(n) = attr_num(&p.attrs, "texture") {
                self.setup_texture_param(ctx, p, n, set)?;
            } else if let Some(n) = attr_num(&p.attrs, "sampler") {
                self.setup_sampler_param(ctx, p, n, set)?;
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
        self.setup_outputs(ctx, &f.ret)?;
        Ok(())
    }

    fn setup_globals(&mut self, set: u32) -> Result<(), String> {
        let globals = self.globals.clone();
        for g in &globals {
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
                    self.global_plain_vars.insert(g.name.clone(), Local { ptr: var_id, ty: g.ty.clone() });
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
                    self.bindings.push(BindingInfo { set, binding, msl_index: binding, kind, stage: self.stage });
                    self.global_var_map.insert(g.name.clone(), Val::Buf(BufferRef { ptr: var_id, elem: laid, is_array: is_ptr, sc }));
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
        _n: u32,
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
        let var_ty = if is_ptr {
            // Represent as an unsized-like array not supported; require explicit array type.
            // Common case is `threadgroup T*` used as an array - model as runtime-sized? Not legal for Workgroup.
            // Fallback: treat as a single element pointer.
            elem.clone()
        } else {
            elem.clone()
        };
        let ptr_ty = Ty::Ptr(Box::new(var_ty.clone()), SC_WORKGROUP);
        let ptr_ty_id = self.ty_id(&ptr_ty)?;
        let var_id = self.id();
        self.globals_code.extend([hdr(59, 4), ptr_ty_id, var_id, SC_WORKGROUP]);
        if is_ptr {
            ctx.names.insert(p.name.clone(), Val::Buf(BufferRef { ptr: var_id, elem: var_ty, is_array: true, sc: SC_WORKGROUP }));
        } else {
            ctx.names.insert(p.name.clone(), Val::Buf(BufferRef { ptr: var_id, elem: var_ty, is_array: false, sc: SC_WORKGROUP }));
        }
        Ok(())
    }

    fn setup_buffer_param(
        &mut self,
        ctx: &mut FnCtx,
        p: &Param,
        n: u32,
        set: u32,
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
        let var_id = self.add_global_var(&wrapper, sc, set, n)?;
        let kind = if sc == SC_UNIFORM {
            BindingKind::UniformBuffer
        } else {
            BindingKind::StorageBuffer
        };
        self.bindings.push(BindingInfo {
            set,
            binding: n,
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
        let var_id = self.add_global_var(&var_ty, SC_UNIFORM_CONSTANT, set, 64 + n)?;
        self.bindings.push(BindingInfo {
            set,
            binding: 64 + n,
            msl_index: n,
            kind: BindingKind::SampledImage,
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
    ) -> Result<(), String> {
        if p.ty != Ty::Sampler {
            return Err(format!("sampler parameter `{}` must have type sampler", p.name));
        }
        let var_id = self.add_global_var(&Ty::Sampler, SC_UNIFORM_CONSTANT, set, 96 + n)?;
        self.bindings.push(BindingInfo {
            set,
            binding: 96 + n,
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
            let var_id = self.add_io_var(&vec3u, SC_INPUT)?;
            self.decorate(var_id, DEC_BUILTIN, &[BI_NUM_WORKGROUPS]);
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
        let var_id = self.add_io_var(&ty, SC_INPUT)?;
        self.decorate(var_id, DEC_BUILTIN, &[bi]);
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
                let id = self.add_io_var(&want_ty, SC_INPUT)?;
                self.decorate(id, DEC_BUILTIN, &[bi]);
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
            f.params.iter().map(|p| p.ty.clone()).collect()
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
        self.emit_stmt(&mut ctx, &body)?;
        for bi in 0..ctx.blocks.len() {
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

fn vertex_scalar_info(ty: &Ty) -> Result<(u32, ScalarKind), String> {
    let (elem, n) = match ty {
        Ty::Vector(e, n) => ((**e).clone(), *n),
        Ty::Float(_) | Ty::Int(..) => (ty.clone(), 1),
        other => return Err(format!("vertex attribute type {other:?} is not supported")),
    };
    let scalar = match elem {
        Ty::Float(_) => ScalarKind::Float,
        Ty::Int(_, true) => ScalarKind::Int,
        Ty::Int(_, false) => ScalarKind::Uint,
        _ => return Err("vertex attribute must be numeric".into()),
    };
    Ok((n, scalar))
}

fn workgroup_size_of(attrs: &[Attr]) -> Result<[u32; 3], String> {
    for a in attrs {
        if a.name == "threads_per_threadgroup" || a.name == "numthreads" {
            let nums: Vec<u32> = a
                .args
                .iter()
                .filter_map(|x| match x {
                    AttrArg::Num(n) => Some(*n),
                    _ => None,
                })
                .collect();
            if nums.len() != 3 {
                return Err(format!(
                    "`{}` requires three integer arguments",
                    a.name
                ));
            }
            if nums.iter().any(|n| *n == 0) {
                return Err("workgroup dimensions must be non-zero".into());
            }
            return Ok([nums[0], nums[1], nums[2]]);
        }
    }
    Ok([1, 1, 1])
}

impl Param {
    fn space_or_default(&self) -> u32 {
        self.space.unwrap_or(SC_UNIFORM)
    }
}

// ---------------------------------------------------------------------------
// Module assembly and validation
// ---------------------------------------------------------------------------

fn validate_words(words: &[u32], bound: u32) -> Result<(), String> {
    if words.len() < 5 {
        return Err("internal: SPIR-V module is truncated".into());
    }
    if words[0] != 0x0723_0203 {
        return Err("internal: bad SPIR-V magic number".into());
    }
    if words[1] != 0x0001_0300 {
        return Err("internal: bad SPIR-V version word".into());
    }
    if words[3] != bound || bound < 2 || bound > i32::MAX as u32 {
        return Err("internal: bad SPIR-V id bound".into());
    }
    let mut i = 5usize;
    let mut func_depth: i32 = 0;
    while i < words.len() {
        let w = words[i];
        let wc = (w >> 16) as usize;
        let op = w & 0xffff;
        if wc == 0 {
            return Err(format!("internal: zero word count at word {i} context {:?}", &words[i.saturating_sub(6)..(i+6).min(words.len())]));
        }
        if i + wc > words.len() {
            return Err(format!(
                "internal: instruction (opcode {op}) at word {i} overruns the module"
            ));
        }
        if op == 54 {
            func_depth += 1;
            if wc != 5 {
                return Err("internal: malformed OpFunction".into());
            }
        } else if op == 56 {
            func_depth -= 1;
            if func_depth < 0 {
                return Err("internal: unbalanced OpFunctionEnd".into());
            }
        }
        i += wc;
    }
    if i != words.len() {
        return Err("internal: SPIR-V instruction stream has trailing words".into());
    }
    if func_depth != 0 {
        return Err("internal: unbalanced OpFunction/OpFunctionEnd".into());
    }
    Ok(())
}

fn compile_module(module: Module, idx: usize) -> Result<CompiledMsl, String> {
    let f = module
        .funcs
        .get(idx)
        .ok_or_else(|| "internal: bad function index".to_string())?;
    if f.stage.is_none() {
        return Err(format!("`{}` is not a stage entry point", f.name));
    }
    if f.body.is_none() {
        return Err(format!("entry point `{}` has no function body", f.name));
    }
    if f.ret != Ty::Void && matches!(f.stage, Some(Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh | Stage::RayGeneration | Stage::Intersection | Stage::AnyHit | Stage::ClosestHit | Stage::Miss | Stage::Callable)) {
        return Err(format!("{} entry `{}` must return void", f.stage.unwrap().as_str(), f.name));
    }
    let name = f.name.clone();
    let mut c = Compiler::new(module)?;
    c.compile_function(idx)?;
    let stage = c.stage;
    let fid = c.func_ids[idx];
    match stage {
        Stage::Object | Stage::Mesh => {
            c.capability(5265); // MeshShadingEXT
        }
        Stage::RayGeneration
        | Stage::Intersection
        | Stage::AnyHit
        | Stage::ClosestHit
        | Stage::Miss
        | Stage::Callable => {
            c.capability(5353); // RayTracingKHR
        }
        Stage::Vertex | Stage::Fragment | Stage::Kernel | Stage::Tile => {}
    }

    let enc = encode_str(&name);
    let mut entry = Vec::new();
    entry.push(hdr(
        15,
        3 + enc.len() as u32 + c.interface.len() as u32,
    ));
    entry.push(stage.execution_model());
    entry.push(fid);
    entry.extend(enc);
    entry.extend_from_slice(&c.interface);

    let mut modes = Vec::new();
    match stage {
        Stage::Fragment => {
            modes.extend_from_slice(&[hdr(16, 3), fid, 7]); // OriginUpperLeft
        }
        Stage::Kernel | Stage::Tile => {
            modes.extend_from_slice(&[
                hdr(16, 6),
                fid,
                17, // LocalSize
                c.workgroup_size[0],
                c.workgroup_size[1],
                c.workgroup_size[2],
            ]);
        }
        Stage::Mesh => {
            // MeshEXT requires OutputVertices/OutputPrimitives/OutputTrianglesEXT modes
            // when fully specified; we emit LocalSize as a safe default for compute-like
            // setup and leave mesh-specific outputs to explicit mesh support.
            modes.extend_from_slice(&[
                hdr(16, 6),
                fid,
                17, // LocalSize
                c.workgroup_size[0],
                c.workgroup_size[1],
                c.workgroup_size[2],
            ]);
        }
        Stage::Object => {
            modes.extend_from_slice(&[
                hdr(16, 6),
                fid,
                17, // LocalSize
                c.workgroup_size[0],
                c.workgroup_size[1],
                c.workgroup_size[2],
            ]);
        }
        Stage::Vertex
        | Stage::RayGeneration
        | Stage::Intersection
        | Stage::AnyHit
        | Stage::ClosestHit
        | Stage::Miss
        | Stage::Callable => {}
    }

    let mut words = Vec::with_capacity(
        5 + c.caps.len()
            + c.ext_imports.len()
            + 3
            + entry.len()
            + modes.len()
            + c.annotations.len()
            + c.decls.len()
            + c.globals_code.len()
            + c.funcs_code.len(),
    );
    words.push(0x0723_0203);
    words.push(0x0001_0300);
    words.push(0);
    words.push(c.next_id);
    words.push(0);
    words.extend_from_slice(&c.caps);
    words.extend_from_slice(&c.ext_imports);
    words.extend_from_slice(&[hdr(14, 3), 0, 1]); // Logical, GLSL450
    words.extend_from_slice(&entry);
    words.extend_from_slice(&modes);
    words.extend_from_slice(&c.annotations);
    words.extend_from_slice(&c.decls);
    words.extend_from_slice(&c.globals_code);
    words.extend_from_slice(&c.funcs_code);
    validate_words(&words, c.next_id)?;
    let mut bytes = Vec::with_capacity(words.len() * 4);
    for w in &words {
        bytes.extend_from_slice(&w.to_le_bytes());
    }
    Ok(CompiledMsl {
        spirv: bytes,
        stage,
        entry_point: name,
        workgroup_size: c.workgroup_size,
        bindings: c.bindings,
        vertex_inputs: c.vertex_inputs,
    })
}

