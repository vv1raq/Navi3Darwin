use super::*;
use crate::shader::ir::Function;
use std::collections::{HashMap, HashSet};

pub fn call_order(funcs: &[Function]) -> Result<Vec<usize>, String> {
    let map: HashMap<&str, usize> = funcs.iter().enumerate().map(|(i, f)| (f.name.as_str(), i)).collect();
    let mut state = vec![0u8; funcs.len()];
    let mut order = Vec::new();
    fn visit(
        i: usize,
        funcs: &[Function],
        map: &HashMap<&str, usize>,
        state: &mut [u8],
        order: &mut Vec<usize>,
    ) -> Result<(), String> {
        match state[i] {
            1 => return Err(format!("recursive call involving @{} is unsupported", funcs[i].name)),
            2 => return Ok(()),
            _ => {}
        }
        state[i] = 1;
        for b in &funcs[i].blocks {
            for line in &b.insts {
                if !line.contains("call ") {
                    continue;
                }
                let mut rest = line.as_str();
                while let Some(pos) = rest.find('@') {
                    let after = &rest[pos + 1..];
                    let n = after
                        .chars()
                        .take_while(|c| c.is_ascii_alphanumeric() || matches!(c, '_' | '.' | '$' | '-'))
                        .count();
                    let name = &after[..n];
                    if n > 0 && after[n..].trim_start().starts_with('(') {
                        if let Some(&callee) = map.get(name) {
                            visit(callee, funcs, map, state, order)?;
                        }
                    }
                    rest = &after[n.max(1)..];
                }
            }
        }
        state[i] = 2;
        order.push(i);
        Ok(())
    }
    for i in 0..funcs.len() {
        visit(i, funcs, &map, &mut state, &mut order)?;
    }
    Ok(order)
}

struct CfgBlock {
    label: String,
    insts: Vec<String>,
    term: String,
    succs: Vec<usize>,
}

