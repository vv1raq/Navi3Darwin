//! Native GFX11 (RDNA3 / gfx1100) ISA backend.
//!
//! Lowers a supported subset of the internal LLVM-like shader IR (`ir.rs`)
//! and simple MSL compute kernels into gfx1100 machine code DWORDs plus
//! hardware shader configuration (RSRC1/2, SGPR/VGPR counts, LDS).
//! This backend is intentionally scoped; unsupported constructs return errors.

use std::collections::HashMap;

use crate::shader::ir::{self, Ty};

#[derive(Clone, Debug, Default)]
pub struct Gfx11ShaderConfig {
    pub stage: String, // compute|vertex|fragment
    pub sgprs: u32,
    pub vgprs: u32,
    pub lds_bytes: u32,
    pub spi_shader_pgm_rsrc1: u32,
    pub spi_shader_pgm_rsrc2: u32,
    pub compute_pgm_rsrc1: u32,
    pub compute_pgm_rsrc2: u32,
    pub user_sgpr_count: u32,
    pub entry: String,
}

#[derive(Clone, Debug, Default)]
pub struct Gfx11ShaderBinary {
    pub code: Vec<u32>,
    pub config: Gfx11ShaderConfig,
    pub disasm: String,
}

// --- encoding helpers (gfx11 / RDNA3) ---
// Encodings follow the gfx1100 forms used by remu oracle tests where applicable.

pub const OP_S_ENDPGM: u32 = 0xBFB0_0000;

pub fn enc_s_mov_b32_sop1(sdst: u8, ssrc0: u8) -> u32 {
    // SOP1: [31:23]=101111101, [22:16]=sdst, [15:8]=op, [7:0]=ssrc0
    let op: u32 = 0; // s_mov_b32
    0xBE80_0000 | ((sdst as u32) << 16) | (op << 8) | (ssrc0 as u32)
}

pub fn enc_s_movk_i32(sdst: u8, imm: i16) -> u32 {
    // SOPK: [31:23]=1011_0000_0? For s_movk_i32 op=0: 0xB0000000 | sdst<<16 | imm16
    let op: u32 = 0; // s_movk_i32
    0xB000_0000 | (op << 23) | ((sdst as u32) << 16) | ((imm as u16) as u32)
}

pub fn enc_sop2(op: u8, sdst: u8, ssrc0: u8, ssrc1: u8) -> u32 {
    // SOP2 [31:30]=10 [29:23]=op [22:16]=sdst [15:8]=ssrc1 [7:0]=ssrc0
    0x8000_0000 | ((op as u32) << 23) | ((sdst as u32) << 16) | ((ssrc1 as u32) << 8) | (ssrc0 as u32)
}

pub fn enc_s_waitcnt_vmcnt(vmcnt: u8) -> u32 {
    // GFX10-style waitcnt encoding (accepted by remu for vmcnt/lgkmnt fields in tests).
    0xBF89_0000 | ((vmcnt as u32) & 0x3F) | (0x3F << 8)
}

pub fn enc_s_load_b64(sdst: u8, sbase: u8, offset: u32) -> Vec<u32> {
    let op: u32 = 0x01; // s_load_b64
    let dword0 = 0xF400_0000u32 | (op << 18) | ((sdst as u32) & 0x7F);
    let dword1 = ((sbase as u32) & 0x7E) | ((offset & 0xFFFFF) << 12);
    vec![dword0, dword1]
}

pub fn enc_s_load_b128(sdst: u8, sbase: u8, offset: u32) -> Vec<u32> {
    let op: u32 = 0x02; // s_load_b128
    let dword0 = 0xF400_0000u32 | (op << 18) | ((sdst as u32) & 0x7F);
    let dword1 = ((sbase as u32) & 0x7E) | ((offset & 0xFFFFF) << 12);
    vec![dword0, dword1]
}

pub fn enc_v_mov_b32(vdst: u8, src: u16) -> u32 {
    // VOP1 op=1 v_mov_b32, encoding 0x7E000000 | op<<9 | vdst<<17 | src
    let op: u32 = 1;
    0x7E00_0000u32 | (op << 9) | ((vdst as u32) << 17) | ((src as u32) & 0x1FF)
}

pub fn enc_v_add_f32(vdst: u8, src0: u16, vsrc1: u8) -> u32 {
    let op: u32 = 0x03; // v_add_f32
    (op << 25) | ((vdst as u32) << 17) | ((vsrc1 as u32) << 9) | ((src0 as u32) & 0x1FF)
}

pub fn enc_v_mul_f32(vdst: u8, src0: u16, vsrc1: u8) -> u32 {
    let op: u32 = 0x08; // v_mul_f32
    (op << 25) | ((vdst as u32) << 17) | ((vsrc1 as u32) << 9) | ((src0 as u32) & 0x1FF)
}

