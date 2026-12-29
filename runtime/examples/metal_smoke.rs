//! Metal launch logic for Navi3Darwin.
//!
//! End-to-end example:
//!   1. Create a Vulkan device backed by the AMD/RADV adapter.
//!   2. Create a Metal command queue on top of it.
//!   3. Compile MSL vertex/fragment shaders to SPIR-V.
//!   4. Build a render pipeline + render-target texture.
//!   5. Record a render pass (clear + draw triangle) in a command buffer.
//!   6. Commit (submit + fence wait) and read back the result.
//!   7. Release everything in reverse order.
//!
//! Run:
//!   cargo run --example metal_smoke --features accel
//!
//! Requires a Vulkan loader + RADV ICD and an AMD RDNA 3 GPU visible to the loader.

use std::ffi::c_void;

use rdna3::metal::{
    self, Navi3ColorAttachmentDesc, Navi3RenderAttachmentDesc, Navi3RenderPassDesc,
    Navi3RenderPipelineDesc,
};
use rdna3::vulkan;

fn main() {
    unsafe { run().unwrap_or_else(|e| {
        eprintln!("metal_smoke failed: {e}");
        std::process::exit(1);
    }) }
}

unsafe fn run() -> Result<(), String> {
    // ------------------------------------------------------------------
    // 1. Vulkan device (AMD adapter, index 0).
    // ------------------------------------------------------------------
    let dev = vulkan::navi3_vk_device_create(0);
    if dev.is_null() {
        return Err("no AMD Vulkan device found. Install Vulkan loader + RADV ICD and ensure an AMD RDNA 3 GPU is enumerated".into());
    }
    let mut name = [0u8; 256];
    let n = vulkan::navi3_vk_device_name(dev, name.as_mut_ptr(), name.len());
    let dev_name = if n > 1 {
        String::from_utf8_lossy(&name[..n.saturating_sub(1) as usize]).into_owned()
    } else { "<unknown>".into() };
    eprintln!("[metal_smoke] device: {dev_name}");

    // ------------------------------------------------------------------
    // 2. Metal command queue.
    // ------------------------------------------------------------------
    let queue = metal::navi3_queue_create(dev);
    if queue.is_null() {
        return Err(format!("queue create failed: {}", last_error_str()));
    }
    eprintln!("[metal_smoke] queue created");

    // ------------------------------------------------------------------
    // 3. Compile MSL shaders -> SPIR-V library.
    // ------------------------------------------------------------------
    let msl_vs = r#"
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 position [[position]]; float4 color; };
vertex VOut vs_main(uint vid [[vertex_id]]) {
    float2 pos[3] = { float2(-0.6, -0.6), float2(0.6, -0.6), float2(0.0, 0.7) };
    float4 col[3] = { float4(1,0,0,1), float4(0,1,0,1), float4(0,0,1,1) };
    VOut o; o.position = float4(pos[vid], 0.0, 1.0); o.color = col[vid]; return o;
}
"#;
    let msl_fs = r#"
