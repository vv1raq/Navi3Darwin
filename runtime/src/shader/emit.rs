//! Lower the supported subset of textual LLVM IR from Metal AIR to SPIR-V
//! 1.3. Unsupported instructions, types, CFG shapes and globals are reported
//! as errors instead of being skipped or replaced with zero.
//!
//! This is not an AIR metadata or Metal ABI frontend: stage metadata is
//! stripped by `air::parse`, entry-point interface lists are empty, and
//! `addrspace(1)`/`addrspace(2)` globals receive synthetic sequential bindings.
//! `shader::compile` validates the result with `spirv-val`.

use crate::shader::air::{ParsedAir, Stage};
use crate::shader::ir::{self, Function, Global, Ty};
use std::collections::{HashMap, HashSet};

mod cfg;
mod inst;

#[derive(Clone, Debug)]
pub(super) struct Val {
    pub id: u32,
    pub ty: Ty,
}

#[derive(Clone, Debug)]
pub(super) struct GlobalInfo {
    pub var_id: u32,
    pub ty: Ty,
    pub sc: u32,
    pub addrspace: u32,
    pub descriptor: bool,
}

pub(super) struct LoopInfo {
    pub merge: usize,
    pub cont: usize,
}

#[derive(Clone, Debug)]
pub(super) enum KernelParamBinding {
    /// Storage buffer global variable (runtime-array wrapper) for a buffer arg.
    Buffer { var_id: u32, elem_ty: Ty, sc: u32 },
    /// Built-in GlobalInvocationId input variable for thread_position_in_grid.
    ThreadPositionInGrid { var_id: u32, scalar_ty: Ty },
}

pub fn emit(parsed: &ParsedAir) -> Result<Vec<u8>, String> {
    let module = ir::parse_module(&parsed.llvm_ir)?;
    let mut e = Emitter::new();
    e.named = module.named_types.clone();
    e.capability(1); // Shader
    e.memory_model(0, 1); // Logical, GLSL450

    for f in &module.functions {
        if e.func_ids.contains_key(&f.name) {
            return Err(format!("duplicate function @{}", f.name));
        }
        let id = e.id();
        e.func_ids.insert(f.name.clone(), id);
        e.functions.insert(f.name.clone(), f.clone());
    }
    let entry_idx = module
        .functions
        .iter()
        .position(|f| f.name == parsed.entry_point)
        .ok_or_else(|| format!("entry point @{} not defined", parsed.entry_point))?;
    let entry_fn = &module.functions[entry_idx];
    if entry_fn.ret != Ty::Void {
        return Err(format!(
            "entry point @{} must have signature void () for SPIR-V",
            parsed.entry_point
        ));
    }

    for g in &module.globals {
        e.add_global(g)?;
    }

    // Lower supported AIR kernel arguments into SPIR-V interface variables.
    let mut kernel_bindings: HashMap<String, KernelParamBinding> = HashMap::new();
    let mut interface: Vec<u32> = Vec::new();
    if !parsed.kernel_args.is_empty() {
        if !matches!(parsed.stage, Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh) {
            return Err("AIR kernel argument metadata is only supported for compute-like kernels".into());
        }
        if entry_fn.params.len() != parsed.kernel_args.len() {
            return Err(format!(
                "entry point @{} parameter count ({}) does not match AIR kernel arg metadata ({})",
                parsed.entry_point,
                entry_fn.params.len(),
                parsed.kernel_args.len()
            ));
        }
        for (p, arg) in entry_fn.params.iter().zip(parsed.kernel_args.iter()) {
            let pname = p.name.clone().ok_or_else(|| {
                format!(
                    "entry point @{} parameter {} must be named for AIR kernel arg lowering",
                    parsed.entry_point, arg.index
                )
            })?;
            match &arg.kind {
                crate::shader::air::KernelArgKind::Buffer { location_index, .. } => {
                    let sc = match &p.ty {
                        Ty::OpaquePtr(1) | Ty::OpaquePtr(2) => 12u32, // StorageBuffer
                        Ty::OpaquePtr(as_) => {
                            return Err(format!(
                                "AIR buffer arg %{pname} must be ptr addrspace(1) (or 2), got addrspace({as_})"
                            ))
                        }
                        other => {
                            return Err(format!(
                                "AIR buffer arg %{pname} must be a pointer parameter, got {other:?}"
                            ))
                        }
                    };
                    let elem_ty = infer_buffer_elem_type(entry_fn, &pname)?;
                    let var_id = e.add_runtime_array_buffer_global(&pname, &elem_ty, sc, *location_index)?;
                    // SPIR-V 1.3 entry interfaces only list Input and Output variables.
                    kernel_bindings.insert(
                        pname,
                        KernelParamBinding::Buffer { var_id, elem_ty, sc },
                    );
                }
                crate::shader::air::KernelArgKind::ThreadPositionInGrid => {
                    let scalar_ty = match &p.ty {
                        Ty::Int(32, _) | Ty::Int(64, _) => p.ty.clone(),
                        other => {
                            return Err(format!(
                                "AIR thread_position_in_grid arg %{pname} must be i32 or i64, got {other:?}"
                            ))
                        }
                    };
                    let var_id = e.add_builtin_u32_vec3_input(28)?; // GlobalInvocationId
                    interface.push(var_id);
                    kernel_bindings.insert(
                        pname,
                        KernelParamBinding::ThreadPositionInGrid { var_id, scalar_ty },
                    );
                }
            }
        }
    } else if !entry_fn.params.is_empty() {
        return Err(format!(
            "entry point @{} must have signature void () for SPIR-V",
            parsed.entry_point
        ));
    }

    let entry_id = e.func_ids[&parsed.entry_point];
    let exec = match parsed.stage {
        Stage::Vertex => 0,      // Vertex
        Stage::Fragment => 4,    // Fragment
        Stage::Kernel => 5,      // GLCompute
        Stage::Object => 5267,   // TaskEXT
        Stage::Mesh => 5266,     // MeshEXT
        Stage::Tile => 5,        // GLCompute (tile-kernel style)
        Stage::RayGeneration => 5313,
        Stage::Intersection => 5314,
        Stage::AnyHit => 5315,
        Stage::ClosestHit => 5316,
        Stage::Miss => 5317,
        Stage::Callable => 5318,
    };
    match parsed.stage {
        Stage::Object | Stage::Mesh => e.capability(5265), // MeshShadingEXT
        Stage::RayGeneration
        | Stage::Intersection
        | Stage::AnyHit
        | Stage::ClosestHit
        | Stage::Miss
        | Stage::Callable => e.capability(5353), // RayTracingKHR
        Stage::Vertex | Stage::Fragment | Stage::Kernel | Stage::Tile => {}
    }
    e.entry_point(exec, &parsed.entry_point, entry_id, &interface);
    match parsed.stage {
        Stage::Fragment => e.execution_mode(entry_id, 7, &[]), // OriginUpperLeft
        Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh => {
            e.execution_mode(entry_id, 17, &[1, 1, 1]); // LocalSize
        }
        Stage::Vertex
        | Stage::RayGeneration
        | Stage::Intersection
        | Stage::AnyHit
        | Stage::ClosestHit
        | Stage::Miss
        | Stage::Callable => {}
    }

    e.kernel_bindings = kernel_bindings;
    let order = cfg::call_order(&module.functions)?;
    for idx in order {
        e.emit_function(&module.functions[idx], &parsed.entry_point)?;
    }
    Ok(e.into_bytes())
}