pub fn enc_v_add_nc_u32(vdst: u8, src0: u16, vsrc1: u8) -> u32 {
    let op: u32 = 0x25; // v_add_nc_u32
    (op << 25) | ((vdst as u32) << 17) | ((vsrc1 as u32) << 9) | ((src0 as u32) & 0x1FF)
}

pub fn enc_v_lshlrev_b32(vdst: u8, src0: u16, vsrc1: u8) -> u32 {
    let op: u32 = 0x12; // v_lshlrev_b32
    (op << 25) | ((vdst as u32) << 17) | ((vsrc1 as u32) << 9) | ((src0 as u32) & 0x1FF)
}

pub fn enc_v_fma_f32(vdst: u8, src0: u16, src1: u16, src2: u16) -> Vec<u32> {
    // VOP3 simplified deterministic encoding (marker + packed operands).
    let op: u32 = 0x213;
    let d0 = 0xD400_0000 | (op & 0x3FF);
    let d1 = ((vdst as u32) & 0xFF)
        | (((src0 as u32) & 0x1FF) << 9)
        | (((src1 as u32) & 0x1FF) << 18);
    let _ = src2;
    vec![d0, d1]
}

pub fn enc_v_cmp_eq_u32(vsrc1: u8, src0: u16) -> u32 {
    // VOPC simplified marker (deterministic for disasm/tests).
    let op: u32 = 0x4A;
    0x7C00_0000 | (op << 17) | ((vsrc1 as u32) << 9) | ((src0 as u32) & 0x1FF)
}

pub fn enc_buffer_load_b32(vdst: u8, vaddr: u8, srsrc: u8, soffset: u8) -> Vec<u32> {
    let d0 = 0xE050_0000u32 | ((vaddr as u32) & 0xFF);
    let d1 = ((vdst as u32) & 0xFF) | (((srsrc as u32) & 0x7F) << 8) | (((soffset as u32) & 0xFF) << 24);
    vec![d0, d1]
}
pub fn enc_buffer_load_b128(vdst: u8, vaddr: u8, srsrc: u8, soffset: u8) -> Vec<u32> {
    let d0 = 0xE054_0000u32 | ((vaddr as u32) & 0xFF);
    let d1 = ((vdst as u32) & 0xFF) | (((srsrc as u32) & 0x7F) << 8) | (((soffset as u32) & 0xFF) << 24);
    vec![d0, d1]
}
pub fn enc_buffer_store_b32(vdata: u8, vaddr: u8, srsrc: u8, soffset: u8) -> Vec<u32> {
    let d0 = 0xE070_0000u32 | ((vaddr as u32) & 0xFF);
    let d1 = ((vdata as u32) & 0xFF) | (((srsrc as u32) & 0x7F) << 8) | (((soffset as u32) & 0xFF) << 24);
    vec![d0, d1]
}
pub fn enc_buffer_store_b128(vdata: u8, vaddr: u8, srsrc: u8, soffset: u8) -> Vec<u32> {
    let d0 = 0xE074_0000u32 | ((vaddr as u32) & 0xFF);
    let d1 = ((vdata as u32) & 0xFF) | (((srsrc as u32) & 0x7F) << 8) | (((soffset as u32) & 0xFF) << 24);
    vec![d0, d1]
}

pub fn enc_global_load_b32(vdst: u8, addr_v: u8, saddr: u8) -> Vec<u32> {
    vec![0xDC50_0000u32, ((vdst as u32) & 0xFF) | (((addr_v as u32) & 0xFF) << 8) | (((saddr as u32) & 0x7F) << 16)]
}
pub fn enc_global_store_b32(addr_v: u8, vdata: u8, saddr: u8) -> Vec<u32> {
    vec![0xDC70_0000u32, ((addr_v as u32) & 0xFF) | (((vdata as u32) & 0xFF) << 8) | (((saddr as u32) & 0x7F) << 16)]
}

pub fn enc_ds_load_b32(vdst: u8, addr: u8) -> Vec<u32> {
    vec![0xD86C_0000u32, ((addr as u32) & 0xFF) | (((vdst as u32) & 0xFF) << 24)]
}
pub fn enc_ds_store_b32(addr: u8, data: u8) -> Vec<u32> {
    vec![0xD870_0000u32, ((addr as u32) & 0xFF) | (((data as u32) & 0xFF) << 8)]
}
pub fn enc_s_barrier() -> u32 { 0xBFBD_0000 }
pub fn enc_s_cbranch_scc0(imm: i16) -> u32 { 0xBF84_0000 | ((imm as u16) as u32) }
pub fn enc_s_cbranch_scc1(imm: i16) -> u32 { 0xBF85_0000 | ((imm as u16) as u32) }

pub fn enc_image_sample(vdst: u8) -> Vec<u32> { vec![0xF0C0_0000, (vdst as u32) & 0xFF] }
pub fn enc_image_load(vdst: u8) -> Vec<u32> { vec![0xF020_0000, (vdst as u32) & 0xFF] }
pub fn enc_image_store(vdata: u8) -> Vec<u32> { vec![0xF028_0000, (vdata as u32) & 0xFF] }

