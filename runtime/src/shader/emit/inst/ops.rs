use super::super::inst::PtrArg;
use super::*;
use crate::shader::ir;
use std::collections::HashSet;

/// Convert an integer value to an unsigned SPIR-V type of the same width.
/// Textual LLVM integers are stored canonically as signed SPIR-V integers so
/// phis/selects/calls never see signedness mismatches; opcodes that require
/// unsigned operands/results get a local OpBitcast instead.
fn to_unsigned(e: &mut Emitter, v: Val) -> Result<Val, String> {
    let Ty::Int(w, _) = v.ty else {
        return Err(format!("expected integer operand, got {:?}", v.ty));
    };
    e.coerce(v, &Ty::Int(w, false))
}

fn emit_binary_result(
    e: &mut Emitter,
    lhs: Option<&str>,
    code: u32,
    ty: &Ty,
    a: u32,
    b: u32,
) -> Result<(), String> {
    let (dst, res) = e.result_id(lhs)?;
    let tid = e.ty_id(ty)?;
    e.body.push(hdr(code, 5));
    e.body.extend([tid, res, a, b]);
    e.set_result(&dst, res, ty.clone());
    Ok(())
}

pub(super) fn lower_binary(
    e: &mut Emitter,
    lhs: Option<&str>,
    op: &str,
    rest: &str,
) -> Result<(), String> {
    let parts = ir::split_top_level(rest, ',');
    if parts.len() != 2 {
        return Err(format!("instruction '{op}' expects two operands"));
    }
    let a = e.parse_typed(parts[0])?;
    let b = e.parse_operand_of_type(parts[1], &a.ty)?;
    if !compatible_type(&a.ty, &b.ty) {
        return Err(format!("operand type mismatch in '{op}': {:?} vs {:?}", a.ty, b.ty));
    }
    let b = e.coerce(b, &a.ty)?;
    match (&a.ty, op) {
        (ty, "fadd" | "fsub" | "fmul" | "fdiv" | "frem" | "fmod")
            if matches!(ty, Ty::Float(_)) || matches!(ty, Ty::Vector(el,_) if matches!(**el,Ty::Float(_))) => {
            let code = match op {
                "fadd" => 129,
                "fsub" => 131,
                "fmul" => 133,
                "fdiv" => 136,
                "frem" => 140,
                _ => 141,
            };
            emit_binary_result(e, lhs, code, &a.ty, a.id, b.id)
        }
        (Ty::Bool, "and" | "or" | "xor") => {
            let code = match op {
                "and" => 167, // LogicalAnd
                "or" => 166,  // LogicalOr
                _ => 165,     // LogicalNotEqual == xor on i1
            };
            emit_binary_result(e, lhs, code, &Ty::Bool, a.id, b.id)
        }
        (Ty::Int(w, _), "add" | "sub" | "mul" | "udiv" | "sdiv" | "urem" | "srem"
        | "and" | "or" | "xor" | "shl" | "lshr" | "ashr") => {
            let w = *w;
            let canonical = Ty::Int(w, true);
            let a = e.coerce(a, &canonical)?;
            let b = e.coerce(b, &canonical)?;
            let (code, unsigned) = match op {
                "add" => (128, false),
                "sub" => (130, false),
                "mul" => (132, false),
                "udiv" => (134, true),
                "sdiv" => (135, false),
                "urem" => (137, true),
                "srem" => (138, false),
                "and" => (199, false),
                "or" => (197, false),
                "xor" => (198, false),
                "shl" => (196, true),
                "lshr" => (194, true),
                "ashr" => (195, false),
                _ => return Err(format!("unsupported integer binary op {op}")),
            };
            if !unsigned {
                return emit_binary_result(e, lhs, code, &canonical, a.id, b.id);
            }
            let uty = Ty::Int(w, false);
            let au = to_unsigned(e, a)?;
            let bu = to_unsigned(e, b)?;
            let utid = e.ty_id(&uty)?;
            let (dst, res) = e.result_id(lhs)?;
            let tmp = e.id();
            e.body.push(hdr(code, 5));
            e.body.extend([utid, tmp, au.id, bu.id]);
            let ctid = e.ty_id(&canonical)?;
            e.body.push(hdr(124, 4)); // OpBitcast back to canonical integer type
            e.body.extend([ctid, res, tmp]);
            e.set_result(&dst, res, canonical);
            Ok(())
        }
        (t, _) => Err(format!("invalid operand type {t:?} for '{op}'")),
    }
}

pub(super) fn lower_unary(
    e: &mut Emitter,
    lhs: Option<&str>,
    op: &str,
    rest: &str,
) -> Result<(), String> {
    let a = e.parse_typed(rest)?;
    let (code, target, a) = match (&a.ty, op) {
        (Ty::Float(_), "fneg") => (127, a.ty.clone(), a),
        (Ty::Int(w, _), "neg") => {
            let canonical = Ty::Int(*w, true);
            let coerced = e.coerce(a, &canonical)?;
            (126, canonical, coerced)
        }
        (t, _) => return Err(format!("invalid operand type {t:?} for '{op}'")),
    };
    let (dst, res) = e.result_id(lhs)?;
    let tid = e.ty_id(&target)?;
    e.body.push(hdr(code, 4));
    e.body.extend([tid, res, a.id]);
    e.set_result(&dst, res, target);
    Ok(())
}

pub(super) fn lower_icmp(e: &mut Emitter, lhs: Option<&str>, rest: &str) -> Result<(), String> {
    let (pred, ops) = rest.split_once(' ').ok_or("malformed icmp")?;
    let parts = ir::split_top_level(ops, ',');
    if parts.len() != 2 {
        return Err("icmp expects two operands".into());
    }
    let a = e.parse_typed(parts[0])?;
    let b = e.parse_operand_of_type(parts[1], &a.ty)?;
    if !compatible_type(&a.ty, &b.ty) {
        return Err(format!("icmp operand type mismatch: {:?} vs {:?}", a.ty, b.ty));
    }
    let b = e.coerce(b, &a.ty)?;
    let (code, a, b) = match (&a.ty, pred) {
        (Ty::Bool, "eq") => (164, a, b),
        (Ty::Bool, "ne") => (165, a, b),
        (Ty::Bool, _) => return Err(format!("unsupported icmp predicate {pred} on i1")),
        (Ty::Int(w, _), p) => {
            let code = match p {
                "eq" => 170,
                "ne" => 171,
                "ugt" => 172,
                "uge" => 174,
                "ult" => 176,
                "ule" => 178,
                "sgt" => 173,
                "sge" => 175,
                "slt" => 177,
                "sle" => 179,
                _ => return Err(format!("unsupported icmp predicate {p}")),
            };
            let unsigned = matches!(p, "ugt" | "uge" | "ult" | "ule");
            let target = if unsigned {
                Ty::Int(*w, false)
            } else {
                Ty::Int(*w, true)
            };
            let a = e.coerce(a, &target)?;
            let b = e.coerce(b, &target)?;
            (code, a, b)
        }
        (t, _) => return Err(format!("unsupported icmp operand type {t:?}")),
    };
    let (dst, res) = e.result_id(lhs)?;
    let tid = e.ty_id(&Ty::Bool)?;
    e.body.push(hdr(code, 5));
    e.body.extend([tid, res, a.id, b.id]);
    e.set_result(&dst, res, Ty::Bool);
    Ok(())
}

