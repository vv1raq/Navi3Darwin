//! Vulkan path test on a software ICD (Mesa lavapipe or SwiftShader).
//!
//! No AMD GPU is required: the test locates a software Vulkan ICD manifest,
//! points the Vulkan loader at it, then runs an MSL compute kernel through the
//! real `rdna3::metal` C ABI -> SPIR-V -> Vulkan pipeline/dispatch/readback
//! path. It prints `SKIP` when no software ICD is installed.

#![cfg(feature = "accel")]

use std::ffi::{c_void, CStr};
use std::path::{Path, PathBuf};

use rdna3::metal;
use rdna3::vulkan::{VulkanDevice, VulkanError};

fn manifest_is_software(path: &Path) -> bool {
    // The Vulkan loader only accepts JSON ICD manifests; skip shared
    // libraries or other files whose names merely mention a software driver.
    let is_json = path
        .extension()
        .map(|e| e.eq_ignore_ascii_case("json"))
        .unwrap_or(false);
    if !is_json {
        return false;
    }
    let name = path
        .file_name()
        .map(|s| s.to_string_lossy().to_ascii_lowercase())
        .unwrap_or_default();
    let named_software =
        name.contains("lvp") || name.contains("lavapipe") || name.contains("swiftshader");
    match std::fs::read_to_string(path) {
        Ok(text) => {
            let text = text.to_ascii_lowercase();
            let body_is_software = text.contains("lvp") || text.contains("lavapipe") || text.contains("swiftshader");
            (text.contains("file_format_version") || text.contains("\"icd\""))
                && (named_software || body_is_software)
        }
        Err(_) => false,
    }
}

fn manifest_candidates_in(dir: &Path, out: &mut Vec<PathBuf>) {
    let Ok(entries) = std::fs::read_dir(dir) else { return };
    for entry in entries.flatten() {
        let path = entry.path();
        if path.is_file() && manifest_is_software(&path) {
            out.push(path);
        }
    }
}

fn find_software_icd() -> Option<PathBuf> {
    if let Ok(p) = std::env::var("NAVI3_SOFTWARE_VK_ICD") {
        let path = PathBuf::from(p);
        if path.is_file() && manifest_is_software(&path) {
            return Some(path);
        }
    }
    let sep = if cfg!(windows) { ';' } else { ':' };
    for key in ["VK_ICD_FILENAMES", "VK_DRIVER_FILES"] {
        if let Ok(value) = std::env::var(key) {
            for part in value.split(sep) {
                if part.is_empty() {
                    continue;
                }
                let path = PathBuf::from(part);
                if path.is_file() && manifest_is_software(&path) {
                    return Some(path);
                }
            }
        }
    }

    let mut dirs: Vec<PathBuf> = Vec::new();
    for var in ["XDG_DATA_DIRS", "XDG_DATA_HOME"] {
        if let Ok(value) = std::env::var(var) {
            for part in value.split(sep) {
                if !part.is_empty() {
                    dirs.push(Path::new(part).join("vulkan").join("icd.d"));
                }
            }
        }
    }
    if let Ok(home) = std::env::var("HOME") {
        dirs.push(Path::new(&home).join(".local/share/vulkan/icd.d"));
    }
    if let Ok(sdk) = std::env::var("VULKAN_SDK") {
        let root = PathBuf::from(&sdk);
        dirs.push(root.join("share/vulkan/icd.d"));
        dirs.push(root.join("Bin"));
        dirs.push(root.join("bin"));
    }
    for d in [
        "/usr/share/vulkan/icd.d",
        "/usr/local/share/vulkan/icd.d",
        "/etc/vulkan/icd.d",
        "/opt/homebrew/share/vulkan/icd.d",
        "/usr/local/share/vulkan/icd.d",
    ] {
        dirs.push(PathBuf::from(d));
    }
    if cfg!(windows) {
        dirs.push(PathBuf::from(r"C:\Windows\System32"));
        if let Ok(path) = std::env::var("PATH") {
            for part in path.split(';') {
                if !part.is_empty() {
                    dirs.push(PathBuf::from(part));
                }
            }
        }
    }

    let mut candidates = Vec::new();
    for dir in dirs {
        manifest_candidates_in(&dir, &mut candidates);
    }
    candidates.sort();
    candidates.into_iter().next()
}