fn infer_buffer_elem_type(f: &Function, param: &str) -> Result<Ty, String> {
    // Minimal inference for AIR buffer args: look for the first GEP/load/store
    // that uses the param directly and take its element/base type.
    let mut found: Option<Ty> = None;
    for b in &f.blocks {
        for inst in &b.insts {
            let line = inst.trim();
            if let Some(rest) = line.strip_prefix("store ") {
                // store <ty> ..., ptr addrspace(1) %param
                let parts = ir::split_top_level(rest, ',');
                if parts.len() >= 2 {
                    let ptr_part = parts[1].trim();
                    if operand_mentions_param(ptr_part, param) {
                        let (ty, _) = ir::parse_type(parts[0].trim(), &HashMap::new())
                            .map_err(|e| format!("cannot infer buffer element type for %{param}: {e}"))?;
                        if !matches!(ty, Ty::Void | Ty::OpaquePtr(_) | Ty::Ptr(..)) {
                            found.get_or_insert(ty);
                        }
                    }
                }
            }
            let rhs = line.split_once('=').map(|(_, r)| r.trim()).unwrap_or(line);
            if let Some(rest) = rhs.strip_prefix("load ") {
                let s = rest.trim().strip_prefix("volatile ").unwrap_or(rest.trim());
                let parts = ir::split_top_level(s, ',');
                if parts.len() >= 2 && operand_mentions_param(parts[1], param) {
                    let (ty, _) = ir::parse_type(parts[0].trim(), &HashMap::new())
                        .map_err(|e| format!("cannot infer buffer element type for %{param}: {e}"))?;
                    if !matches!(ty, Ty::Void | Ty::OpaquePtr(_) | Ty::Ptr(..)) {
                        found.get_or_insert(ty);
                    }
                }
            }
            if let Some(rest) = rhs.strip_prefix("getelementptr ") {
                let mut s = rest.trim();
                loop {
                    let first = s.split_whitespace().next().unwrap_or("");
                    if matches!(first, "inbounds" | "inrange" | "nuw" | "nusw") {
                        s = s[first.len()..].trim_start();
                    } else {
                        break;
                    }
                }
                let parts = ir::split_top_level(s, ',');
                if parts.len() >= 2 && operand_mentions_param(parts[1], param) {
                    let (ty, _) = ir::parse_type(parts[0].trim(), &HashMap::new())
                        .map_err(|e| format!("cannot infer buffer element type for %{param}: {e}"))?;
                    if !matches!(ty, Ty::Void | Ty::OpaquePtr(_) | Ty::Ptr(..)) {
                        found.get_or_insert(ty);
                    }
                }
            }
        }
    }
    found.ok_or_else(|| {
        format!(
            "cannot infer AIR buffer element type for %{param}; use the buffer in a typed GEP/load/store"
        )
    })
}

fn operand_mentions_param(operand: &str, param: &str) -> bool {
    // conservative token check
    let needle = format!("%{param}");
    operand
        .split(|c: char| !(c.is_ascii_alphanumeric() || c == '_' || c == '.' || c == '%'))
        .any(|t| t == needle)
}

pub(super) struct Emitter {
    pub named: HashMap<String, Ty>,
    pub functions: HashMap<String, Function>,
    pub caps: Vec<u32>,
    pub cap_set: HashSet<u32>,
    pub mem_model: Vec<u32>,
    pub entry: Vec<u32>,
    pub modes: Vec<u32>,
    pub annot: Vec<u32>,
    pub decls: Vec<u32>,
    pub body: Vec<u32>,
    pub next_id: u32,
    pub func_ids: HashMap<String, u32>,
    pub globals: HashMap<String, GlobalInfo>,
    pub next_binding: u32,
    pub type_cache: HashMap<Ty, u32>,
    pub const_cache: HashMap<(Ty, String), u32>,
    pub null_cache: HashMap<u32, u32>,
    pub undef_cache: HashMap<u32, u32>,
    pub decorated_arrays: HashSet<u32>,
    pub decorated_structs: HashSet<u32>,
    pub kernel_bindings: HashMap<String, KernelParamBinding>,
    pub kernel_thread_id_setups: Vec<(u32, u32, Ty)>, // (var_id,res_id,scalar_ty)
    // Current function state.
    pub vals: HashMap<String, Val>,
    pub prevals: HashMap<String, Val>,
    pub ids: HashMap<String, u32>,
    pub labels: HashMap<String, u32>,
    pub allocas: Vec<(u32, u32)>, // (pointer type id, variable id)
    pub cur_ret: Ty,
}