pub(super) fn lower_fcmp(e: &mut Emitter, lhs: Option<&str>, rest: &str) -> Result<(), String> {
    let (pred, ops) = rest.split_once(' ').ok_or("malformed fcmp")?;
    let parts = ir::split_top_level(ops, ',');
    if parts.len() != 2 {
        return Err("fcmp expects two operands".into());
    }
    let a = e.parse_typed(parts[0])?;
    let b = e.parse_operand_of_type(parts[1], &a.ty)?;
    if a.ty != b.ty || !matches!(a.ty, Ty::Float(_)) {
        return Err(format!("invalid fcmp operand types {:?}, {:?}", a.ty, b.ty));
    }
    if pred == "true" || pred == "false" {
        let name = parse_name(lhs.ok_or("fcmp requires a result value")?)?;
        let v = e.const_of(&Ty::Bool, pred)?;
        e.vals.insert(name, Val { id: v, ty: Ty::Bool });
        return Ok(());
    }
    let (dst, res) = e.result_id(lhs)?;
    let bool_tid = e.ty_id(&Ty::Bool)?;
    if pred == "ord" || pred == "uno" {
        // OpOrdered/OpUnordered require the Kernel capability and are not
        // available to Shader modules. Probe each operand for NaN instead:
        // ordered => a == a && b == b, unordered => !(a ==_ord a) || ... .
        if pred == "ord" {
            let t1 = e.id();
            e.body.extend([hdr(180, 5), bool_tid, t1, a.id, a.id]); // OpFOrdEqual
            let t2 = e.id();
            e.body.extend([hdr(180, 5), bool_tid, t2, b.id, b.id]);
            e.body.push(hdr(167, 5)); // OpLogicalAnd
            e.body.extend([bool_tid, res, t1, t2]);
        } else {
            let t1 = e.id();
            e.body.extend([hdr(183, 5), bool_tid, t1, a.id, a.id]); // OpFUnordNotEqual
            let t2 = e.id();
            e.body.extend([hdr(183, 5), bool_tid, t2, b.id, b.id]);
            e.body.push(hdr(166, 5)); // OpLogicalOr
            e.body.extend([bool_tid, res, t1, t2]);
        }
        e.set_result(&dst, res, Ty::Bool);
        return Ok(());
    }
    let code = match pred {
        "oeq" => 180,
        "ueq" => 181,
        "one" => 182,
        "une" => 183,
        "olt" => 184,
        "ult" => 185,
        "ogt" => 186,
        "ugt" => 187,
        "ole" => 188,
        "ule" => 189,
        "oge" => 190,
        "uge" => 191,
        _ => return Err(format!("unsupported fcmp predicate {pred}")),
    };
    e.body.push(hdr(code, 5));
    e.body.extend([bool_tid, res, a.id, b.id]);
    e.set_result(&dst, res, Ty::Bool);
    Ok(())
}

pub(super) fn lower_cast(
    e: &mut Emitter,
    lhs: Option<&str>,
    op: &str,
    rest: &str,
) -> Result<(), String> {
    let (left, right) = rest.split_once(" to ").ok_or_else(|| format!("malformed {op}: {rest}"))?;
    let lt = left.trim();
    let (src_ann, src_rest) = ir::parse_type(lt, &e.named)?;
    let (tgt, tail) = ir::parse_type(right.trim(), &e.named)?;
    if !tail.trim().is_empty() {
        return Err(format!("bad target type in {op}: {right}"));
    }
    if matches!(tgt, Ty::OpaquePtr(_)) {
        if op == "bitcast" && tgt == Ty::OpaquePtr(0) && src_ann == Ty::OpaquePtr(0) {
            let tok = src_rest.trim();
            if tok.starts_with('%') {
                let a = e.lookup_val(tok)?;
                if let Ty::Ptr(_, sc) = &a.ty {
                    if matches!(*sc, 6 | 7) {
                        // Only default-address-space pointers (Private or
                        // Function storage) are identity in opaque LLVM IR.
                        let name = parse_name(lhs.ok_or("bitcast requires result")?)?;
                        e.vals.insert(name, a);
                        return Ok(());
                    }
                }
            }
        }
        return Err(format!("unsupported cast target type in {op}: {right}"));
    }
    if matches!(src_ann, Ty::OpaquePtr(_) | Ty::Void | Ty::Ptr(..))
        || matches!(tgt, Ty::Void | Ty::Ptr(..))
    {
        return Err(format!("unsupported cast operand type in {op}: {left} -> {right}"));
    }
    let a = e.parse_typed(left)?;
    match op {
        "trunc" | "zext" | "sext" => {
            let (Ty::Int(sw, _), Ty::Int(tw, _)) = (&a.ty, &tgt) else {
                return Err(format!("integer cast with bad types: {op} {:?} -> {:?}", a.ty, tgt));
            };
            if op == "trunc" && tw >= sw {
                return Err("trunc must narrow the integer type".into());
            }
            if matches!(op, "zext" | "sext") && tw <= sw {
                return Err("extending cast must widen the integer type".into());
            }
            let sw = *sw;
            let tw = *tw;
            let canonical = Ty::Int(tw, true);
            if op == "sext" {
                let a = e.coerce(a, &Ty::Int(sw, true))?;
                let (dst, res) = e.result_id(lhs)?;
                let tid = e.ty_id(&canonical)?;
                e.body.push(hdr(114, 4)); // OpSConvert
                e.body.extend([tid, res, a.id]);
                e.set_result(&dst, res, canonical);
                return Ok(());
            }
            let src_u = to_unsigned(e, a)?;
            let uty = Ty::Int(tw, false);
            let utid = e.ty_id(&uty)?;
            let (dst, res) = e.result_id(lhs)?;
            let tmp = e.id();
            e.body.push(hdr(113, 4)); // OpUConvert (zero extension / truncation)
            e.body.extend([utid, tmp, src_u.id]);
            let ctid = e.ty_id(&canonical)?;
            e.body.push(hdr(124, 4));
            e.body.extend([ctid, res, tmp]);
            e.set_result(&dst, res, canonical);
            Ok(())
        }
        "fptrunc" | "fpext" => {
            let (Ty::Float(sw), Ty::Float(tw)) = (&a.ty, &tgt) else {
                return Err(format!("float cast with bad types: {op} {:?} -> {:?}", a.ty, tgt));
            };
            if op == "fptrunc" && tw >= sw {
                return Err("fptrunc must narrow the floating type".into());
            }
            if op == "fpext" && tw <= sw {
                return Err("fpext must widen the floating type".into());
            }
            let (dst, res) = e.result_id(lhs)?;
            let tid = e.ty_id(&tgt)?;
            e.body.push(hdr(115, 4)); // OpFConvert
            e.body.extend([tid, res, a.id]);
            e.set_result(&dst, res, tgt);
            Ok(())
        }
        "sitofp" | "uitofp" => {
            let (Ty::Int(w, _), Ty::Float(_)) = (&a.ty, &tgt) else {
                return Err(format!("int-to-float cast with bad types: {op}"));
            };
            let w = *w;
            let a = if op == "sitofp" {
                e.coerce(a, &Ty::Int(w, true))?
            } else {
                to_unsigned(e, a)?
            };
            let (dst, res) = e.result_id(lhs)?;
            let tid = e.ty_id(&tgt)?;
            let code = if op == "sitofp" { 111 } else { 112 };
            e.body.push(hdr(code, 4)); // OpConvertSToF / OpConvertUToF
            e.body.extend([tid, res, a.id]);
            e.set_result(&dst, res, tgt);
            Ok(())
        }
        "fptosi" | "fptoui" => {
            if let (Ty::Vector(src,n),Ty::Vector(dst,m)) = (&a.ty,&tgt) {
                if n != m || !matches!(**src,Ty::Float(_)) || !matches!(**dst,Ty::Int(..)) {
                    return Err(format!("invalid vector conversion {op}"));
                }
                let Ty::Int(width,_) = **dst else {unreachable!()};
                let signed = op == "fptosi";
                let ty = Ty::Vector(Box::new(Ty::Int(width,signed)),*n);
                let tid = e.ty_id(&ty)?;
                let (name,id) = e.result_id(lhs)?;
                e.body.extend([hdr(if signed {110} else {109},4),tid,id,a.id]);
                e.set_result(&name,id,ty);
                return Ok(());
            }
            let (Ty::Float(_), Ty::Int(w, _)) = (&a.ty, &tgt) else {
                return Err(format!("float-to-int cast with bad types: {op}"));
            };
            let w = *w;
            let canonical = Ty::Int(w, true);
            let (dst, res) = e.result_id(lhs)?;
            if op == "fptosi" {
                let tid = e.ty_id(&canonical)?;
                e.body.push(hdr(110, 4)); // OpConvertFToS
                e.body.extend([tid, res, a.id]);
                e.set_result(&dst, res, canonical);
                return Ok(());
            }
            let uty = Ty::Int(w, false);
            let utid = e.ty_id(&uty)?;
            let tmp = e.id();
            e.body.push(hdr(109, 4)); // OpConvertFToU
            e.body.extend([utid, tmp, a.id]);
            let ctid = e.ty_id(&canonical)?;
            e.body.push(hdr(124, 4));
            e.body.extend([ctid, res, tmp]);
            e.set_result(&dst, res, canonical);
            Ok(())
        }
        "bitcast" => {
            let width = |t: &Ty| -> Option<u32> {
                match t {
                    Ty::Int(w, _) => Some(*w),
                    Ty::Float(w) => Some(*w),
                    _ => None,
                }
            };
            let (Some(sw), Some(tw)) = (width(&a.ty), width(&tgt)) else {
                return Err(format!("unsupported bitcast types: {:?} -> {:?}", a.ty, tgt));
            };
            if sw != tw {
                return Err(format!("bitcast width mismatch: {:?} -> {:?}", a.ty, tgt));
            }
            let out = match &tgt {
                Ty::Int(w, _) => Ty::Int(*w, true),
                other => other.clone(),
            };
            let src = match &a.ty {
                Ty::Int(w, _) => Ty::Int(*w, true),
                other => other.clone(),
            };
            let a = e.coerce(a, &src)?;
            if a.ty == out {
                let name = parse_name(lhs.ok_or("bitcast requires result")?)?;
                e.vals.insert(name, a);
                return Ok(());
            }
            let (dst, res) = e.result_id(lhs)?;
            let tid = e.ty_id(&out)?;
            e.body.push(hdr(124, 4)); // OpBitcast
            e.body.extend([tid, res, a.id]);
            e.set_result(&dst, res, out);
            Ok(())
        }
        _ => Err(format!("unsupported cast opcode {op}")),
    }
}

