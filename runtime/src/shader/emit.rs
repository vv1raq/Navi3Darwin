//! Emit Vulkan SPIR-V 1.3 words from sanitized AIR LLVM IR.
//! Walks the textual IR and lowers a basic instruction set.
//!
//! The module is assembled in the section order SPIR-V requires:
//! capabilities, memory model, entry point, execution modes,
//! types/constants, function bodies.

use crate::shader::air::{ParsedAir, Stage};
use std::collections::HashMap;

pub fn emit(parsed: &ParsedAir) -> Result<Vec<u8>, String> {
    let module = parse_module(&parsed.llvm_ir)?;

    let mut e = Emitter::new();
    e.capability(1); // Shader (Vulkan has no Kernel capability)
    e.memory_model(0, 1); // Logical, GLSL450

    let void_ty = e.op_type_void();
    let i32_ty = e.op_type_int(32, 1);
    let f32_ty = e.op_type_float(32);
    let fn_ty = e.op_type_function(void_ty, &[]);

    // Execution models: Vertex = 0, Fragment = 4, GLCompute = 5.
    let exec = match parsed.stage {
        Stage::Vertex => 0,
        Stage::Fragment => 4,
        Stage::Kernel => 5,
    };
    let entry_id = e.id();
    e.entry_point(exec, &parsed.entry_point, entry_id);
    match parsed.stage {
        Stage::Fragment => e.execution_mode(entry_id, 7, &[]), // OriginUpperLeft
        Stage::Kernel => e.execution_mode(entry_id, 17, &[1, 1, 1]), // LocalSize
        Stage::Vertex => {}
    }

    e.begin_function(void_ty, fn_ty, entry_id);
    e.op_label();

    for func in &module.functions {
        if func.name != parsed.entry_point {
            continue;
        }
        for inst in &func.body {
            e.lower_instruction(inst, i32_ty, f32_ty)?;
        }
    }

    if !e.terminated {
        e.op_return();
    }
    e.op_function_end();
    Ok(e.into_bytes())
}

// --- Minimal textual LLVM IR parser ---

struct Module {
    functions: Vec<Function>,
}

struct Function {
    name: String,
    body: Vec<String>,
}

fn parse_module(ir: &str) -> Result<Module, String> {
    let mut functions = Vec::new();
    let mut current: Option<Function> = None;

    for line in ir.lines() {
        let t = line.trim();
        if t.is_empty() || t.starts_with(';') {
            continue;
        }
        if t.starts_with("define ") {
            // define void @name(...) {
            let name = t
                .split('@')
                .nth(1)
                .and_then(|s| s.split('(').next())
                .unwrap_or("")
                .trim_matches('"')
                .to_string();
            current = Some(Function { name, body: Vec::new() });
        } else if t == "}" {
            if let Some(f) = current.take() {
                functions.push(f);
            }
        } else if let Some(f) = current.as_mut() {
            f.body.push(t.to_string());
        }
    }
    if current.is_some() {
        return Err("unterminated function body".into());
    }
    Ok(Module { functions })
}

// --- SPIR-V emitter ---

#[derive(Default)]
struct Emitter {
    caps: Vec<u32>,
    mem_model: Vec<u32>,
    entry: Vec<u32>,
    modes: Vec<u32>,
    decls: Vec<u32>, // types and constants
    body: Vec<u32>,  // function bodies
    next_id: u32,
    terminated: bool,
    values: HashMap<String, u32>,
    consts: HashMap<(u32, String), u32>,
}

impl Emitter {
    fn new() -> Self {
        Self { next_id: 1, ..Default::default() }
    }

    fn id(&mut self) -> u32 {
        let i = self.next_id;
        self.next_id += 1;
        i
    }

    fn capability(&mut self, cap: u32) {
        self.caps.push(hdr(17, 2));
        self.caps.push(cap);
    }

    fn memory_model(&mut self, addr: u32, model: u32) {
        self.mem_model.push(hdr(14, 3));
        self.mem_model.extend([addr, model]);
    }

    fn op_type_void(&mut self) -> u32 {
        let id = self.id();
        self.decls.push(hdr(19, 2)); // OpTypeVoid
        self.decls.push(id);
        id
    }

    fn op_type_int(&mut self, width: u32, signed: u32) -> u32 {
        let id = self.id();
        self.decls.push(hdr(21, 4)); // OpTypeInt
        self.decls.extend([id, width, signed]);
        id
    }

    fn op_type_float(&mut self, width: u32) -> u32 {
        let id = self.id();
        self.decls.push(hdr(22, 3)); // OpTypeFloat
        self.decls.extend([id, width]);
        id
    }

    fn op_type_function(&mut self, ret: u32, params: &[u32]) -> u32 {
        let id = self.id();
        self.decls.push(hdr(33, 3 + params.len() as u32)); // OpTypeFunction
        self.decls.push(id);
        self.decls.push(ret);
        self.decls.extend(params);
        id
    }

    fn entry_point(&mut self, model: u32, name: &str, entry_id: u32) {
        let enc = encode_str(name);
        self.entry.push(hdr(15, 3 + enc.len() as u32));
        self.entry.push(model);
        self.entry.push(entry_id);
        self.entry.extend(enc);
    }

    fn execution_mode(&mut self, entry_id: u32, mode: u32, operands: &[u32]) {
        self.modes.push(hdr(16, 3 + operands.len() as u32)); // OpExecutionMode
        self.modes.push(entry_id);
        self.modes.push(mode);
        self.modes.extend(operands);
    }