impl Emitter {
    pub(super) fn lower_function_body(&mut self, f: &Function) -> Result<(), String> {
        if f.blocks.is_empty() {
            return Err(format!("function @{} has no blocks", f.name));
        }
        let mut blocks: Vec<CfgBlock> = Vec::new();
        let mut label_idx = HashMap::new();
        for b in &f.blocks {
            label_idx.insert(b.label.clone(), blocks.len());
            blocks.push(CfgBlock {
                label: b.label.clone(),
                insts: Vec::new(),
                term: String::new(),
                succs: Vec::new(),
            });
        }
        for (bi, b) in f.blocks.iter().enumerate() {
            let insts: Vec<String> = b.insts.iter().map(|s| s.trim().to_string()).filter(|s| !s.is_empty()).collect();
            if insts.is_empty() {
                return Err(format!("block %{} in @{} is empty", b.label, f.name));
            }
            for (i, line) in insts.iter().enumerate() {
                if is_terminator(line) {
                    if i != insts.len() - 1 {
                        return Err(format!("instruction after terminator in %{}", b.label));
                    }
                } else if is_unsupported_terminator(line) {
                    return Err(format!("unsupported LLVM terminator in %{}: {line}", b.label));
                }
            }
            let term = insts.last().unwrap().clone();
            if !is_terminator(&term) {
                return Err(format!("block %{} in @{} has no terminator", b.label, f.name));
            }
            let mut succs = Vec::new();
            for target in extract_label_targets(&term)? {
                let ti = *label_idx
                    .get(&target)
                    .ok_or_else(|| format!("branch to unknown label %{target} in @{}", f.name))?;
                if !succs.contains(&ti) {
                    succs.push(ti);
                }
            }
            blocks[bi].insts = insts[..insts.len() - 1].to_vec();
            blocks[bi].term = term;
            blocks[bi].succs = succs;
        }
        let n = blocks.len();
        let mut preds = vec![Vec::new(); n];
        for (u, b) in blocks.iter().enumerate() {
            for &v in &b.succs {
                preds[v].push(u);
            }
        }
        // Require all blocks to be reachable; unreachable IR blocks are not
        // silently emitted or dropped.
        let mut reachable = vec![false; n];
        let mut stack = vec![0usize];
        reachable[0] = true;
        while let Some(u) = stack.pop() {
            for &v in &blocks[u].succs {
                if !reachable[v] {
                    reachable[v] = true;
                    stack.push(v);
                }
            }
        }
        if let Some(i) = reachable.iter().position(|r| !r) {
            return Err(format!("unreachable block %{} in @{} is unsupported", blocks[i].label, f.name));
        }

        let succs: Vec<Vec<usize>> = blocks.iter().map(|b| b.succs.clone()).collect();
        let dom = compute_dom(n, &succs, &preds, 0);
        let post = compute_postdom(n, &succs, &preds);

        // Natural-loop discovery from back edges.
        let mut loops: HashMap<usize, LoopInfo> = HashMap::new();
        for u in 0..n {
            for &h in &succs[u] {
                if !dom[u].contains(&h) {
                    continue;
                }
                if h == u {
                    return Err(format!("self-loop at %{} is unsupported", blocks[h].label));
                }
                let mut nodes: HashSet<usize> = HashSet::new();
                nodes.insert(h);
                let mut st = vec![u];
                while let Some(x) = st.pop() {
                    if x == h {
                        continue;
                    }
                    if !dom[x].contains(&h) {
                        return Err(format!("irreducible loop at %{} is unsupported", blocks[h].label));
                    }
                    if nodes.insert(x) {
                        for &p in &preds[x] {
                            st.push(p);
                        }
                    }
                }
                let mut exits = HashSet::new();
                for &x in &nodes {
                    for &s in &succs[x] {
                        if !nodes.contains(&s) {
                            exits.insert(s);
                        }
                    }
                }
                if exits.is_empty() {
                    return Err(format!("infinite loop at %{} is unsupported", blocks[h].label));
                }
                if exits.len() > 1 {
                    return Err(format!("loop at %{} with multiple exits is unsupported", blocks[h].label));
                }
                if loops.contains_key(&h) {
                    return Err(format!("multiple back edges to %{} are unsupported", blocks[h].label));
                }
                let merge = *exits.iter().next().unwrap();
                loops.insert(h, LoopInfo { merge, cont: u });
            }
        }

        let rpo = rpo_order(&succs);
        for bi in rpo {
            let b = &blocks[bi];
            let label_id = *self.labels.get(&b.label).ok_or("missing label id")?;
            self.body.push(hdr(248, 2));
            self.body.push(label_id);
            if bi == 0 {
                let vars = self.allocas.clone();
                for (pty, vid) in vars {
                    self.body.push(hdr(59, 4));
                    self.body.extend([pty, vid, 7]); // Function
                }
                // Lower AIR kernel-arg bindings (thread id builtins).
                let tid_setups = std::mem::take(&mut self.kernel_thread_id_setups);
                for (var_id, res_id, scalar_ty) in tid_setups {
                    let vec_ty = Ty::Vector(Box::new(Ty::Int(32, false)), 3);
                    let vec_tid = self.ty_id(&vec_ty)?;
                    let loaded = self.id();
                    self.body.push(hdr(61, 4)); // OpLoad
                    self.body.extend([vec_tid, loaded, var_id]);
                    let u32_tid = self.ty_id(&Ty::Int(32, false))?;
                    let comp = self.id();
                    self.body.push(hdr(81, 5)); // OpCompositeExtract
                    self.body.extend([u32_tid, comp, loaded, 0]);
                    match scalar_ty {
                        Ty::Int(32, _) => {
                            let dst_tid = self.ty_id(&Ty::Int(32, true))?;
                            self.body.push(hdr(124, 4)); // OpBitcast
                            self.body.extend([dst_tid, res_id, comp]);
                        }
                        Ty::Int(64, _) => {
                            let dst_tid = self.ty_id(&Ty::Int(64, true))?;
                            self.body.push(hdr(113, 4)); // OpUConvert
                            self.body.extend([dst_tid, res_id, comp]);
                        }
                        _ => return Err("unsupported thread id scalar type".into()),
                    }
                }
                // Graphics builtin inputs: load the variable once in the
                // entry-block prelude.
                let builtin_setups = std::mem::take(&mut self.stage_builtin_setups);
                for (var_id, res_id, ty) in builtin_setups {
                    let tid = self.ty_id(&ty)?;
                    self.body.push(hdr(61, 4)); // OpLoad
                    self.body.extend([tid, res_id, var_id]);
                }
                // [[stage_in]] structs: load every field variable and rebuild
                // the struct with OpCompositeConstruct.
                let input_setups = std::mem::take(&mut self.stage_input_setups);
                for (res_id, fields, struct_ty) in input_setups {
                    let mut elem_ids = Vec::with_capacity(fields.len());
                    for f in &fields {
                        let ftid = self.ty_id(&f.ty)?;
                        let loaded = self.id();
                        self.body.push(hdr(61, 4)); // OpLoad
                        self.body.extend([ftid, loaded, f.var_id]);
                        elem_ids.push(loaded);
                    }
                    let stid = self.ty_id(&struct_ty)?;
                    self.body.push(hdr(80, 3 + elem_ids.len() as u32)); // OpCompositeConstruct
                    self.body.extend(std::iter::once(stid).chain(std::iter::once(res_id)).chain(elem_ids));
                }
            }
            let mut seen_non_phi = false;
            for line in &b.insts {
                if line.starts_with("phi ") {
                    if seen_non_phi {
                        return Err(format!("phi after non-phi instruction in %{}", b.label));
                    }
                    self.lower_phi(line)?;
                } else {
                    seen_non_phi = true;
                    self.lower_inst(line)?;
                }
            }
            if let Some(li) = loops.get(&bi) {
                if b.term.starts_with("switch ") {
                    return Err("switch in loop header is unsupported".into());
                }
                let merge_id = *self.labels.get(&blocks[li.merge].label).ok_or("missing merge label")?;
                let cont_id = *self.labels.get(&blocks[li.cont].label).ok_or("missing continue label")?;
                self.body.push(hdr(246, 4));
                self.body.extend([merge_id, cont_id, 0]);
            } else if term_needs_selection(&b.term)? {
                let merge = immediate_postdom(bi, &post, n)
                    .ok_or_else(|| format!("cannot determine structured merge block for %{}", b.label))?;
                if merge == bi {
                    return Err(format!("degenerate selection merge at %{}", b.label));
                }
                let merge_id = *self.labels.get(&blocks[merge].label).ok_or("missing merge label")?;
                self.body.push(hdr(247, 3));
                self.body.extend([merge_id, 0]);
            }
            self.lower_term(&b.term)?;
        }
        Ok(())
    }
}

