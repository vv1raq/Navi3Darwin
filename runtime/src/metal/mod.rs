//! Metal-to-Vulkan bridge exposed to the Objective-C plugin bundle.
//!
//! The plugin records high-level Metal commands through this C ABI. At commit
//! time the recorded stream is translated into a Vulkan render pass, pipeline,
//! descriptor and transfer command buffer which is submitted to the RADV
//! device queue. No device or queue is fabricated: queue creation requires a
//! live `VulkanDevice` handle from `navi3_vk_device_create`.
//!
//! The legacy `navi3_create_queue` / `navi3_submit` entry points are kept for
//! callers of the earlier skeleton API and remain fail-closed.

mod command;
mod resource;
pub mod gfx11;
pub mod addrlib;

use std::cell::RefCell;
use std::ffi::{c_void, CStr, CString};
use std::ptr;

use ash::vk;
use ash::vk::Handle;

use command::{render_pass_from_c, Command, CommandBuffer, EncodingState};
use resource::{
    shutdown_device_cache, AccelerationStructure, Buffer, ComputePipeline, DepthStencilState,
    MetalQueue, MeshPipeline, RayTracingPipeline, RenderPipeline, Sampler, ShaderFunction,
    ShaderLibrary, Texture, TilePipeline,
};
use crate::vulkan::VulkanDevice;

// ---------------------------------------------------------------------------
// C ABI descriptor structs (must match runtime/include/navi3_metal.h)
// ---------------------------------------------------------------------------

