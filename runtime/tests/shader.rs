#![cfg(feature = "accel")]

use std::process::Command;

fn tool_available(name: &str) -> bool {
    Command::new(name).arg("--version").output().is_ok()
}

fn words(spirv: &[u8]) -> Vec<u32> {
    spirv.chunks(4).map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]])).collect()
}

const FRAG: &str = r#"
    !air.fragment = !{!"frag_main"}
    define void @frag_main() {
        %a = add i32 1, 2
        %b = mul i32 %a, 4
        %c = fadd float 1.5, 2.0
        %d = fdiv float %c, 0.5
        %e = sdiv i32 %b, 3
        ret void
    }
"#;

#[test]
fn translates_minimal_air() {
    let spirv = rdna3::shader::compile(FRAG.as_bytes(), "fragment", &std::env::temp_dir());
    match spirv {
        Ok(spirv) => {
            assert!(spirv.len() >= 20);
            assert_eq!(words(&spirv)[0], 0x07230203);
        }
        // Without SPIRV-Tools the pipeline can only fail at validation.
        Err(rdna3::shader::ShaderError::Validate(m)) if !tool_available("spirv-val") => {
            assert!(m.contains("spirv-val"));
        }
        Err(e) => panic!("compile failed: {e:?}"),
    }
}

#[test]
fn emitted_module_header_is_consistent() {
    let parsed = rdna3::shader::air::parse(FRAG, "fragment").unwrap();
    let spirv = rdna3::shader::emit::emit(&parsed).unwrap();
    let w = words(&spirv);
    assert_eq!(w[0], 0x07230203);
    assert_eq!(w[1], 0x00010300);
    // The id bound must exceed every result id used in the module.
    assert!(w[3] > 1);
}

#[test]
fn all_stages_validate() {
    if !tool_available("spirv-val") {
        return;
    }
    for (stage, tag) in [("vertex", "!air.vertex"), ("fragment", "!air.fragment"), ("kernel", "!air.kernel")] {
        let ir = format!("{tag} = !{{!\"main0\"}}\ndefine void @main0() {{\n  %a = sub i32 5, 2\n  ret void\n}}\n");
        rdna3::shader::compile(ir.as_bytes(), stage, &std::env::temp_dir())
            .unwrap_or_else(|e| panic!("{stage}: {e:?}"));
    }
}

#[test]
fn rejects_empty_air() {
    assert!(rdna3::shader::compile(b"", "vertex", &std::env::temp_dir()).is_err());
}

#[test]
fn detects_bitcode_magic() {
    assert!(rdna3::shader::llvm::is_bitcode(b"BC\xC0\xDE"));
    assert!(rdna3::shader::llvm::is_bitcode(&[0xDE, 0xC0, 0x17, 0x0B]));
    assert!(!rdna3::shader::llvm::is_bitcode(b"define void @f() {}"));
}

#[test]
fn bitcode_roundtrips_through_llvm_dis() {
    if !tool_available("llvm-as") || !tool_available("llvm-dis") {
        return;
    }
    let dir = std::env::temp_dir();
    let ll = dir.join("navi3_rt.ll");
    let bc = dir.join("navi3_rt.bc");
    std::fs::write(&ll, "define void @f() {\n  ret void\n}\n").unwrap();
    assert!(Command::new("llvm-as").arg(&ll).arg("-o").arg(&bc).status().unwrap().success());
    let bytes = std::fs::read(&bc).unwrap();
    assert!(rdna3::shader::llvm::is_bitcode(&bytes));
    let text = rdna3::shader::llvm::to_textual(&bytes, &dir).unwrap();
    assert!(text.contains("define void @f()"));
}

fn emit_and_validate(ir: &str, stage: &str) -> Vec<u8> {
    let parsed = rdna3::shader::air::parse(ir, stage).unwrap();
    let spirv = rdna3::shader::emit::emit(&parsed).unwrap();
    if tool_available("spirv-val") {
        rdna3::shader::validate::run(&spirv).unwrap();
    }
    spirv
}

fn emit_err(ir: &str, stage: &str) -> String {
    let parsed = rdna3::shader::air::parse(ir, stage).unwrap();
    rdna3::shader::emit::emit(&parsed).unwrap_err()
}

#[test]
fn lowers_selection_phi_and_icmp() {
    let ir = r#"
!air.fragment = !{!"main"}
define void @main() {
entry:
  %c = icmp slt i32 1, 2
  br i1 %c, label %then, label %else
then:
  %x = add i32 10, 5
  br label %merge
else:
  %y = mul i32 3, 4
  br label %merge
merge:
  %p = phi i32 [ %x, %then ], [ %y, %else ]
  %z = xor i32 %p, 1
  %s = select i1 %c, i32 %z, i32 %p
  ret void
}
"#;
    let spirv = emit_and_validate(ir, "fragment");
    assert!(spirv.len() > 100);
}