impl Emitter {
    fn new() -> Self {
        Self {
            named: HashMap::new(),
            functions: HashMap::new(),
            caps: Vec::new(),
            cap_set: HashSet::new(),
            mem_model: Vec::new(),
            entry: Vec::new(),
            modes: Vec::new(),
            annot: Vec::new(),
            decls: Vec::new(),
            body: Vec::new(),
            next_id: 1,
            func_ids: HashMap::new(),
            globals: HashMap::new(),
            next_binding: 0,
            type_cache: HashMap::new(),
            const_cache: HashMap::new(),
            null_cache: HashMap::new(),
            undef_cache: HashMap::new(),
            decorated_arrays: HashSet::new(),
            decorated_structs: HashSet::new(),
            kernel_bindings: HashMap::new(),
            kernel_thread_id_setups: Vec::new(),
            vals: HashMap::new(),
            prevals: HashMap::new(),
            ids: HashMap::new(),
            labels: HashMap::new(),
            allocas: Vec::new(),
            cur_ret: Ty::Void,
        }
    }

    pub(super) fn id(&mut self) -> u32 {
        let i = self.next_id;
        self.next_id += 1;
        i
    }

    pub(super) fn capability(&mut self, cap: u32) {
        if self.cap_set.insert(cap) {
            self.caps.push(hdr(17, 2));
            self.caps.push(cap);
        }
    }

    fn memory_model(&mut self, addr: u32, model: u32) {
        self.mem_model.push(hdr(14, 3));
        self.mem_model.extend([addr, model]);
    }

    fn entry_point(&mut self, model: u32, name: &str, entry_id: u32, interface: &[u32]) {
        let enc = encode_str(name);
        self.entry.push(hdr(15, 3 + enc.len() as u32 + interface.len() as u32));
        self.entry.push(model);
        self.entry.push(entry_id);
        self.entry.extend(enc);
        self.entry.extend_from_slice(interface);
    }

    fn execution_mode(&mut self, entry_id: u32, mode: u32, ops: &[u32]) {
        self.modes.push(hdr(16, 3 + ops.len() as u32));
        self.modes.push(entry_id);
        self.modes.push(mode);
        self.modes.extend(ops);
    }

    pub(super) fn ty_id(&mut self, ty: &Ty) -> Result<u32, String> {
        if let Some(id) = self.type_cache.get(ty) {
            return Ok(*id);
        }
        let id = self.id();
        let mut ins = Vec::new();
        match ty {
            Ty::Void => {
                ins.push(hdr(19, 2));
                ins.push(id);
            }
            Ty::Bool => {
                ins.push(hdr(20, 2));
                ins.push(id);
            }
            Ty::Int(w, signed) => {
                match w {
                    8 => self.capability(39),  // Int8
                    16 => self.capability(22), // Int16
                    64 => self.capability(11), // Int64
                    _ => {}
                }
                ins.extend([hdr(21, 4), id, *w, if *signed { 1 } else { 0 }]);
            }
            Ty::Float(w) => {
                match w {
                    16 => self.capability(9), // Float16
                    64 => self.capability(10), // Float64
                    _ => {}
                }
                ins.extend([hdr(22, 3), id, *w]);
            }
            Ty::Ptr(pointee, sc) => {
                let p = self.ty_id(pointee)?;
                ins.extend([hdr(32, 4), id, *sc, p]);
            }
            Ty::Array(elem, n) => {
                if *n == 0 || *n > i32::MAX as u32 {
                    return Err(format!("unsupported array length {n}"));
                }
                let e = self.ty_id(elem)?;
                let len = self.const_i32(*n as i32)?;
                ins.extend([hdr(28, 4), id, e, len]);
            }
            Ty::RuntimeArray(elem) => {
                let e = self.ty_id(elem)?;
                ins.extend([hdr(29, 3), id, e]); // OpTypeRuntimeArray
            }
            Ty::Vector(elem, n) => {
                if !(2..=4).contains(n) {
                    return Err(format!("unsupported vector component count {n}"));
                }
                let e = self.ty_id(elem)?;
                ins.extend([hdr(23, 4), id, e, *n]);
            }
            Ty::Struct(fields) => {
                let mut fs = Vec::new();
                for f in fields {
                    fs.push(self.ty_id(f)?);
                }
                ins.push(hdr(30, 2 + fs.len() as u32));
                ins.push(id);
                ins.extend(fs);
            }
            Ty::OpaquePtr(_) => return Err("opaque pointer type cannot be emitted".into()),
        }
        // Synthetic type ids are allocated before children in some branches;
        // insert only after children are emitted, then append definitions.
        self.type_cache.insert(ty.clone(), id);
        self.decls.extend(ins);
        Ok(id)
    }

    pub(super) fn const_i32(&mut self, v: i32) -> Result<u32, String> {
        self.const_of(&Ty::Int(32, true), &v.to_string())
    }

    pub(super) fn null_const(&mut self, ty: &Ty) -> Result<u32, String> {
        if matches!(ty, Ty::Ptr(..) | Ty::OpaquePtr(_) | Ty::Void) {
            return Err(format!("null constant of type {ty:?} is not supported"));
        }
        let tid = self.ty_id(ty)?;
        if let Some(id) = self.null_cache.get(&tid) {
            return Ok(*id);
        }
        let id = self.id();
        self.decls.extend([hdr(46, 3), tid, id]);
        self.null_cache.insert(tid, id);
        Ok(id)
    }

    pub(super) fn undef_value(&mut self, ty: &Ty) -> Result<u32, String> {
        let tid = self.ty_id(ty)?;
        if let Some(id) = self.undef_cache.get(&tid) {
            return Ok(*id);
        }
        let id = self.id();
        self.decls.extend([hdr(1, 3), tid, id]);
        self.undef_cache.insert(tid, id);
        Ok(id)
    }