fn is_terminator(line: &str) -> bool {
    line == "ret" || line == "unreachable" || line.starts_with("ret ") || line.starts_with("br ")
        || line.starts_with("switch ")
}

fn is_unsupported_terminator(line: &str) -> bool {
    line.starts_with("invoke ") || line.starts_with("indirectbr ") || line.starts_with("resume ")
        || line.starts_with("callbr ")
}

fn extract_label_targets(term: &str) -> Result<Vec<String>, String> {
    let mut out = Vec::new();
    let mut rest = term;
    while let Some(pos) = rest.find("label %") {
        let after = &rest[pos + "label %".len()..];
        let n = after.chars().take_while(|c| *c != ',' && *c != ']' && !c.is_whitespace()).count();
        if n == 0 {
            return Err(format!("malformed label in terminator: {term}"));
        }
        out.push(after[..n].trim_matches('"').to_string());
        rest = &after[n..];
    }
    Ok(out)
}

fn term_needs_selection(term: &str) -> Result<bool, String> {
    if term.starts_with("switch ") {
        return Ok(true);
    }
    if term.starts_with("br ") {
        let labels = extract_label_targets(term)?;
        if labels.len() == 2 && labels[0] != labels[1] {
            return Ok(true);
        }
        if labels.is_empty() {
            return Err(format!("malformed branch: {term}"));
        }
    }
    Ok(false)
}

fn compute_dom(n: usize, succs: &[Vec<usize>], preds: &[Vec<usize>], root: usize) -> Vec<HashSet<usize>> {
    let all: HashSet<usize> = (0..n).collect();
    let mut dom = vec![all; n];
    dom[root] = HashSet::from([root]);
    loop {
        let mut changed = false;
        for i in 0..n {
            if i == root {
                continue;
            }
            let mut it = preds[i].iter();
            let mut new = match it.next() {
                Some(&p) => dom[p].clone(),
                None => continue,
            };
            for &p in it {
                new.retain(|x| dom[p].contains(x));
            }
            new.insert(i);
            if new != dom[i] {
                dom[i] = new;
                changed = true;
            }
        }
        if !changed {
            break;
        }
    }
    let _ = succs;
    dom
}

fn compute_postdom(n: usize, succs: &[Vec<usize>], preds: &[Vec<usize>]) -> Vec<HashSet<usize>> {
    // Nodes 0..n are blocks; n is the virtual function exit. Dominators in
    // the reversed graph (root = virtual exit) are the postdominators.
    let total = n + 1;
    let mut rev_succs = vec![Vec::new(); total];
    for u in 0..n {
        if succs[u].is_empty() {
            rev_succs[n].push(u);
        }
        for &v in &succs[u] {
            rev_succs[v].push(u);
        }
    }
    let _ = preds;
    let mut rev_preds = vec![Vec::new(); total];
    for u in 0..total {
        for &v in &rev_succs[u] {
            rev_preds[v].push(u);
        }
    }
    let dom = compute_dom(total, &rev_succs, &rev_preds, n);
    dom[..n].to_vec()
}

fn immediate_postdom(b: usize, post: &[HashSet<usize>], n: usize) -> Option<usize> {
    let mut best: Option<usize> = None;
    let mut best_len = usize::MAX;
    let mut tie = false;
    for &x in &post[b] {
        if x == b || x == n {
            continue;
        }
        let l = post[x].len();
        if l < best_len {
            best = Some(x);
            best_len = l;
            tie = false;
        } else if l == best_len && best != Some(x) {
            tie = true;
        }
    }
    if tie { None } else { best }
}

fn rpo_order(succs: &[Vec<usize>]) -> Vec<usize> {
    fn dfs(u: usize, succs: &[Vec<usize>], seen: &mut [bool], out: &mut Vec<usize>) {
        if seen[u] {
            return;
        }
        seen[u] = true;
        for &v in succs[u].iter().rev() {
            dfs(v, succs, seen, out);
        }
        out.push(u);
    }
    let mut seen = vec![false; succs.len()];
    let mut post = Vec::new();
    dfs(0, succs, &mut seen, &mut post);
    post.reverse();
    post
}