#[test]
fn lowers_loop_with_phis_and_branch() {
    let ir = r#"
!air.fragment = !{!"main"}
define void @main() {
entry:
  br label %loop
loop:
  %i = phi i32 [ 0, %entry ], [ %next, %latch ]
  %sum = phi i32 [ 0, %entry ], [ %sum2, %latch ]
  %cmp = icmp slt i32 %i, 4
  br i1 %cmp, label %body, label %exit
body:
  %sum2 = add i32 %sum, %i
  %next = add i32 %i, 1
  br label %latch
latch:
  br label %loop
exit:
  ret void
}
"#;
    emit_and_validate(ir, "fragment");
}

#[test]
fn lowers_switch_selection() {
    let ir = r#"
!air.fragment = !{!"main"}
define void @main() {
entry:
  switch i32 1, label %default [ i32 0, label %case0 i32 1, label %case1 ]
case0:
  br label %merge
case1:
  br label %merge
default:
  br label %merge
merge:
  ret void
}
"#;
    emit_and_validate(ir, "fragment");
}

#[test]
fn lowers_alloca_gep_load_store() {
    let ir = r#"
!air.fragment = !{!"main"}
define void @main() {
entry:
  %slot = alloca [4 x i32]
  %id = bitcast ptr %slot to ptr
  %p0 = getelementptr [4 x i32], ptr %id, i64 0, i64 0
  store i32 7, ptr %p0
  %idx = add i32 1, 1
  %p = getelementptr [4 x i32], ptr %slot, i64 0, i32 %idx
  store i32 9, ptr %p
  %v = load i32, ptr %p
  %q = getelementptr i32, ptr %p0, i64 0
  %w = load i32, ptr %q
  %sum = add i32 %v, %w
  ret void
}
"#;
    emit_and_validate(ir, "fragment");
}

#[test]
fn lowers_descriptor_and_workgroup_globals() {
    let ir = r#"
!air.kernel = !{!"main"}
@buf = addrspace(1) global i32 zeroinitializer
@scratch = addrspace(3) global i32 zeroinitializer
define void @main() {
entry:
  %v = load i32, ptr addrspace(1) @buf
  %a = add i32 %v, 1
  store i32 %a, ptr addrspace(1) @buf
  %w = load i32, ptr addrspace(3) @scratch
  %b = add i32 %w, %a
  store i32 %b, ptr addrspace(3) @scratch
  ret void
}
"#;
    emit_and_validate(ir, "kernel");
}

#[test]
fn lowers_calls_and_helper_functions() {
    let ir = r#"
!air.fragment = !{!"main"}
define i32 @helper(i32 %a, i32 %b) {
entry:
  %s = add i32 %a, %b
  ret i32 %s
}
define void @sink(i32 %x) {
entry:
  ret void
}
define void @main() {
entry:
  %r = call i32 @helper(i32 2, i32 3)
  %s = sdiv i32 %r, 2
  call void @sink(i32 %s)
  ret void
}
"#;
    emit_and_validate(ir, "fragment");
}

#[test]
fn lowers_casts_comparisons_and_mixed_integer_types() {
    let ir = r#"
!air.fragment = !{!"main"}
define void @main() {
entry:
  %a = zext i8 255 to i32
  %b = sext i8 -1 to i32
  %c = sitofp i32 %a to float
  %d = fcmp olt float %c, 10.0
  %e = fptosi float 3.5 to i32
  %f = trunc i32 %e to i16
  %g = shl i32 1, 2
  %h = lshr i32 %g, 1
  %i = ashr i32 -8, 1
  %j = and i32 %h, 7
  %k = or i32 %j, 8
  %l = xor i32 %k, 3
  %m = sub i32 0, %l
  %n = icmp ugt i32 %m, 1
  %o = fdiv float 1.0, 2.0
  %p = frem float %o, 0.5
  %q = fneg float %p
  %r = bitcast float %q to i32
  %u = urem i32 %l, 3
  %v = srem i32 %l, 3
  %w = udiv i32 %l, 2
  ret void
}
"#;
    emit_and_validate(ir, "fragment");
}