    pub(super) fn const_of(&mut self, ty: &Ty, text: &str) -> Result<u32, String> {
        let text = text.trim();
        let key = (ty.clone(), text.to_string());
        if let Some(id) = self.const_cache.get(&key) {
            return Ok(*id);
        }
        let id = if text == "undef" {
            self.undef_value(ty)?
        } else if text == "poison" {
            return Err(format!("poison constant of type {ty:?} is unsupported"));
        } else if text == "zeroinitializer" {
            self.null_const(ty)?
        } else if text == "null" {
            return Err(format!("null constant of type {ty:?} is unsupported"));
        } else {
            match ty {
                Ty::Bool => {
                    let v = match text {
                        "true" | "1" => 41u32,
                        "false" | "0" => 42u32,
                        _ => return Err(format!("bad bool constant: {text}")),
                    };
                    let tid = self.ty_id(ty)?;
                    let id = self.id();
                    self.decls.extend([hdr(v, 3), tid, id]);
                    id
                }
                Ty::Int(w, signed) => {
                    let v = parse_int(text)?;
                    let mask = if *w >= 128 { u128::MAX } else { (1u128 << *w) - 1 };
                    let mut bits = (v as u128) & mask;
                    if *signed && *w < 32 && (bits & (1u128 << (*w - 1))) != 0 {
                        // SPIR-V requires high-order literal bits to be sign
                        // extended for signed integer types narrower than 32.
                        bits |= !mask;
                    }
                    let nwords = if *w <= 32 { 1 } else { 2 };
                    let tid = self.ty_id(ty)?;
                    let id = self.id();
                    self.decls.push(hdr(43, 3 + nwords as u32));
                    self.decls.extend([tid, id]);
                    self.decls.push(bits as u32);
                    if nwords == 2 {
                        self.decls.push((bits >> 32) as u32);
                    }
                    id
                }
                Ty::Float(w) => {
                    let (bits, nwords) = parse_float_bits(text, *w)?;
                    let tid = self.ty_id(ty)?;
                    let id = self.id();
                    self.decls.push(hdr(43, 3 + nwords as u32));
                    self.decls.extend([tid, id, bits as u32]);
                    if nwords == 2 {
                        self.decls.push((bits >> 32) as u32);
                    }
                    id
                }
                Ty::Struct(fields) => {
                    let inner = text
                        .strip_prefix('{')
                        .and_then(|s| s.strip_suffix('}'))
                        .ok_or_else(|| format!("bad struct constant: {text}"))?;
                    let parts = ir::split_top_level(inner, ',');
                    if parts.iter().filter(|p| !p.trim().is_empty()).count() != fields.len() {
                        return Err(format!("struct constant field count mismatch: {text}"));
                    }
                    let mut elems = Vec::new();
                    for (field, part) in fields.iter().zip(parts.iter().filter(|p| !p.trim().is_empty())) {
                        let value = strip_optional_const_type(&self.named, field, part)?;
                        elems.push(self.const_of(field, value)?);
                    }
                    let tid = self.ty_id(ty)?;
                    let id = self.id();
                    self.decls.push(hdr(44, 3 + elems.len() as u32));
                    self.decls.extend([tid, id]);
                    self.decls.extend(elems);
                    id
                }
                Ty::Array(elem, n) => {
                    let inner = text
                        .strip_prefix('[')
                        .and_then(|s| s.strip_suffix(']'))
                        .ok_or_else(|| format!("bad array constant: {text}"))?;
                    let parts: Vec<&str> = ir::split_top_level(inner, ',').into_iter().filter(|p| !p.trim().is_empty()).collect();
                    if parts.len() != *n as usize {
                        return Err(format!("array constant length mismatch: {text}"));
                    }
                    let mut elems = Vec::new();
                    for part in parts {
                        let value = strip_optional_const_type(&self.named, elem, part)?;
                        elems.push(self.const_of(elem, value)?);
                    }
                    let tid = self.ty_id(ty)?;
                    let id = self.id();
                    self.decls.push(hdr(44, 3 + elems.len() as u32));
                    self.decls.extend([tid, id]);
                    self.decls.extend(elems);
                    id
                }
                Ty::Vector(elem, n) => {
                    let inner = text
                        .strip_prefix('<')
                        .and_then(|s| s.strip_suffix('>'))
                        .ok_or_else(|| format!("bad vector constant: {text}"))?;
                    let parts: Vec<&str> = ir::split_top_level(inner, ',').into_iter().filter(|p| !p.trim().is_empty()).collect();
                    if parts.len() != *n as usize {
                        return Err(format!("vector constant length mismatch: {text}"));
                    }
                    let mut elems = Vec::new();
                    for part in parts {
                        let value = strip_optional_const_type(&self.named, elem, part)?;
                        elems.push(self.const_of(elem, value)?);
                    }
                    let tid = self.ty_id(ty)?;
                    let id = self.id();
                    self.decls.push(hdr(44, 3 + elems.len() as u32));
                    self.decls.extend([tid, id]);
                    self.decls.extend(elems);
                    id
                }
                Ty::Ptr(..) | Ty::OpaquePtr(_) | Ty::Void | Ty::RuntimeArray(_) => {
                    return Err(format!("constant of type {ty:?} is not supported: {text}"));
                }
            }
        };
        self.const_cache.insert(key, id);
        Ok(id)
    }

