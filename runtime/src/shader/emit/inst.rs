use super::*;
use crate::shader::ir;

pub(super) mod ops;

pub(super) enum PtrArg {
    Val { val: Val, pointee: Ty, sc: u32 },
    Global(GlobalInfo),
}

impl Emitter {
    pub(super) fn lookup_val(&self, tok: &str) -> Result<Val, String> {
        let t = tok.trim();
        if !t.starts_with('%') {
            return Err(format!("expected value operand, got {tok}"));
        }
        let name = t.trim_start_matches('%').trim_matches('"');
        if let Some(v) = self.vals.get(name) {
            return Ok(v.clone());
        }
        if let Some(v) = self.prevals.get(name) {
            return Ok(v.clone());
        }
        Err(format!("use of undefined SSA value %{name}"))
    }

    fn check_ann(&self, ann: &Ty, val: &Val, tok: &str) -> Result<(), String> {
        match ann {
            Ty::OpaquePtr(_) => {
                if matches!(val.ty, Ty::Ptr(..)) || &val.ty == ann {
                    Ok(())
                } else {
                    Err(format!("operand {tok} is not a pointer (has {:?})", val.ty))
                }
            }
            Ty::Int(aw, _) => match &val.ty {
                Ty::Int(vw, _) if aw == vw => Ok(()),
                _ => Err(format!("type mismatch for {tok}: annotated {ann:?}, value is {:?}", val.ty)),
            },
            a if a == &val.ty => Ok(()),
            a => Err(format!("type mismatch for {tok}: annotated {a:?}, value is {:?}", val.ty)),
        }
    }

    pub(super) fn coerce(&mut self, v: Val, target: &Ty) -> Result<Val, String> {
        if &v.ty == target {
            return Ok(v);
        }
        match (&v.ty, target) {
            (Ty::Int(w1, _), Ty::Int(w2, _)) if w1 == w2 => {
                let tid = self.ty_id(target)?;
                let id = self.id();
                self.body.push(hdr(124, 4)); // OpBitcast, same-width signedness change
                self.body.extend([tid, id, v.id]);
                Ok(Val { id, ty: target.clone() })
            }
            _ => Err(format!("cannot convert operand {:?} to required type {:?}", v.ty, target)),
        }
    }

    pub(super) fn parse_typed_ext(&mut self, chunk: &str) -> Result<(Val, Option<i128>), String> {
        let (ann, rest) = ir::parse_type(chunk.trim(), &self.named)?;
        let text = rest.trim();
        if text.is_empty() {
            return Err(format!("missing operand value in '{chunk}'"));
        }
        if text.starts_with('%') {
            let v = self.lookup_val(text)?;
            self.check_ann(&ann, &v, text)?;
            Ok((v, None))
        } else if text.starts_with('@') {
            Err(format!("global @ used as a scalar value in '{chunk}'"))
        } else {
            let ty = match ann {
                Ty::OpaquePtr(_) => return Err(format!("pointer constant unsupported in '{chunk}'")),
                Ty::Void => return Err(format!("void operand in '{chunk}'")),
                t => t,
            };
            let id = self.const_of(&ty, text)?;
            let c = match &ty {
                Ty::Int(..) => parse_int(text).ok(),
                Ty::Bool => match text {
                    "true" | "1" => Some(1),
                    "false" | "0" => Some(0),
                    _ => None,
                },
                _ => None,
            };
            Ok((Val { id, ty }, c))
        }
    }

    pub(super) fn parse_typed(&mut self, chunk: &str) -> Result<Val, String> {
        self.parse_typed_ext(chunk).map(|(v, _)| v)
    }