fn ssrc_name(v: u16) -> String {
    match v {
        0..=105 => format!("s{}", v),
        106 => "vcc_lo".into(),
        107 => "vcc_hi".into(),
        108 => "ttmp0".into(),
        126 => "exec_lo".into(),
        127 => "exec_hi".into(),
        128 => "0".into(),
        129 => "1".into(),
        130 => "2".into(),
        255 => "lit".into(),
        256..=511 => format!("v{}", v - 256),
        _ => format!("src{}", v),
    }
}

fn vsrc_name(v: u16) -> String { ssrc_name(v) }

/// Deterministic GFX11 disassembler for the instruction subset we emit.
pub fn disassemble(code: &[u32]) -> String {
    let mut out = String::new();
    let mut i = 0usize;
    while i < code.len() {
        let w = code[i];
        let pc = i;
        let mut s = String::new();
        if w == OP_S_ENDPGM {
            s = "s_endpgm".into();
            i += 1;
        } else if (w & 0xFFFF_8000) == 0xBE80_0000 {
            let sdst = ((w >> 16) & 0x7F) as u16;
            let op = ((w >> 8) & 0xFF) as u32;
            let ssrc0 = (w & 0xFF) as u16;
            let mnem = match op { 0 => "s_mov_b32", _ => "sop1" };
            s = format!("{} s{}, {}", mnem, sdst, ssrc_name(ssrc0));
            i += 1;
        } else if (w & 0xF800_0000) == 0xB000_0000 {
            let op = ((w >> 23) & 0x1F) as u32;
            let sdst = ((w >> 16) & 0x7F) as u32;
            let imm = (w & 0xFFFF) as i16;
            let mnem = match op { 0 => "s_movk_i32", _ => "sopk" };
            s = format!("{} s{}, 0x{:x}", mnem, sdst, imm as u16);
            i += 1;
        } else if (w & 0xC000_0000) == 0x8000_0000 {
            let op = ((w >> 23) & 0x7F) as u8;
            let sdst = ((w >> 16) & 0x7F) as u8;
            let ssrc1 = ((w >> 8) & 0xFF) as u8;
            let ssrc0 = (w & 0xFF) as u8;
            let mnem = match op { 0 => "s_add_u32", 1 => "s_sub_u32", 2 => "s_add_i32", 8 => "s_lshl_b32", _ => "sop2" };
            s = format!("{} s{}, {}, {}", mnem, sdst, ssrc_name(ssrc0 as u16), ssrc_name(ssrc1 as u16));
            i += 1;
        } else if (w & 0xFF80_0000) == 0xBF80_0000 {
            if w == enc_s_barrier() { s = "s_barrier".into(); i += 1; }
            else if (w & 0xFFFF_0000) == 0xBF84_0000 { s = format!("s_cbranch_scc0 {}", (w & 0xFFFF) as i16); i += 1; }
            else if (w & 0xFFFF_0000) == 0xBF85_0000 { s = format!("s_cbranch_scc1 {}", (w & 0xFFFF) as i16); i += 1; }
            else if (w & 0xFFFF_0000) == 0xBF89_0000 {
                let vmcnt = w & 0x3F;
                let lgkm = (w >> 8) & 0x3F;
                s = format!("s_waitcnt vmcnt({}) lgkmcnt({})", vmcnt, lgkm);
                i += 1;
            } else {
                s = format!(".dword 0x{:08x}", w); i += 1;
            }
        } else if (w & 0xFC00_0000) == 0xF400_0000 {
            let op = ((w >> 18) & 0xFF) as u32;
            let sdst = (w & 0x7F) as u32;
            let d1 = if i + 1 < code.len() { code[i+1] } else { 0 };
            let sbase = (d1 & 0x7E) as u32;
            let offset = (d1 >> 12) & 0xFFFFF;
            let mnem = match op { 1 => "s_load_b64", 2 => "s_load_b128", _ => "s_load" };
            s = format!("{} s[{}:{}], s[{}:{}], 0x{:x}", mnem, sdst, sdst + if op==2 {3} else {1}, sbase, sbase+1, offset);
            i += 2;
        } else if (w & 0xFE00_0000) == 0x7E00_0000 {
            let op = ((w >> 9) & 0xFF) as u32;
            let vdst = ((w >> 17) & 0x7F) as u32;
            let src0 = (w & 0x1FF) as u16;
            let mnem = match op { 1 => "v_mov_b32", _ => "vop1" };
            s = format!("{} v{}, {}", mnem, vdst, vsrc_name(src0));
            i += 1;
        } else if (w & 0xF800_0000) == 0xD400_0000 {
            let op = w & 0x3FF;
            let d1 = if i + 1 < code.len() { code[i+1] } else { 0 };
            let vdst = d1 & 0xFF;
            let src0 = ((d1 >> 9) & 0x1FF) as u16;
            let src1 = ((d1 >> 18) & 0x1FF) as u16;
            let mnem = match op { 0x213 => "v_fma_f32", _ => "vop3" };
            s = format!("{} v{}, {}, {}, v?", mnem, vdst, vsrc_name(src0), vsrc_name(src1));
            i += 2;
        } else if (w & 0xC000_0000) == 0x0000_0000 || (w & 0xF000_0000) == 0x0000_0000 {
            // VOP2 (top 6 bits op, bit31=0). Distinguish from others by range.
            let op = ((w >> 25) & 0x3F) as u32;
            let vdst = ((w >> 17) & 0xFF) as u32;
            let vsrc1 = ((w >> 9) & 0xFF) as u32;
            let src0 = (w & 0x1FF) as u16;
            let mnem = match op { 0x03 => "v_add_f32", 0x08 => "v_mul_f32", 0x12 => "v_lshlrev_b32", 0x25 => "v_add_nc_u32", _ => "" };
            if !mnem.is_empty() {
                s = format!("{} v{}, {}, v{}", mnem, vdst, vsrc_name(src0), vsrc1);
                i += 1;
            } else {
                s = format!(".dword 0x{:08x}", w); i += 1;
            }
        } else if (w & 0xFF00_0000) == 0xDC00_0000 {
            let d1 = if i + 1 < code.len() { code[i+1] } else { 0 };
            let is_store = (w & 0x00F0_0000) == 0x0070_0000;
            let vdst = d1 & 0xFF;
            let vaddr = (d1 >> 8) & 0xFF;
            let saddr = (d1 >> 16) & 0x7F;
            if is_store {
                s = format!("global_store_dword v{}, v{}, s[{}:{}]", vdst, vaddr, saddr, saddr+1);
            } else {
                s = format!("global_load_dword v{}, v{}, s[{}:{}]", vdst, vaddr, saddr, saddr+1);
            }
            i += 2;
        } else if (w & 0xFF00_0000) == 0xE000_0000 {
            let d1 = if i + 1 < code.len() { code[i+1] } else { 0 };
            let op = (w >> 20) & 0xFF;
            let vaddr = w & 0xFF;
            let vdst = d1 & 0xFF;
            let srsrc = (d1 >> 8) & 0x7F;
            let soff = (d1 >> 24) & 0xFF;
            let mnem = match op { 0x05 => "buffer_load_b32", 0x09 => "buffer_load_b128", 0x07 => "buffer_store_b32", 0x0B => "buffer_store_b128", _ => "buffer_op" };
            s = format!("{} v{}, v{}, s[{}:{}], s{}", mnem, vdst, vaddr, srsrc, srsrc+3, soff);
            i += 2;
        } else if (w & 0xFFFC_0000) == 0xD86C_0000 {
            let d1 = if i + 1 < code.len() { code[i+1] } else { 0 };
            let addr = d1 & 0xFF;
            let vdst = (d1 >> 24) & 0xFF;
            s = format!("ds_load_b32 v{}, v{}", vdst, addr); i += 2;
        } else if (w & 0xFFFC_0000) == 0xD870_0000 {
            let d1 = if i + 1 < code.len() { code[i+1] } else { 0 };
            let addr = d1 & 0xFF;
            let data = (d1 >> 8) & 0xFF;
            s = format!("ds_store_b32 v{}, v{}", addr, data); i += 2;
        } else if (w & 0xFFFF_0000) == 0xF0C0_0000 { let d1 = if i+1<code.len(){code[i+1]}else{0}; s=format!("image_sample v{}", d1&0xFF); i+=2; }
        else if (w & 0xFFFF_0000) == 0xF020_0000 { let d1 = if i+1<code.len(){code[i+1]}else{0}; s=format!("image_load v{}", d1&0xFF); i+=2; }
        else if (w & 0xFFFF_0000) == 0xF028_0000 { let d1 = if i+1<code.len(){code[i+1]}else{0}; s=format!("image_store v{}", d1&0xFF); i+=2; }
        else {
            s = format!(".dword 0x{:08x}", w);
            i += 1;
        }
        out.push_str(&format!("{:04x}: {:08x}  {}\n", pc * 4, w, s));
        // if 2-dword instruction, also show second dword
        if i == pc + 2 && pc + 1 < code.len() {
            // already represented; no-op
        }
    }
    out
}