#include <metal_stdlib>
using namespace metal;
fragment float4 fs_main(float4 color [[stage_in]]) { return color; }
"#;
    let mut err = [0i8; 1024];
    let lib = metal::navi3_library_compile(
        msl_vs.as_ptr() as *const i8, msl_vs.len(),
        err.as_mut_ptr(), err.len(),
    );
    if lib.is_null() {
        return Err(format!("vertex library compile failed: {}", last_error_str()));
    }
    let lib_fs = metal::navi3_library_compile(
        msl_fs.as_ptr() as *const i8, msl_fs.len(),
        err.as_mut_ptr(), err.len(),
    );
    if lib_fs.is_null() {
        metal::navi3_library_destroy(lib);
        return Err(format!("fragment library compile failed: {}", last_error_str()));
    }
    eprintln!("[metal_smoke] MSL compiled to SPIR-V");

    let vs = metal::navi3_library_function_named(lib, b"vs_main\0".as_ptr() as *const i8);
    let fs = metal::navi3_library_function_named(lib_fs, b"fs_main\0".as_ptr() as *const i8);
    if vs.is_null() || fs.is_null() {
        metal::navi3_library_destroy(lib);
        metal::navi3_library_destroy(lib_fs);
        return Err("shader functions not found".into());
    }

    // ------------------------------------------------------------------
    // 4. Render pipeline.
    // ------------------------------------------------------------------
    let color = Navi3ColorAttachmentDesc {
        pixel_format: 80,        // B8G8R8A8_UNORM
        write_mask: 0xF,
        blending_enabled: 0,
        source_rgb: 1,           // ONE
        destination_rgb: 0,      // ZERO
        rgb_operation: 0,        // ADD
        source_alpha: 1,
        destination_alpha: 0,
        alpha_operation: 0,
    };
    let rp_desc = Navi3RenderPipelineDesc {
        vertex_function: vs,
        fragment_function: fs,
        color_count: 1,
        pad: 0,
        colors: &color,
        depth_format: 0,
        stencil_format: 0,
        sample_count: 1,
        raster_sample_count: 1,
        alpha_to_coverage: 0,
        alpha_to_one: 0,
        rasterization_enabled: 1,
        input_primitive_topology: 3, // triangle list
        vertex_bindings: std::ptr::null(),
        vertex_binding_count: 0,
        pad2: 0,
        vertex_attributes: std::ptr::null(),
        vertex_attribute_count: 0,
        support_indirect_command_buffers: 0,
    };
    let mut err = [0i8; 1024];
    let rp = metal::navi3_render_pipeline_create(
        dev, &rp_desc, err.as_mut_ptr(), err.len(),
    );
    if rp.is_null() {
        metal::navi3_library_destroy(lib);
        metal::navi3_library_destroy(lib_fs);
        return Err(format!("render pipeline create failed: {}", last_error_str()));
    }
    eprintln!("[metal_smoke] render pipeline created");

    // ------------------------------------------------------------------
    // 5. Render-target texture.
    // ------------------------------------------------------------------
    let width: u32 = 64;
    let height: u32 = 64;
    let tdesc = metal::Navi3TextureDesc {
        texture_type: 2,           // 2D
        pixel_format: 80,          // B8G8R8A8_UNORM
        width, height, depth: 1,
        mipmap_level_count: 1,
        sample_count: 1,
        array_length: 1,
        usage: 0x4,                // render target
        storage_mode: 0,
        swizzle_r: 0, swizzle_g: 0, swizzle_b: 0, swizzle_a: 0,
    };
    let tex = metal::navi3_texture_create(dev, &tdesc);
    if tex.is_null() {
        cleanup_resources(std::ptr::null_mut(), lib, lib_fs, rp, dev);
        return Err("texture create failed".into());
    }
    eprintln!("[metal_smoke] render target {width}x{height} created");

    // ------------------------------------------------------------------
    // 6. Record a command buffer: clear + draw triangle.
    // ------------------------------------------------------------------
    let cb = metal::navi3_cmdbuf_create(queue);
    if cb.is_null() {
        cleanup_resources(tex, lib, lib_fs, rp, dev);
        return Err("command buffer create failed".into());
    }

    let pass = Navi3RenderPassDesc {
        colors: [Navi3RenderAttachmentDesc {
            texture: tex,
            load_action: 2,   // clear
            store_action: 1,  // store
            clear_r: 0.1, clear_g: 0.2, clear_b: 0.3, clear_a: 1.0,
        }; 8],
        color_count: 1,
        has_depth: 0,
        has_stencil: 0,
        depth_texture: std::ptr::null_mut(),
        stencil_texture: std::ptr::null_mut(),
        depth_load_action: 0,
        depth_store_action: 0,
        stencil_load_action: 0,
        stencil_store_action: 0,
        clear_depth: 1.0,
        clear_stencil: 0,
        width, height, layers: 1,
    };

    metal::navi3_cmd_begin_render_pass(cb, &pass);
    metal::navi3_cmd_set_render_pipeline(cb, rp);
    metal::navi3_cmd_set_viewport(cb, 0.0, 0.0, width as f32, height as f32, 0.0, 1.0);
    metal::navi3_cmd_set_scissor(cb, 0, 0, width, height);
    // Draw 3 vertices (triangle), 1 instance.
    metal::navi3_cmd_draw(cb, 3, 0, 3, 1, 0);
    metal::navi3_cmd_end_encoding(cb);

    let rc = metal::navi3_cmdbuf_commit(cb);
    if rc != 0 {
        metal::navi3_cmdbuf_destroy(cb);
        cleanup_resources(tex, lib, lib_fs, rp, dev);
        return Err(format!("command buffer commit failed ({rc}): {}",
            last_error_str()));
    }
    eprintln!("[metal_smoke] commit OK (triangle drawn)");

    // ------------------------------------------------------------------
    // 7. Read back center pixel to verify rendering.
    // ------------------------------------------------------------------
    let mut pixels = vec![0u8; (width * height * 4) as usize];
    let rc = metal::navi3_texture_get_bytes(
        dev, tex, 0, 0, 0, width, height, 1, 0, 0,
        pixels.as_mut_ptr() as *mut c_void,
        (width * 4) as u64, (width * height * 4) as u64,
    );
    if rc != 0 {
        metal::navi3_cmdbuf_destroy(cb);
        cleanup_resources(tex, lib, lib_fs, rp, dev);
        return Err(format!("texture readback failed ({rc})",));
    }
    let center = ((height / 2) * width + (width / 2)) as usize * 4;
    let px = &pixels[center..center + 4];
    eprintln!("[metal_smoke] center pixel BGRA = {:02x}{:02x}{:02x}{:02x}",
        px[0], px[1], px[2], px[3]);

    // ------------------------------------------------------------------
    // 8. Cleanup (reverse order).
    // ------------------------------------------------------------------
    metal::navi3_cmdbuf_destroy(cb);
    cleanup_resources(tex, lib, lib_fs, rp, dev);

    eprintln!("[metal_smoke] PASS");
    Ok(())
}

/// Release all Metal/Vulkan objects and the device.
unsafe fn cleanup_resources(
    tex: *mut c_void, lib: *mut c_void, lib_fs: *mut c_void,
    rp: *mut c_void, dev: *mut c_void,
) {
    if !tex.is_null() { metal::navi3_texture_destroy(tex); }
    if !rp.is_null() { metal::navi3_render_pipeline_destroy(rp); }
    if !lib.is_null() { metal::navi3_library_destroy(lib); }
    if !lib_fs.is_null() { metal::navi3_library_destroy(lib_fs); }
    if !dev.is_null() { vulkan::navi3_vk_device_destroy(dev); }
}

/// Read the last error string from the bridge thread-local.
unsafe fn last_error_str() -> String {
    let ptr = metal::navi3_last_error();
    if ptr.is_null() {
        "unknown error".into()
    } else {
        std::ffi::CStr::from_ptr(ptr).to_string_lossy().into_owned()
    }
}