    /// Parse an operand whose type is already known (LLVM prints the type
    /// only once for binary arithmetic/comparison instructions).
    pub(super) fn parse_operand_of_type(&mut self, chunk: &str, ty: &Ty) -> Result<Val, String> {
        let t = chunk.trim();
        if t.starts_with('%') {
            let v = self.lookup_val(t)?;
            if !compatible_type(&v.ty, ty) {
                return Err(format!("operand {t} has type {:?}, expected {ty:?}", v.ty));
            }
            return Ok(v);
        }
        if t.starts_with('@') {
            return Err(format!("global @ used as scalar operand: {t}"));
        }
        if let Ok((ann, rest)) = ir::parse_type(t, &self.named) {
            let r = rest.trim();
            if !r.is_empty() {
                if !matches!(ann, Ty::OpaquePtr(_)) && !compatible_type(&ann, ty) {
                    return Err(format!("operand {t} annotated {ann:?}, expected {ty:?}"));
                }
                if r.starts_with('%') {
                    let v = self.lookup_val(r)?;
                    if !compatible_type(&v.ty, ty) {
                        return Err(format!("operand {r} has type {:?}, expected {ty:?}", v.ty));
                    }
                    return Ok(v);
                }
                let id = self.const_of(ty, r)?;
                return Ok(Val { id, ty: ty.clone() });
            }
        }
        let id = self.const_of(ty, t)?;
        Ok(Val { id, ty: ty.clone() })
    }

    pub(super) fn parse_ptr_arg(&self, chunk: &str) -> Result<PtrArg, String> {
        let (ann, rest) = ir::parse_type(chunk.trim(), &self.named)?;
        let Ty::OpaquePtr(asp) = ann else {
            return Err(format!("expected pointer type in operand '{chunk}'"));
        };
        let tok = rest.trim();
        if tok.starts_with('@') {
            let name = tok.trim_start_matches('@').trim_matches('"');
            let g = self
                .globals
                .get(name)
                .ok_or_else(|| format!("unknown global @{name}"))?
                .clone();
            if g.addrspace != asp {
                return Err(format!(
                    "pointer operand '{chunk}' address space does not match global @{name} (addrspace({}))",
                    g.addrspace
                ));
            }
            Ok(PtrArg::Global(g))
        } else if tok.starts_with('%') {
            let v = self.lookup_val(tok)?;
            let (pointee, sc) = match &v.ty {
                Ty::Ptr(pointee, sc) => ((**pointee).clone(), *sc),
                other => return Err(format!("operand {tok} is not a concrete pointer (has {other:?})")),
            };
            let matches = match sc {
                2 => asp == 2,           // Uniform
                4 => asp == 3,           // Workgroup <-> LLVM addrspace(3)
                6 | 7 => asp == 0,       // Private/Function <-> LLVM default AS
                12 => asp == 1 || asp == 2, // StorageBuffer <-> AS 1 or 2
                _ => false,
            };
            if !matches {
                return Err(format!("pointer operand '{chunk}' address space mismatch"));
            }
            Ok(PtrArg::Val { val: v, pointee, sc })
        } else {
            Err(format!("unsupported pointer operand '{chunk}'"))
        }
    }

    pub(super) fn result_id(&mut self, lhs: Option<&str>) -> Result<(Option<String>, u32), String> {
        match lhs {
            Some(l) => {
                let name = parse_name(l)?;
                let id = *self.ids.get(&name).ok_or_else(|| format!("missing preassigned id for %{name}"))?;
                Ok((Some(name), id))
            }
            None => Ok((None, self.id())),
        }
    }

    pub(super) fn set_result(&mut self, dst: &Option<String>, id: u32, ty: Ty) {
        if let Some(name) = dst {
            self.vals.insert(name.clone(), Val { id, ty });
        }
    }

    pub(super) fn descriptor_ptr(&mut self, g: &GlobalInfo) -> Result<(u32, Ty), String> {
        debug_assert!(g.descriptor);
        let ptr_ty = self.ty_id(&Ty::Ptr(Box::new(g.ty.clone()), g.sc))?;
        let idx = self.const_i32(0)?;
        let id = self.id();
        self.body.push(hdr(65, 5));
        self.body.extend([ptr_ty, id, g.var_id, idx]);
        Ok((id, g.ty.clone()))
    }