    pub(super) fn add_runtime_array_buffer_global(
        &mut self,
        name: &str,
        elem_ty: &Ty,
        sc: u32,
        binding: u32,
    ) -> Result<u32, String> {
        if !matches!(sc, 12) {
            return Err(format!("buffer arg @{name} must use StorageBuffer storage class"));
        }
        if matches!(elem_ty, Ty::Void | Ty::OpaquePtr(_) | Ty::Ptr(..) | Ty::RuntimeArray(_)) {
            return Err(format!("unsupported AIR buffer element type for @{name}: {elem_ty:?}"));
        }
        let runtime = Ty::RuntimeArray(Box::new(elem_ty.clone()));
        self.decorate_layout(&runtime)?; // ArrayStride
        let block = Ty::Struct(vec![runtime]);
        let block_id = self.ty_id(&block)?;
        if self.decorated_structs.insert(block_id) {
            self.annot.push(hdr(71, 3));
            self.annot.extend([block_id, 2]); // Block
            self.annot.push(hdr(72, 5));
            self.annot.extend([block_id, 0, 35, 0]); // member 0 Offset 0
        }
        let var_ty = Ty::Ptr(Box::new(block), sc);
        let ptr_ty = self.ty_id(&var_ty)?;
        let var_id = self.id();
        self.decls.push(hdr(59, 4));
        self.decls.extend([ptr_ty, var_id, sc]); // OpVariable
        self.annot.extend([hdr(71, 4), var_id, 34, 0]); // DescriptorSet 0
        self.annot.extend([hdr(71, 4), var_id, 33, binding]); // Binding
        Ok(var_id)
    }

    pub(super) fn add_builtin_u32_vec3_input(&mut self, builtin: u32) -> Result<u32, String> {
        // vec3<u32>
        let vec_ty = Ty::Vector(Box::new(Ty::Int(32, false)), 3);
        let ptr_ty = Ty::Ptr(Box::new(vec_ty), 1); // Input
        let ptr_ty_id = self.ty_id(&ptr_ty)?;
        let var_id = self.id();
        self.decls.push(hdr(59, 4));
        self.decls.extend([ptr_ty_id, var_id, 1]); // OpVariable Input
        self.annot.extend([hdr(71, 4), var_id, 11, builtin]); // BuiltIn
        Ok(var_id)
    }

    pub(super) fn add_global(&mut self, g: &Global) -> Result<(), String> {
        let sc = match g.addrspace {
            0 => 6,       // Private
            1 | 2 => 12,  // StorageBuffer
            3 => 4,       // Workgroup
            n => return Err(format!("unsupported global address space {n} on @{}", g.name)),
        };
        if matches!(g.ty, Ty::OpaquePtr(_) | Ty::Void | Ty::Ptr(..)) {
            return Err(format!("unsupported global type on @{}", g.name));
        }
        let descriptor = sc == 12;
        self.decorate_layout(&g.ty)?;
        let var_ty = if descriptor {
            let block = Ty::Struct(vec![g.ty.clone()]);
            let block_id = self.ty_id(&block)?;
            if self.decorated_structs.insert(block_id) {
                self.annot.push(hdr(71, 3));
                self.annot.extend([block_id, 2]); // Block
                self.annot.push(hdr(72, 5));
                self.annot.extend([block_id, 0, 35, 0]); // member 0 Offset 0
            }
            Ty::Ptr(Box::new(block), sc)
        } else {
            Ty::Ptr(Box::new(g.ty.clone()), sc)
        };
        let ptr_ty = self.ty_id(&var_ty)?;
        let var_id = self.id();
        // SPIR-V allows initializers only for Private/Function variables.
        // Workgroup and StorageBuffer contents come from the execution
        // environment (and cannot be zeroed by OpVariable).
        let init_id = if sc == 6 && g.zero_init {
            Some(self.const_of(&g.ty, "zeroinitializer")?)
        } else {
            None
        };
        let wc = if init_id.is_some() { 5 } else { 4 };
        self.decls.push(hdr(59, wc));
        self.decls.extend([ptr_ty, var_id, sc]);
        if let Some(i) = init_id {
            self.decls.push(i);
        }
        if descriptor {
            let binding = self.next_binding;
            self.next_binding += 1;
            self.annot.extend([hdr(71, 4), var_id, 34, 0]); // DescriptorSet 0
            self.annot.extend([hdr(71, 4), var_id, 33, binding]); // Binding
        }
        self.globals.insert(g.name.clone(), GlobalInfo {
            var_id,
            ty: g.ty.clone(),
            sc,
            addrspace: g.addrspace,
            descriptor,
        });
        Ok(())
    }

    fn runtime_array_align(&self, ty: &Ty) -> Result<u32, String> {
        match ty {
            Ty::RuntimeArray(elem) => Ok(self.size_align(elem)?.1),
            _ => Err("not a runtime array".into()),
        }
    }

    pub(super) fn size_align(&self, ty: &Ty) -> Result<(u32, u32), String> {
        match ty {
            Ty::Bool | Ty::Int(32, _) | Ty::Float(32) => Ok((4, 4)),
            Ty::Int(8, _) => Ok((1, 1)),
            Ty::Int(16, _) | Ty::Float(16) => Ok((2, 2)),
            Ty::Int(64, _) | Ty::Float(64) => Ok((8, 8)),
            Ty::Vector(e, n) => {
                let (s, a) = self.size_align(e)?;
                let size = s.checked_mul(*n).ok_or("vector size overflow")?;
                let factor = if *n == 2 { 2 } else { 4 };
                let align = a.checked_mul(factor).ok_or("vector alignment overflow")?;
                Ok((size, align))
            }
            Ty::Array(e, n) => {
                let (s, a) = self.size_align(e)?;
                let stride = round_up(s, a)?;
                let size = stride.checked_mul(*n).ok_or("array size overflow")?;
                Ok((size, a))
            }
            Ty::RuntimeArray(_) => Err("runtime array has no fixed size".into()),
            Ty::Struct(fields) => {
                let mut off = 0u32;
                let mut maxa = 1u32;
                for f in fields {
                    let (s, a) = self.size_align(f)?;
                    off = round_up(off, a)?.checked_add(s).ok_or("struct size overflow")?;
                    maxa = maxa.max(a);
                }
                Ok((round_up(off, maxa)?, maxa))
            }
            _ => Err(format!("type {ty:?} has no storage layout")),
        }
    }