#[test]
fn rejects_undefined_operands_and_unsupported_ir() {
    let undefined = r#"
!air.fragment = !{!"main"}
define void @main() {
entry:
  %x = add i32 %missing, 1
  ret void
}
"#;
    assert!(emit_err(undefined, "fragment").contains("undefined"));

    let intrinsic = r#"
!air.fragment = !{!"main"}
define void @main() {
entry:
  %x = call float @llvm.fabs.f32(float 1.0)
  ret void
}
"#;
    assert!(emit_err(intrinsic, "fragment").contains("unsupported call target"));

    let freeze = r#"
!air.fragment = !{!"main"}
define void @main() {
entry:
  %x = freeze i32 1
  ret void
}
"#;
    assert!(emit_err(freeze, "fragment").contains("unsupported LLVM IR instruction"));

    let ptr_param = r#"
!air.fragment = !{!"main"}
define void @helper(ptr %p) {
entry:
  ret void
}
define void @main() {
entry:
  ret void
}
"#;
    assert!(emit_err(ptr_param, "fragment").contains("pointer parameter"));
}

#[test]
fn rejects_recursion_and_unstructured_control_flow() {
    let recursive = r#"
!air.fragment = !{!"main"}
define void @main() {
entry:
  call void @main()
  ret void
}
"#;
    assert!(emit_err(recursive, "fragment").contains("recursive"));

    let multiple_exit = r#"
!air.fragment = !{!"main"}
define void @main() {
entry:
  br label %header
header:
  %c = icmp slt i32 0, 1
  br i1 %c, label %body, label %exit
body:
  %d = icmp slt i32 0, 2
  br i1 %d, label %header, label %other
other:
  ret void
exit:
  ret void
}
"#;
    assert!(emit_err(multiple_exit, "fragment").contains("multiple exits"));
}

fn opcode_list(spirv: &[u8]) -> Vec<u32> {
    let w = words(spirv);
    let mut ops = Vec::new();
    let mut i = 5usize;
    while i < w.len() {
        let wc = (w[i] >> 16) as usize;
        assert!(wc >= 1, "malformed instruction at word {i}");
        ops.push(w[i] & 0xffff);
        i += wc;
    }
    ops
}

fn ops_for(ir: &str, stage: &str) -> Vec<u32> {
    let spirv = emit_and_validate(ir, stage);
    opcode_list(&spirv)
}

fn compile_err(ir: &str, stage: &str) -> String {
    match rdna3::shader::air::parse(ir, stage) {
        Err(e) => e,
        Ok(parsed) => match rdna3::shader::emit::emit(&parsed) {
            Err(e) => e,
            Ok(_) => panic!("expected an error for input:\n{ir}"),
        },
    }
}

fn wrapped(body: &str) -> String {
    format!("!air.fragment = !{{!\"main\"}}\n{body}\n")
}

#[test]
fn extracts_aggregate_fields_and_rejects_bad_indices() {
    for index in [0, 1] {
        let ir = wrapped(&format!("define void @main() {{\nentry:\n  %x = extractvalue {{ i32 }} zeroinitializer, {index}\n  ret void\n}}"));
        let parsed = rdna3::shader::air::parse(&ir, "fragment").unwrap();
        let result = rdna3::shader::emit::emit(&parsed);
        if index == 0 {
            assert!(opcode_list(&result.unwrap()).contains(&81));
        } else {
            assert!(result.is_err());
        }
    }
}

#[test]
fn emits_correct_icmp_opcodes() {
    let preds: [(&str, u32); 10] = [
        ("eq", 170),
        ("ne", 171),
        ("ugt", 172),
        ("sgt", 173),
        ("uge", 174),
        ("sge", 175),
        ("ult", 176),
        ("slt", 177),
        ("ule", 178),
        ("sle", 179),
    ];
    for (pred, code) in preds {
        let ir = format!(
            "!air.fragment = !{{!\"main\"}}\ndefine void @main() {{\nentry:\n  %c = icmp {pred} i32 1, 2\n  ret void\n}}\n"
        );
        let ops = ops_for(&ir, "fragment");
        let found: Vec<u32> = ops.into_iter().filter(|o| (170..=179).contains(o)).collect();
        assert_eq!(found, vec![code], "icmp predicate {pred}");
    }
    let bool_eq = ops_for(
        &wrapped("define void @main() {\nentry:\n  %c = icmp eq i1 true, false\n  ret void\n}"),
        "fragment",
    );
    assert!(bool_eq.contains(&164));
    let bool_ne = ops_for(
        &wrapped("define void @main() {\nentry:\n  %c = icmp ne i1 true, false\n  ret void\n}"),
        "fragment",
    );
    assert!(bool_ne.contains(&165));
}

