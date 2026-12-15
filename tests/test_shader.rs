#[cfg(feature = "accel")]
#[test]
fn translates_minimal_air() {
    let air = r#"
        !air.fragment = !{!"frag_main"}
        define void @frag_main() {
            %a = add i32 1, 2
            ret void
        }
    "#;
    let spirv = rdna3::shader::compile(air, "fragment", &std::env::temp_dir())
        .expect("compile");
    assert!(spirv.len() >= 20);
    let magic = u32::from_le_bytes([spirv[0], spirv[1], spirv[2], spirv[3]]);
    assert_eq!(magic, 0x07230203);
}

#[cfg(feature = "accel")]
#[test]
fn rejects_empty_air() {
    assert!(rdna3::shader::compile("", "vertex", &std::env::temp_dir()).is_err());
}

#[cfg(feature = "accel")]
#[test]
fn detects_bitcode_magic() {
    assert!(rdna3::shader::llvm::is_bitcode("BC\xC0\xDE"));
    assert!(!rdna3::shader::llvm::is_bitcode("define void @f() {}"));
}