fn err_buf_str(buf: &[i8]) -> String {
    unsafe { CStr::from_ptr(buf.as_ptr() as *const _) }
        .to_string_lossy()
        .into_owned()
}

fn last_error() -> String {
    unsafe { CStr::from_ptr(metal::navi3_last_error()) }
        .to_string_lossy()
        .into_owned()
}

#[test]
fn software_vulkan_runs_compiled_msl_compute_shader() {
    let Some(manifest) = find_software_icd() else {
        eprintln!(
            "SKIP software_vulkan_runs_compiled_msl_compute_shader: no lavapipe/SwiftShader \
             Vulkan ICD manifest found (set NAVI3_SOFTWARE_VK_ICD or install Mesa lavapipe)"
        );
        return;
    };
    std::env::set_var("VK_ICD_FILENAMES", &manifest);
    std::env::set_var("VK_DRIVER_FILES", &manifest);

    let dev = match VulkanDevice::create_any(0) {
        Ok(d) => d,
        Err(VulkanError::Loader(e)) => {
            eprintln!(
                "SKIP software_vulkan_runs_compiled_msl_compute_shader: Vulkan loader unavailable ({e})"
            );
            return;
        }
        Err(e) => panic!(
            "software Vulkan device creation failed with {}: {e}",
            manifest.display()
        ),
    };
    let lower = dev.info.name.to_ascii_lowercase();
    assert!(
        dev.info.vendor_id == 0x10005
            || lower.contains("llvmpipe")
            || lower.contains("lavapipe")
            || lower.contains("swiftshader"),
        "expected a software Vulkan device, got {} (vendor {:#x})",
        dev.info.name,
        dev.info.vendor_id
    );
    eprintln!(
        "software Vulkan device: {} (vendor {:#x}, {:?}, ICD {})",
        dev.info.name,
        dev.info.vendor_id,
        dev.info.device_type,
        manifest.display()
    );

    let dev_ptr = Box::into_raw(Box::new(dev)) as *mut c_void;
    let outcome = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| unsafe {
        run_compute(dev_ptr)
    }));
    unsafe { rdna3::vulkan::navi3_vk_device_destroy(dev_ptr) };
    if let Err(payload) = outcome {
        std::panic::resume_unwind(payload);
    }
}

unsafe fn run_compute(dev_ptr: *mut c_void) {
    run_kernel(dev_ptr, SIMPLE);
    run_kernel(dev_ptr, INTEGER_OPS);
    run_kernel(dev_ptr, POINTER_OPS);
    // Same result, computed through pointer, reference, method and loop paths.
    run_kernel(dev_ptr, FEATURES);
    run_kernel(dev_ptr, SHARED);
    render_and_readback(dev_ptr);
}

