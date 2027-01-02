//! Straight-line i32/u32 kernels from the MSL frontend. The launch ABI
//! supplies the x invocation index in v0 and a buffer base in s[0:1].
use super::*;
use std::collections::HashSet;

#[derive(Clone, Copy, PartialEq, Eq)]
enum Value {
    Literal(u32),
    Reg(u8),
    Grid,
}

struct Emitter {
    code: Vec<u32>,
    next: u8,
}

impl Emitter {
    fn alloc(&mut self) -> Result<u8, String> {
        let reg = self.next;
        self.next = reg.checked_add(1).ok_or("GFX11 register limit")?;
        Ok(reg)
    }

    fn reg(&mut self, value: Value) -> Result<u8, String> {
        match value {
            Value::Reg(v) => Ok(v),
            Value::Literal(n) => {
                let dst = self.alloc()?;
                if n <= 64 {
                    self.code.push(enc_v_mov_b32(dst, 128 + n as u16));
                } else {
                    self.code.extend([enc_v_mov_b32(dst, 255), n]);
                }
                Ok(dst)
            }
            Value::Grid => Err("expected scalar invocation index".into()),
        }
    }
}

pub(super) fn lower(bytes: &[u8], entry: &str) -> Result<Gfx11ShaderBinary, String> {
    let words: Vec<_> = bytes
        .chunks_exact(4)
        .map(|w| u32::from_le_bytes([w[0], w[1], w[2], w[3]]))
        .collect();
    let mut stream = words.get(5..).ok_or("short SPIR-V header")?;
    let mut ints = HashSet::new();
    let mut locals = HashSet::new();
    let mut addresses = HashSet::new();
    let mut values = HashMap::new();
    let (mut grid, mut buffer, mut binding, mut set) = (0, 0, 0, 0);
    let mut body = false;
    let mut stored = false;
    let mut emit = Emitter {
        code: vec![enc_v_lshlrev_b32(1, 130, 0)],
        next: 2,
    };
    while let Some(&head) = stream.first() {
        let len = (head >> 16) as usize;
        let args = stream.get(1..len).ok_or("invalid SPIR-V instruction")?;
        stream = &stream[len..];
        let op = head & 0xffff;
        let get = |id: &u32| values.get(id).copied().ok_or("unsupported SPIR-V operand");
        match (op, args) {
            (21, &[id, 32, _]) => {
                ints.insert(id);
            }
            (43, &[ty, id, n]) if ints.contains(&ty) => {
                values.insert(id, Value::Literal(n));
            }
            (71, &[id, 11, 28]) => grid = id,
            (71, &[id, 33, 0]) => binding = id,
            (71, &[id, 34, 0]) => set = id,
            (59, &[_, id, 12]) if buffer == 0 => buffer = id,
            (54, _) if !body => body = true,
            _ if !body => continue,
            (248 | 253 | 56, _) => {}
            (59, &[_, id, 7]) => {
                locals.insert(id);
            }
            (61, &[_, id, ptr]) if ptr == grid => {
                values.insert(id, Value::Grid);
            }
            (81, &[ty, id, src, 0]) if ints.contains(&ty) && get(&src)? == Value::Grid => {
                values.insert(id, Value::Reg(0));
            }
            (65, &[_, id, base, member, index])
                if base == buffer
                    && base == binding
                    && base == set
                    && get(&member)? == Value::Literal(0)
                    && get(&index)? == Value::Reg(0) =>
            {
                addresses.insert(id);
            }
            (62, &[ptr, src]) if locals.contains(&ptr) => {
                let value = get(&src)?;
                values.insert(ptr, value);
            }
            (61, &[ty, id, ptr]) if ints.contains(&ty) && locals.contains(&ptr) => {
                let value = get(&ptr)?;
                values.insert(id, value);
            }
            (61, &[ty, id, ptr]) if ints.contains(&ty) && addresses.contains(&ptr) && !stored => {
                let dst = emit.alloc()?;
                emit.code.extend(enc_global_load_b32(dst, 1, 0));
                emit.code.push(enc_s_waitcnt_vmcnt(0));
                values.insert(id, Value::Reg(dst));
            }
            (124, &[ty, id, src]) if ints.contains(&ty) => {
                let value = get(&src)?;
                values.insert(id, value);
            }
            (128 | 130 | 132 | 197..=199, &[ty, id, a, b]) if ints.contains(&ty) => {
                let x = u32::from(emit.reg(get(&a)?)?);
                let y = u32::from(emit.reg(get(&b)?)?);
                let dst = emit.alloc()?;
                if op == 132 {
                    emit.code
                        .extend([0xd72c0000 | u32::from(dst), (256 + x) | ((256 + y) << 9)]);
                } else {
                    let opcode = match op {
                        128 => 0x25,
                        130 => 0x26,
                        197 => 0x1c,
                        198 => 0x1d,
                        _ => 0x1b,
                    };
                    emit.code
                        .push((opcode << 25) | (u32::from(dst) << 17) | (y << 9) | (256 + x));
                }
                values.insert(id, Value::Reg(dst));
            }
            (62, &[ptr, src]) if addresses.contains(&ptr) && !stored => {
                let data = emit.reg(get(&src)?)?;
                emit.code.extend(enc_global_store_b32(1, data, 0));
                emit.code.push(0xbc7c0000); // s_waitcnt_vscnt null, 0
                stored = true;
            }
            _ => {
                return Err(format!(
                    "unsupported GFX11 compute instruction or operands (SPIR-V opcode {op})"
                ))
            }
        }
    }
    if !stored {
        return Err("expected a store to buffer(0) indexed by grid x".into());
    }
    emit.code.push(OP_S_ENDPGM);
    let config = calc_config("compute", 2, u32::from(emit.next), 0, 2, entry);
    let disasm = disassemble(&emit.code);
    Ok(Gfx11ShaderBinary {
        code: emit.code,
        config,
        disasm,
    })
}
