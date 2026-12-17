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
        (Ty::Float(_), "fadd" | "fsub" | "fmul" | "fdiv" | "frem" | "fmod") => {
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
    let is_descriptor = matches!(&ptr, PtrArg::Global(g) if g.descriptor);
    let (base_id, sc) = match ptr {
        PtrArg::Val { val, pointee, sc } => {
            if let Ty::RuntimeArray(inner) = &pointee {
                if **inner != base_ty {
                    return Err(format!("GEP base pointee {:?} does not match annotated {base_ty:?}", pointee));
                }
                (val.id, sc)
            } else {
                if pointee != base_ty {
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
    if is_runtime_array_buf {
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
        let is_zero = !first_v.id.to_string().is_empty() && first_c.map(|v| v == 0).unwrap_or(false);
        let _ = is_zero;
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