unsafe fn render_and_readback(dev: *mut c_void) {
    let src = r#"
        vertex float4 fullscreen(uint i [[vertex_id]]) {
            float x = i == 1u ? 3.0f : -1.0f;
            float y = i == 2u ? 3.0f : -1.0f;
            return float4(x, y, 0.0f, 1.0f);
        }
        fragment float4 solid() { return float4(1.0f, 0.0f, 0.0f, 1.0f); }
    "#;
    let mut err = [0i8; 1024];
    let lib = metal::navi3_library_compile(src.as_ptr().cast(), src.len(), err.as_mut_ptr(), err.len());
    assert!(!lib.is_null(), "{}", err_buf_str(&err));
    let mut color: metal::Navi3ColorAttachmentDesc = std::mem::zeroed();
    color.pixel_format = 70; // RGBA8Unorm
    color.write_mask = 15;
    let mut desc: metal::Navi3RenderPipelineDesc = std::mem::zeroed();
    desc.vertex_function = metal::navi3_library_function_named(lib, b"fullscreen\0".as_ptr().cast());
    desc.fragment_function = metal::navi3_library_function_named(lib, b"solid\0".as_ptr().cast());
    assert!(!desc.vertex_function.is_null() && !desc.fragment_function.is_null());
    desc.color_count = 1;
    desc.colors = &color;
    desc.sample_count = 1;
    desc.raster_sample_count = 1;
    desc.rasterization_enabled = 1;
    let pipeline = metal::navi3_render_pipeline_create(dev, &desc, err.as_mut_ptr(), err.len());
    assert!(!pipeline.is_null(), "{}", err_buf_str(&err));
    let texture = metal::navi3_texture_create(dev, &metal::Navi3TextureDesc {
        texture_type: 2, pixel_format: 70, width: 8, height: 8, depth: 1,
        mipmap_level_count: 1, sample_count: 1, array_length: 1, usage: 5,
        storage_mode: 0, swizzle_r: 2, swizzle_g: 3, swizzle_b: 4, swizzle_a: 5,
    });
    assert!(!texture.is_null(), "{}", last_error());
    let mut pass: metal::Navi3RenderPassDesc = std::mem::zeroed();
    pass.width = 8;
    pass.height = 8;
    pass.layers = 1;
    pass.color_count = 1;
    pass.colors[0].texture = texture;
    pass.colors[0].load_action = 2;
    pass.colors[0].store_action = 1;
    pass.colors[0].clear_b = 1.0;
    let queue = metal::navi3_queue_create(dev);
    assert!(!queue.is_null());
    let cb = metal::navi3_cmdbuf_create(queue);
    assert!(!cb.is_null());
    metal::navi3_cmd_begin_render_pass(cb, &pass);
    metal::navi3_cmd_set_render_pipeline(cb, pipeline);
    metal::navi3_cmd_draw(cb, 3, 0, 3, 1, 0);
    metal::navi3_cmd_end_encoding(cb);
    assert_eq!(metal::navi3_cmdbuf_commit(cb), 0, "{}", last_error());
    let mut pixels = [0u8; 256];
    let rc = metal::navi3_texture_get_bytes(dev, texture, 0, 0, 0, 8, 8, 1, 0, 0,
                                             pixels.as_mut_ptr().cast(), 32, 256);
    assert_eq!(rc, 0, "{}", last_error());
    for pixel in pixels.chunks_exact(4) {
        assert_eq!(pixel, [255, 0, 0, 255]);
    }
    metal::navi3_cmdbuf_destroy(cb);
    metal::navi3_queue_destroy(queue);
    metal::navi3_texture_destroy(texture);
    metal::navi3_render_pipeline_destroy(pipeline);
    metal::navi3_library_destroy(lib);
}

const SHARED: &str = r#"
struct Resources { device uint* output [[id(3)]]; };
kernel void main0(constant Resources& args [[buffer(1)]],
                  threadgroup uint* scratch [[threadgroup(2)]],
                  uint gid [[thread_position_in_grid]], uint lane [[thread_index_in_threadgroup]]) {
    scratch[lane ^ 1u] = gid * 3u + 1u;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    args.output[gid ^ 1u] = scratch[lane];
}
"#;

const FEATURES: &str = r#"
#include <metal_stdlib>
using namespace metal;
namespace math { constant uint K = 3; }
class Acc {
    uint v; uint w;
public:
    void clear() { v = 0; this->w = 0; }
    void add(uint a) { v += a; }
    uint get() const { return v + w; }
};
void bump(thread uint& x) { x += 1; }
uint read_at(device const uint* p, uint i) { return *(p + i); }
void put(device uint& dst, uint value) { dst = value; }
void put_ptr(device uint* p, uint i, uint value) { p[i] = value; }
kernel void main0(device uint* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    Acc acc;
    acc.clear();
    uint table[4] = {1};
    for (uint k = 0; k < 8 && acc.get() < gid * math::K; k++) {
        uint left = gid * math::K - acc.get();
        acc.add(left > gid ? gid : left);
    }
    uint n = 3;
    while (n && table[0]) { n--; }
    uint r = acc.get() + n + table[2];
    bump(r);
    put_ptr(out, gid, r);
    put(out[gid], read_at(out, gid));
}
"#;

const INTEGER_OPS: &str = r#"
kernel void main0(device uint* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    uint x = gid ^ 7u;
    out[gid] = ((x ^ 7u) * 5u - gid * 2u) + 1u;
}
"#;