pub(super) fn lower_select(e: &mut Emitter, lhs: Option<&str>, rest: &str) -> Result<(), String> {
    let parts = ir::split_top_level(rest, ',');
    if parts.len() != 3 {
        return Err("select expects three operands".into());
    }
    let cond = e.parse_typed(parts[0])?;
    if cond.ty != Ty::Bool {
        return Err(format!("select condition must be i1/bool, got {:?}", cond.ty));
    }
    let a = e.parse_typed(parts[1])?;
    let b = e.parse_typed(parts[2])?;
    if !compatible_type(&a.ty, &b.ty) {
        return Err(format!("select operand type mismatch: {:?} vs {:?}", a.ty, b.ty));
    }
    let b = e.coerce(b, &a.ty)?;
    let (dst, res) = e.result_id(lhs)?;
    let tid = e.ty_id(&a.ty)?;
    e.body.push(hdr(169, 6)); // OpSelect
    e.body.extend([tid, res, cond.id, a.id, b.id]);
    e.set_result(&dst, res, a.ty);
    Ok(())
}

fn descend_index(ty: &Ty, idx: Option<i128>, what: &str) -> Result<Ty, String> {
    match ty {
        Ty::Array(elem, _) => Ok((**elem).clone()),
        Ty::Struct(fields) => {
            let i = idx.ok_or_else(|| format!("struct GEP index in {what} must be constant"))?;
            if i < 0 || i as usize >= fields.len() {
                return Err(format!("struct GEP index {i} out of bounds"));
            }
            Ok(fields[i as usize].clone())
        }
        other => Err(format!("cannot index into type {other:?} in {what}")),
    }
}

pub(super) fn lower_gep(e: &mut Emitter, lhs: Option<&str>, rest: &str) -> Result<(), String> {
    let mut s = rest.trim();
    loop {
        let first = s.split_whitespace().next().unwrap_or("");
        if matches!(first, "inbounds" | "nuw" | "nusw" | "nneg") {
            s = s[first.len()..].trim_start();
        } else {
            break;
        }
    }
    let parts = ir::split_top_level(s, ',');
    if parts.len() < 3 {
        return Err(format!("getelementptr requires base type, pointer and index: {rest}"));
    }
    let (base_ty, tail) = ir::parse_type(parts[0].trim(), &e.named)?;
    if !tail.trim().is_empty() || matches!(base_ty, Ty::OpaquePtr(_) | Ty::Void | Ty::Ptr(..)) {
        return Err(format!("invalid GEP base type in: {rest}"));
    }
    let ptr = e.parse_ptr_arg(parts[1])?;
    let mut indices = Vec::new();
    // Parse the pointer-offset index (first GEP index).
    let (first_v, first_c) = e.parse_typed_ext(parts[2].trim())?;
    if !matches!(first_v.ty, Ty::Int(..)) {
        return Err(format!("GEP index must be integer, got {:?}", first_v.ty));
    }
    for chunk in &parts[3..] {
        let (v, c) = e.parse_typed_ext(chunk)?;
        if !matches!(v.ty, Ty::Int(..)) {
            return Err(format!("GEP index must be integer, got {:?}", v.ty));
        }
        indices.push((v, c));
    }

    // AIR buffer-arg case: pointer is a StorageBuffer runtime-array wrapper.
    let is_runtime_array_buf = matches!(&ptr, PtrArg::Val { pointee: Ty::RuntimeArray(inner), sc: 12, .. } if **inner == base_ty);
    let workgroup_array = match &ptr {
        PtrArg::Val { pointee: Ty::RuntimeArray(elem), sc: 4, .. } if **elem == base_ty => Some(u32::MAX),
        PtrArg::Val { val, pointee: Ty::Array(elem,n), sc: 4 }
            if **elem == base_ty && e.kernel_bindings.values().any(|b|
                matches!(b, KernelParamBinding::Workgroup{var_id,..} if *var_id == val.id)) => Some(*n),
        _ => None,
    };
    let is_descriptor = matches!(&ptr, PtrArg::Global(g) if g.descriptor);
    let (base_id, sc) = match ptr {
        PtrArg::Val { val, pointee, sc } => {
            if let Ty::RuntimeArray(inner) = &pointee {
                if **inner != base_ty {
                    return Err(format!("GEP base pointee {:?} does not match annotated {base_ty:?}", pointee));
                }
                (val.id, sc)
            } else {
                if pointee != base_ty && workgroup_array.is_none() {
                    return Err(format!("GEP base pointee {:?} does not match annotated {base_ty:?}", pointee));
                }
                (val.id, sc)
            }
        }
        PtrArg::Global(g) => {
            if g.ty != base_ty {
                return Err("GEP on global with wrong base type".into());
            }
            (g.var_id, g.sc)
        }
    };

    let mut cur = base_ty.clone();
    let mut idx_ids = Vec::new();
    if let Some(len) = workgroup_array {
        if first_c.is_some_and(|i| i < 0 || i >= i128::from(len)) {
            return Err("threadgroup array index out of bounds".into());
        }
        idx_ids.push(first_v.id);
    } else if is_runtime_array_buf {
        // OpAccessChain into {RuntimeArray<elem>}: [0 (struct member), element_index]
        idx_ids.push(e.const_i32(0)?);
        if let Some(ci) = first_c {
            if ci < 0 || ci > i32::MAX as i128 {
                return Err(format!("GEP constant index {ci} is out of supported range"));
            }
            idx_ids.push(e.const_i32(ci as i32)?);
        } else {
            idx_ids.push(first_v.id);
        }
        // cur stays base_ty (element type); any further indices index into the element.
    } else {
        // Normal case: first index is pointer offset and must be constant zero.
        if first_c != Some(0) {
            // also allow a constant 0 that wasn't folded? first_c has it
            return Err("GEP pointer-offset index must be constant zero".into());
        }
        if is_descriptor {
            idx_ids.push(e.const_i32(0)?);
        }
    }
    for (v, c) in &indices {
        let next = descend_index(&cur, *c, "getelementptr")?;
        if let Some(ci) = c {
            if *ci < 0 || *ci > i32::MAX as i128 {
                return Err(format!("GEP constant index {ci} is out of supported range"));
            }
            idx_ids.push(e.const_i32(*ci as i32)?);
        } else {
            idx_ids.push(v.id);
        }
        cur = next;
    }
    let result_ptr_ty = Ty::Ptr(Box::new(cur), sc);
    if idx_ids.is_empty() {
        // GEP with only a zero pointer-offset index is pointer-preserving.
        if let Some(l) = lhs {
            let d = parse_name(l)?;
            e.vals.insert(d, Val { id: base_id, ty: result_ptr_ty });
        }
        return Ok(());
    }
    let (d, res) = e.result_id(lhs)?;
    let ptr_tid = e.ty_id(&result_ptr_ty)?;
    e.body.push(hdr(65, 4 + idx_ids.len() as u32)); // OpAccessChain
    e.body.extend([ptr_tid, res, base_id]);
    e.body.extend(idx_ids);
    e.set_result(&d, res, result_ptr_ty);
    Ok(())
}

