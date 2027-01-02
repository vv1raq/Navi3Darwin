#![cfg(feature = "accel")]

use rdna3::shader::gfx11_isa;

#[test]
fn compute_uses_spirv_operands_and_rejects_unsupported_programs() {
    let compile = |expr: &str| {
        let src = format!("kernel void k(device uint* a [[buffer(0)]], uint x [[thread_position_in_grid]]) {{ a[x] = {expr}; }}");
        gfx11_isa::compile_msl(&src, "compute", Some("k"))
    };
    let base = compile("x").unwrap().code;
    assert_eq!(base, compile("x /* + 1 and barrier */").unwrap().code);
    assert_ne!(base, compile("x * 3u + 1u").unwrap().code);
    assert_ne!(compile("x + 2u").unwrap().code, compile("x + 7u").unwrap().code);
    assert!(compile("a[x + 1u]").is_err());
    assert!(compile("x / 7u").is_err());
    assert!(gfx11_isa::compile_msl("kernel void f() {}", "compute", Some("other")).is_err());
}

#[test]
fn compute_msl_to_gfx11_has_endpgm_and_rsrc() {
    let msl = r#"
#include <metal_stdlib>
using namespace metal;
kernel void add1(device uint* buf [[buffer(0)]], uint id [[thread_position_in_grid]]) {
    buf[id] = buf[id] + 1;
}
"#;
    let bin = gfx11_isa::compile_msl(msl, "compute", Some("add1")).expect("compile");
    // llvm-mc -triple=amdgcn-amd-amdhsa -mcpu=gfx1100 -show-encoding
    // ABI: x in v0, device pointer in s[0:1].
    assert_eq!(bin.code, [
        0x30020082, 0xdc520000, 0x02000001, 0xbf8903f7,
        0x7e060281, 0x4a080702, 0xdc6a0000, 0x00000401,
        0xbc7c0000, 0xbfb00000,
    ]);
    assert!(bin.code.contains(&gfx11_isa::OP_S_ENDPGM), "missing s_endpgm");
    assert!(bin.config.sgprs >= 2);
    assert!(bin.config.vgprs >= 1);
    assert!(bin.config.compute_pgm_rsrc2 != 0);
    assert!(bin.disasm.contains("s_endpgm"));
    assert!(bin.disasm.contains("global_store_dword") || bin.disasm.contains("buffer_store"));
}

#[test]
fn vertex_and_fragment_emit_valid_gfx11() {
    let vs = "vertex float4 vs_main(uint vid [[vertex_id]]) { return float4(0.0); }";
    let fs = "fragment float4 fs_main() { return float4(1.0); }";
    let vb = gfx11_isa::compile_msl(vs, "vertex", Some("vs_main")).expect("vs");
    let fb = gfx11_isa::compile_msl(fs, "fragment", Some("fs_main")).expect("fs");
    for b in [&vb, &fb] {
        assert!(b.code.contains(&gfx11_isa::OP_S_ENDPGM));
        assert!(b.config.vgprs > 0);
        assert!(!b.disasm.is_empty());
    }
    assert!(vb.config.spi_shader_pgm_rsrc1 != 0 || vb.config.spi_shader_pgm_rsrc2 == 0); // rsrc1 may be 0 for small shaders
    // at least valid config produced
    assert!(vb.config.stage == "vertex");
    assert!(fb.config.stage == "fragment");
}

#[test]
fn ir_to_gfx11_compute_disasm_roundtrip_contains_ops() {
    let ir = r#"
define void @k(ptr addrspace(1) %buf) {
entry:
  %v = load i32, ptr addrspace(1) %buf
  %r = add i32 %v, 1
  store i32 %r, ptr addrspace(1) %buf
  ret void
}
"#;
    let bin = gfx11_isa::compile_ir(ir, "compute", Some("k")).expect("compile ir");
    assert!(bin.code.contains(&gfx11_isa::OP_S_ENDPGM));
    let dis = &bin.disasm;
    assert!(dis.contains("s_endpgm"));
    // disassembler should be able to decode emitted opcodes (no unknown-only dump for the main ops)
    assert!(dis.contains("v_add_nc_u32") || dis.contains("global_load_dword") || dis.contains("s_load"));
    // roundtrip: disassemble again is deterministic
    let dis2 = gfx11_isa::disassemble(&bin.code);
    assert_eq!(dis, &dis2);
}

#[test]
fn auto_detects_ir_and_msl() {
    let ir = "define void @k() {\nentry:\n  ret void\n}\n";
    let b1 = gfx11_isa::compile_auto(ir, "compute", Some("k")).expect("ir");
    assert_eq!(b1.config.entry, "k");
    let msl = "kernel void myk(device uint* b [[buffer(0)]], uint id [[thread_position_in_grid]]) { b[id]=id; }";
    let b2 = gfx11_isa::compile_auto(msl, "compute", Some("myk")).expect("msl");
    assert_eq!(b2.config.entry, "myk");
    assert!(b2.code.last() == Some(&gfx11_isa::OP_S_ENDPGM));
}