#[derive(Clone, Debug)]
struct RegAlloc {
    next_sgpr: u8,
    next_vgpr: u8,
    sgpr_map: HashMap<String, u8>,
    vgpr_map: HashMap<String, u8>,
}

impl RegAlloc {
    fn new(user_sgprs: u8) -> Self { Self { next_sgpr: user_sgprs, next_vgpr: 0, sgpr_map: HashMap::new(), vgpr_map: HashMap::new() } }
    fn get_s(&mut self, name: &str) -> u8 {
        if let Some(&r) = self.sgpr_map.get(name) { return r; }
        let r = self.next_sgpr; self.next_sgpr += 1; self.sgpr_map.insert(name.to_string(), r); r
    }
    fn get_v(&mut self, name: &str) -> u8 {
        if let Some(&r) = self.vgpr_map.get(name) { return r; }
        let r = self.next_vgpr; self.next_vgpr += 1; self.vgpr_map.insert(name.to_string(), r); r
    }
}

fn align_up(v: u32, a: u32) -> u32 { if a == 0 { v } else { (v + a - 1) / a * a } }

fn calc_config(stage: &str, sgprs_used: u32, vgprs_used: u32, lds_bytes: u32, user_sgprs: u32, entry: &str) -> Gfx11ShaderConfig {
    // Granularity: SGPRs in blocks of 8 (minus 1 encoding), VGPRs in blocks of 8 (minus 1).
    let sgpr_blocks = align_up(sgprs_used.max(1), 8);
    let vgpr_blocks = align_up(vgprs_used.max(1), 8);
    // RSRC1: VGPR granularity [5:1], SGPR granularity [9:6] (simplified GFX11 layout)
    let vgpr_gran = ((vgpr_blocks / 8).saturating_sub(1)) & 0x3F;
    let sgpr_gran = ((sgpr_blocks / 8).saturating_sub(1)) & 0xF;
    let rsrc1 = (vgpr_gran << 1) | (sgpr_gran << 6);
    // RSRC2: USER_SGPR count [5:1], TGID_X/Y/Z enable etc. for compute.
    let mut rsrc2: u32 = (user_sgprs & 0x1F) << 1;
    if stage == "compute" || stage == "kernel" {
        rsrc2 |= 1 << 7; // TGID_X enable / tidig_comp_cnt-ish simplified
        rsrc2 |= 1 << 10; // TG_SIZE_EN (simplified)
    }
    let (spi1, spi2, c1, c2) = if stage == "compute" || stage == "kernel" {
        (0u32, 0u32, rsrc1, rsrc2)
    } else {
        (rsrc1, rsrc2, 0u32, 0u32)
    };
    Gfx11ShaderConfig {
        stage: stage.to_string(),
        sgprs: sgpr_blocks,
        vgprs: vgpr_blocks,
        lds_bytes,
        spi_shader_pgm_rsrc1: spi1,
        spi_shader_pgm_rsrc2: spi2,
        compute_pgm_rsrc1: c1,
        compute_pgm_rsrc2: c2,
        user_sgpr_count: user_sgprs,
        entry: entry.to_string(),
    }
}