    pub(super) fn lower_phi(&mut self, line: &str) -> Result<(), String> {
        let (lhs, rhs) = split_assign(line).ok_or("phi must assign an SSA value")?;
        let dst = parse_name(lhs)?;
        let rest = rhs.strip_prefix("phi ").ok_or_else(|| format!("malformed phi: {line}"))?.trim();
        let (ty, tail) = ir::parse_type(rest, &self.named)?;
        if matches!(ty, Ty::OpaquePtr(_) | Ty::Void) {
            return Err("phi of pointer type is unsupported (opaque pointer has no concrete storage)".into());
        }
        let tail = tail.trim();
        if !tail.starts_with('[') {
            return Err(format!("malformed phi operands: {line}"));
        }
        let groups = ir::split_top_level(tail, ',');
        let mut pairs = Vec::new();
        for g in groups {
            let g = g.trim();
            if g.is_empty() {
                continue;
            }
            if !g.starts_with('[') || !g.ends_with(']') {
                return Err(format!("malformed phi incoming group: {g}"));
            }
            let inner = &g[1..g.len() - 1];
            let parts = ir::split_top_level(inner, ',');
            if parts.len() != 2 {
                return Err(format!("malformed phi incoming entry: {g}"));
            }
            let value_txt = parts[0].trim();
            let pred_txt = parts[1].trim().trim_start_matches('%').trim_matches('"');
            let pred_id = *self
                .labels
                .get(pred_txt)
                .ok_or_else(|| format!("phi references unknown block %{pred_txt}"))?;
            let val_id = if value_txt.starts_with('%') {
                let v = self.lookup_val(value_txt)?;
                if v.ty != ty {
                    return Err(format!("phi value %{} type {:?} does not match {ty:?}", value_txt.trim_start_matches('%'), v.ty));
                }
                v.id
            } else if value_txt.starts_with('@') {
                return Err("global pointer in phi is unsupported".into());
            } else {
                let raw = match ir::parse_type(value_txt, &self.named) {
                    Ok((ann, r)) if !r.trim().is_empty() => {
                        if !matches!(ann, Ty::OpaquePtr(_)) && ann != ty {
                            return Err(format!("phi constant type mismatch in {g}"));
                        }
                        r.trim()
                    }
                    _ => value_txt,
                };
                self.const_of(&ty, raw)?
            };
            pairs.push((val_id, pred_id));
        }
        let res_id = *self.ids.get(&dst).ok_or("missing phi result id")?;
        let tid = self.ty_id(&ty)?;
        self.body.push(hdr(245, 3 + 2 * pairs.len() as u32));
        self.body.extend([tid, res_id]);
        for (v, p) in pairs {
            self.body.extend([v, p]);
        }
        self.vals.insert(dst, Val { id: res_id, ty });
        Ok(())
    }

    pub(super) fn lower_term(&mut self, term: &str) -> Result<(), String> {
        let term = term.trim();
        if term == "ret void" {
            if self.cur_ret != Ty::Void {
                return Err(format!("ret void in function returning {:?}", self.cur_ret));
            }
            self.body.push(hdr(253, 1));
            Ok(())
        } else if let Some(rest) = term.strip_prefix("ret ") {
            let want = self.cur_ret.clone();
            let v = self.parse_typed(rest)?;
            if !compatible_type(&v.ty, &want) {
                return Err(format!("return type mismatch: expected {want:?}, got {:?}", v.ty));
            }
            let v = self.coerce(v, &want)?;
            self.body.push(hdr(254, 2));
            self.body.push(v.id);
            Ok(())
        } else if term == "unreachable" {
            self.body.push(hdr(255, 1));
            Ok(())
        } else if let Some(rest) = term.strip_prefix("br label ") {
            let target = rest.trim().trim_start_matches('%').trim_matches('"');
            let tid = *self.labels.get(target).ok_or_else(|| format!("unknown branch target %{target}"))?;
            self.body.push(hdr(249, 2));
            self.body.push(tid);
            Ok(())
        } else if let Some(rest) = term.strip_prefix("br ") {
            let parts = ir::split_top_level(rest, ',');
            if parts.len() != 3 {
                return Err(format!("malformed conditional branch: {term}"));
            }
            let cond = self.parse_typed(parts[0])?;
            if cond.ty != Ty::Bool {
                return Err(format!("branch condition must be i1/bool, got {:?}", cond.ty));
            }
            let a = parse_label_chunk(parts[1])?;
            let b = parse_label_chunk(parts[2])?;
            let aid = *self.labels.get(&a).ok_or_else(|| format!("unknown branch target %{a}"))?;
            let bid = *self.labels.get(&b).ok_or_else(|| format!("unknown branch target %{b}"))?;
            if aid == bid {
                self.body.push(hdr(249, 2));
                self.body.push(aid);
            } else {
                self.body.push(hdr(250, 4));
                self.body.extend([cond.id, aid, bid]);
            }
            Ok(())
        } else if let Some(rest) = term.strip_prefix("switch ") {
            ops::emit_switch(self, rest)
        } else {
            Err(format!("unsupported terminator: {term}"))
        }
    }