#[test]
fn emits_correct_fcmp_opcodes_and_ordered_probes() {
    let preds: [(&str, u32); 12] = [
        ("oeq", 180),
        ("ueq", 181),
        ("one", 182),
        ("une", 183),
        ("olt", 184),
        ("ult", 185),
        ("ogt", 186),
        ("ugt", 187),
        ("ole", 188),
        ("ule", 189),
        ("oge", 190),
        ("uge", 191),
    ];
    for (pred, code) in preds {
        let ir = format!(
            "!air.fragment = !{{!\"main\"}}\ndefine void @main() {{\nentry:\n  %c = fcmp {pred} float 1.0, 2.0\n  ret void\n}}\n"
        );
        let ops = ops_for(&ir, "fragment");
        let found: Vec<u32> = ops.into_iter().filter(|o| (180..=191).contains(o)).collect();
        assert_eq!(found, vec![code], "fcmp predicate {pred}");
    }
    let ord = ops_for(
        &wrapped("define void @main() {\nentry:\n  %c = fcmp ord float 1.0, 2.0\n  ret void\n}"),
        "fragment",
    );
    assert!(ord.contains(&180) && ord.contains(&167), "ord uses ordered probes + LogicalAnd");
    let uno = ops_for(
        &wrapped("define void @main() {\nentry:\n  %c = fcmp uno float 1.0, 2.0\n  ret void\n}"),
        "fragment",
    );
    assert!(uno.contains(&183) && uno.contains(&166), "uno uses unordered probes + LogicalOr");
    let constant = ops_for(
        &wrapped(
            "define void @main() {\nentry:\n  %a = fcmp true float 1.0, 2.0\n  %b = fcmp false float 1.0, 2.0\n  ret void\n}",
        ),
        "fragment",
    );
    assert!(!constant.iter().any(|o| (180..=191).contains(o)));
    assert!(constant.contains(&41) && constant.contains(&42));
}

#[test]
fn emits_correct_arithmetic_and_conversion_opcodes() {
    let arith = r#"
define void @main() {
entry:
  %a = add i32 1, 2
  %b = sub i32 %a, 1
  %c = mul i32 %b, 3
  %d = udiv i32 %c, 2
  %e = sdiv i32 %c, 2
  %f = urem i32 %c, 2
  %g = srem i32 %c, 2
  %h = shl i32 %g, 1
  %i = lshr i32 %h, 1
  %j = ashr i32 %i, 1
  %k = and i32 %j, 7
  %l = or i32 %k, 1
  %m = xor i32 %l, 3
  %n = neg i32 %m
  %o = fadd float 1.0, 2.0
  %p = fsub float %o, 1.0
  %q = fmul float %p, 2.0
  %r = fdiv float %q, 2.0
  %s = frem float %r, 1.0
  %t = fmod float %r, 1.0
  %u = fneg float %t
  ret void
}
"#;
    let ops = ops_for(&wrapped(arith), "fragment");
    for code in [
        126u32, 127, 128, 129, 130, 131, 132, 133, 134, 135, 136, 137, 138, 140, 141, 194,
        195, 196, 197, 198, 199,
    ] {
        assert!(ops.contains(&code), "missing opcode {code}");
    }
    let casts = r#"
define void @main() {
entry:
  %a = trunc i32 300 to i8
  %b = zext i8 7 to i32
  %c = sext i8 -1 to i32
  %d = fptrunc double 1.5 to float
  %e = fpext float 1.5 to double
  %f = sitofp i32 2 to float
  %g = uitofp i32 2 to float
  %h = fptosi float 2.5 to i32
  %i = fptoui float 2.5 to i32
  %j = bitcast float 1.0 to i32
  ret void
}
"#;
    let ops = ops_for(&wrapped(casts), "fragment");
    for code in [109u32, 110, 111, 112, 113, 114, 115, 124] {
        assert!(ops.contains(&code), "missing cast opcode {code}");
    }
}

#[test]
fn lowers_hex_floats_vectors_aggregates_and_workgroup_arrays() {
    let ir = r#"
!air.vertex = !{!"main"}
%Pair = type { i32, float }
%Vec = type { float, <3 x float> }
@priv = addrspace(0) global [2 x i32] zeroinitializer
@priv2 = addrspace(0) global i32 undef
@buf0 = addrspace(1) global i32 zeroinitializer
@buf1 = addrspace(1) global %Vec zeroinitializer
@scratch = addrspace(3) global [4 x i32] zeroinitializer
define void @main() {
entry:
  %slot = alloca %Pair
  %f1 = getelementptr %Pair, ptr %slot, i64 0, i32 1
  store float 0x3FF0000000000000, ptr %f1
  %v = load float, ptr %f1
  %h = fadd half 0xH3C00, 0.5
  %d = fpext float %v to double
  %d2 = fadd double %d, 0.5
  %b = fptosi float 2.7 to i32
  %c = icmp ne i32 %b, 0
  %t = fcmp true float %v, %v
  %f = fcmp false float %v, %v
  %eq = icmp eq i1 %c, %t
  %m = mul i32 %b, 3
  %p = getelementptr [2 x i32], ptr @priv, i64 0, i32 %m
  %z = getelementptr [2 x i32], ptr @priv, i64 0, i32 0
  %pv = load i32, ptr %z
  store i32 %pv, ptr addrspace(0) @priv2
  %q = getelementptr %Vec, ptr addrspace(1) @buf1, i64 0, i32 1
  %vec = load <3 x float>, ptr addrspace(1) %q
  %r = getelementptr i32, ptr addrspace(1) @buf0, i64 0
  %rv = load i32, ptr addrspace(1) %r
  %sp = getelementptr [4 x i32], ptr addrspace(3) @scratch, i64 0, i32 1
  store i32 5, ptr addrspace(3) %sp
  %sv = load i32, ptr addrspace(3) %sp
  ret void
}
"#;
    let spirv = emit_and_validate(ir, "vertex");
    assert!(spirv.len() > 200);
}