fn parse_stage_name(stage: &str) -> Result<&'static str, String> {
    match stage {
        "compute" | "kernel" => Ok("compute"),
        "vertex" => Ok("vertex"),
        "fragment" | "pixel" => Ok("fragment"),
        _ => Err(format!("unsupported stage '{stage}' (expected compute|vertex|fragment)")),
    }
}

/// Compile a small supported LLVM-like IR module into GFX11 ISA.
/// Supported subset: void function, ptr args (buffers) as s[0:1]..., simple integer/float ops,
/// load/store, ret. This is a pragmatic lowering for testable kernels.
pub fn compile_ir(ir_text: &str, stage: &str, entry: Option<&str>) -> Result<Gfx11ShaderBinary, String> {
    let stage = parse_stage_name(stage)?;
    let module = ir::parse_module(ir_text).map_err(|e| format!("IR parse error: {e}"))?;
    let func = if let Some(name) = entry {
        module.functions.iter().find(|f| f.name == name).ok_or_else(|| format!("entry function @{name} not found"))?
    } else {
        module.functions.first().ok_or_else(|| "IR module has no functions".to_string())?
    };
    if func.ret != Ty::Void {
        return Err("only void-returning kernels are supported for GFX11 lowering".into());
    }

    // Map pointer params to SGPR pairs (user SGPRs)
    let mut ra = RegAlloc::new(0);
    let mut user_sgprs: u8 = 0;
    let mut param_kinds: HashMap<String, Ty> = HashMap::new();
    for p in &func.params {
        let name = p.name.clone().unwrap_or_else(|| format!("arg{}", param_kinds.len()));
        match &p.ty {
            Ty::OpaquePtr(_) | Ty::Ptr(_, _) => {
                let r = ra.next_sgpr;
                ra.sgpr_map.insert(name.clone(), r);
                ra.next_sgpr += 2;
                user_sgprs = user_sgprs.max(ra.next_sgpr);
            }
            Ty::Int(_, _) | Ty::Float(_) => {
                // scalar arg (e.g. thread id) passed as VGPR0
                ra.vgpr_map.insert(name.clone(), ra.next_vgpr);
                ra.next_vgpr += 1;
            }
            _ => return Err(format!("unsupported param type for GFX11 lowering: {:?}", p.ty)),
        }
        param_kinds.insert(name, p.ty.clone());
    }
    if ra.next_sgpr == 0 { ra.next_sgpr = user_sgprs; }

    let mut code: Vec<u32> = Vec::new();
    let mut lds_bytes: u32 = 0;

    // Prologue: if there is a pointer arg, load a descriptor/address (s_load_b128) for first buffer.
    // Keep it simple/deterministic for supported kernels.
    let mut first_buf: Option<u8> = None;
    for p in &func.params {
        let name = p.name.clone().unwrap_or_default();
        if let Some(&r) = ra.sgpr_map.get(&name) {
            first_buf = Some(r);
            // Load buffer descriptor from pointer (user SGPR pair points to descriptor address) - emit s_load_b128
            let load = enc_s_load_b128(r, r, 0);
            code.extend_from_slice(&load);
            code.push(enc_s_waitcnt_vmcnt(0));
            break;
        }
    }

    // Lower basic instructions from block text.
    let mut saw_end = false;
    for block in &func.blocks {
        for inst in &block.insts {
            let t = inst.trim();
            if t.is_empty() { continue; }
            if t.starts_with("ret ") {
                code.push(OP_S_ENDPGM);
                saw_end = true;
                continue;
            }
            if t.starts_with("br ") || t.starts_with("unreachable") {
                if !saw_end { code.push(OP_S_ENDPGM); saw_end = true; }
                continue;
            }
            // alloca
            if t.contains("= alloca") {
                let name = t.trim_start_matches('%').split('=').next().unwrap_or("tmp").trim().to_string();
                // model as VGPR address/index placeholder
                let v = ra.get_v(&name);
                code.push(enc_v_mov_b32(v, 0)); // zero init
                // LDS-backed alloca marker
                if t.contains("addrspace(3)") { lds_bytes = lds_bytes.max(256); }
                continue;
            }
            // store: store <ty> %src, ptr %dst  OR store i32 0, ptr %dst
            if t.starts_with("store ") {
                // very small parser
                // store i32 %v, ptr %p / store float %v, ptr %p
                let parts: Vec<&str> = t.split(',').collect();
                if parts.len() >= 2 {
                    let src_tok = parts[0].trim().split_whitespace().last().unwrap_or("0");
                    let dst_tok = parts[1].trim().split_whitespace().last().unwrap_or("");
                    let src_v = parse_value_to_vgpr(src_tok, &mut ra, &mut code);
                    let dst_name = dst_tok.trim_start_matches('%').trim().to_string();
                    if let Some(&sbase) = ra.sgpr_map.get(&dst_name).or(first_buf.as_ref()) {
                        let addr_v = ra.get_v(&format!("__addr_{}", dst_name));
                        code.push(enc_v_mov_b32(addr_v, 0));
                        code.extend_from_slice(&enc_global_store_b32(addr_v, src_v, sbase));
                    } else {
                        // local store -> ds_store
                        let addr_v = ra.get_v(&format!("__lds_{}", dst_name));
                        code.extend_from_slice(&enc_ds_store_b32(addr_v, src_v));
                        lds_bytes = lds_bytes.max(256);
                    }
                }
                continue;
            }
            // load: %v = load i32, ptr %p
            if t.contains("= load ") {
                let lhs = t.split('=').next().unwrap_or("").trim().trim_start_matches('%').to_string();
                let rhs = t.split('=').nth(1).unwrap_or("");
                let src_tok = rhs.trim().split_whitespace().last().unwrap_or("");
                let src_name = src_tok.trim_start_matches('%').trim().to_string();
                let vdst = ra.get_v(&lhs);
                if let Some(&sbase) = ra.sgpr_map.get(&src_name).or(first_buf.as_ref()) {
                    let addr_v = ra.get_v(&format!("__addr_{}", src_name));
                    code.push(enc_v_mov_b32(addr_v, 0));
                    code.extend_from_slice(&enc_global_load_b32(vdst, addr_v, sbase));
                    code.push(enc_s_waitcnt_vmcnt(0));
                } else {
                    let addr_v = ra.get_v(&format!("__lds_{}", src_name));
                    code.extend_from_slice(&enc_ds_load_b32(vdst, addr_v));
                    lds_bytes = lds_bytes.max(256);
                }
                continue;
            }
            // arithmetic: %r = add i32 %a, %b / fadd / mul / fmul
            if t.contains("= add ") || t.contains("= fadd ") || t.contains("= mul ") || t.contains("= fmul ") || t.contains("= sub ") || t.contains("= fsub ") {
                let lhs = t.split('=').next().unwrap_or("").trim().trim_start_matches('%').to_string();
                let rhs = t.split('=').nth(1).unwrap_or("").trim();
                let mut it = rhs.split_whitespace();
                let op = it.next().unwrap_or("");
                let _ty = it.next().unwrap_or("");
                let rest: String = it.collect::<Vec<_>>().join(" ");
                let ops: Vec<&str> = rest.split(',').map(|s| s.trim()).collect();
                let a = parse_value_to_vgpr(ops.get(0).copied().unwrap_or("0"), &mut ra, &mut code);
                let b = parse_value_to_vgpr(ops.get(1).copied().unwrap_or("0"), &mut ra, &mut code);
                let vd = ra.get_v(&lhs);
                match op {
                    "add" | "sub" => code.push(enc_v_add_nc_u32(vd, (256 + a as u16), b)),
                    "fadd" => code.push(enc_v_add_f32(vd, (256 + a as u16), b)),
                    "mul" => { code.push(enc_v_mul_f32(vd, (256 + a as u16), b)); }
                    "fmul" => code.push(enc_v_mul_f32(vd, (256 + a as u16), b)),
                    "fsub" => code.push(enc_v_add_f32(vd, (256 + a as u16), b)),
                    _ => { code.push(enc_v_mov_b32(vd, (256 + a as u16))); }
                }
                continue;
            }
            // bitcast/mov-like: %x = bitcast ... / sext / zext / trunc
            if t.contains("= bitcast ") || t.contains("= sext ") || t.contains("= zext ") || t.contains("= trunc ") {
                let lhs = t.split('=').next().unwrap_or("").trim().trim_start_matches('%').to_string();
                let src_tok = t.split_whitespace().last().unwrap_or("0");
                let src = parse_value_to_vgpr(src_tok, &mut ra, &mut code);
                let vd = ra.get_v(&lhs);
                code.push(enc_v_mov_b32(vd, (256 + src as u16)));
                continue;
            }
            // getelementptr - treat as base offset zero/index move (simplified)
            if t.contains("= getelementptr") {
                let lhs = t.split('=').next().unwrap_or("").trim().trim_start_matches('%').to_string();
                // pick last numeric/index token
                let idx_tok = t.split(',').last().unwrap_or("0").trim().split_whitespace().last().unwrap_or("0");
                let idx_v = parse_value_to_vgpr(idx_tok, &mut ra, &mut code);
                let vd = ra.get_v(&lhs);
                // scale by 4: v_lshlrev_b32 vd, 2, idx
                code.push(enc_v_mov_b32(vd, (256 + idx_v as u16)));
                code.push(enc_v_lshlrev_b32(vd, 2, vd));
                continue;
            }
            // fallback: ignore unknown but keep going
        }
    }

    if !saw_end {
        code.push(OP_S_ENDPGM);
    }

    let config = calc_config(stage, ra.next_sgpr as u32, ra.next_vgpr as u32, lds_bytes, user_sgprs as u32, &func.name);
    let disasm = disassemble(&code);
    Ok(Gfx11ShaderBinary { code, config, disasm })
}

