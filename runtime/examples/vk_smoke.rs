use std::ffi::c_void;

use rdna3::metal::{self, Navi3ColorAttachmentDesc, Navi3RenderAttachmentDesc, Navi3RenderPassDesc, Navi3RenderPipelineDesc};

fn main() {
    unsafe { run(); }
}

unsafe fn run() {
    eprintln!("Navi3Darwin Vulkan/Metal smoke");
    let dev = rdna3::vulkan::navi3_vk_device_create(0);
    if dev.is_null() {
        eprintln!("SKIP/FAIL: no AMD Vulkan device found (install Vulkan loader + RADV/MoltenVK and ensure an AMD GPU is visible)");
        std::process::exit(2);
    }
    let mut name = [0u8; 256];
    let n = rdna3::vulkan::navi3_vk_device_name(dev, name.as_mut_ptr(), name.len());
    let name = if n > 0 && n <= name.len() { String::from_utf8_lossy(&name[..n.saturating_sub(1)]).to_string() } else { "<unknown>".into() };
    eprintln!("device: {name}");

    let queue = metal::navi3_queue_create(dev);
    assert!(!queue.is_null(), "queue create failed: {:?}", unsafe { std::ffi::CStr::from_ptr(metal::navi3_last_error()) });

    // Compile MSL.
    let msl = r#"
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 position [[position]]; float4 color; };
vertex VOut vs_main(uint vid [[vertex_id]]) {
    float2 pos[3] = { float2(-0.6, -0.6), float2(0.6, -0.6), float2(0.0, 0.7) };
    float4 col[3] = { float4(1,0,0,1), float4(0,1,0,1), float4(0,0,1,1) };
    VOut o; o.position = float4(pos[vid], 0.0, 1.0); o.color = col[vid]; return o;
}
fragment float4 fs_main(VOut in [[stage_in]]) { return in.color; }
"#;
    let mut err = [0i8; 1024];
    let lib = metal::navi3_library_compile(msl.as_ptr() as *const i8, msl.len(), err.as_mut_ptr(), err.len());
    assert!(!lib.is_null(), "library compile failed: {}", std::ffi::CStr::from_ptr(err.as_ptr() as *const _).to_string_lossy());
    let vs = metal::navi3_library_function_named(lib, b"vs_main\0".as_ptr() as *const i8);
    let fs = metal::navi3_library_function_named(lib, b"fs_main\0".as_ptr() as *const i8);
    assert!(!vs.is_null() && !fs.is_null(), "functions not found");

    let color = Navi3ColorAttachmentDesc { pixel_format: 70 /* BGRA8Unorm */, write_mask: 0xF, blending_enabled: 0, source_rgb: 1, destination_rgb: 5, rgb_operation: 1, source_alpha: 1, destination_alpha: 5, alpha_operation: 1 };
    let rp_desc = Navi3RenderPipelineDesc {
        vertex_function: vs, fragment_function: fs, color_count: 1, pad: 0, colors: &color,
        depth_format: 0, stencil_format: 0, sample_count: 1, raster_sample_count: 1,
        alpha_to_coverage: 0, alpha_to_one: 0, rasterization_enabled: 1, input_primitive_topology: 0,
        vertex_bindings: std::ptr::null(), vertex_binding_count: 0, pad2: 0,
        vertex_attributes: std::ptr::null(), vertex_attribute_count: 0, support_indirect_command_buffers: 0,
    };
    let rp = metal::navi3_render_pipeline_create(dev, &rp_desc, err.as_mut_ptr(), err.len());
    assert!(!rp.is_null(), "render pipeline create failed: {}", std::ffi::CStr::from_ptr(err.as_ptr() as *const _).to_string_lossy());

    // Create render target texture.
    let tdesc = metal::Navi3TextureDesc { texture_type: 2, pixel_format: 70, width: 64, height: 64, depth: 1, mipmap_level_count: 1, sample_count: 1, array_length: 1, usage: 0x4 /* renderTarget */, storage_mode: 0, swizzle_r: 0, swizzle_g: 0, swizzle_b: 0, swizzle_a: 0 };
    let tex = metal::navi3_texture_create(dev, &tdesc);
    assert!(!tex.is_null(), "texture create failed");

    let cb = metal::navi3_cmdbuf_create(queue);
    assert!(!cb.is_null(), "cmdbuf create failed");
    let pass = Navi3RenderPassDesc {
        colors: [Navi3RenderAttachmentDesc { texture: tex, load_action: 2 /* clear */, store_action: 1 /* store */, clear_r: 0.0, clear_g: 0.0, clear_b: 0.0, clear_a: 1.0 }; 8],
        color_count: 1, has_depth: 0, has_stencil: 0, depth_texture: std::ptr::null_mut(), stencil_texture: std::ptr::null_mut(),
        depth_load_action: 0, depth_store_action: 0, stencil_load_action: 0, stencil_store_action: 0,
        clear_depth: 1.0, clear_stencil: 0, width: 64, height: 64, layers: 1,
    };
    metal::navi3_cmd_begin_render_pass(cb, &pass);
    metal::navi3_cmd_set_render_pipeline(cb, rp);
    metal::navi3_cmd_set_viewport(cb, 0.0, 0.0, 64.0, 64.0, 0.0, 1.0);
    metal::navi3_cmd_set_scissor(cb, 0, 0, 64, 64);
    metal::navi3_cmd_draw(cb, 0 /* triangles */, 0, 3, 1, 0);
    metal::navi3_cmd_end_encoding(cb);
    let rc = metal::navi3_cmdbuf_commit(cb);
    assert_eq!(rc, 0, "commit failed: {:?}", std::ffi::CStr::from_ptr(metal::navi3_last_error()));

    // Read back.
    let mut pixels = vec![0u8; 64 * 64 * 4];
    let rc = metal::navi3_texture_get_bytes(dev, tex, 0, 0, 0, 64, 64, 1, 0, 0, pixels.as_mut_ptr() as *mut c_void, 64 * 4, 64 * 64 * 4);
    assert_eq!(rc, 0, "readback failed");
    let center = ((32 * 64 + 32) * 4) as usize;
    let px = &pixels[center..center+4];
    eprintln!("center pixel BGRA = {:?}", px);
    assert!(px[0] > 0 || px[1] > 0 || px[2] > 0, "rendered image is empty");
    eprintln!("PASS: Vulkan/Metal end-to-end render+readback succeeded");

    metal::navi3_cmdbuf_destroy(cb);
    metal::navi3_render_pipeline_destroy(rp);
    metal::navi3_texture_destroy(tex);
    metal::navi3_library_destroy(lib);
    metal::navi3_queue_destroy(queue);
    rdna3::vulkan::navi3_vk_device_destroy(dev);
}