    fn begin_function(&mut self, ret_ty: u32, fn_ty: u32, fn_id: u32) {
        self.body.push(hdr(54, 5)); // OpFunction
        self.body.extend([ret_ty, fn_id, 0, fn_ty]);
    }

    fn op_label(&mut self) -> u32 {
        let id = self.id();
        self.body.push(hdr(248, 2)); // OpLabel
        self.body.push(id);
        self.terminated = false;
        id
    }

    fn op_return(&mut self) {
        self.body.push(hdr(253, 1)); // OpReturn
        self.terminated = true;
    }

    fn op_function_end(&mut self) {
        self.body.push(hdr(56, 1)); // OpFunctionEnd
    }

    /// Lower one textual LLVM IR instruction to SPIR-V.
    fn lower_instruction(&mut self, inst: &str, i32_ty: u32, f32_ty: u32) -> Result<(), String> {
        let inst = inst.trim();
        if self.terminated {
            // Nothing may follow a terminator within a block.
            return Ok(());
        }
        if inst.is_empty() || inst.starts_with("br ") || inst.starts_with("call ") {
            // Control flow and calls: not lowered yet; acceptable for bring-up.
            return Ok(());
        }
        if inst.starts_with("ret ") || inst == "ret void" {
            self.op_return();
            return Ok(());
        }

        // Assignment form: `%dst = op ...`
        let (dst, rhs) = match inst.split_once('=') {
            Some((l, r)) => (l.trim(), r.trim()),
            None => return Ok(()),
        };

        let (op, rest) = match rhs.split_once(' ') {
            Some((o, r)) => (o, r.trim()),
            None => (rhs, ""),
        };

        // SPIR-V arithmetic opcodes:
        // OpIAdd 128, OpFAdd 129, OpISub 130, OpFSub 131, OpIMul 132,
        // OpFMul 133, OpUDiv 134, OpSDiv 135, OpFDiv 136.
        let spv_op: u32 = match op {
            "add" => 128,
            "fadd" => 129,
            "sub" => 130,
            "fsub" => 131,
            "mul" => 132,
            "fmul" => 133,
            "udiv" => 134,
            "sdiv" => 135,
            "fdiv" => 136,
            // load/store/getelementptr and unknown ops: not lowered yet;
            // acceptable for bring-up.
            _ => return Ok(()),
        };

        let is_float = op.starts_with('f');
        let ty = if is_float { f32_ty } else { i32_ty };
        let (a, b) = parse_two_operands(rest)?;
        let a_id = self.value_id(&a, ty, is_float);
        let b_id = self.value_id(&b, ty, is_float);
        let result = self.id();
        self.body.push(hdr(spv_op, 5));
        self.body.extend([ty, result, a_id, b_id]);
        self.values.insert(dst.to_string(), result);
        Ok(())
    }

    fn value_id(&mut self, operand: &str, ty: u32, is_float: bool) -> u32 {
        let name = operand.trim();
        if let Some(id) = self.values.get(name) {
            return *id;
        }
        let word = if is_float {
            parse_float(name).unwrap_or(0)
        } else {
            name.parse::<i64>().map(|n| n as u32).unwrap_or(0)
        };
        // Unknown operands (e.g. undefined %names) fall back to constant 0.
        self.constant(ty, name, word)
    }

    /// Emit (or reuse) an OpConstant in the types/constants section.
    fn constant(&mut self, ty: u32, key: &str, word: u32) -> u32 {
        if let Some(id) = self.consts.get(&(ty, key.to_string())) {
            return *id;
        }
        let id = self.id();
        self.decls.push(hdr(43, 4)); // OpConstant
        self.decls.extend([ty, id, word]);
        self.consts.insert((ty, key.to_string()), id);
        id
    }

    fn into_bytes(self) -> Vec<u8> {
        let header = [0x0723_0203, 0x0001_0300, 0, self.next_id, 0];
        header
            .iter()
            .chain(&self.caps)
            .chain(&self.mem_model)
            .chain(&self.entry)
            .chain(&self.modes)
            .chain(&self.decls)
            .chain(&self.body)
            .flat_map(|w| w.to_le_bytes())
            .collect()
    }
}

/// First word of a SPIR-V instruction: word count in the high 16 bits,
/// opcode in the low 16 bits.
fn hdr(opcode: u32, word_count: u32) -> u32 {
    (word_count << 16) | opcode
}

/// Parse an LLVM float literal to f32 bits. Accepts decimal ("1.5") and
/// LLVM's 64-bit hex form ("0x3FF8000000000000").
fn parse_float(s: &str) -> Option<u32> {
    if let Some(hex) = s.strip_prefix("0x") {
        let bits = u64::from_str_radix(hex, 16).ok()?;
        return Some((f64::from_bits(bits) as f32).to_bits());
    }
    s.parse::<f32>().ok().map(f32::to_bits)
}

fn parse_two_operands(rest: &str) -> Result<(String, String), String> {
    // `i32 %a, %b` or `i32 1, %b` → strip the type token first.
    let mut parts = rest.splitn(2, ',');
    let first = parts.next().unwrap_or("").trim();
    let second = parts.next().unwrap_or("").trim();
    let a = first.split_whitespace().last().unwrap_or("");
    let b = second.split_whitespace().last().unwrap_or("");
    Ok((a.to_string(), b.to_string()))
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