#[test]
fn lowers_nested_loops_and_struct_gep() {
    let ir = r#"
!air.fragment = !{!"main"}
define void @main() {
entry:
  %slot = alloca { i32, float }
  %fld = getelementptr { i32, float }, ptr %slot, i64 0, i32 1
  store float 2.5, ptr %fld
  %fv = load float, ptr %fld
  br label %outer
outer:
  %i = phi i32 [ 0, %entry ], [ %ni, %outerlatch ]
  %c = icmp slt i32 %i, 2
  br i1 %c, label %inner, label %exit
inner:
  %j = phi i32 [ 0, %outer ], [ %nj, %innerlatch ]
  %d = icmp slt i32 %j, 3
  br i1 %d, label %body, label %inner_exit
body:
  %nj = add i32 %j, 1
  br label %innerlatch
innerlatch:
  br label %inner
inner_exit:
  %ni = add i32 %i, 1
  br label %outerlatch
outerlatch:
  br label %outer
exit:
  ret void
}
"#;
    emit_and_validate(ir, "fragment");
}

#[test]
fn declaration_only_functions_are_accepted_when_unused() {
    let ir = r#"
!air.fragment = !{!"main"}
declare void @external_helper(i32)
define void @main() {
entry:
  ret void
}
"#;
    emit_and_validate(ir, "fragment");
}

#[test]
fn rejects_unsupported_air_metadata_and_stage() {
    let extra = format!("{FRAG}\n!air.buffer = !{{!\"0\"}}\n");
    assert!(rdna3::shader::air::parse(&extra, "fragment").unwrap_err().contains("unsupported AIR metadata"));

    // Harmless module metadata allowlisted by the minimal real-AIR subset is ignored.
    let llvm_meta = format!("{FRAG}\n!llvm.module.flags = !{{!0}}\n!0 = !{{i32 2, !\"Debug Info Version\", i32 3}}\n!llvm.ident = !{{!1}}\n!1 = !{{!\"clang version 17.0.0\"}}\n");
    let parsed = rdna3::shader::air::parse(&llvm_meta, "fragment").unwrap();
    assert!(parsed.kernel_args.is_empty());

    let unknown_meta = format!("{FRAG}\n!llvm.dbg.cu = !{{!0}}\n");
    assert!(rdna3::shader::air::parse(&unknown_meta, "fragment").unwrap_err().contains("unsupported LLVM metadata"));

    let two_stages = format!("{FRAG}\n!air.vertex = !{{!\"main\"}}\n");
    assert!(rdna3::shader::air::parse(&two_stages, "fragment").unwrap_err().contains("multiple AIR stage"));

    let wrong = rdna3::shader::air::parse(FRAG, "vertex").unwrap_err();
    assert!(wrong.contains("declares") && wrong.contains("requested"));

    let unknown = rdna3::shader::air::parse(FRAG, "bogus").unwrap_err();
    assert!(unknown.contains("unsupported shader stage"));

    let missing = rdna3::shader::air::parse("define void @main() {\nentry:\n  ret void\n}", "fragment").unwrap_err();
    assert!(missing.contains("metadata not found"));

    let missing_entry = compile_err(
        "!air.fragment = !{!\"missing\"}\ndefine void @main() {\nentry:\n  ret void\n}\n",
        "fragment",
    );
    assert!(missing_entry.contains("entry point @missing not defined"));
}

