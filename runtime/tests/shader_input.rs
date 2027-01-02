#![cfg(feature = "accel")]
use rdna3::shader::{input, validate};
use std::{fs, process::Command};

#[test]
fn plain_ir_and_named_metadata() {
    let source = "define void @first() {\nentry:\n ret void\n}\n";
    let compiled = input::compile(source.as_bytes(), None, None).unwrap();
    assert_eq!(compiled[0].entry_point, "first");
    let text = format!("{source}!air.kernel = !{{!0}}\n!0 = !{{ptr @first, !1, !1}}\n!1 = !{{}}");
    assert_eq!(
        input::compile(text.as_bytes(), None, None).unwrap()[0].spirv,
        compiled[0].spirv
    );
    assert!(input::compile(text.as_bytes(), Some("vertex"), None).is_err());
    assert!(input::compile(text.as_bytes(), None, Some("missing")).is_err());
}

#[test]
fn reject_truncated_and_overflowing_inputs() {
    let mut bad = vec![0u8; 88];
    bad[..4].copy_from_slice(b"MTLB");
    bad[72..80].copy_from_slice(&u64::MAX.to_le_bytes());
    bad[80..].copy_from_slice(&12u64.to_le_bytes());
    for end in 4..=bad.len() {
        assert!(input::compile(&bad[..end], None, None).is_err());
    }
    assert!(input::compile(b"\xde\xc0\x17\x0b", None, None).is_err());
}

fn tag(out: &mut Vec<u8>, name: &[u8; 4], value: &[u8]) {
    out.extend(name);
    out.extend((value.len() as u16).to_le_bytes());
    out.extend(value);
}

#[test]
fn cli_compiles_two_embedded_modules() {
    if Command::new("clang").arg("--version").output().is_err() {
        eprintln!("SKIP: clang unavailable");
        return;
    }
    let dir = std::env::temp_dir().join(format!("navi3_input_{}", std::process::id()));
    fs::create_dir_all(&dir).unwrap();
    let mut table = 2u32.to_le_bytes().to_vec();
    let mut code = Vec::new();
    let mut expected = vec![];
    // Exercise both Darwin's wrapped bitcode and raw bitcode on every host.
    for (name, target) in [
        ("first", "arm64-apple-macos11"),
        ("second", "x86_64-unknown-linux-gnu"),
    ] {
        let ll = dir.join(format!("{name}.ll"));
        let air = ll.with_extension("air");
        fs::write(&ll,format!("define void @{name}() {{\nentry:\n ret void\n}}\n!air.kernel = !{{!0}}\n!0 = !{{ptr @{name}, !1, !1}}\n!1 = !{{}}\n")).unwrap();
        assert!(Command::new("clang")
            .args(["-target", target, "-x", "ir", "-emit-llvm", "-c"])
            .arg(&ll)
            .arg("-o")
            .arg(&air)
            .status()
            .unwrap()
            .success());
        let bc = fs::read(air).unwrap();
        let entry = input::compile(&bc, None, None).unwrap().remove(0);
        assert_eq!(entry.entry_point, name);
        assert_eq!(
            input::compile(&fs::read(ll).unwrap(), None, None).unwrap()[0].spirv,
            entry.spirv
        );
        if std::env::var_os("RDNA3_VALIDATE_MSL").is_some() {
            validate::run_vulkan(&entry.spirv).unwrap();
        }
        expected.push(entry.spirv);
        let mut record = vec![];
        tag(&mut record, b"NAME", format!("{name}\0").as_bytes());
        tag(&mut record, b"TYPE", &[2]);
        let mut offsets = [0; 24];
        offsets[16..].copy_from_slice(&(code.len() as u64).to_le_bytes());
        tag(&mut record, b"OFFT", &offsets);
        record.extend(b"ENDT");
        table.extend((record.len() as u32 + 4).to_le_bytes());
        table.extend(record);
        // A metallib record needs exactly one LLVM wrapper.
        if bc.starts_with(b"BC\xc0\xde") {
            for word in [0x0b17c0deu32, 0, 20, bc.len() as u32, u32::MAX] {
                code.extend(word.to_le_bytes());
            }
        } else {
            assert!(bc.starts_with(b"\xde\xc0\x17\x0b"));
        }
        code.extend(bc);
        while code.len() % 16 != 0 {
            code.push(0);
        }
    }
    let mut lib = vec![0; 88];
    lib[..4].copy_from_slice(b"MTLB");
    lib[24..32].copy_from_slice(&88u64.to_le_bytes());
    lib[32..40].copy_from_slice(&(table.len() as u64 - 4).to_le_bytes());
    lib.extend(table);
    let at = lib.len() as u64;
    lib[72..80].copy_from_slice(&at.to_le_bytes());
    lib[80..88].copy_from_slice(&(code.len() as u64).to_le_bytes());
    lib.extend(code);
    let entries = input::compile(&lib, None, None).unwrap();
    assert_eq!(entries.len(), 2);
    let path = dir.join("sample.metallib");
    fs::write(&path, lib).unwrap();
    let out = dir.join("selected.spv");
    assert!(Command::new(env!("CARGO_BIN_EXE_msl2spirv"))
        .arg(path)
        .args(["--entry", "second", "-o"])
        .arg(&out)
        .status()
        .unwrap()
        .success());
    assert_eq!(fs::read(out).unwrap(), expected[1]);
    fs::remove_dir_all(dir).unwrap();
}