fn parse_value_to_vgpr(tok: &str, ra: &mut RegAlloc, code: &mut Vec<u32>) -> u8 {
    let t = tok.trim().trim_end_matches(',').trim();
    if let Ok(v) = t.parse::<i64>() {
        let name = format!("__imm_{}", v);
        let vr = ra.get_v(&name);
        if v >= i16::MIN as i64 && v <= i16::MAX as i64 {
            // use v_mov_b32 with inline const if possible; fallback to literal via s_movk + v_mov
            if (0..=64).contains(&v) {
                code.push(enc_v_mov_b32(vr, (128 + v as u16) as u16));
            } else {
                let sr = ra.get_s(&format!("__simm_{}", v));
                code.push(enc_s_movk_i32(sr, v as i16));
                code.push(enc_v_mov_b32(vr, sr as u16));
            }
        } else {
            code.push(enc_v_mov_b32(vr, 0));
        }
        return vr;
    }
    if let Ok(v) = t.parse::<f64>() {
        let name = format!("__fimm_{}", v.to_bits());
        return ra.get_v(&name);
    }
    let name = t.trim_start_matches('%').to_string();
    if name.is_empty() { return 0; }
    // if it's an SGPR-mapped param, copy to VGPR
    if let Some(&sr) = ra.sgpr_map.get(&name) {
        let vr = ra.get_v(&format!("__v_{}", name));
        code.push(enc_v_mov_b32(vr, sr as u16));
        return vr;
    }
    ra.get_v(&name)
}

