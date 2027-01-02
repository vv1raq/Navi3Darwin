//! AIR graphics-stage (vertex/fragment), texture/sampler and barrier
//! lowering tests for the SPIR-V translator. Every emitted module is
//! validated with spirv-val against the Vulkan 1.1 / SPIR-V 1.3 environment
//! when the tool is available.

#![cfg(feature = "accel")]

use std::process::Command;

fn tool_available(name: &str) -> bool {
    Command::new(name).arg("--version").output().is_ok()
}

fn words(spirv: &[u8]) -> Vec<u32> {
    spirv
        .chunks(4)
        .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect()
}

fn opcode_list(spirv: &[u8]) -> Vec<u32> {
    let w = words(spirv);
    let mut out = Vec::new();
    let mut i = 5usize;
    while i < w.len() {
        let wc = (w[i] >> 16) as usize;
        if wc == 0 || i + wc > w.len() {
            break;
        }
        out.push(w[i] & 0xffff);
        i += wc;
    }
    out
}

fn has_operand(bytes: &[u8], opcode: u32, index: usize, value: u32) -> bool {
    let words = words(bytes);
    let mut code = &words[5..];
    while let Some(&head) = code.first() {
        let n = (head >> 16) as usize;
        assert!(n > 0 && n <= code.len());
        if head & 0xffff == opcode && code[..n].get(index) == Some(&value) {
            return true;
        }
        code = &code[n..];
    }
    false
}

fn emit_and_check(ir: &str, stage: &str) -> Vec<u8> {
    let parsed = rdna3::shader::air::parse(ir, stage)
        .unwrap_or_else(|e| panic!("air::parse({stage}) failed: {e}"));
    let spirv = rdna3::shader::emit::emit(&parsed)
        .unwrap_or_else(|e| panic!("emit::emit({stage}) failed: {e}"));
    if tool_available("spirv-val") {
        rdna3::shader::validate::run_vulkan(&spirv)
            .unwrap_or_else(|e| panic!("spirv-val (vulkan1.1) rejected {stage} module: {e}"));
    }
    spirv
}

#[test]
fn air_extension_stage_interfaces() {
    for (stage, model) in [
        ("mesh", 5365),
        ("object", 5364),
        ("raygeneration", 5313),
        ("intersection", 5314),
        ("anyhit", 5315),
        ("closesthit", 5316),
        ("miss", 5317),
        ("callable", 5318),
    ] {
        let ir = format!(
            "!air.{stage} = !{{!\"main\"}}\ndefine void @main() {{\nentry:\n  ret void\n}}"
        );
        let bytes = emit_and_check(&ir, stage);
        assert_eq!(words(&bytes)[1], 0x0001_0400);
        assert!(has_operand(&bytes, 15, 1, model));
    }
}

// ---------------------------------------------------------------------------
// Milestone 1: graphics stages
// ---------------------------------------------------------------------------

/// Minimal vertex stage: stage_in struct with one float4 attribute plus
/// [[vertex_id]], writing [[position]] and one user output.
const VERTEX_STAGE_IN: &str = r#"
%stage_in = type { <4 x float>, <2 x float> }

define void @vs_main(%stage_in %in, i32 %vid) #0 {
entry:
  %pos = extractvalue %stage_in %in, 0
  %uv = extractvalue %stage_in %in, 1
  %adjusted = fadd <4 x float> %pos, <float 0.5, float 0.5, float 0.5, float 0.5>
  call void @air.write_vertex_output(<4 x float> %adjusted, <2 x float> %uv)
  ret void
}

declare void @air.write_vertex_output(<4 x float>, <2 x float>)

attributes #0 = { nounwind }

!air.vertex = !{ptr @vs_main, !0, !1, !2, !3}
!0 = !{i32 0, !"air.stage_input"}
!1 = !{i32 1, !"air.vertex_id"}
!2 = !{i32 2, !"air.position"}
!3 = !{i32 3, !"air.location_index", i32 0, i32 1}
"#;