const POINTER_OPS: &str = r#"
struct Number { uint v; };
Number operator+(Number a, uint b) { return Number{a.v + b}; }
kernel void main0(device uint* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    device uint* p = out + gid;
    Number a = Number{gid * 3u};
    Number result = a + 1u;
    *p = result.v;
}
"#;

const SIMPLE: &str = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device uint* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    out[gid] = gid * 3 + 1;
}
"#;

unsafe fn run_kernel(dev_ptr: *mut c_void, src: &str) {
    if src == INTEGER_OPS || src == SIMPLE {
        let native = rdna3::shader::gfx11_isa::compile_msl(src, "compute", Some("main0")).unwrap();
        assert!(native.disasm.contains("global_store_dword"));
    }
    let mut err = [0i8; 1024];
    let lib = metal::navi3_library_compile(
        src.as_ptr() as *const _,
        src.len(),
        err.as_mut_ptr(),
        err.len(),
    );
    assert!(!lib.is_null(), "MSL compile failed: {}", err_buf_str(&err));
    let func = metal::navi3_library_function_named(lib, b"main0\0".as_ptr() as *const _);
    assert!(!func.is_null(), "main0 function not found");
    let pipe = metal::navi3_compute_pipeline_create(dev_ptr, func, err.as_mut_ptr(), err.len());
    assert!(
        !pipe.is_null(),
        "compute pipeline create failed: {}",
        err_buf_str(&err)
    );
    let queue = metal::navi3_queue_create(dev_ptr);
    assert!(!queue.is_null(), "queue create failed: {}", last_error());
    let cb = metal::navi3_cmdbuf_create(queue);
    assert!(!cb.is_null(), "cmdbuf create failed: {}", last_error());

    let count = 16u64;
    let buf = metal::navi3_buffer_create(dev_ptr, count * 4, 0);
    assert!(!buf.is_null(), "buffer create failed: {}", last_error());
    let contents = metal::navi3_buffer_contents(buf);
    assert!(!contents.is_null(), "buffer has no host mapping");
    std::ptr::write_bytes(contents as *mut u8, 0, (count * 4) as usize);

    metal::navi3_cmd_begin_compute(cb);
    metal::navi3_cmd_set_compute_pipeline(cb, pipe);
    let mut args = std::ptr::null_mut();
    if src == SHARED {
        assert_eq!(metal::navi3_function_argument_kind(func, 1, 3), 1);
        assert_eq!(metal::navi3_function_argument_kind(func, 0, 3), 0);
        args = metal::navi3_buffer_create(dev_ptr, 256, 0);
        assert!(!args.is_null());
        metal::navi3_buffer_set_argument(args, 32 + 3*32, 0, buf, 0);
        metal::navi3_cmd_bind_buffer(cb, 2, 1, args, 32);
        for bytes in [32,64] {
            if bytes == 64 { metal::navi3_cmd_compute_barrier(cb); }
            metal::navi3_cmd_set_threadgroup_memory(cb,2,bytes);
            metal::navi3_cmd_dispatch(cb, count as u32 / 8, 1, 1, 8, 1, 1);
        }
    } else {
        metal::navi3_cmd_bind_buffer(cb, 2, 0, buf, 0);
        metal::navi3_cmd_dispatch(cb, count as u32, 1, 1, 1, 1, 1);
    }
    metal::navi3_cmd_end_encoding(cb);
    let rc = metal::navi3_cmdbuf_commit(cb);
    assert_eq!(rc, 0, "commit failed: {}", last_error());

    let out = std::slice::from_raw_parts(contents as *const u32, count as usize);
    for (i, value) in out.iter().enumerate() {
        assert_eq!(
            *value,
            (i as u32) * 3 + 1,
            "unexpected output at index {i}: {value}"
        );
    }

    metal::navi3_cmdbuf_destroy(cb);
    metal::navi3_queue_destroy(queue);
    if !args.is_null() { metal::navi3_buffer_destroy(args); }
    metal::navi3_buffer_destroy(buf);
    metal::navi3_compute_pipeline_destroy(pipe);
    metal::navi3_library_destroy(lib);
}