fn validate_extra_modifiers(parts: &[&str], what: &str) -> Result<(), String> {
    for extra in parts {
        let x = extra.trim();
        if x.is_empty() {
            continue;
        }
        if let Some(a) = x.strip_prefix("align ") {
            let n = a
                .trim()
                .parse::<u32>()
                .map_err(|_| format!("unsupported {what} modifier: {x}"))?;
            if n == 0 || !n.is_power_of_two() {
                return Err(format!("unsupported {what} modifier: {x}"));
            }
        } else {
            return Err(format!("unsupported {what} modifier: {x}"));
        }
    }
    Ok(())
}

pub(super) fn lower_load(e: &mut Emitter, lhs: Option<&str>, rest: &str) -> Result<(), String> {
    let s = rest.trim();
    if s.starts_with("volatile ") {
        return Err("volatile loads are unsupported".into());
    }
    if s.starts_with("atomic ") {
        return Err("atomic loads are unsupported".into());
    }
    let parts = ir::split_top_level(s, ',');
    if parts.len() < 2 {
        return Err(format!("malformed load: {rest}"));
    }
    let (ty, tail) = ir::parse_type(parts[0].trim(), &e.named)?;
    if !tail.trim().is_empty() || matches!(ty, Ty::OpaquePtr(_) | Ty::Void | Ty::Ptr(..)) {
        return Err(format!("unsupported load result type in: {rest}"));
    }
    let ptr = e.parse_ptr_arg(parts[1])?;
    validate_extra_modifiers(&parts[2..], "load")?;
    let (dst, res) = e.result_id(lhs)?;
    let (ptr_id, res_ty) = match ptr {
        PtrArg::Val { val, pointee, .. } => {
            if !compatible_type(&pointee, &ty) {
                return Err(format!("load type {:?} does not match pointer to {pointee:?}", ty));
            }
            (val.id, pointee)
        }
        PtrArg::Global(g) => {
            if !compatible_type(&g.ty, &ty) {
                return Err(format!("load type {:?} does not match global element type {:?}", ty, g.ty));
            }
            if g.descriptor {
                let (p, pty) = e.descriptor_ptr(&g)?;
                (p, pty)
            } else {
                (g.var_id, g.ty.clone())
            }
        }
    };
    let tid = e.ty_id(&res_ty)?;
    e.body.push(hdr(61, 4)); // OpLoad
    e.body.extend([tid, res, ptr_id]);
    e.set_result(&dst, res, res_ty);
    Ok(())
}

pub(super) fn lower_store(e: &mut Emitter, line: &str) -> Result<(), String> {
    let rest = line.trim().strip_prefix("store ").ok_or("not store")?.trim();
    if rest.starts_with("volatile ") {
        return Err("volatile stores are unsupported".into());
    }
    if rest.starts_with("atomic ") {
        return Err("atomic stores are unsupported".into());
    }
    let parts = ir::split_top_level(rest, ',');
    if parts.len() < 2 {
        return Err(format!("malformed store: {line}"));
    }
    let val = e.parse_typed(parts[0])?;
    let ptr = e.parse_ptr_arg(parts[1])?;
    validate_extra_modifiers(&parts[2..], "store")?;
    let (ptr_id, pointee) = match ptr {
        PtrArg::Val { val: pv, pointee, .. } => {
            if !compatible_type(&pointee, &val.ty) {
                return Err(format!("store value type {:?} does not match pointer to {pointee:?}", val.ty));
            }
            (pv.id, pointee)
        }
        PtrArg::Global(g) => {
            if !compatible_type(&g.ty, &val.ty) {
                return Err(format!("store value type {:?} does not match global element", val.ty));
            }
            let pid = if g.descriptor {
                e.descriptor_ptr(&g)?.0
            } else {
                g.var_id
            };
            (pid, g.ty.clone())
        }
    };
    let val = e.coerce(val, &pointee)?;
    e.body.push(hdr(62, 3)); // OpStore
    e.body.extend([ptr_id, val.id]);
    Ok(())
}

pub(super) fn lower_call(e: &mut Emitter, line: &str, lhs: Option<&str>) -> Result<(), String> {
    let mut s = line.trim();
    loop {
        let mut stripped = false;
        for p in ["tail ", "musttail ", "notail "] {
            if let Some(r) = s.strip_prefix(p) {
                s = r.trim_start();
                stripped = true;
            }
        }
        if !stripped {
            break;
        }
    }
    let rest = s.strip_prefix("call ").ok_or_else(|| format!("malformed call: {line}"))?.trim();
    let rest = rest
        .strip_prefix("fastcc ")
        .or_else(|| rest.strip_prefix("ccc "))
        .unwrap_or(rest)
        .trim();
    let (ret, after_ret) = ir::parse_type(rest, &e.named)
        .map_err(|e| format!("cannot parse call return type in '{line}': {e}"))?;
    let after_ret = after_ret.trim_start();
    let at = after_ret
        .strip_prefix('@')
        .ok_or_else(|| format!("unsupported or indirect call syntax in: {line}"))?;
    let after = at;
    let n = after
        .chars()
        .take_while(|c| c.is_ascii_alphanumeric() || matches!(c, '_' | '.' | '$' | '-'))
        .count();
    if n == 0 {
        return Err(format!("missing call target name in: {line}"));
    }
    let name = after[..n].to_string();
    let tail = after[n..].trim_start();
    let open = tail.strip_prefix('(').ok_or_else(|| format!("missing call arguments in: {line}"))?;
    let close = ir::find_matching(open, '(', ')')
        .ok_or_else(|| format!("unterminated call args: {line}"))?;
    let args_text = &open[..close];
    let suffix = open[close + 1..].trim();
    if !suffix.is_empty() {
        return Err(format!("unsupported call suffix '{suffix}' in {line}"));
    }
    // AIR intrinsics are calls to `@air.*` functions that are not defined in
    // the module. They are lowered directly to SPIR-V image instructions.
    if name.starts_with("air.") {
        let raw_args: Vec<&str> = ir::split_top_level(args_text, ',')
            .into_iter()
            .filter(|x| !x.trim().is_empty())
            .collect();
        return lower_air_intrinsic(e, lhs, &name, &ret, &raw_args, line);
    }
    let f = e
        .functions
        .get(&name)
        .cloned()
        .ok_or_else(|| format!("unsupported call target @{name} (not defined in module; intrinsics and declarations are unsupported)"))?;
    if !compatible_type(&f.ret, &ret) {
        return Err(format!("call return type {:?} does not match @{name} return {:?}", ret, f.ret));
    }
    let mut arg_ids = Vec::new();
    let raw_args: Vec<&str> = ir::split_top_level(args_text, ',')
        .into_iter()
        .filter(|x| !x.trim().is_empty())
        .collect();
    if raw_args.len() != f.params.len() {
        return Err(format!("call to @{name} has wrong argument count"));
    }
    for (raw, param) in raw_args.iter().zip(f.params.iter()) {
        let a = e.parse_typed(raw)?;
        if !compatible_type(&a.ty, &param.ty) {
            return Err(format!("call @{name} argument type mismatch: {:?} vs {:?}", a.ty, param.ty));
        }
        let a = e.coerce(a, &param.ty)?;
        arg_ids.push(a.id);
    }
    let (dst, res) = if let Some(l) = lhs {
        let d = parse_name(l)?;
        let id = *e.ids.get(&d).ok_or("missing call result id")?;
        (Some(d), id)
    } else {
        (None, e.id())
    };
    if ret == Ty::Void && dst.is_some() {
        return Err("void call cannot have a result assignment".into());
    }
    let ret_ty = f.ret.clone();
    let tid = e.ty_id(&ret_ty)?;
    let fid = *e.func_ids.get(&name).ok_or("missing callee id")?;
    e.body.push(hdr(57, 4 + arg_ids.len() as u32)); // OpFunctionCall
    e.body.extend([tid, res, fid]);
    e.body.extend(arg_ids);
    if ret_ty != Ty::Void {
        e.set_result(&dst, res, ret_ty);
    }
    Ok(())
}