#[test]
fn rejects_tightened_parser_and_emitter_constructs() {
    let cases: Vec<(String, &str)> = vec![
        (
            wrapped("declare void @ext() #0\ndefine void @main() {\nentry:\n  ret void\n}"),
            "attributes",
        ),
        (
            wrapped("define void @main() noreturn {\nentry:\n  ret void\n}"),
            "attributes",
        ),
        (
            wrapped("define void @helper(i32 byval(ptr) %x) {\nentry:\n  ret void\n}\ndefine void @main() {\nentry:\n  ret void\n}"),
            "parameter attribute",
        ),
        (
            wrapped("declare void @ext()\ndefine void @main() {\nentry:\n  call void @ext()\n  ret void\n}"),
            "unsupported call target",
        ),
        (
            wrapped("define void @sink() {\nentry:\n  ret void\n}\ndefine void @main() {\nentry:\n  call void @sink() #1\n  ret void\n}"),
            "call suffix",
        ),
        (
            wrapped("define void @sink() {\nentry:\n  ret void\n}\ndefine void @main() {\nentry:\n  call x86_stdcallcc void @sink()\n  ret void\n}"),
            "cannot parse call return type",
        ),
        (
            wrapped("@c = constant i32 1\ndefine void @main() {\nentry:\n  ret void\n}"),
            "constant globals",
        ),
        (
            wrapped("@g = global i32 5\ndefine void @main() {\nentry:\n  ret void\n}"),
            "unsupported initializer",
        ),
        (
            wrapped("@g = global i32 null\ndefine void @main() {\nentry:\n  ret void\n}"),
            "unsupported initializer",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca ptr addrspace(4294967296)\n  ret void\n}"),
            "bad pointer address space",
        ),
        (
            wrapped("@b = addrspace(1) global i32 zeroinitializer\ndefine void @main() {\nentry:\n  %v = load i32, ptr @b\n  ret void\n}"),
            "address space does not match global",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca i32\n  %q = getelementptr i32, ptr addrspace(1) %p, i64 0\n  ret void\n}"),
            "address space mismatch",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca i32\n  %q = bitcast ptr addrspace(1) %p to ptr\n  ret void\n}"),
            "unsupported cast target type",
        ),
        (
            wrapped("define void @main() {\nentry:\n  br i1 true, label %done garbage, label %done\ndone:\n  ret void\n}"),
            "unexpected text after label operand",
        ),
        (
            wrapped("define void @main() {\nentry:\n  switch i32 1, label %d junk [ ]\nd:\n  ret void\n}"),
            "unexpected text after switch default label",
        ),
        (
            wrapped("@g = global ptr zeroinitializer\ndefine void @main() {\nentry:\n  ret void\n}"),
            "unsupported global type",
        ),
        (
            wrapped("@g = addrspace(4) global i32 zeroinitializer\ndefine void @main() {\nentry:\n  ret void\n}"),
            "unsupported global address space",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %x = add i32 poison, 1\n  ret void\n}"),
            "poison constant",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %x = add i32 null, 1\n  ret void\n}"),
            "null constant",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %n = add i32 1, 2\n  %p = alloca i32, i32 %n\n  ret void\n}"),
            "dynamic alloca",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca i32, i32 4\n  ret void\n}"),
            "counts other than 1",
        ),
        (
            wrapped("define void @main() {\nentry:\n  br label %other\nother:\n  %p = alloca i32\n  ret void\n}"),
            "alloca outside the entry block",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca ptr\n  ret void\n}"),
            "unsupported alloca type",
        ),
        (
            wrapped("define void @main(i32 %x) {\nentry:\n  ret void\n}"),
            "must have signature void ()",
        ),
        (
            wrapped("define i32 @main() {\nentry:\n  ret i32 0\n}"),
            "must have signature void ()",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca i32\n  %v = load volatile i32, ptr %p\n  ret void\n}"),
            "volatile loads",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca i32\n  %v = load atomic i32, ptr %p seq_cst, align 4\n  ret void\n}"),
            "atomic loads",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca i32\n  store volatile i32 1, ptr %p\n  ret void\n}"),
            "volatile stores",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca i32\n  store atomic i32 1, ptr %p seq_cst, align 4\n  ret void\n}"),
            "atomic stores",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca i32\n  store i32 1, ptr %p, !tbaa !0\n  ret void\n}"),
            "unsupported store modifier",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca i32\n  %q = getelementptr i32, ptr %p, i64 1\n  ret void\n}"),
            "pointer-offset index must be constant zero",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %v = alloca <4 x float>\n  %q = getelementptr <4 x float>, ptr %v, i64 0, i32 0\n  ret void\n}"),
            "cannot index into type",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca i32\n  %q = getelementptr i8, ptr %p, i64 0\n  ret void\n}"),
            "does not match annotated",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca i32\n  %x = ptrtoint ptr %p to i64\n  ret void\n}"),
            "pointer conversion",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %p = alloca i32\n  %q = bitcast ptr %p to ptr addrspace(1)\n  ret void\n}"),
            "unsupported cast target type",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %x = trunc i8 1 to i32\n  ret void\n}"),
            "trunc must narrow",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %x = fptrunc float 1.0 to double\n  ret void\n}"),
            "fptrunc must narrow",
        ),
        (
            wrapped("define void @sink() {\nentry:\n  ret void\n}\ndefine void @main() {\nentry:\n  %x = call void @sink()\n  ret void\n}"),
            "void call cannot have a result assignment",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %x = select i32 1, i32 2, i32 3\n  ret void\n}"),
            "select condition must be",
        ),
        (
            wrapped("define void @main() {\nentry:\n  switch float 1.0, label %d [ ]\nd:\n  ret void\n}"),
            "only i32 switch selectors",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %x = add i128 1, 2\n  ret void\n}"),
            "unsupported integer width",
        ),
        (
            wrapped("%a = type [2 x void]\ndefine void @main() {\nentry:\n  ret void\n}"),
            "array of void",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %a = add i32 1, 2\n  %a = add i32 3, 4\n  ret void\n}"),
            "duplicate SSA name",
        ),
        (
            wrapped("define void @main() {\nentry:\n  ret void\ndead:\n  ret void\n}"),
            "unreachable block",
        ),
        (
            wrapped("define void @main() {\nentry:\n  br label %entry\n}"),
            "self-loop",
        ),
        (
            wrapped("define void @main() {\nentry:\n  %c = icmp ugt i1 true, false\n  ret void\n}"),
            "unsupported icmp predicate",
        ),
    ];
    for (ir, expected) in cases {
        let err = compile_err(&ir, "fragment");
        assert!(
            err.contains(expected),
            "expected error containing '{expected}', got '{err}' for:\n{ir}"
        );
    }
}