    pub(super) fn lower_inst(&mut self, line: &str) -> Result<(), String> {
        let line = line.trim();
        if line.starts_with("store ") {
            return ops::lower_store(self, line);
        }
        if line.starts_with("call ")
            || line.starts_with("tail call ")
            || line.starts_with("musttail call ")
            || line.starts_with("notail call ")
        {
            return ops::lower_call(self, line, None);
        }
        let (lhs, rhs) = match split_assign(line) {
            Some((l, r)) => (Some(l), r),
            None => return Err(format!("unsupported LLVM IR instruction: {line}")),
        };
        let (op, rest) = rhs.split_once(' ').unwrap_or((rhs.as_str(), ""));
        let op = op.trim();
        let rest = rest.trim();
        if matches!(op, "tail" | "musttail" | "notail") && rest.starts_with("call ") {
            return ops::lower_call(self, rest, Some(lhs.ok_or("call lhs missing")?));
        }
        match op {
            "alloca" => {
                let name = parse_name(lhs.ok_or("alloca lhs missing")?)?;
                if !self.vals.contains_key(&name) {
                    return Err(format!("alloca %{name} was not predeclared"));
                }
                Ok(())
            }
            "add" | "fadd" | "sub" | "fsub" | "mul" | "fmul" | "udiv" | "sdiv"
            | "fdiv" | "urem" | "srem" | "frem" | "fmod" | "and" | "or" | "xor"
            | "shl" | "lshr" | "ashr" => ops::lower_binary(self, lhs, op, rest),
            "neg" | "fneg" => ops::lower_unary(self, lhs, op, rest),
            "icmp" => ops::lower_icmp(self, lhs, rest),
            "fcmp" => ops::lower_fcmp(self, lhs, rest),
            "trunc" | "zext" | "sext" | "fptrunc" | "fpext" | "sitofp" | "uitofp"
            | "fptosi" | "fptoui" | "bitcast" => ops::lower_cast(self, lhs, op, rest),
            "ptrtoint" | "inttoptr" | "addrspacecast" => {
                Err(format!("unsupported pointer conversion instruction: {op} in {line}"))
            }
            "select" => ops::lower_select(self, lhs, rest),
            "getelementptr" => ops::lower_gep(self, lhs, rest),
            "load" => ops::lower_load(self, lhs, rest),
            "call" => ops::lower_call(self, &format!("call {rest}"), lhs),
            "phi" => self.lower_phi(line),
            "extractvalue" => ops::lower_extractvalue(self, lhs, rest),
            "insertvalue" => ops::lower_insertvalue(self, lhs, rest),
            "extractelement" => ops::lower_extractelement(self, lhs, rest),
            "insertelement" => ops::lower_insertelement(self, lhs, rest),
            "fence" | "atomicrmw" | "cmpxchg" | "shufflevector" | "freeze"
            | "va_arg" | "landingpad" | "catchpad" | "cleanuppad" => {
                Err(format!("unsupported LLVM IR instruction '{op}': {line}"))
            }
            _ => Err(format!("unsupported LLVM IR instruction '{op}': {line}")),
        }
    }
}

pub(super) fn compatible_type(a: &Ty, b: &Ty) -> bool {
    match (a, b) {
        (Ty::Int(w1, _), Ty::Int(w2, _)) => w1 == w2,
        _ => a == b,
    }
}

pub(super) fn parse_label_chunk(chunk: &str) -> Result<String, String> {
    let t = chunk.trim();
    let rest = t
        .strip_prefix("label %")
        .ok_or_else(|| format!("expected label operand, got '{chunk}'"))?;
    let n = rest.chars().take_while(|c| *c != ',' && *c != ']' && !c.is_whitespace()).count();
    if n == 0 {
        return Err(format!("empty label operand: '{chunk}'"));
    }
    if !rest[n..].trim().is_empty() {
        return Err(format!("unexpected text after label operand: '{chunk}'"));
    }
    Ok(rest[..n].trim_matches('"').to_string())
}
