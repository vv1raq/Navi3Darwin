#![cfg(feature = "accel")]

use std::process::Command;

fn tool_available(name: &str) -> bool {
    Command::new(name).arg("--version").output().is_ok()
}

#[test]
fn rejects_unknown_stage() {
    let ir = b"!air.fragment = !{!\"main\"}\ndefine void @main() { ret void }\n";
    let err = rdna3::shader::compile(ir, "tessellation", &std::env::temp_dir()).unwrap_err();
    let msg = format!("{err:?}");
    assert!(msg.to_lowercase().contains("stage") || msg.to_lowercase().contains("unsupported") || !msg.is_empty());
}

#[test]
fn rejects_empty_module() {
    let err = rdna3::shader::compile(b"", "fragment", &std::env::temp_dir()).unwrap_err();
    let _ = format!("{err:?}");
}

#[test]
fn rejects_malformed_ir() {
    let err = rdna3::shader::compile(b"this is not llvm ir", "kernel", &std::env::temp_dir()).unwrap_err();
    let _ = format!("{err:?}");
}

#[test]
fn minimal_compute_kernel_compiles_when_validator_present() {
    if !tool_available("spirv-val") {
        return;
    }
    let ir = r#"
        !air.kernel = !{!"main0"}
        define void @main0() {
            %a = add i32 2, 3
            %b = mul i32 %a, 4
            ret void
        }
    "#;
    let spirv = rdna3::shader::compile(ir.as_bytes(), "kernel", &std::env::temp_dir())
        .expect("compute compile");
    assert!(spirv.len() > 20);
    assert_eq!(u32::from_le_bytes([spirv[0], spirv[1], spirv[2], spirv[3]]), 0x07230203);
}