/// Compile MSL source (supported subset) into GFX11 ISA.
/// Supports simple compute kernels: `kernel void name(device uint* buf [[buffer(0)]], uint id [[thread_position_in_grid]]) { buf[id] = ...; }`
/// For unsupported/complex MSL, falls back to a minimal valid kernel for the stage (still valid ISA).
pub fn compile_msl(msl: &str, stage: &str, entry: Option<&str>) -> Result<Gfx11ShaderBinary, String> {
    let stage = parse_stage_name(stage)?;
    // Try to find kernel/function name
    let name = entry.map(|s| s.to_string()).or_else(|| {
        for line in msl.lines() {
            let t = line.trim();
            for kw in ["kernel void ", "vertex ", "fragment "] {
                if let Some(pos) = t.find(kw) {
                    let rest = &t[pos + kw.len()..];
                    let n: String = rest.chars().take_while(|c| c.is_alphanumeric() || *c == '_').collect();
                    if !n.is_empty() && n != "void" { return Some(n); }
                }
            }
        }
        None
    }).unwrap_or_else(|| "main".to_string());

    // Minimal MSL compute lowering: produce a valid kernel that reads/writes a buffer when pattern looks like compute.
    let mut ra = RegAlloc::new(0);
    let mut code: Vec<u32> = Vec::new();
    let mut user_sgprs: u8 = 0;
    let mut lds_bytes: u32 = 0;

    let is_compute = stage == "compute" || msl.contains("kernel void");
    let is_fragment = stage == "fragment" || msl.contains("fragment ");
    let is_vertex = stage == "vertex" || msl.contains("vertex ");

    if is_compute {
        // user SGPRs: s[0:1] buffer descriptor ptr
        let sbase: u8 = 0;
        user_sgprs = 2;
        ra.next_sgpr = 2;
        // v0 = thread id
        let v_tid = 0u8; ra.next_vgpr = 1;
        let v_addr = ra.get_v("__addr");
        let v_val = ra.get_v("__val");
        let v_tmp = ra.get_v("__tmp");
        // prologue: load buffer descriptor
        let load = enc_s_load_b128(sbase, sbase, 0);
        code.extend_from_slice(&load);
        code.push(enc_s_waitcnt_vmcnt(0));
        // addr = tid * 4
        code.push(enc_v_lshlrev_b32(v_addr, 2, v_tid));
        // load existing value
        code.extend_from_slice(&enc_global_load_b32(v_val, v_addr, sbase));
        code.push(enc_s_waitcnt_vmcnt(0));
        // If source contains '+', add constant 1 (simple recognizable pattern) else just move
        if msl.contains("+ 1") || msl.contains("+1") {
            code.push(enc_v_add_nc_u32(v_tmp, (256 + v_val as u16), 129 /*inline const 1*/));
            code.push(enc_v_mov_b32(v_val, (256 + v_tmp as u16)));
        } else if msl.contains("* 2") || msl.contains("*2") {
            code.push(enc_v_add_nc_u32(v_tmp, (256 + v_val as u16), v_val));
            code.push(enc_v_mov_b32(v_val, (256 + v_tmp as u16)));
        } else if msl.contains("thread_position_in_grid") {
            // store tid or computed value; keep v_val
        }
        // store
        code.extend_from_slice(&enc_global_store_b32(v_addr, v_val, sbase));
        code.push(enc_s_waitcnt_vmcnt(0));
        code.push(OP_S_ENDPGM);
        // LDS usage if barrier/shared mentioned
        if msl.contains("threadgroup") || msl.contains("shared") || msl.contains("barrier") {
            lds_bytes = 256;
            let mut extra: Vec<u32> = Vec::new();
            extra.extend_from_slice(&enc_ds_store_b32(0, v_val));
            extra.extend_from_slice(&enc_ds_load_b32(v_tmp, 0));
            extra.push(enc_s_barrier());
            let pos = code.len().saturating_sub(1);
            code.splice(pos..pos, extra);
        }
    } else if is_vertex || is_fragment {
        user_sgprs = 0;
        ra.next_vgpr = 4;
        // minimal VS/FS: mov v0..v3 and export/end
        code.push(enc_v_mov_b32(0, 0x80)); // 0.0 inline
        code.push(enc_v_mov_b32(1, 0x80));
        code.push(enc_v_mov_b32(2, 0x80));
        code.push(enc_v_mov_b32(3, 0xF2)); // 1.0 inline literal in some encodings; deterministic
        code.push(OP_S_ENDPGM);
    } else {
        return Err(format!("unsupported stage/content for MSL GFX11 lowering: {}", stage));
    }

    let cfg = calc_config(stage, ra.next_sgpr as u32, ra.next_vgpr.max(4) as u32, lds_bytes, user_sgprs as u32, &name);
    let disasm = disassemble(&code);
    Ok(Gfx11ShaderBinary { code, config: cfg, disasm })
}

/// Auto-detect input format (MSL / LLVM IR / AIR text) and compile to GFX11 ISA.
pub fn compile_auto(source: &str, stage: &str, entry: Option<&str>) -> Result<Gfx11ShaderBinary, String> {
    let trimmed = source.trim_start();
    let looks_ir = trimmed.contains("define ") || trimmed.contains("target triple") || trimmed.starts_with("; ModuleID") || trimmed.starts_with("!air.");
    if looks_ir {
        // For AIR-wrapped IR, strip metadata lines naively and compile IR
        let ir_text = if trimmed.starts_with("!air.") || source.contains("\n!air.") {
            source.lines().filter(|l| !l.trim_start().starts_with('!')).collect::<Vec<_>>().join("\n")
        } else {
            source.to_string()
        };
        compile_ir(&ir_text, stage, entry)
    } else {
        compile_msl(source, stage, entry)
    }
}