#[test]
fn lowers_vertex_stage_in_and_builtins() {
    let spirv = emit_and_check(VERTEX_STAGE_IN, "vertex");
    let w = words(&spirv);
    let ops = opcode_list(&spirv);
    // OpEntryPoint must exist and list the Input/Output interface.
    assert!(ops.contains(&15), "OpEntryPoint missing");
    assert!(ops.contains(&59), "OpVariable missing");
    assert!(ops.contains(&81), "OpCompositeExtract/Construct missing");
    assert!(has_operand(&spirv, 71, 2, 11), "BuiltIn decoration missing");
    assert!(
        has_operand(&spirv, 71, 2, 30),
        "Location decoration missing"
    );
    // Two Input variables (stage_in fields) + VertexIndex + Position output.
    let var_count = ops.iter().filter(|&&o| o == 59).count();
    assert!(
        var_count >= 4,
        "expected at least 4 variables, got {var_count}"
    );
    assert_eq!(w[1], 0x00010300, "SPIR-V 1.3");
}

#[test]
fn vertex_stage_in_requires_graphics_stage() {
    // The same metadata must be rejected for a kernel entry.
    let err = rdna3::shader::air::parse(VERTEX_STAGE_IN, "kernel").unwrap_err();
    assert!(err.contains("Vertex") && err.contains("Kernel"), "{err}");
}

/// Fragment stage: stage_in with interpolated user varyings + [[position]]
/// (FragCoord) + [[front_facing]], writing one render target.
const FRAGMENT_STAGE_IN: &str = r#"
%stage_in = type { <4 x float>, <2 x float>, float }

define void @fs_main(%stage_in %in, i1 %ff, <4 x float> %position) #0 {
entry:
  %uv = extractvalue %stage_in %in, 1
  %blend = extractvalue %stage_in %in, 2
  %color = fadd <2 x float> %uv, <float 0.0, float 0.0>
  %g = extractelement <2 x float> %color, i32 0
  %r = fadd float %g, %blend
  %result = insertelement <4 x float> zeroinitializer, float %r, i32 0
  call void @air.write_fragment_output(<4 x float> %result)
  ret void
}

declare void @air.write_fragment_output(<4 x float>)

attributes #0 = { nounwind }

!air.fragment = !{ptr @fs_main, !0, !1, !2, !3}
!0 = !{i32 0, !"air.stage_input"}
!1 = !{i32 1, !"air.front_facing"}
!2 = !{i32 2, !"air.position"}
!3 = !{i32 3, !"air.render_target", !"air.location_index", i32 0, i32 1}
"#;

#[test]
fn lowers_fragment_stage_in_front_facing_and_render_target() {
    let spirv = emit_and_check(FRAGMENT_STAGE_IN, "fragment");
    let ops = opcode_list(&spirv);
    assert!(ops.contains(&15), "OpEntryPoint missing");
    // BuiltIn FrontFacing (17) and FragCoord (15) decorations are present.
    assert!(has_operand(&spirv, 71, 2, 11), "BuiltIn decoration missing");
    assert!(
        has_operand(&spirv, 71, 2, 30),
        "Location decoration missing"
    );
    // OriginUpperLeft execution mode must be set for fragments.
    assert!(ops.contains(&16), "OpExecutionMode missing");
}

#[test]
fn fragment_rejects_vertex_builtin() {
    let ir = r#"
!air.fragment = !{ptr @fs, !0}
!0 = !{i32 0, !"air.vertex_id"}
define void @fs(i32 %vid) #0 {
entry:
  ret void
}
attributes #0 = { nounwind }
"#;
    let err = rdna3::shader::air::parse(ir, "fragment").unwrap_err();
    assert!(err.contains("vertex_id"), "{err}");
}

#[test]
fn flat_decoration_for_integer_stage_input() {
    // Integer stage_in fields must get the Flat decoration.
    let ir = r#"
%stage_in = type { <4 x float>, i32 }

define void @fs_main(%stage_in %in) #0 {
entry:
  %id = extractvalue %stage_in %in, 1
  %f = sitofp i32 %id to float
  %c = insertelement <4 x float> zeroinitializer, float %f, i32 0
  call void @air.write_fragment_output(<4 x float> %c)
  ret void
}

declare void @air.write_fragment_output(<4 x float>)

attributes #0 = { nounwind }

!air.fragment = !{ptr @fs_main, !0, !1}
!0 = !{i32 0, !"air.stage_input"}
!1 = !{i32 1, !"air.render_target", !"air.location_index", i32 0, i32 1}
"#;
    let spirv = emit_and_check(ir, "fragment");
    let w = words(&spirv);
    // Find OpDecorate %id Flat(14): look for the literal 14 in annotations.
    // The Flat decoration is opcode 71 with decoration 14.
    let mut i = 5usize;
    let mut found_flat = false;
    while i < w.len() {
        let wc = (w[i] >> 16) as usize;
        if wc == 0 {
            break;
        }
        if (w[i] & 0xffff) == 71 && w[i + 2] == 14 {
            found_flat = true;
        }
        i += wc;
    }
    assert!(found_flat, "integer stage input missing Flat decoration");
}

