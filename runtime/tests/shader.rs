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