pub(super) fn emit_switch(e: &mut Emitter, rest: &str) -> Result<(), String> {
    let parts = ir::split_top_level(rest, ',');
    if parts.len() != 2 {
        return Err(format!("malformed switch: {rest}"));
    }
    let sel = e.parse_typed(parts[0])?;
    if !matches!(sel.ty, Ty::Int(32, _)) {
        return Err(format!("only i32 switch selectors are supported, got {:?}", sel.ty));
    }
    let second = parts[1].trim();
    let lb = second.find('[').ok_or("switch missing '['")?;
    let rb = second.rfind(']').ok_or("switch missing ']'")?;
    if rb <= lb {
        return Err(format!("malformed switch body: {rest}"));
    }
    if !second[rb + 1..].trim().is_empty() {
        return Err(format!("trailing text after switch cases: {rest}"));
    }
    let default_label = parse_switch_label(&second[..lb])?;
    let default_id = *e
        .labels
        .get(&default_label)
        .ok_or_else(|| format!("unknown switch default %{default_label}"))?;
    let mut body = second[lb + 1..rb].trim();
    let mut cases = Vec::new();
    let mut seen_literals = HashSet::new();
    while !body.is_empty() {
        let pos = body.find("label %").ok_or_else(|| format!("malformed switch case list: {body}"))?;
        let lit_text = body[..pos].trim().trim_end_matches(',').trim();
        if lit_text.is_empty() {
            return Err(format!("switch case missing literal: {body}"));
        }
        let (lty, ltail) = ir::parse_type(lit_text, &e.named)?;
        if !matches!(lty, Ty::Int(32, _)) {
            return Err(format!("switch case literal type must be i32, got {lty:?}"));
        }
        let lv = parse_switch_literal(ltail.trim().trim_end_matches(','))?;
        if lv < i32::MIN as i128 || lv > u32::MAX as i128 {
            return Err(format!("switch case literal {lv} out of range"));
        }
        if !seen_literals.insert(lv as i32 as u32) {
            return Err(format!("duplicate switch case literal {lv}"));
        }
        let after = &body[pos + "label %".len()..];
        let n = after
            .chars()
            .take_while(|c| *c != ',' && *c != ']' && !c.is_whitespace())
            .count();
        if n == 0 {
            return Err("empty switch case label".into());
        }
        let label = after[..n].trim_matches('"').to_string();
        let lid = *e
            .labels
            .get(&label)
            .ok_or_else(|| format!("unknown switch target %{label}"))?;
        cases.push((lv as i32 as u32, lid));
        body = after[n..].trim_start().trim_start_matches(',').trim_start();
    }
    e.body.push(hdr(251, 3 + 2 * cases.len() as u32)); // OpSwitch
    e.body.extend([sel.id, default_id]);
    for (lit, lid) in cases {
        e.body.extend([lit, lid]);
    }
    Ok(())
}

fn parse_switch_label(s: &str) -> Result<String, String> {
    let t = s.trim();
    let rest = t.strip_prefix("label %").ok_or_else(|| format!("malformed switch default: {s}"))?;
    let n = rest
        .chars()
        .take_while(|c| *c != ',' && *c != ']' && !c.is_whitespace())
        .count();
    if n == 0 {
        return Err("empty switch default label".into());
    }
    if !rest[n..].trim().is_empty() {
        return Err(format!("unexpected text after switch default label: {s}"));
    }
    Ok(rest[..n].trim_matches('"').to_string())
}

fn parse_switch_literal(s: &str) -> Result<i128, String> {
    let t = s.trim().trim_end_matches(',');
    parse_int(t)
}

// ---------------------------------------------------------------------------
// extractvalue / insertvalue / extractelement / insertelement
// ---------------------------------------------------------------------------

/// Parse the constant index list at the end of an aggregate instruction,
/// e.g. `, 0, 1` from `%x = extractvalue {i32, i32} %agg, 0, 1`.
fn parse_index_list(parts: &[&str], what: &str) -> Result<Vec<u32>, String> {
    let mut out = Vec::new();
    for p in parts {
        let t = p.trim();
        if t.is_empty() {
            continue;
        }
        let v = parse_int(t)
            .map_err(|_| format!("non-constant index in {what}: {t}"))?;
        if v < 0 || v > i32::MAX as i128 {
            return Err(format!("index out of range in {what}: {t}"));
        }
        out.push(v as u32);
    }
    if out.is_empty() {
        return Err(format!("{what} requires at least one index"));
    }
    Ok(out)
}

/// Follow constant indices through an aggregate type.
fn index_aggregate(ty: &Ty, indices: &[u32], what: &str) -> Result<Ty, String> {
    let mut cur = ty.clone();
    for (i, idx) in indices.iter().enumerate() {
        cur = match cur {
            Ty::Struct(fields) => fields
                .get(*idx as usize)
                .cloned()
                .ok_or_else(|| format!("struct index {idx} out of bounds in {what}"))?,
            Ty::Array(elem, n) => {
                if *idx >= n {
                    return Err(format!("array index {idx} out of bounds in {what}"));
                }
                (*elem).clone()
            }
            Ty::Vector(elem, _) => (*elem).clone(),
            other => {
                return Err(format!("cannot index into type {other:?} in {what} (index depth {})", i))
            }
        };
    }
    Ok(cur)
}

pub(super) fn lower_extractvalue(
    e: &mut Emitter,
    lhs: Option<&str>,
    rest: &str,
) -> Result<(), String> {
    let parts = ir::split_top_level(rest, ',');
    if parts.len() < 2 {
        return Err(format!("extractvalue expects an aggregate and indices: {rest}"));
    }
    let agg = e.parse_typed(parts[0])?;
    let indices = parse_index_list(&parts[1..], "extractvalue")?;
    let res_ty = index_aggregate(&agg.ty, &indices, "extractvalue")?;
    let (dst, res) = e.result_id(lhs)?;
    let tid = e.ty_id(&res_ty)?;
    e.body.push(hdr(81, 4 + indices.len() as u32)); // OpCompositeExtract
    e.body.extend(std::iter::once(tid).chain(std::iter::once(res)).chain(
        std::iter::once(agg.id).chain(indices.iter().copied()),
    ));
    e.set_result(&dst, res, res_ty);
    Ok(())
}