    pub(super) fn decorate_layout(&mut self, ty: &Ty) -> Result<(), String> {
        match ty {
            Ty::Array(elem, _) => {
                self.decorate_layout(elem)?;
                let (s, a) = self.size_align(elem)?;
                let stride = round_up(s, a)?;
                let id = self.ty_id(ty)?;
                if self.decorated_arrays.insert(id) {
                    self.annot.push(hdr(71, 4));
                    self.annot.extend([id, 6, stride]); // ArrayStride
                }
                Ok(())
            }
            Ty::RuntimeArray(elem) => {
                self.decorate_layout(elem)?;
                let (s, a) = self.size_align(elem)?;
                let stride = round_up(s, a)?;
                let id = self.ty_id(ty)?;
                if self.decorated_arrays.insert(id) {
                    self.annot.push(hdr(71, 4));
                    self.annot.extend([id, 6, stride]); // ArrayStride
                }
                Ok(())
            }
            Ty::Struct(fields) => {
                let id = self.ty_id(ty)?;
                if self.decorated_structs.contains(&id) {
                    return Ok(());
                }
                if fields.is_empty() {
                    return Err("empty structs in interface storage are unsupported".into());
                }
                let mut off = 0u32;
                for (i, f) in fields.iter().enumerate() {
                    self.decorate_layout(f)?;
                    if let Ty::RuntimeArray(_) = f {
                        if i + 1 != fields.len() {
                            return Err("runtime array must be the last struct member".into());
                        }
                        let a = self.runtime_array_align(f)?;
                        off = round_up(off, a)?;
                        self.annot.push(hdr(72, 5));
                        self.annot.extend([id, i as u32, 35, off]); // Member Offset
                        // no fixed size to add
                        break;
                    }
                    let (s, a) = self.size_align(f)?;
                    off = round_up(off, a)?;
                    self.annot.push(hdr(72, 5));
                    self.annot.extend([id, i as u32, 35, off]); // Member Offset
                    off = off.checked_add(s).ok_or("struct layout overflow")?;
                }
                self.decorated_structs.insert(id);
                Ok(())
            }
            Ty::Vector(..) => Ok(()),
            Ty::OpaquePtr(_) | Ty::Void | Ty::Ptr(..) => {
                Err(format!("type {ty:?} is not valid in a storage buffer block"))
            }
            _ => Ok(()),
        }
    }

    pub(super) fn emit_function(&mut self, f: &Function, entry_name: &str) -> Result<(), String> {
        let is_entry = f.name == entry_name;
        let has_kernel_bindings = is_entry && !self.kernel_bindings.is_empty();
        for p in &f.params {
            let is_kernel_param = has_kernel_bindings
                && p.name
                    .as_ref()
                    .map(|n| self.kernel_bindings.contains_key(n))
                    .unwrap_or(false);
            if !is_kernel_param && matches!(p.ty, Ty::OpaquePtr(_) | Ty::Ptr(..)) {
                return Err(format!("pointer parameter in function @{} is unsupported", f.name));
            }
            if matches!(p.ty, Ty::Void) {
                return Err(format!("void parameter in function @{}", f.name));
            }
        }
        if matches!(f.ret, Ty::OpaquePtr(_) | Ty::Ptr(..)) {
            return Err(format!("pointer return type in function @{} is unsupported", f.name));
        }
        self.vals.clear();
        self.prevals.clear();
        self.ids.clear();
        self.labels.clear();
        self.allocas.clear();
        self.cur_ret = f.ret.clone();

        let fn_id = *self.func_ids.get(&f.name).ok_or("missing function id")?;
        let ret_id = self.ty_id(&f.ret)?;
        let mut param_types = Vec::new();
        let mut param_ids = Vec::new();
        for p in &f.params {
            let is_kernel_param = has_kernel_bindings
                && p.name
                    .as_ref()
                    .map(|n| self.kernel_bindings.contains_key(n))
                    .unwrap_or(false);
            if is_kernel_param {
                let pname = p.name.clone().unwrap();
                let val = match self.kernel_bindings.get(&pname).cloned() {
                    Some(KernelParamBinding::Buffer { var_id, elem_ty, sc }) => {
                        // Represent as pointer to the runtime-array wrapper so GEP can
                        // emit OpAccessChain %var %0 %index.
                        Val { id: var_id, ty: Ty::Ptr(Box::new(Ty::RuntimeArray(Box::new(elem_ty))), sc) }
                    }
                    Some(KernelParamBinding::ThreadPositionInGrid { var_id, scalar_ty }) => {
                        // Reserve ids; actual load/extract emitted in prelude.
                        let id = self.id();
                        self.kernel_thread_id_setups.push((var_id, id, scalar_ty.clone()));
                        Val { id, ty: scalar_ty }
                    }
                    None => return Err(format!("missing kernel binding for %{pname}")),
                };
                if self.vals.contains_key(&pname) {
                    return Err(format!("duplicate parameter %{pname} in @{}", f.name));
                }
                self.vals.insert(pname, val);
                continue;
            }
            param_types.push(self.ty_id(&p.ty)?);
            let id = self.id();
            param_ids.push(id);
            if let Some(n) = &p.name {
                if self.vals.contains_key(n) {
                    return Err(format!("duplicate parameter %{n} in @{}", f.name));
                }
                self.vals.insert(n.clone(), Val { id, ty: p.ty.clone() });
            }
        }
        let mut fn_words = vec![ret_id];
        fn_words.extend(&param_types);
        let fn_ty = self.id();
        self.decls.push(hdr(33, 3 + param_types.len() as u32));
        self.decls.push(fn_ty);
        self.decls.extend(fn_words);

        // Reserve block label ids.
        for b in &f.blocks {
            if self.labels.contains_key(&b.label) {
                return Err(format!("duplicate block label %{} in @{}", b.label, f.name));
            }
            let id = self.id();
            self.labels.insert(b.label.clone(), id);
        }

        // Pre-scan allocas and assignment result names.
        for (bi, b) in f.blocks.iter().enumerate() {
            for inst in &b.insts {
                if let Some((lhs, rhs)) = split_assign(inst) {
                    let name = parse_name(lhs)?;
                    if self.ids.contains_key(&name) || self.vals.contains_key(&name) {
                        return Err(format!("duplicate SSA name %{name} in @{}", f.name));
                    }
                    let id = self.id();
                    self.ids.insert(name.clone(), id);
                    if let Some(rest) = rhs.strip_prefix("alloca ") {
                        if bi != 0 {
                            return Err(format!(
                                "alloca outside the entry block is unsupported in @{}",
                                f.name
                            ));
                        }
                        let (ty, count) = parse_alloca(rest, &self.named)?;
                        if matches!(ty, Ty::Void | Ty::OpaquePtr(_) | Ty::Ptr(..)) {
                            return Err(format!("unsupported alloca type {ty:?} in @{}", f.name));
                        }
                        let alloc_ty = if count == 1 {
                            ty
                        } else {
                            Ty::Array(Box::new(ty), count)
                        };
                        let pty = Ty::Ptr(Box::new(alloc_ty), 7); // Function
                        let ptr_ty_id = self.ty_id(&pty)?;
                        self.allocas.push((ptr_ty_id, id));
                        let v = Val { id, ty: pty };
                        self.vals.insert(name, v);
                    } else if let Some(ty) = infer_result_ty(&rhs, &self.named) {
                        if !matches!(ty, Ty::OpaquePtr(_) | Ty::Void) {
                            self.prevals.insert(name, Val { id, ty });
                        }
                    }
                }
            }
        }

        self.body.push(hdr(54, 5));
        self.body.extend([ret_id, fn_id, 0, fn_ty]);
        for (id, p) in param_ids.iter().zip(f.params.iter()) {
            let tid = self.ty_id(&p.ty)?;
            self.body.push(hdr(55, 3));
            self.body.extend([tid, *id]);
        }
        let result = self.lower_function_body(f);
        self.body.push(hdr(56, 1)); // OpFunctionEnd
        result
    }

