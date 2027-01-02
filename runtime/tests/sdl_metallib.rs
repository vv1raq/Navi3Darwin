#![cfg(feature = "accel")]

use rdna3::shader::{input, msl::Stage, validate};

#[test]
#[ignore = "requires SDL_METALLIB, llvm-dis or clang, and spirv-val"]
fn validate_sdl_macos_library() {
    let path = std::env::var_os("SDL_METALLIB").expect("set SDL_METALLIB to the macOS SDL library");
    let bytes = std::fs::read(path).unwrap();
    let entries = input::compile(&bytes, None, None).unwrap();
    assert_eq!(entries.len(), 7);
    for (name, samples, bindings) in [
        ("SDL_Solid_vertex", 0, &[2, 3][..]),
        ("SDL_Copy_vertex", 0, &[2, 3]),
        ("SDL_Solid_fragment", 0, &[0]),
        ("SDL_Copy_fragment", 2, &[0, 64, 96]),
        ("SDL_Palette_fragment", 18, &[0, 64, 65, 96, 97]),
        ("SDL_YUV_fragment", 3, &[0, 1, 64, 65, 66, 96]),
        ("SDL_NV12_fragment", 4, &[0, 1, 64, 65, 96]),
    ] {
        let shader = entries.iter().find(|e| e.entry_point == name).expect(name);
        validate::run_vulkan(&shader.spirv).unwrap_or_else(|e| panic!("{name}: {e}"));
        let vertex = name.ends_with("_vertex");
        assert_eq!(
            shader.stage,
            if vertex {
                Stage::Vertex
            } else {
                Stage::Fragment
            }
        );
        assert_eq!(
            shader
                .bindings
                .iter()
                .map(|b| b.binding)
                .collect::<Vec<_>>(),
            bindings,
            "{name}"
        );
        let words: Vec<_> = shader
            .spirv
            .chunks_exact(4)
            .map(|w| u32::from_le_bytes(w.try_into().unwrap()))
            .collect();
        let mut code = &words[5..];
        let mut ops = Vec::new();
        while let Some(&head) = code.first() {
            ops.push(head & 0xffff);
            code = &code[(head >> 16) as usize..];
        }
        assert!(
            ops.contains(&133) && ops.contains(&62),
            "{name} lacks FMul or Store"
        );
        assert_eq!(
            ops.iter().filter(|&&op| matches!(op, 87 | 88)).count(),
            samples,
            "{name}"
        );
    }
}