pub(super) fn lower_insertvalue(
    e: &mut Emitter,
    lhs: Option<&str>,
    rest: &str,
) -> Result<(), String> {
    let parts = ir::split_top_level(rest, ',');
    if parts.len() < 3 {
        return Err(format!(
            "insertvalue expects an aggregate, a value and indices: {rest}"
        ));
    }
    let agg = e.parse_typed(parts[0])?;
    let value = e.parse_typed(parts[1])?;
    let indices = parse_index_list(&parts[2..], "insertvalue")?;
    let field_ty = index_aggregate(&agg.ty, &indices, "insertvalue")?;
    let value = if compatible_type(&value.ty, &field_ty) {
        e.coerce(value, &field_ty)?
    } else {
        return Err(format!(
            "insertvalue value type {:?} does not match field type {field_ty:?}",
            value.ty
        ));
    };
    let (dst, res) = e.result_id(lhs)?;
    let tid = e.ty_id(&agg.ty)?;
    e.body.push(hdr(82, 5 + indices.len() as u32)); // OpCompositeInsert
    let mut ops = Vec::with_capacity(4 + indices.len());
    ops.push(tid);
    ops.push(res);
    ops.push(value.id);
    ops.push(agg.id);
    ops.extend(indices.iter().copied());
    e.body.extend(ops);
    e.set_result(&dst, res, agg.ty);
    Ok(())
}

pub(super) fn lower_extractelement(
    e: &mut Emitter,
    lhs: Option<&str>,
    rest: &str,
) -> Result<(), String> {
    let parts = ir::split_top_level(rest, ',');
    if parts.len() != 2 {
        return Err(format!("extractelement expects a vector and an index: {rest}"));
    }
    let vec = e.parse_typed(parts[0])?;
    let Ty::Vector(elem, n) = &vec.ty else {
        return Err(format!("extractelement operand is not a vector: {:?}", vec.ty));
    };
    let index = e.parse_typed(parts[1])?;
    if !matches!(index.ty, Ty::Int(..)) {
        return Err(format!("extractelement index must be an integer, got {:?}", index.ty));
    }
    let _ = n;
    let (dst, res) = e.result_id(lhs)?;
    let tid = e.ty_id(elem)?;
    e.body.push(hdr(77, 5)); // OpVectorExtractDynamic
    e.body.extend([tid, res, vec.id, index.id]);
    e.set_result(&dst, res, (**elem).clone());
    Ok(())
}

pub(super) fn lower_insertelement(
    e: &mut Emitter,
    lhs: Option<&str>,
    rest: &str,
) -> Result<(), String> {
    let parts = ir::split_top_level(rest, ',');
    if parts.len() != 3 {
        return Err(format!(
            "insertelement expects a vector, a value and an index: {rest}"
        ));
    }
    let vec = e.parse_typed(parts[0])?;
    let Ty::Vector(elem, _) = &vec.ty else {
        return Err(format!("insertelement operand is not a vector: {:?}", vec.ty));
    };
    let value = e.parse_typed(parts[1])?;
    let index = e.parse_typed(parts[2])?;
    if !matches!(index.ty, Ty::Int(..)) {
        return Err(format!("insertelement index must be an integer, got {:?}", index.ty));
    }
    let value = if compatible_type(&value.ty, elem) {
        e.coerce(value, elem)?
    } else {
        return Err(format!(
            "insertelement value type {:?} does not match element type {elem:?}",
            value.ty
        ));
    };
    let (dst, res) = e.result_id(lhs)?;
    let tid = e.ty_id(&vec.ty)?;
    e.body.push(hdr(78, 6)); // OpVectorInsertDynamic
    e.body.extend([tid, res, vec.id, value.id, index.id]);
    e.set_result(&dst, res, vec.ty);
    Ok(())
}

// ---------------------------------------------------------------------------
// AIR intrinsics -> SPIR-V image/barrier instructions
// ---------------------------------------------------------------------------

/// Coordinate component count per SPIR-V `Dim` (1D/2D/3D/Cube/Rect/Buffer).
fn dim_coord_count(dim: u32) -> Result<u32, String> {
    Ok(match dim {
        0 => 1, // 1D
        1 => 2, // 2D
        2 => 3, // 3D
        3 => 3, // Cube
        4 => 2, // Rect
        5 => 1, // Buffer
        other => return Err(format!("unsupported AIR texture dimensionality {other}")),
    })
}

/// Resolve an AIR texture operand (an entry texture parameter) to its image
/// variable id and description.
fn lookup_texture(e: &Emitter, tok: &str) -> Result<(u32, ImageInfo), String> {
    let t = tok.trim();
    let name = t
        .strip_prefix('%')
        .ok_or_else(|| format!("texture operand must be an SSA value, got '{tok}'"))?
        .trim_matches('"');
    let b = e
        .kernel_bindings
        .get(name)
        .ok_or_else(|| format!("AIR texture operand %{name} is not a texture parameter"))?;
    match b {
        KernelParamBinding::Texture { var_id, img, .. } => Ok((*var_id, img.clone())),
        _ => Err(format!("AIR texture operand %{name} is not a texture parameter")),
    }
}

/// Resolve an AIR sampler operand to its sampler variable id.
fn lookup_sampler(e: &Emitter, tok: &str) -> Result<u32, String> {
    let t = tok.trim();
    let name = t
        .strip_prefix('%')
        .ok_or_else(|| format!("sampler operand must be an SSA value, got '{tok}'"))?
        .trim_matches('"');
    let b = e
        .kernel_bindings
        .get(name)
        .ok_or_else(|| format!("AIR sampler operand %{name} is not a sampler parameter"))?;
    match b {
        KernelParamBinding::Sampler { var_id } => Ok(*var_id),
        _ => Err(format!("AIR sampler operand %{name} is not a sampler parameter")),
    }
}

/// Strip an optional leading type annotation from a call argument, e.g.
/// `float %1` or `<4 x float> %2`, leaving the bare operand text.
fn strip_arg_type<'a>(e: &Emitter, arg: &'a str) -> Result<&'a str, String> {
    let t = arg.trim();
    if let Ok((_ann, rest)) = ir::parse_type(t, &e.named) {
        let r = rest.trim();
        if !r.is_empty() && (r.starts_with('%') || !r.contains('%')) {
            return Ok(r);
        }
    }
    Ok(t)
}