#[test]
fn compiles_stage_metadata_from_requested_stage() {
    if !tool_available("spirv-val") {
        return;
    }
    for (stage, tag) in [("vertex", "vertex"), ("fragment", "fragment"), ("kernel", "kernel")] {
        let ir = format!("!air.{tag} = !{{!\"main\"}}\ndefine void @main() {{\nentry:\n  ret void\n}}\n");
        rdna3::shader::compile(ir.as_bytes(), stage, &std::env::temp_dir())
            .unwrap_or_else(|e| panic!("{stage}: {e:?}"));
    }
}

const REAL_AIR_KERNEL: &str = r#"; ModuleID = 'kernel.air'
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx14.0.0"

define void @add_one(ptr addrspace(1) nocapture noundef writeonly align 4 "air-buffer-no-alias" %out, ptr addrspace(1) nocapture noundef readonly align 4 "air-buffer-no-alias" %in, i32 noundef %tid) local_unnamed_addr #0 {
entry:
  %idxprom = zext i32 %tid to i64
  %in.ptr = getelementptr inbounds i32, ptr addrspace(1) %in, i64 %idxprom
  %val = load i32, ptr addrspace(1) %in.ptr, align 4
  %sum = add i32 %val, 1
  %out.ptr = getelementptr inbounds i32, ptr addrspace(1) %out, i64 %idxprom
  store i32 %sum, ptr addrspace(1) %out.ptr, align 4
  ret void
}

attributes #0 = { mustprogress nofree norecurse nosync nounwind willreturn memory(argmem: readwrite) "frame-pointer"="all" "no-trapping-math"="true" }

