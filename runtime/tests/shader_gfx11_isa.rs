#![cfg(feature = "accel")]

use rdna3::shader::gfx11_isa;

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