/// Lower a call to an `@air.*` intrinsic that is not defined in the module.
/// The recognized set covers texture sampling, fetches, writes, size queries
/// and workgroup barriers; everything else is rejected.
fn lower_air_intrinsic(
    e: &mut Emitter,
    lhs: Option<&str>,
    name: &str,
    ret: &Ty,
    raw_args: &[&str],
    line: &str,
) -> Result<(), String> {
    match name {
        "air.write_fragment_output" | "air.write_vertex_output" => {
            if e.output_call != Some(name) || ret != &Ty::Void || lhs.is_some() || raw_args.len()!=e.outputs.len() {
                return Err(format!("invalid output call @{name}"));
            }
            for (i,arg) in raw_args.iter().enumerate() {
                let v=e.parse_typed(arg)?;
                let (id,ty)=&e.outputs[i];
                if *ty!=v.ty {return Err(format!("output {i} type mismatch"));}
                e.body.extend([hdr(62,3),*id,v.id]);
            }
            Ok(())
        }
        "air.wg.barrier" => {
            if !raw_args.is_empty() {
                return Err(format!("@{name} expects no arguments"));
            }
            if ret != &Ty::Void {
                return Err(format!("@{name} must return void"));
            }
            let scope = e.const_i32(2)?;       // Workgroup execution scope
            let mem_scope = e.const_i32(2)?;    // Workgroup memory scope
            let sem = e.const_i32(0x108)?;      // AcquireRelease | WorkgroupMemory
            e.body.push(hdr(224, 4)); // OpControlBarrier
            e.body.extend([scope, mem_scope, sem]);
            if lhs.is_some() {
                return Err(format!("@{name} cannot produce a result"));
            }
            Ok(())
        }
        "air.memfence" => {
            if !raw_args.is_empty() {
                return Err(format!("@{name} expects no arguments"));
            }
            if ret != &Ty::Void {
                return Err(format!("@{name} must return void"));
            }
            let scope = e.const_i32(1)?; // Device
            let sem = e.const_i32(0x8)?; // AcquireRelease
            e.body.push(hdr(225, 3)); // OpMemoryBarrier
            e.body.extend([scope, sem]);
            if lhs.is_some() {
                return Err(format!("@{name} cannot produce a result"));
            }
            Ok(())
        }
        _ => lower_air_texture_intrinsic(e, lhs, name, ret, raw_args, line),
    }
}

fn lower_air_texture_intrinsic(
    e: &mut Emitter,
    lhs: Option<&str>,
    name: &str,
    ret: &Ty,
    raw_args: &[&str],
    line: &str,
) -> Result<(), String> {
    // air.sample_texture_<dim>: (texture, sampler, coord[, lod]) -> vec4
    // air.read_texture_<dim>:   (texture, coord[, lod]) -> vec4
    // air.write_texture_<dim>:  (texture, coord, value) -> void
    // air.get_texture_width/height/depth: (texture[, lod]) -> i32
    let (kind, dims) = match name.strip_prefix("air.sample_texture_") {
        Some(d) => ("sample", d),
        None => match name.strip_prefix("air.read_texture_") {
            Some(d) => ("read", d),
            None => match name.strip_prefix("air.write_texture_") {
                Some(d) => ("write", d),
                None => match name.strip_prefix("air.get_texture_") {
                    Some(d) if d == "width" || d == "height" || d == "depth" => ("size", d),
                    _ => {
                        return Err(format!(
                            "unsupported AIR intrinsic @{name} (not defined in module; only air.sample_texture_*, air.read_texture_*, air.write_texture_*, air.get_texture_width/height/depth, air.wg.barrier and air.memfence are recognized)"
                        ))
                    }
                },
            },
        },
    };
    if e.kernel_bindings.is_empty() {
        return Err(format!(
            "@{name} requires AIR texture argument metadata on the entry point"
        ));
    }

    // Parse all argument values first (they are plain SSA values/constants).
    let args: Vec<Val> = raw_args
        .iter()
        .map(|a| e.parse_typed(a))
        .collect::<Result<_, _>>()
        .map_err(|err| format!("in {line}: {err}"))?;

    match kind {
        "sample" => {
            // (texture, sampler, coord[, lod]) -> <4 x sampled>
            if args.len() != 3 && args.len() != 4 {
                return Err(format!(
                    "@{name} expects (texture, sampler, coord[, lod]), got {} args",
                    args.len()
                ));
            }
            let (var_id, img) = texture_operand(e, &args[0], line, name)?;
            if img.access != TextureAccess::Sample {
                return Err(format!("@{name} requires a sampled texture"));
            }
            let sampler_tok = raw_args.get(1).ok_or_else(|| format!("@{name} missing sampler"))?;
            let sampler_var = lookup_sampler(e, strip_arg_type(e, sampler_tok)?)?;
            let coord = coerce_coord(e, &args[2], &img, name)?;
            let res_ty = Ty::Vector(Box::new(img.sampled_ty.clone()), 4);
            if !compatible_type(ret, &res_ty) && *ret != Ty::Void {
                return Err(format!(
                    "@{name} returns {ret:?} but the texture produces {res_ty:?}"
                ));
            }
            // OpLoad the image and sampler, then OpSampledImage.
            let image_val = load_image(e, var_id, &img)?;
            let sampler_val = load_sampler(e, sampler_var)?;
            let sampled_ty_id = sampled_image_type_id(e, &img);
            let sampled_id = e.id();
            e.body.push(hdr(86, 5)); // OpSampledImage
            e.body.extend([sampled_ty_id, sampled_id, image_val, sampler_val]);
            let (dst, res) = e.result_id(lhs)?;
            let rtid = e.ty_id(&res_ty)?;
            let lod = args.get(3);
            match lod {
                Some(l) => {
                    // Explicit LOD -> OpImageSampleExplicitLod with Lod operand.
                    let lod_f = coerce_to_f32(e, l, name)?;
                    e.body.push(hdr(88, 7)); // OpImageSampleExplicitLod
                    e.body.extend([rtid, res, sampled_id, coord, 2u32, lod_f]);
                }
                None => {
                    // Implicit LOD is only valid in fragment stages.
                    e.body.push(hdr(87, 5)); // OpImageSampleImplicitLod
                    e.body.extend([rtid, res, sampled_id, coord]);
                }
            }
            e.set_result(&dst, res, res_ty);
            Ok(())
        }
        "read" => {
            // (texture, coord[, lod]) -> <4 x sampled>; OpImageFetch for
            // sampled images, OpImageRead for storage images.
            if args.len() != 2 && args.len() != 3 {
                return Err(format!(
                    "@{name} expects (texture, coord[, lod]), got {} args",
                    args.len()
                ));
            }
            let (var_id, img) = texture_operand(e, &args[0], line, name)?;
            if img.access == TextureAccess::Write {
                return Err(format!("@{name} cannot read a write-only texture"));
            }
            let coord = coerce_coord_int(e, &args[1], &img, name)?;
            let res_ty = Ty::Vector(Box::new(img.sampled_ty.clone()), 4);
            if !compatible_type(ret, &res_ty) && *ret != Ty::Void {
                return Err(format!(
                    "@{name} returns {ret:?} but the texture produces {res_ty:?}"
                ));
            }
            let image_val = load_image(e, var_id, &img)?;
            let (dst, res) = e.result_id(lhs)?;
            let rtid = e.ty_id(&res_ty)?;
            if img.sampled_flag == 1 {
                // Sampled image: OpImageFetch with Lod (default 0).
                let lod = match args.get(2) {
                    Some(l) => coerce_to_i32(e, l, name)?,
                    None => e.const_i32(0)?,
                };
                e.body.push(hdr(95, 7)); // OpImageFetch
                e.body.extend([rtid, res, image_val, coord, 2u32, lod]);
            } else {
                if args.len() == 3 {
                    return Err(format!(
                        "@{name} storage-image read does not accept a lod argument"
                    ));
                }
                e.body.push(hdr(98, 5)); // OpImageRead
                e.body.extend([rtid, res, image_val, coord]);
            }
            e.set_result(&dst, res, res_ty);
            Ok(())
        }
        "write" => {
            // (texture, coord, value) -> void; OpImageWrite.
            if args.len() != 3 {
                return Err(format!(
                    "@{name} expects (texture, coord, value), got {} args",
                    args.len()
                ));
            }
            let (var_id, img) = texture_operand(e, &args[0], line, name)?;
            if !matches!(img.access, TextureAccess::Write | TextureAccess::ReadWrite) {
                return Err(format!(
                    "@{name} requires a storage (access::write/read_write) texture"
                ));
            }
            let coord = coerce_coord_int(e, &args[1], &img, name)?;
            let value = coerce_to_vec4(e, &args[2], &img.sampled_ty, name)?;
            let image_val = load_image(e, var_id, &img)?;
            e.body.push(hdr(99, 4)); // OpImageWrite
            e.body.extend([image_val, coord, value]);
            if lhs.is_some() {
                return Err(format!("@{name} cannot produce a result"));
            }
            Ok(())
        }
        "size" => {
            // air.get_texture_width/height/depth(texture[, lod]) -> i32
            if args.len() != 1 && args.len() != 2 {
                return Err(format!(
                    "@{name} expects (texture[, lod]), got {} args",
                    args.len()
                ));
            }
            let (var_id, img) = texture_operand(e, &args[0], line, name)?;
            e.capability(50); // ImageQuery
            let image_val = load_image(e, var_id, &img)?;
            let base = dim_coord_count(img.dim)?;
            let count = base + if img.arrayed { 1 } else { 0 };
            if dims == "height" && count < 2 {
                return Err(format!(
                    "@{name} is not available on 1D/buffer textures"
                ));
            }
            if dims == "depth" && img.dim != 2 {
                return Err(format!("@{name} is only valid on 3D textures"));
            }
            let scalar_ty = Ty::Int(32, true);
            let size_ty = if count == 1 {
                scalar_ty.clone()
            } else {
                Ty::Vector(Box::new(scalar_ty.clone()), count)
            };
            let stid = e.ty_id(&size_ty)?;
            let size_id = e.id();
            let use_lod = img.sampled_flag == 1 && !img.ms && img.dim != 5;
            if use_lod {
                let lod = match args.get(1) {
                    Some(l) => coerce_to_i32(e, l, name)?,
                    None => e.const_i32(0)?,
                };
                e.body.push(hdr(103, 5)); // OpImageQuerySizeLod
                e.body.extend([stid, size_id, image_val, lod]);
            } else {
                if args.len() == 2 {
                    return Err(format!(
                        "@{name} does not accept a lod argument for this texture type"
                    ));
                }
                e.body.push(hdr(104, 4)); // OpImageQuerySize
                e.body.extend([stid, size_id, image_val]);
            }
            let (dst, res) = e.result_id(lhs)?;
            let out_ty = Ty::Int(32, true);
            let out = if count == 1 {
                if dims != "width" {
                    return Err(format!("@{name} is not available on 1D/buffer textures"));
                }
                size_id
            } else {
                let comp = match dims {
                    "width" => 0u32,
                    "height" => 1,
                    _ => 2,
                };
                let otid = e.ty_id(&out_ty)?;
                let extracted = e.id();
                e.body.push(hdr(81, 5)); // OpCompositeExtract
                e.body.extend([otid, extracted, size_id, comp]);
                extracted
            };
            let _ = res;
            if let Some(l) = lhs {
                let d = parse_name(l)?;
                e.vals.insert(d, Val { id: out, ty: out_ty });
            }
            let _ = dst;
            Ok(())
        }
        _ => Err(format!("unsupported AIR intrinsic @{name}")),
    }
}