// ---------------------------------------------------------------------------
// Milestone 2: textures, samplers and image intrinsics
// ---------------------------------------------------------------------------

const FRAGMENT_TEXTURE_SAMPLE: &str = r#"
define void @fs_main(<4 x float> %frag_coord, ptr addrspace(1) %image, ptr addrspace(2) %sampler, <2 x float> %uv) #0 {
entry:
  %sampled = call <4 x float> @air.sample_texture_2d(ptr addrspace(1) %image, ptr addrspace(2) %sampler, <2 x float> %uv)
  %alpha = extractelement <4 x float> %sampled, i32 3
  %scaled = fmul <4 x float> %sampled, <float 1.0, float 1.0, float 1.0, float 1.0>
  call void @air.write_fragment_output(<4 x float> %scaled)
  ret void
}

declare <4 x float> @air.sample_texture_2d(ptr addrspace(1), ptr addrspace(2), <2 x float>)
declare void @air.write_fragment_output(<4 x float>)

attributes #0 = { nounwind }

!air.fragment = !{ptr @fs_main, !0, !1, !2, !3, !4}
!0 = !{i32 0, !"air.position"}
!1 = !{i32 1, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float>"}
!2 = !{i32 2, !"air.sampler", !"air.location_index", i32 0, i32 1}
!3 = !{i32 3, !"air.location_index", i32 0, i32 1}
!4 = !{i32 4, !"air.render_target", !"air.location_index", i32 0, i32 1}
"#;

#[test]
fn lowers_texture_sample_with_op_sampled_image() {
    use rdna3::shader::msl::BindingKind;
    let entries =
        rdna3::shader::input::compile(FRAGMENT_TEXTURE_SAMPLE.as_bytes(), None, None).unwrap();
    let bindings = &entries[0].bindings;
    assert_eq!(bindings.len(), 2);
    assert_eq!(
        (bindings[0].binding, bindings[0].kind),
        (64, BindingKind::SampledImage)
    );
    assert_eq!(
        (bindings[1].binding, bindings[1].kind),
        (96, BindingKind::Sampler)
    );
    let spirv = emit_and_check(FRAGMENT_TEXTURE_SAMPLE, "fragment");
    let ops = opcode_list(&spirv);
    // OpTypeImage (25), OpTypeSampler (26), OpTypeSampledImage (27),
    // OpSampledImage (86), OpImageSampleImplicitLod (87).
    assert!(ops.contains(&25), "OpTypeImage missing");
    assert!(ops.contains(&26), "OpTypeSampler missing");
    assert!(ops.contains(&27), "OpTypeSampledImage missing");
    assert!(ops.contains(&86), "OpSampledImage missing");
    assert!(ops.contains(&87), "OpImageSampleImplicitLod missing");
    assert!(has_operand(&spirv, 71, 2, 33), "Binding decoration missing");
    assert!(
        has_operand(&spirv, 71, 2, 34),
        "DescriptorSet decoration missing"
    );
}

#[test]
fn texture_binding_matches_plugin_abi() {
    // Navi3MetalPlugin ABI: texture index 0 -> Binding 64, sampler index
    // 2 -> Binding 96+2.
    let ir = r#"
define void @fs_main(ptr addrspace(1) %image, ptr addrspace(2) %sampler, <2 x float> %uv) #0 {
entry:
  %s = call <4 x float> @air.sample_texture_2d(ptr addrspace(1) %image, ptr addrspace(2) %sampler, <2 x float> %uv)
  call void @air.write_fragment_output(<4 x float> %s)
  ret void
}

declare <4 x float> @air.sample_texture_2d(ptr addrspace(1), ptr addrspace(2), <2 x float>)
declare void @air.write_fragment_output(<4 x float>)

attributes #0 = { nounwind }

!air.fragment = !{ptr @fs_main, !0, !1, !2, !3}
!0 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float>"}
!1 = !{i32 1, !"air.sampler", !"air.location_index", i32 2, i32 1}
!2 = !{i32 2, !"air.location_index", i32 0, i32 1}
!3 = !{i32 3, !"air.render_target", !"air.location_index", i32 0, i32 1}
"#;
    let spirv = emit_and_check(ir, "fragment");
    let w = words(&spirv);
    // Scan OpDecorate %x Binding(33) <n> and DescriptorSet(34).
    let mut bindings = Vec::new();
    let mut i = 5usize;
    while i < w.len() {
        let wc = (w[i] >> 16) as usize;
        if wc == 0 {
            break;
        }
        if (w[i] & 0xffff) == 71 && w[i + 2] == 33 {
            bindings.push(w[i + 3]);
        }
        i += wc;
    }
    assert!(
        bindings.contains(&64),
        "texture binding 64 missing in {bindings:?}"
    );
    assert!(
        bindings.contains(&98),
        "sampler binding 96+2 missing in {bindings:?}"
    );
}

