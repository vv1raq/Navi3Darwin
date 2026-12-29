//! Minimal RT/mesh/tile smoke (Vulkan/RADV, feature-gated).
//! Requires: Vulkan loader + RADV ICD + AMD RDNA GPU with VK_KHR_ray_tracing_pipeline / VK_EXT_mesh_shader.
//! Run: cargo run --example rt_mesh_tile_smoke --features accel

use rdna3::{metal, vulkan};

fn main() {
    unsafe {
        run().unwrap_or_else(|e| {
            eprintln!("rt_mesh_tile_smoke: {e}");
            std::process::exit(1);
        })
    }
}

unsafe fn run() -> Result<(), String> {
    let dev = vulkan::navi3_vk_device_create(0);
    if dev.is_null() {
        return Err("no AMD Vulkan device (need Vulkan loader + RADV ICD)".into());
    }

    let mut name = [0u8; 256];
    let n = vulkan::navi3_vk_device_name(dev, name.as_mut_ptr(), name.len());
    let name = if n > 1 {
        String::from_utf8_lossy(&name[..n.saturating_sub(1) as usize]).into_owned()
    } else {
        "<unknown>".into()
    };
    eprintln!("[rt_mesh_tile_smoke] device: {name}");

    for f in 0..6u32 {
        let mut buf = [0i8; 256];
        let _ = metal::navi3_feature_status(f, buf.as_mut_ptr(), buf.len());
        let s = std::ffi::CStr::from_ptr(buf.as_ptr()).to_string_lossy().into_owned();
        eprintln!("[rt_mesh_tile_smoke] feature {f}: supported={} status={s}", metal::navi3_feature_supported(f));
    }

    // --- AS creation smoke (BLAS, no geometry buffers; probes VK AS path) ---
    let as_info = metal::Navi3AccelerationStructureBuildInfo {
        kind: 0, flags: 0, vertex_count: 3, vertex_format: 0, vertex_offset: 0, vertex_stride: 12,
        vertex_buffer: std::ptr::null_mut(), index_buffer: std::ptr::null_mut(), index_offset: 0, index_count: 0, index_type: 0,
        transform_buffer: std::ptr::null_mut(), transform_offset: 0, instances_buffer: std::ptr::null_mut(), instances_offset: 0,
        instance_count: 0, _pad0: 0, dst_as: std::ptr::null_mut(), scratch_buffer: std::ptr::null_mut(), scratch_offset: 0, scratch_size: 0,
    };
    let as_handle = metal::navi3_acceleration_structure_create(dev, &as_info as *const _, std::ptr::null_mut(), 0);
    if as_handle.is_null() {
        eprintln!("[rt_mesh_tile_smoke] AS create unavailable: {}", last_err());
    } else {
        eprintln!("[rt_mesh_tile_smoke] AS created");
        metal::navi3_acceleration_structure_destroy(as_handle);
    }

    // --- Mesh pipeline creation smoke (expected to fail without real mesh shader; probes VK_EXT_mesh_shader path) ---
    let mesh_desc = metal::Navi3MeshPipelineDesc {
        object_shader: std::ptr::null_mut(),
        mesh_shader: std::ptr::null_mut(),
        fragment_shader: std::ptr::null_mut(),
        max_total_threads: 0,
        max_mesh_output_vertices: 0,
        max_mesh_output_primitives: 0,
        local_size_x: 0,
        local_size_y: 0,
        local_size_z: 0,
    };
    let mesh_pipe = metal::navi3_mesh_pipeline_create(dev, &mesh_desc as *const _, std::ptr::null_mut(), 0);
    if mesh_pipe.is_null() {
        eprintln!("[rt_mesh_tile_smoke] mesh pipeline create unavailable (expected without mesh shader): {}", last_err());
    } else {
        eprintln!("[rt_mesh_tile_smoke] mesh pipeline created");
        metal::navi3_mesh_pipeline_destroy(mesh_pipe);
    }

    // --- Tile pipeline creation smoke (expected to fail without tile/kernel shader; probes compute-emulation path) ---
    let tile_desc = metal::Navi3TilePipelineDesc {
        tile_shader: std::ptr::null_mut(),
        tile_width: 8,
        tile_height: 8,
        threadgroup_memory_length: 0,
    };
    let tile_pipe = metal::navi3_tile_pipeline_create(dev, &tile_desc as *const _, std::ptr::null_mut(), 0);
    if tile_pipe.is_null() {
        eprintln!("[rt_mesh_tile_smoke] tile pipeline create unavailable (expected without tile shader): {}", last_err());
    } else {
        eprintln!("[rt_mesh_tile_smoke] tile pipeline created");
        metal::navi3_tile_pipeline_destroy(tile_pipe);
    }

    vulkan::navi3_vk_device_destroy(dev);
    eprintln!("[rt_mesh_tile_smoke] done");
    Ok(())
}

unsafe fn last_err() -> String {
    let p = metal::navi3_last_error();
    if p.is_null() { return String::new(); }
    std::ffi::CStr::from_ptr(p).to_string_lossy().into_owned()
}