/// Resolve the texture operand of an AIR image intrinsic: it is either a
/// direct texture parameter reference or a value previously loaded from one.
fn texture_operand(
    e: &Emitter,
    v: &Val,
    line: &str,
    name: &str,
) -> Result<(u32, ImageInfo), String> {
    let _ = line;
    // Direct parameter reference: the Val id is the image variable id and
    // kernel_bindings knows the description.
    for b in e.kernel_bindings.values() {
        if let KernelParamBinding::Texture { var_id, img, .. } = b {
            if var_id == &v.id {
                return Ok((*var_id, img.clone()));
            }
        }
    }
    Err(format!(
        "@{name}: first operand is not a texture parameter of this entry point"
    ))
}

fn load_image(e: &mut Emitter, var_id: u32, img: &ImageInfo) -> Result<u32, String> {
    // OpLoad of the image variable; the result type is the image type id.
    let image_ty_id = image_type_id(e, img);
    let id = e.id();
    e.body.push(hdr(61, 4)); // OpLoad
    e.body.extend([image_ty_id, id, var_id]);
    Ok(id)
}

fn load_sampler(e: &mut Emitter, var_id: u32) -> Result<u32, String> {
    let sampler_ty = e.sampler_type_id_pub();
    let id = e.id();
    e.body.push(hdr(61, 4)); // OpLoad
    e.body.extend([sampler_ty, id, var_id]);
    Ok(id)
}

/// The `OpTypeImage` id for an image description (cached by a key derived
/// from the description so identical textures share one type).
pub(in crate::shader::emit) fn image_type_id(e: &mut Emitter, img: &ImageInfo) -> u32 {
    let key = format!(
        "__air_image_{}_{:?}_{}_{}_{}_{}_{}",
        img.dim, img.sampled_ty, img.arrayed, img.ms, img.sampled_flag, img.format, img.depth
    );
    if let Some(&id) = e.type_ids.get(&key) {
        return id;
    }
    let sampled_tid = e.ty_id(&img.sampled_ty).expect("image sampled type");
    let id = e.id();
    e.decls.push(hdr(25, 9)); // OpTypeImage
    e.decls.extend([
        id,
        sampled_tid,
        img.dim,
        img.depth,
        if img.arrayed { 1 } else { 0 },
        if img.ms { 1 } else { 0 },
        img.sampled_flag,
        img.format,
    ]);
    e.type_ids.insert(key, id);
    id
}

fn sampled_image_type_id(e: &mut Emitter, img: &ImageInfo) -> u32 {
    let image_id = image_type_id(e, img);
    let key = format!("__air_sampled_{image_id}");
    if let Some(&id) = e.type_ids.get(&key) {
        return id;
    }
    let id = e.id();
    e.decls.push(hdr(27, 3)); // OpTypeSampledImage
    e.decls.extend([id, image_id]);
    e.type_ids.insert(key, id);
    id
}

/// Coerce a floating coordinate operand to the image's coordinate type.
fn coerce_coord(
    e: &mut Emitter,
    v: &Val,
    img: &ImageInfo,
    name: &str,
) -> Result<u32, String> {
    let n = dim_coord_count(img.dim)? + if img.arrayed { 1 } else { 0 };
    let target = if n == 1 {
        Ty::Float(32)
    } else {
        Ty::Vector(Box::new(Ty::Float(32)), n)
    };
    coerce_value(e, v, &target, name)
}

/// Coerce an integer coordinate operand (fetch/write) to the image's type.
fn coerce_coord_int(
    e: &mut Emitter,
    v: &Val,
    img: &ImageInfo,
    name: &str,
) -> Result<u32, String> {
    let n = dim_coord_count(img.dim)? + if img.arrayed { 1 } else { 0 };
    let target = if n == 1 {
        Ty::Int(32, true)
    } else {
        Ty::Vector(Box::new(Ty::Int(32, true)), n)
    };
    coerce_value(e, v, &target, name)
}

fn coerce_to_f32(e: &mut Emitter, v: &Val, name: &str) -> Result<u32, String> {
    coerce_value(e, v, &Ty::Float(32), name)
}

fn coerce_to_i32(e: &mut Emitter, v: &Val, name: &str) -> Result<u32, String> {
    coerce_value(e, v, &Ty::Int(32, true), name)
}

fn coerce_to_vec4(e: &mut Emitter, v: &Val, elem: &Ty, name: &str) -> Result<u32, String> {
    coerce_value(e, v, &Ty::Vector(Box::new(elem.clone()), 4), name)
}

/// General operand coercion for intrinsic arguments: same-type passthrough,
/// same-width signedness change via OpBitcast, and width conversion between
/// float/int widths via OpFConvert/OpUConvert/OpSConvert as needed.
fn coerce_value(e: &mut Emitter, v: &Val, target: &Ty, name: &str) -> Result<u32, String> {
    if &v.ty == target {
        return Ok(v.id);
    }
    e.coerce(v.clone(), target)
        .map_err(|err| format!("in @{name}: {err}"))
        .map(|out| out.id)
}