pub const NAVI3_MAX_COLOR_ATTACHMENTS: usize = 8;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Navi3TextureDesc {
    pub texture_type: u32,
    pub pixel_format: u32,
    pub width: u32,
    pub height: u32,
    pub depth: u32,
    pub mipmap_level_count: u32,
    pub sample_count: u32,
    pub array_length: u32,
    pub usage: u32,
    pub storage_mode: u32,
    pub swizzle_r: u32,
    pub swizzle_g: u32,
    pub swizzle_b: u32,
    pub swizzle_a: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Navi3SamplerDesc {
    pub min_filter: u32,
    pub mag_filter: u32,
    pub mip_filter: u32,
    pub s_address: u32,
    pub t_address: u32,
    pub r_address: u32,
    pub border_color: u32,
    pub normalized_coordinates: u32,
    pub lod_min_clamp: f32,
    pub lod_max_clamp: f32,
    pub max_anisotropy: u32,
    pub compare_function: u32,
    pub compare_enabled: u32,
    pub support_argument_buffers: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Navi3StencilDesc {
    pub compare_function: u32,
    pub stencil_failure_operation: u32,
    pub depth_failure_operation: u32,
    pub depth_stencil_pass_operation: u32,
    pub read_mask: u32,
    pub write_mask: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Navi3DepthStencilDesc {
    pub depth_compare_function: u32,
    pub depth_write_enabled: u32,
    pub stencil_enabled: u32,
    pub pad: u32,
    pub front: Navi3StencilDesc,
    pub back: Navi3StencilDesc,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Navi3ColorAttachmentDesc {
    pub pixel_format: u32,
    pub write_mask: u32,
    pub blending_enabled: u32,
    pub source_rgb: u32,
    pub destination_rgb: u32,
    pub rgb_operation: u32,
    pub source_alpha: u32,
    pub destination_alpha: u32,
    pub alpha_operation: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Navi3VertexBindingDesc {
    pub index: u32,
    pub stride: u32,
    pub step_function: u32,
    pub pad: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Navi3VertexAttributeDesc {
    pub location: u32,
    pub binding: u32,
    pub offset: u32,
    pub format: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Navi3RenderPipelineDesc {
    pub vertex_function: *mut c_void,
    pub fragment_function: *mut c_void,
    pub color_count: u32,
    pub pad: u32,
    pub colors: *const Navi3ColorAttachmentDesc,
    pub depth_format: u32,
    pub stencil_format: u32,
    pub sample_count: u32,
    pub raster_sample_count: u32,
    pub alpha_to_coverage: u32,
    pub alpha_to_one: u32,
    pub rasterization_enabled: u32,
    pub input_primitive_topology: u32,
    pub vertex_bindings: *const Navi3VertexBindingDesc,
    pub vertex_binding_count: u32,
    pub pad2: u32,
    pub vertex_attributes: *const Navi3VertexAttributeDesc,
    pub vertex_attribute_count: u32,
    pub support_indirect_command_buffers: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Navi3RenderAttachmentDesc {
    pub texture: *mut c_void,
    pub load_action: u32,
    pub store_action: u32,
    pub clear_r: f64,
    pub clear_g: f64,
    pub clear_b: f64,
    pub clear_a: f64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Navi3RenderPassDesc {
    pub colors: [Navi3RenderAttachmentDesc; NAVI3_MAX_COLOR_ATTACHMENTS],
    pub color_count: u32,
    pub has_depth: u32,
    pub has_stencil: u32,
    pub depth_texture: *mut c_void,
    pub stencil_texture: *mut c_void,
    pub depth_load_action: u32,
    pub depth_store_action: u32,
    pub stencil_load_action: u32,
    pub stencil_store_action: u32,
    pub clear_depth: f32,
    pub clear_stencil: u32,
    pub width: u32,
    pub height: u32,
    pub layers: u32,
}

// ---------------------------------------------------------------------------
// Error reporting
// ---------------------------------------------------------------------------

thread_local! {
    static LAST_ERROR: RefCell<CString> = RefCell::new(CString::new("no error").unwrap());
}

fn set_error(msg: impl AsRef<str>) {
    let text = msg.as_ref().replace('\0', " ");
    LAST_ERROR.with(|slot| {
        *slot.borrow_mut() = CString::new(text).unwrap_or_else(|_| CString::new("error").unwrap());
    });
}

fn clear_error() {
    LAST_ERROR.with(|slot| {
        *slot.borrow_mut() = CString::new("").unwrap();
    });
}

fn write_errbuf(errbuf: *mut i8, errcap: usize, msg: &str) {
    if errbuf.is_null() || errcap == 0 {
        return;
    }
    let bytes = msg.as_bytes();
    let n = bytes.len().min(errcap - 1);
    unsafe {
        ptr::copy_nonoverlapping(bytes.as_ptr(), errbuf as *mut u8, n);
        *errbuf.add(n) = 0;
    }
}

/// Return the message for the last failed call on the calling thread.
#[no_mangle]
pub extern "C" fn navi3_last_error() -> *const i8 {
    LAST_ERROR.with(|slot| slot.borrow().as_ptr())
}

/// Set last error message (used by ObjC bridge for explicit unsupported paths).
/// # Safety
/// `msg` must be a valid NUL-terminated C string or null.
#[no_mangle]
pub unsafe extern "C" fn navi3_set_last_error(msg: *const i8) {
    if msg.is_null() { clear_error(); return; }
    if let Ok(s) = CStr::from_ptr(msg).to_str() { set_error(s); }
}

/// Release cached Vulkan objects owned by the bridge for a device. Must be
/// called after all Metal resources/queues and before `navi3_vk_device_destroy`.
///
/// # Safety
/// `vk_device` must be null or a live handle from `navi3_vk_device_create`.
#[no_mangle]
include!("ffi_device.rs");
include!("ffi_texture.rs");
include!("ffi_heap_library.rs");

// ---------------------------------------------------------------------------
// Ray tracing / mesh shader / tile shader C ABI descriptors
// (must match runtime/include/navi3_metal.h)
// ---------------------------------------------------------------------------

/// Ray tracing pipeline descriptor (VK_KHR_acceleration_structure +
/// VK_KHR_ray_tracing_pipeline).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Navi3RayTracingPipelineDesc {
    pub raygen_shader: *mut c_void,    // *mut ShaderFunction (Stage::RayGeneration)
    pub miss_shader: *mut c_void,      // *mut ShaderFunction (Stage::Miss) or null
    pub closest_hit_shader: *mut c_void, // *mut ShaderFunction (Stage::ClosestHit) or null
    pub any_hit_shader: *mut c_void,   // *mut ShaderFunction (Stage::AnyHit) or null
    pub intersection_shader: *mut c_void, // *mut ShaderFunction (Stage::Intersection) or null
    pub callable_shader: *mut c_void,  // *mut ShaderFunction (Stage::Callable) or null
    pub max_recursion_depth: u32,
    pub max_payload_size: u32,
    pub max_attribute_size: u32,
}

/// Mesh pipeline descriptor (VK_EXT_mesh_shader).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Navi3MeshPipelineDesc {
    pub object_shader: *mut c_void, // *mut ShaderFunction (Stage::Object/task) or null
    pub mesh_shader: *mut c_void,   // *mut ShaderFunction (Stage::Mesh)
    pub fragment_shader: *mut c_void, // *mut ShaderFunction (Stage::Fragment) or null
    pub max_total_threads: u32,
    pub max_mesh_output_vertices: u32,
    pub max_mesh_output_primitives: u32,
    pub local_size_x: u32,
    pub local_size_y: u32,
    pub local_size_z: u32,
}

/// Tile pipeline descriptor. Native Metal tile shaders have no Vulkan equivalent;
/// this is a compute-emulation path (kernel-stage shader executed as compute dispatch).
/// Limitations: no tile memory/imageblocks, no per-tile framebuffer attachments,
/// no programmable blending, no raster-order groups.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Navi3TilePipelineDesc {
    pub tile_shader: *mut c_void, // *mut ShaderFunction (Stage::Tile or Kernel)
    pub tile_width: u32,
    pub tile_height: u32,
    pub threadgroup_memory_length: u32,
}

/// Acceleration structure build info (VK_KHR_acceleration_structure).
/// Plain C ABI: no Vulkan lifetime-bearing structs.
#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Navi3AccelerationStructureBuildInfo {
    pub kind: u32, // 0 = BLAS triangles, 1 = TLAS instances
    pub flags: u32,
    pub vertex_count: u32,
    pub vertex_format: u32, // 0 = R32G32B32_SFLOAT
    pub vertex_offset: u64,
    pub vertex_stride: u64,
    pub vertex_buffer: *mut c_void,
    pub index_buffer: *mut c_void,
    pub index_offset: u64,
    pub index_count: u32,
    pub index_type: u32, // 0=none,1=uint16,2=uint32
    pub transform_buffer: *mut c_void,
    pub transform_offset: u64,
    pub instances_buffer: *mut c_void,
    pub instances_offset: u64,
    pub instance_count: u32,
    pub _pad0: u32,
    pub dst_as: *mut c_void,      // Navi3AccelerationStructure handle
    pub scratch_buffer: *mut c_void,
    pub scratch_offset: u64,
    pub scratch_size: u64,
}

include!("ffi_pipeline.rs");