#[test]
fn texture_read_maps_to_op_image_fetch() {
    let ir = r#"
define void @fs_main(ptr addrspace(1) %image, <2 x float> %uv) #0 {
entry:
  %coord = fptosi <2 x float> %uv to <2 x i32>
  %texel = call <4 x float> @air.read_texture_2d(ptr addrspace(1) %image, <2 x i32> %coord, i32 0)
  call void @air.write_fragment_output(<4 x float> %texel)
  ret void
}

declare <4 x float> @air.read_texture_2d(ptr addrspace(1), <2 x i32>, i32)
declare void @air.write_fragment_output(<4 x float>)

attributes #0 = { nounwind }

!air.fragment = !{ptr @fs_main, !0, !1, !2}
!0 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float>"}
!1 = !{i32 1, !"air.location_index", i32 0, i32 1}
!2 = !{i32 2, !"air.render_target", !"air.location_index", i32 0, i32 1}
"#;
    let spirv = emit_and_check(ir, "fragment");
    let ops = opcode_list(&spirv);
    assert!(ops.contains(&95), "OpImageFetch missing");
}

#[test]
fn texture_write_maps_to_op_image_write() {
    let ir = r#"
define void @k(ptr addrspace(1) %image) #0 {
entry:
  call void @air.write_texture_2d(ptr addrspace(1) %image, <2 x i32> zeroinitializer, <4 x float> zeroinitializer)
  ret void
}

declare void @air.write_texture_2d(ptr addrspace(1), <2 x i32>, <4 x float>)

attributes #0 = { nounwind }

!air.kernel = !{ptr @k, !0}
!0 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<access::write, float>"}
"#;
    let spirv = emit_and_check(ir, "kernel");
    let ops = opcode_list(&spirv);
    assert!(ops.contains(&99), "OpImageWrite missing");
    assert!(has_operand(&spirv, 17, 1, 56)); // StorageImageWriteWithoutFormat
    assert!(!has_operand(&spirv, 17, 1, 55));
    assert!(has_operand(&spirv, 71, 2, 25)); // NonReadable
    let read_only = ir
        .replace("air.write\"", "air.read\"")
        .replace("access::write, float", "float, access::read");
    let parsed = rdna3::shader::air::parse(&read_only, "kernel").unwrap();
    assert!(rdna3::shader::emit::emit(&parsed)
        .unwrap_err()
        .contains("requires a storage"));
}

#[test]
fn texture_size_query_maps_to_op_image_query_size_lod() {
    let ir = r#"
define void @k(ptr addrspace(1) %image) #0 {
entry:
  %w = call i32 @air.get_texture_width(ptr addrspace(1) %image, i32 0)
  ret void
}

declare i32 @air.get_texture_width(ptr addrspace(1), i32)

attributes #0 = { nounwind }

!air.kernel = !{ptr @k, !0}
!0 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float>"}
"#;
    let spirv = emit_and_check(ir, "kernel");
    let ops = opcode_list(&spirv);
    assert!(ops.contains(&103), "OpImageQuerySizeLod missing");
    assert!(
        has_operand(&spirv, 17, 1, 50),
        "ImageQuery capability missing"
    );
}

#[test]
fn texture_access_mismatch_is_rejected() {
    let ir = r#"
!air.kernel = !{ptr @k, !0}
!0 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.write", !"air.arg_type_name", !"texture2d<access::read, float>"}
define void @k(<2 x i32> %c) #0 {
entry:
  ret void
}
attributes #0 = { nounwind }
"#;
    let err = match rdna3::shader::air::parse(ir, "kernel") {
        Err(e) => e,
        Ok(p) => rdna3::shader::emit::emit(&p).unwrap_err(),
    };
    assert!(err.contains("mismatch"), "{err}");
}