!llvm.module.flags = !{!3}
!llvm.ident = !{!4}
!air.kernel = !{ptr @add_one, !0, !1, !2}
!air.compile_options = !{!5, !6}
!0 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write", !"air.arg_type_name", !"uint*", !"air.arg_name", !"out"}
!1 = !{i32 1, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.arg_type_name", !"const uint*", !"air.arg_name", !"in"}
!2 = !{i32 2, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint", !"air.arg_name", !"tid"}
!3 = !{i32 2, !"frame-pointer", i32 7}
!4 = !{!"Apple metal version 32023.404 (metalfe-32023.404)"}
!5 = !{!"air.compile.denorms_disable"}
!6 = !{!"air.compile.fast_math_enable"}
"#;

#[test]
fn nested_air_metadata_preserves_buffer_bindings() {
    let text = REAL_AIR_KERNEL.replace("nocapture", "captures(none)").replace(
        "!air.kernel = !{ptr @add_one, !0, !1, !2}",
        "!air.kernel = !{!7}\n!7 = !{ptr @add_one, !8, !9}\n!8 = !{}\n!9 = !{!0, !1, !2}",
    );
    let entries = rdna3::shader::input::compile(text.as_bytes(), None, Some("add_one")).unwrap();
    let entry = &entries[0];
    assert_eq!(entry.bindings.iter().map(|b| b.binding).collect::<Vec<_>>(), [0, 1]);
    let original = rdna3::shader::air::parse(REAL_AIR_KERNEL, "kernel").unwrap();
    assert_eq!(entry.spirv, rdna3::shader::emit::emit(&original).unwrap());
}

#[test]
fn lowers_real_air_kernel_buffer_args_and_thread_id() {
    let parsed = rdna3::shader::air::parse(REAL_AIR_KERNEL, "kernel").unwrap();
    assert_eq!(parsed.entry_point, "add_one");
    assert_eq!(parsed.kernel_args.len(), 3);

    let spirv = rdna3::shader::emit::emit(&parsed).unwrap();
    let w = words(&spirv);
    assert_eq!(w[0], 0x07230203);
    let ops = opcode_list(&spirv);
    // StorageBuffer variable + GlobalInvocationId builtin input + access chains/load.
    assert!(ops.contains(&59), "OpVariable");
    assert!(ops.contains(&65), "OpAccessChain");
    assert!(ops.contains(&61), "OpLoad");
    assert!(ops.contains(&81), "OpCompositeExtract");
    // Entry-point interface must include the buffer/global-id vars (not empty).
    assert!(ops.contains(&15), "OpEntryPoint");

    if tool_available("spirv-val") {
        rdna3::shader::validate::run(&spirv).unwrap();
    }
}

#[test]
fn real_air_kernel_rejects_unsupported_builtin_arg() {
    let ir = r#"
!air.kernel = !{ptr @k, !0, !1}
!0 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write"}
!1 = !{i32 1, !"air.threadgroup_position_in_grid", !"air.arg_type_name", !"uint2"}
define void @k(ptr addrspace(1) %out, i64 %gid) #0 {
entry:
  ret void
}
attributes #0 = { nounwind }
"#;
    let err = rdna3::shader::air::parse(ir, "kernel").unwrap_err();
    assert!(err.contains("unsupported AIR kernel arg kind"), "{err}");
}

#[test]
fn real_air_kernel_rejects_malformed_arg_metadata() {
    let ir = r#"
!air.kernel = !{ptr @k, !0, !1}
!0 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write"}
define void @k(ptr addrspace(1) %out, i32 %tid) #0 {
entry:
  ret void
}
attributes #0 = { nounwind }
"#;
    let err = rdna3::shader::air::parse(ir, "kernel").unwrap_err();
    assert!(err.contains("!1") && err.contains("not found"), "{err}");
}

#[test]
fn real_air_kernel_rejects_unknown_air_metadata() {
    let ir = r#"
!air.kernel = !{ptr @k}
!air.indirect_argument_buffer = !{!0}
define void @k() #0 {
entry:
  ret void
}
attributes #0 = { nounwind }
"#;
    let err = rdna3::shader::air::parse(ir, "kernel").unwrap_err();
    assert!(err.contains("unsupported AIR metadata"), "{err}");
}

#[test]
fn real_air_kernel_rejects_param_mismatch() {
    let ir = r#"
!air.kernel = !{ptr @k, !0}
!0 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write"}
define void @k() #0 {
entry:
  ret void
}
attributes #0 = { nounwind }
"#;
    let err = match rdna3::shader::air::parse(ir, "kernel") {
        Err(e) => e,
        Ok(parsed) => rdna3::shader::emit::emit(&parsed).unwrap_err(),
    };
    assert!(err.contains("parameter count"), "{err}");
}

#[test]
fn real_air_kernel_rejects_thread_id_type_mismatch() {
    let ir = r#"
!air.kernel = !{ptr @k, !0}
!0 = !{i32 0, !"air.thread_position_in_grid"}
define void @k(float %tid) #0 {
entry:
  ret void
}
attributes #0 = { nounwind }
"#;
    let err = match rdna3::shader::air::parse(ir, "kernel") {
        Err(e) => e,
        Ok(parsed) => rdna3::shader::emit::emit(&parsed).unwrap_err(),
    };
    assert!(err.contains("thread_position_in_grid") && err.contains("i32 or i64"), "{err}");
}

#[test]
fn real_air_kernel_rejects_buffer_without_usage_type() {
    let ir = r#"
!air.kernel = !{ptr @k, !0}
!0 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write"}
define void @k(ptr addrspace(1) %out) #0 {
entry:
  ret void
}
attributes #0 = { nounwind }
"#;
    let err = match rdna3::shader::air::parse(ir, "kernel") {
        Err(e) => e,
        Ok(parsed) => rdna3::shader::emit::emit(&parsed).unwrap_err(),
    };
    assert!(err.contains("cannot infer AIR buffer element type"), "{err}");
}