    fn into_bytes(self) -> Vec<u8> {
        let header = [0x0723_0203, 0x0001_0300, 0, self.next_id, 0];
        header
            .iter()
            .chain(&self.caps)
            .chain(&self.mem_model)
            .chain(&self.entry)
            .chain(&self.modes)
            .chain(&self.annot)
            .chain(&self.decls)
            .chain(&self.body)
            .flat_map(|w| w.to_le_bytes())
            .collect()
    }
}

fn round_up(v: u32, a: u32) -> Result<u32, String> {
    if a <= 1 {
        Ok(v)
    } else {
        let x = v.checked_add(a - 1).ok_or("layout overflow")?;
        Ok(x / a * a)
    }
}

pub(super) fn hdr(opcode: u32, word_count: u32) -> u32 {
    (word_count << 16) | opcode
}

fn encode_str(s: &str) -> Vec<u32> {
    let mut b = s.as_bytes().to_vec();
    b.push(0);
    while b.len() % 4 != 0 {
        b.push(0);
    }
    b.chunks(4)
        .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect()
}

pub(super) fn split_assign(line: &str) -> Option<(&str, String)> {
    let (l, r) = line.split_once('=')?;
    let l = l.trim();
    if l.starts_with('%') {
        Some((l, r.trim().to_string()))
    } else {
        None
    }
}

pub(super) fn parse_name(tok: &str) -> Result<String, String> {
    let t = tok.trim();
    if !t.starts_with('%') {
        return Err(format!("expected SSA name, got {tok}"));
    }
    let n = t.trim_start_matches('%').trim_matches('"');
    if n.is_empty() {
        return Err("empty SSA name".into());
    }
    Ok(n.to_string())
}

fn parse_alloca(rest: &str, named: &HashMap<String, Ty>) -> Result<(Ty, u32), String> {
    let parts = ir::split_top_level(rest, ',');
    let (ty, tail) = ir::parse_type(parts[0].trim(), named)?;
    if !tail.trim().is_empty() {
        return Err(format!("bad alloca type: {rest}"));
    }
    let mut count = 1u32;
    let mut explicit_count = false;
    for p in &parts[1..] {
        let p = p.trim();
        if p.is_empty() {
            continue;
        }
        if let Some(a) = p.strip_prefix("align ") {
            let n = a
                .trim()
                .parse::<u32>()
                .map_err(|_| format!("bad alloca alignment: {p}"))?;
            if n == 0 || !n.is_power_of_two() {
                return Err(format!("bad alloca alignment: {p}"));
            }
            continue;
        }
        if explicit_count {
            return Err("alloca has multiple count operands".into());
        }
        explicit_count = true;
        if p.starts_with('%') {
            return Err("dynamic alloca is unsupported".into());
        }
        let (cty, cv) = ir::parse_type(p, named)?;
        if !matches!(cty, Ty::Int(..)) {
            return Err(format!("unsupported alloca count type: {p}"));
        }
        let cv = cv.trim();
        if cv.starts_with('%') {
            return Err("dynamic alloca is unsupported".into());
        }
        let n = parse_int(cv)?;
        if n <= 0 || n > u32::MAX as i128 {
            return Err("invalid alloca count".into());
        }
        if n != 1 {
            return Err("alloca element counts other than 1 are unsupported; allocate an array type instead".into());
        }
        count = n as u32;
    }
    Ok((ty, count))
}

fn strip_optional_const_type<'a>(
    named: &HashMap<String, Ty>,
    ty: &Ty,
    part: &'a str,
) -> Result<&'a str, String> {
    let p = part.trim();
    let Ok((ann, rest)) = ir::parse_type(p, named) else {
        return Ok(p);
    };
    if rest.trim().is_empty() {
        return Ok(p);
    }
    if &ann != ty {
        return Err(format!("constant element type mismatch: expected {ty:?}, got {ann:?}"));
    }
    Ok(rest.trim())
}