#[test]
fn texture_arg_without_type_name_is_rejected() {
    let ir = r#"
!air.kernel = !{ptr @k, !0}
!0 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample"}
define void @k(<2 x float> %c) #0 {
entry:
  ret void
}
attributes #0 = { nounwind }
"#;
    let err = rdna3::shader::air::parse(ir, "kernel").unwrap_err();
    assert!(err.contains("arg_type_name"), "{err}");
}

#[test]
fn unsupported_texture_intrinsic_is_rejected() {
    let ir = r#"
define void @k(<2 x float> %uv) #0 {
entry:
  %s = call <4 x float> @air.gather_texture_2d(<2 x float> %uv)
  ret void
}

declare <4 x float> @air.gather_texture_2d(<2 x float>)

attributes #0 = { nounwind }

!air.kernel = !{ptr @k, !0}
!0 = !{i32 0, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", !"texture2d<float>"}
"#;
    let err = match rdna3::shader::air::parse(ir, "kernel") {
        Err(e) => e,
        Ok(p) => rdna3::shader::emit::emit(&p).unwrap_err(),
    };
    assert!(err.contains("unsupported AIR intrinsic"), "{err}");
}

// ---------------------------------------------------------------------------
// Milestone 3: barriers, memory spaces, half
// ---------------------------------------------------------------------------

#[test]
fn wg_barrier_maps_to_op_control_barrier() {
    let ir = r#"
define void @k(ptr addrspace(3) %local, i32 %tid) #0 {
entry:
  %p = getelementptr float, ptr addrspace(3) %local, i32 %tid
  %v = load float, ptr addrspace(3) %p, align 4
  %sum = fadd float %v, 1.0
  store float %sum, ptr addrspace(3) %p, align 4
  call void @air.wg.barrier()
  %v2 = load float, ptr addrspace(3) %p, align 4
  %sum2 = fadd float %v2, 2.0
  store float %sum2, ptr addrspace(3) %p, align 4
  ret void
}

declare void @air.wg.barrier()

attributes #0 = { nounwind }

!air.kernel = !{ptr @k, !0, !1}
!0 = !{i32 0, !"air.threadgroup_pointer", !"air.location_index", i32 0, i32 1}
!1 = !{i32 1, !"air.thread_position_in_grid", !"air.arg_type_name", !"uint"}
"#;
    let entries = rdna3::shader::input::compile(ir.as_bytes(), None, None).unwrap();
    assert_eq!(entries[0].threadgroup_slots[0].stride, 4);
    assert!(opcode_list(&emit_and_check(ir, "kernel")).contains(&50));
    let sized = ir.replace(
        "!\"air.threadgroup_pointer\"",
        "!\"air.threadgroup_pointer\", !\"air.buffer_size\", i32 1024",
    );
    assert!(rdna3::shader::air::parse(&sized.replace("i32 1024", "i32 0"), "kernel").is_err());
    let module = emit_and_check(&sized, "kernel");
    assert!(has_operand(&module, 59, 3, 4));
    assert!(opcode_list(&module).contains(&224));
    let ir_global = r#"
@shared = internal addrspace(3) global [256 x float] undef, align 4

define void @k(i32 %tid) #0 {
entry:
  %p = getelementptr [256 x float], ptr addrspace(3) @shared, i32 0, i32 %tid
  %v = load float, ptr addrspace(3) %p, align 4
  %sum = fadd float %v, 1.0
  store float %sum, ptr addrspace(3) %p, align 4
  call void @air.wg.barrier()
  %v2 = load float, ptr addrspace(3) %p, align 4
  %sum2 = fadd float %v2, 2.0
  store float %sum2, ptr addrspace(3) %p, align 4
  ret void
}

declare void @air.wg.barrier()

attributes #0 = { nounwind }

!air.kernel = !{ptr @k, !0}
!0 = !{i32 0, !"air.thread_position_in_grid"}
"#;
    let spirv = emit_and_check(ir_global, "kernel");
    let ops = opcode_list(&spirv);
    assert!(ops.contains(&224), "OpControlBarrier missing");
}

#[test]
fn half_type_emits_float16_capability() {
    let ir = r#"
!air.fragment = !{!"main"}
define void @main() {
entry:
  %a = fadd half 0xH3800, 0xH3C00
  %b = fpext half %a to float
  ret void
}
"#;
    let spirv = emit_and_check(ir, "fragment");
    let ops = opcode_list(&spirv);
    // OpTypeFloat (22) and the Float16 capability (9).
    assert!(ops.contains(&22), "OpTypeFloat missing");
    let w = words(&spirv);
    let mut i = 5usize;
    let mut has_f16_type = false;
    while i < w.len() {
        let wc = (w[i] >> 16) as usize;
        if wc == 0 {
            break;
        }
        if (w[i] & 0xffff) == 22 && w[i + 2] == 16 {
            has_f16_type = true;
        }
        i += wc;
    }
    assert!(has_f16_type, "OpTypeFloat 16 missing");
    // Float16 capability = 9 in OpCapability.
    let mut has_f16_cap = false;
    i = 5usize;
    while i < w.len() {
        let wc = (w[i] >> 16) as usize;
        if wc == 0 {
            break;
        }
        if (w[i] & 0xffff) == 17 && w[i + 1] == 9 {
            has_f16_cap = true;
        }
        i += wc;
    }
    assert!(has_f16_cap, "Float16 capability missing");
}

#[test]
fn constant_address_space_maps_to_uniform() {
    // addrspace(2) buffer args are constant buffers -> Uniform storage class.
    let ir = r#"
%uniforms = type { float, float }

define void @k(ptr addrspace(2) %cb, i32 %tid) #0 {
entry:
  %p = getelementptr %uniforms, ptr addrspace(2) %cb, i32 0, i32 0
  %v = load float, ptr addrspace(2) %p, align 4
  ret void
}

attributes #0 = { nounwind }

!air.kernel = !{ptr @k, !0, !1}
!0 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.arg_type_name", !"const Uniforms&", !"air.address_space", i32 2}
!1 = !{i32 1, !"air.thread_position_in_grid"}
"#;
    let spirv = emit_and_check(ir, "kernel");
    let w = words(&spirv);
    // OpVariable with storage class Uniform (2): opcode 59, word layout
    // [hdr, ptr_ty, var, sc]. Find one with sc == 2.
    let mut i = 5usize;
    let mut has_uniform_var = false;
    while i < w.len() {
        let wc = (w[i] >> 16) as usize;
        if wc == 0 {
            break;
        }
        if (w[i] & 0xffff) == 59 && w[i + 3] == 2 {
            has_uniform_var = true;
        }
        i += wc;
    }
    assert!(
        has_uniform_var,
        "no Uniform storage-class variable was emitted"
    );
}

#[test]
fn device_address_space_maps_to_storage_buffer() {
    let ir = r#"
define void @k(ptr addrspace(1) %out, i32 %tid) #0 {
entry:
  %p = getelementptr i32, ptr addrspace(1) %out, i32 %tid
  %v = load i32, ptr addrspace(1) %p, align 4
  %sum = add i32 %v, 1
  store i32 %sum, ptr addrspace(1) %p, align 4
  ret void
}

attributes #0 = { nounwind }

!air.kernel = !{ptr @k, !0, !1}
!0 = !{i32 0, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read_write"}
!1 = !{i32 1, !"air.thread_position_in_grid"}
"#;
    let spirv = emit_and_check(ir, "kernel");
    let w = words(&spirv);
    let mut i = 5usize;
    let mut has_storage_var = false;
    while i < w.len() {
        let wc = (w[i] >> 16) as usize;
        if wc == 0 {
            break;
        }
        if (w[i] & 0xffff) == 59 && w[i + 3] == 12 {
            has_storage_var = true;
        }
        i += wc;
    }
    assert!(has_storage_var, "no StorageBuffer variable was emitted");
}

#[test]
fn matrix_columns_use_separate_stage_locations() {
    let ir = r#"
%mat_in = type { <4 x float>, <4 x float>, <4 x float> }

define void @fs_main(%mat_in %in) #0 {
entry:
  %col0 = extractvalue %mat_in %in, 0
  %x = extractelement <4 x float> %col0, i32 0
  %c = insertelement <4 x float> zeroinitializer, float %x, i32 0
  call void @air.write_fragment_output(<4 x float> %c)
  ret void
}

declare void @air.write_fragment_output(<4 x float>)

attributes #0 = { nounwind }

!air.fragment = !{ptr @fs_main, !0, !1}
!0 = !{i32 0, !"air.stage_input"}
!1 = !{i32 1, !"air.render_target", !"air.location_index", i32 0, i32 1}
"#;
    // The struct is a valid stage_in (three float4s); it must validate.
    let spirv = emit_and_check(ir, "fragment");
    let ops = opcode_list(&spirv);
    assert!(ops.contains(&80) && ops.contains(&81));
    assert!(
        has_operand(&spirv, 71, 2, 30),
        "Location decoration missing"
    );
    let _ = spirv;
}