fn parse_int(s: &str) -> Result<i128, String> {
    let t = s.trim().trim_end_matches(',');
    t.parse::<i128>()
        .or_else(|_| t.parse::<u128>().map(|v| v as i128))
        .map_err(|_| format!("bad integer literal: {s}"))
}

fn parse_float_bits(s: &str, width: u32) -> Result<(u64, u32), String> {
    let t = s.trim();
    if let Some(hex) = t.strip_prefix("0xH") {
        if width != 16 || hex.len() != 4 {
            return Err(format!("bad half hex float: {s}"));
        }
        let bits = u16::from_str_radix(hex, 16).map_err(|_| format!("bad half hex float: {s}"))?;
        return Ok((bits as u64, 1));
    }
    if let Some(hex) = t.strip_prefix("0x") {
        // LLVM textual IR encodes hex floating-point literals as a 64-bit
        // double bit pattern for float, double and half types.
        if hex.is_empty() || hex.len() > 16 {
            return Err(format!("bad hex float: {s}"));
        }
        let bits = u64::from_str_radix(hex, 16).map_err(|_| format!("bad hex float: {s}"))?;
        match width {
            64 => Ok((bits, 2)),
            32 => Ok(((f64::from_bits(bits) as f32).to_bits() as u64, 1)),
            16 => Ok((f32_to_f16(f64::from_bits(bits) as f32) as u64, 1)),
            _ => Err(format!("unsupported float width {width}")),
        }
    } else {
        match width {
            64 => Ok((t.parse::<f64>().map_err(|_| format!("bad float: {s}"))?.to_bits(), 2)),
            32 => Ok((t.parse::<f32>().map_err(|_| format!("bad float: {s}"))?.to_bits() as u64, 1)),
            16 => Ok((f32_to_f16(t.parse::<f32>().map_err(|_| format!("bad float: {s}"))?) as u64, 1)),
            _ => Err(format!("unsupported float width {width}")),
        }
    }
}

fn f32_to_f16(v: f32) -> u16 {
    let b = v.to_bits();
    let sign = ((b >> 16) & 0x8000) as u16;
    let exp = ((b >> 23) & 0xff) as i32;
    let mant = b & 0x7f_ffff;
    if exp == 255 {
        return sign | 0x7c00 | if mant != 0 { 0x200 } else { 0 };
    }
    let e = exp - 127 + 15;
    if e >= 31 {
        return sign | 0x7c00;
    }
    let sig = (mant | 0x80_0000) as u64;
    if e >= 1 {
        let mut m = round_shift(sig, 13) as u32;
        let mut e = e;
        if m >= 0x800 {
            e += 1;
            m = 0x400;
        }
        if e >= 31 {
            return sign | 0x7c00;
        }
        return sign | ((e as u16) << 10) | ((m & 0x3ff) as u16);
    }
    let shift = (14 - e) as u32;
    let m = round_shift(sig, shift);
    // m == 0x400 is exactly the minimum normal half encoding.
    sign | (m as u16)
}

fn round_shift(v: u64, shift: u32) -> u64 {
    if shift == 0 {
        return v;
    }
    if shift >= 64 {
        return 0;
    }
    let q = v >> shift;
    let rem = v & ((1u64 << shift) - 1);
    let half = 1u64 << (shift - 1);
    if rem > half || (rem == half && (q & 1) == 1) {
        q + 1
    } else {
        q
    }
}

/// Infer result types for SSA values that may be referenced by phis before
/// their defining block is lowered. All integer results are canonical signed
/// SPIR-V integers; unsigned types are emitted only transiently inside the
/// instruction that requires them.
fn infer_result_ty(rhs: &str, named: &HashMap<String, Ty>) -> Option<Ty> {
    let (op, rest) = rhs.trim().split_once(' ').unwrap_or((rhs.trim(), ""));
    let rest = rest.trim();
    let usable = |t: &Ty| !matches!(t, Ty::OpaquePtr(_) | Ty::Void | Ty::Ptr(..));
    let first_ty = |s: &str| -> Option<Ty> {
        let (t, _) = ir::parse_type(s.trim(), named).ok()?;
        if usable(&t) { Some(t) } else { None }
    };
    match op {
        "add" | "sub" | "mul" | "and" | "or" | "xor" | "fadd" | "fsub" | "fmul"
        | "fdiv" | "frem" | "fmod" | "neg" | "fneg" | "udiv" | "sdiv" | "urem"
        | "srem" | "shl" | "lshr" | "ashr" | "phi" => first_ty(rest),
        "icmp" | "fcmp" => Some(Ty::Bool),
        "select" => {
            let parts = ir::split_top_level(rest, ',');
            if parts.len() != 3 {
                return None;
            }
            let (t, tail) = ir::parse_type(parts[1].trim(), named).ok()?;
            if tail.trim().is_empty() || !usable(&t) {
                return None;
            }
            Some(t)
        }
        "load" => first_ty(rest.strip_prefix("volatile ").unwrap_or(rest)),
        "trunc" | "zext" | "sext" | "fptrunc" | "fpext" | "sitofp" | "uitofp"
        | "fptosi" | "fptoui" | "bitcast" => {
            let p = rest.split_once(" to ")?.1.trim();
            let (t, tail) = ir::parse_type(p, named).ok()?;
            if tail.trim().is_empty() && usable(&t) { Some(t) } else { None }
        }
        "call" | "tail" | "musttail" | "notail" => {
            let mut r = if op == "call" { rest } else { rest.strip_prefix("call ")?.trim() };
            r = r
                .strip_prefix("fastcc ")
                .or_else(|| r.strip_prefix("ccc "))
                .unwrap_or(r)
                .trim();
            let (t, tail) = ir::parse_type(r, named).ok()?;
            if tail.trim_start().starts_with('@') && usable(&t) { Some(t) } else { None }
        }
        _ => None,
    }
}



