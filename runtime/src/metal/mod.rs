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
    shutdown_device_cache, Buffer, ComputePipeline, DepthStencilState, MetalQueue,
    RenderPipeline, Sampler, ShaderFunction, ShaderLibrary, Texture,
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
pub unsafe extern "C" fn navi3_device_cleanup(vk_device: *mut c_void) {
    if !vk_device.is_null() {
        shutdown_device_cache(vk_device as *mut VulkanDevice);
    }
}

// ---------------------------------------------------------------------------
// Queue / command buffers
// ---------------------------------------------------------------------------

/// # Safety
/// `vk_device` must be null or a live handle from `navi3_vk_device_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_queue_create(vk_device: *mut c_void) -> *mut c_void {
    if vk_device.is_null() {
        set_error("null Vulkan device");
        return ptr::null_mut();
    }
    match MetalQueue::create(vk_device as *mut VulkanDevice) {
        Ok(q) => {
            clear_error();
            Box::into_raw(q) as *mut c_void
        }
        Err(e) => {
            set_error(e);
            ptr::null_mut()
        }
    }
}

/// # Safety
/// `queue` must be null or a live handle from `navi3_queue_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_queue_destroy(queue: *mut c_void) {
    if !queue.is_null() {
        drop(Box::from_raw(queue as *mut MetalQueue));
    }
}

/// Wait for all work on a Vulkan device to complete.
///
/// # Safety
/// `vk_device` must be null or a live VulkanDevice handle.
#[no_mangle]
pub unsafe extern "C" fn navi3_device_wait_idle(vk_device: *mut c_void) -> i32 {
    if vk_device.is_null() {
        return -1;
    }
    match (*(vk_device as *mut VulkanDevice)).wait_idle() {
        Ok(()) => {
            clear_error();
            0
        }
        Err(e) => {
            set_error(e.to_string());
            -1
        }
    }
}

/// # Safety
/// `queue` must be a live handle from `navi3_queue_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmdbuf_create(queue: *mut c_void) -> *mut c_void {
    if queue.is_null() {
        set_error("null Metal queue");
        return ptr::null_mut();
    }
    match CommandBuffer::create(queue as *mut MetalQueue) {
        Ok(cb) => {
            clear_error();
            Box::into_raw(cb) as *mut c_void
        }
        Err(e) => {
            set_error(e);
            ptr::null_mut()
        }
    }
}

/// # Safety
/// `cmdbuf` must be a live handle from `navi3_cmdbuf_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmdbuf_commit(cmdbuf: *mut c_void) -> i32 {
    if cmdbuf.is_null() {
        set_error("null command buffer");
        return -1;
    }
    let cb = &mut *(cmdbuf as *mut CommandBuffer);
    match cb.commit() {
        Ok(()) => {
            clear_error();
            0
        }
        Err(e) => {
            set_error(e);
            -1
        }
    }
}

/// # Safety
/// `cmdbuf` must be null or a live handle from `navi3_cmdbuf_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmdbuf_destroy(cmdbuf: *mut c_void) {
    if !cmdbuf.is_null() {
        drop(Box::from_raw(cmdbuf as *mut CommandBuffer));
    }
}

// ---------------------------------------------------------------------------
// Buffers
// ---------------------------------------------------------------------------

/// # Safety
/// `vk_device` must be a live handle from `navi3_vk_device_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_buffer_create(
    vk_device: *mut c_void,
    length: u64,
    options: u32,
) -> *mut c_void {
    if vk_device.is_null() {
        set_error("null Vulkan device");
        return ptr::null_mut();
    }
    match Buffer::create(vk_device as *mut VulkanDevice, length, options) {
        Ok(b) => {
            clear_error();
            Box::into_raw(b) as *mut c_void
        }
        Err(e) => {
            set_error(e);
            ptr::null_mut()
        }
    }
}

/// # Safety
/// `buffer` must be null or a live handle from `navi3_buffer_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_buffer_destroy(buffer: *mut c_void) {
    if !buffer.is_null() {
        drop(Box::from_raw(buffer as *mut Buffer));
    }
}

/// # Safety
/// `buffer` must be null or a live handle from `navi3_buffer_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_buffer_contents(buffer: *mut c_void) -> *mut c_void {
    if buffer.is_null() {
        return ptr::null_mut();
    }
    let b = &*(buffer as *mut Buffer);
    if b.mapped.is_null() {
        set_error("buffer has no host-visible mapping");
        return ptr::null_mut();
    }
    b.mapped
}

/// # Safety
/// `buffer` must be null or a live handle from `navi3_buffer_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_buffer_length(buffer: *mut c_void) -> u64 {
    if buffer.is_null() {
        return 0;
    }
    (*(buffer as *mut Buffer)).size
}

/// # Safety
/// `buffer` must be null or a live handle from `navi3_buffer_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_buffer_host_visible(buffer: *mut c_void) -> u32 {
    if buffer.is_null() {
        return 0;
    }
    (*(buffer as *mut Buffer)).host_visible as u32
}

// ---------------------------------------------------------------------------
// Textures
// ---------------------------------------------------------------------------

/// # Safety
/// `vk_device` must be a live handle and `desc` must point to a readable desc.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_create(
    vk_device: *mut c_void,
    desc: *const Navi3TextureDesc,
) -> *mut c_void {
    if vk_device.is_null() || desc.is_null() {
        set_error("null Vulkan device or texture descriptor");
        return ptr::null_mut();
    }
    match Texture::create(vk_device as *mut VulkanDevice, &*desc) {
        Ok(t) => {
            clear_error();
            Box::into_raw(t) as *mut c_void
        }
        Err(e) => {
            set_error(e);
            ptr::null_mut()
        }
    }
}

/// Create a texture backed by an IOSurface for zero-copy presentation.
///
/// Returns null when IOSurface import is unavailable; caller should fall back to
/// a regular texture + CPU readback.
///
/// # Safety
/// `vk_device` must be a live handle, `desc` must be readable, and `iosurface`
/// must be a valid IOSurfaceRef.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_create_from_iosurface(
    vk_device: *mut c_void,
    desc: *const Navi3TextureDesc,
    iosurface: *mut c_void,
    plane: u32,
) -> *mut c_void {
    if vk_device.is_null() || desc.is_null() || iosurface.is_null() {
        set_error("null Vulkan device, texture descriptor, or IOSurface");
        return ptr::null_mut();
    }
    match Texture::create_from_iosurface(vk_device as *mut VulkanDevice, &*desc, iosurface, plane) {
        Ok(t) => {
            clear_error();
            Box::into_raw(t) as *mut c_void
        }
        Err(e) => {
            // Not fatal for callers that can fall back to CPU readback.
            set_error(e);
            ptr::null_mut()
        }
    }
}

/// Returns 1 when the texture image is imported from an IOSurface (zero-copy).
///
/// # Safety
/// `texture` must be null or a live handle from `navi3_texture_create*`.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_is_iosurface_backed(texture: *mut c_void) -> u32 {
    if texture.is_null() {
        return 0;
    }
    (*(texture as *mut Texture)).iosurface_backed as u32
}

/// # Safety
/// `texture` must be null or a live handle from `navi3_texture_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_destroy(texture: *mut c_void) {
    if !texture.is_null() {
        drop(Box::from_raw(texture as *mut Texture));
    }
}

/// # Safety
/// `texture` must be a live handle from `navi3_texture_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_create_view(
    texture: *mut c_void,
    pixel_format: u32,
    texture_type: u32,
    base_mip: u32,
    mip_count: u32,
    base_layer: u32,
    layer_count: u32,
    swizzle_r: u32,
    swizzle_g: u32,
    swizzle_b: u32,
    swizzle_a: u32,
) -> *mut c_void {
    if texture.is_null() {
        set_error("null texture");
        return ptr::null_mut();
    }
    let parent = &mut *(texture as *mut Texture);
    match Texture::create_view(
        parent,
        pixel_format,
        texture_type,
        base_mip,
        mip_count,
        base_layer,
        layer_count,
        [swizzle_r, swizzle_g, swizzle_b, swizzle_a],
    ) {
        Ok(t) => {
            clear_error();
            Box::into_raw(t) as *mut c_void
        }
        Err(e) => {
            set_error(e);
            ptr::null_mut()
        }
    }
}

/// # Safety
/// `texture` must be null or a live handle from `navi3_texture_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_format(texture: *mut c_void) -> u32 {
    if texture.is_null() {
        return 0;
    }
    (*(texture as *mut Texture)).mtl_format
}

/// # Safety
/// `texture` must be null or a live handle from `navi3_texture_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_width(texture: *mut c_void) -> u32 {
    if texture.is_null() {
        return 0;
    }
    (*(texture as *mut Texture)).extent.width
}

/// # Safety
/// `texture` must be null or a live handle from `navi3_texture_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_height(texture: *mut c_void) -> u32 {
    if texture.is_null() {
        return 0;
    }
    (*(texture as *mut Texture)).extent.height
}

/// # Safety
/// `texture` must be null or a live handle from `navi3_texture_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_depth(texture: *mut c_void) -> u32 {
    if texture.is_null() {
        return 0;
    }
    (*(texture as *mut Texture)).extent.depth
}

/// # Safety
/// `texture` must be null or a live handle from `navi3_texture_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_mip_count(texture: *mut c_void) -> u32 {
    if texture.is_null() {
        return 0;
    }
    (*(texture as *mut Texture)).mip_levels
}

/// # Safety
/// `texture` must be null or a live handle from `navi3_texture_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_array_length(texture: *mut c_void) -> u32 {
    if texture.is_null() {
        return 0;
    }
    (*(texture as *mut Texture)).array_layers
}

/// # Safety
/// `texture` must be null or a live handle from `navi3_texture_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_sample_count(texture: *mut c_void) -> u32 {
    if texture.is_null() {
        return 0;
    }
    (*(texture as *mut Texture)).samples.as_raw()
}

fn region_total_bytes(
    format: u32,
    height: u32,
    depth: u32,
    bytes_per_row: u64,
    bytes_per_image: u64,
) -> Result<u64, String> {
    if height == 0 || depth == 0 {
        return Ok(0);
    }
    let _ = format;
    if depth > 1 || bytes_per_image != 0 {
        bytes_per_image
            .checked_mul(depth as u64)
            .ok_or_else(|| "texture region size overflow".to_string())
    } else {
        bytes_per_row
            .checked_mul(height as u64)
            .ok_or_else(|| "texture region size overflow".to_string())
    }
}

/// # Safety
/// Pointers must be valid for the given sizes.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_replace_region(
    vk_device: *mut c_void,
    texture: *mut c_void,
    x: u32,
    y: u32,
    z: u32,
    width: u32,
    height: u32,
    depth: u32,
    mip_level: u32,
    slice: u32,
    bytes: *const c_void,
    bytes_per_row: u64,
    bytes_per_image: u64,
) -> i32 {
    if texture.is_null() || bytes.is_null() {
        set_error("null texture or source bytes");
        return -1;
    }
    let tex = &mut *(texture as *mut Texture);
    if !vk_device.is_null() && tex.device != vk_device as *mut VulkanDevice {
        set_error("texture belongs to a different Vulkan device");
        return -1;
    }
    let total = match region_total_bytes(tex.mtl_format, height, depth, bytes_per_row, bytes_per_image) {
        Ok(t) => t,
        Err(e) => {
            set_error(e);
            return -1;
        }
    };
    let src = std::slice::from_raw_parts(bytes as *const u8, total as usize);
    match tex.replace_region(
        x,
        y,
        z,
        width,
        height,
        depth,
        mip_level,
        slice,
        src,
        bytes_per_row,
        bytes_per_image,
    ) {
        Ok(()) => {
            clear_error();
            0
        }
        Err(e) => {
            set_error(e);
            -1
        }
    }
}

/// # Safety
/// Pointers must be valid for the given sizes.
#[no_mangle]
pub unsafe extern "C" fn navi3_texture_get_bytes(
    vk_device: *mut c_void,
    texture: *mut c_void,
    x: u32,
    y: u32,
    z: u32,
    width: u32,
    height: u32,
    depth: u32,
    mip_level: u32,
    slice: u32,
    out: *mut c_void,
    bytes_per_row: u64,
    bytes_per_image: u64,
) -> i32 {
    if texture.is_null() || out.is_null() {
        set_error("null texture or destination buffer");
        return -1;
    }
    let tex = &mut *(texture as *mut Texture);
    if !vk_device.is_null() && tex.device != vk_device as *mut VulkanDevice {
        set_error("texture belongs to a different Vulkan device");
        return -1;
    }
    let total = match region_total_bytes(tex.mtl_format, height, depth, bytes_per_row, bytes_per_image) {
        Ok(t) => t,
        Err(e) => {
            set_error(e);
            return -1;
        }
    };
    let dst = std::slice::from_raw_parts_mut(out as *mut u8, total as usize);
    match tex.get_bytes(
        x,
        y,
        z,
        width,
        height,
        depth,
        mip_level,
        slice,
        dst,
        bytes_per_row,
        bytes_per_image,
    ) {
        Ok(()) => {
            clear_error();
            0
        }
        Err(e) => {
            set_error(e);
            -1
        }
    }
}

// ---------------------------------------------------------------------------
// Samplers
// ---------------------------------------------------------------------------

/// # Safety
/// `vk_device` must be a live handle and `desc` readable.
#[no_mangle]
pub unsafe extern "C" fn navi3_sampler_create(
    vk_device: *mut c_void,
    desc: *const Navi3SamplerDesc,
) -> *mut c_void {
    if vk_device.is_null() || desc.is_null() {
        set_error("null Vulkan device or sampler descriptor");
        return ptr::null_mut();
    }
    match Sampler::create(vk_device as *mut VulkanDevice, &*desc) {
        Ok(s) => {
            clear_error();
            Box::into_raw(s) as *mut c_void
        }
        Err(e) => {
            set_error(e);
            ptr::null_mut()
        }
    }
}

/// # Safety
/// `sampler` must be null or a live handle from `navi3_sampler_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_sampler_destroy(sampler: *mut c_void) {
    if !sampler.is_null() {
        drop(Box::from_raw(sampler as *mut Sampler));
    }
}

// ---------------------------------------------------------------------------
// Depth/stencil state
// ---------------------------------------------------------------------------

/// # Safety
/// `vk_device` must be a live handle and `desc` readable.
#[no_mangle]
pub unsafe extern "C" fn navi3_depth_stencil_create(
    vk_device: *mut c_void,
    desc: *const Navi3DepthStencilDesc,
) -> *mut c_void {
    if vk_device.is_null() || desc.is_null() {
        set_error("null Vulkan device or depth/stencil descriptor");
        return ptr::null_mut();
    }
    match DepthStencilState::create(vk_device as *mut VulkanDevice, &*desc) {
        Ok(s) => {
            clear_error();
            Box::into_raw(s) as *mut c_void
        }
        Err(e) => {
            set_error(e);
            ptr::null_mut()
        }
    }
}

/// # Safety
/// `state` must be null or a live handle from `navi3_depth_stencil_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_depth_stencil_destroy(state: *mut c_void) {
    if !state.is_null() {
        drop(Box::from_raw(state as *mut DepthStencilState));
    }
}

// ---------------------------------------------------------------------------
// Heap / residency (real Vulkan memory-backed heap + residency set)
// ---------------------------------------------------------------------------

pub struct MetalHeap {
    pub device: *mut VulkanDevice,
    pub memory: vk::DeviceMemory,
    pub size: u64,
    pub used: std::sync::atomic::AtomicU64,
    pub storage_mode: u32,
}

pub struct MetalResidencySet {
    pub device: *mut VulkanDevice,
    pub allocations: Vec<*mut c_void>,
    pub committed: bool,
}

unsafe fn find_memory_type_local(dev: &VulkanDevice, type_bits: u32, props: vk::MemoryPropertyFlags) -> Result<u32, String> {
    let mem = dev.memory_properties();
    for i in 0..mem.memory_type_count {
        let mt = mem.memory_types[i as usize];
        if (type_bits & (1u32 << i)) != 0 && mt.property_flags.contains(props) {
            return Ok(i);
        }
    }
    // fallback: any matching type
    for i in 0..mem.memory_type_count {
        if (type_bits & (1u32 << i)) != 0 { return Ok(i); }
    }
    Err("no compatible Vulkan memory type for heap".into())
}

#[no_mangle]
pub unsafe extern "C" fn navi3_heap_create(device: *mut c_void, size: u64, storage_mode: u32) -> *mut c_void {
    if device.is_null() { set_error("navi3_heap_create: null device"); return ptr::null_mut(); }
    let dev = &*(device as *mut VulkanDevice);
    let size = size.max(4096);
    let props = match storage_mode {
        2 => vk::MemoryPropertyFlags::DEVICE_LOCAL, // private
        _ => vk::MemoryPropertyFlags::HOST_VISIBLE | vk::MemoryPropertyFlags::HOST_COHERENT,
    };
    // Allocate a raw memory block (heap backing). Buffers/textures suballocated from this heap
    // bind this memory; residency is tracked by keeping this allocation alive.
    let mem_type = match find_memory_type_local(dev, u32::MAX, props) {
        Ok(t) => t,
        Err(e) => { set_error(&e); return ptr::null_mut(); }
    };
    let info = vk::MemoryAllocateInfo::default().allocation_size(size).memory_type_index(mem_type);
    let memory = match dev.device().allocate_memory(&info, None) {
        Ok(m) => m,
        Err(e) => { set_error(&format!("navi3_heap_create: vkAllocateMemory failed: {e:?}")); return ptr::null_mut(); }
    };
    clear_error();
    Box::into_raw(Box::new(MetalHeap { device: device as *mut VulkanDevice, memory, size, used: std::sync::atomic::AtomicU64::new(0), storage_mode })) as *mut c_void
}

#[no_mangle]
pub unsafe extern "C" fn navi3_heap_destroy(heap: *mut c_void) {
    if heap.is_null() { return; }
    let h = Box::from_raw(heap as *mut MetalHeap);
    let dev = &*h.device;
    if h.memory != vk::DeviceMemory::null() {
        dev.device().free_memory(h.memory, None);
    }
}

#[no_mangle]
pub unsafe extern "C" fn navi3_heap_size(heap: *mut c_void) -> u64 {
    if heap.is_null() { return 0; }
    (&*(heap as *mut MetalHeap)).size
}

#[no_mangle]
pub unsafe extern "C" fn navi3_heap_used(heap: *mut c_void) -> u64 {
    if heap.is_null() { return 0; }
    (&*(heap as *mut MetalHeap)).used.load(std::sync::atomic::Ordering::Relaxed)
}

/// Suballocate from heap (linear). Returns offset or u64::MAX on failure.
#[no_mangle]
pub unsafe extern "C" fn navi3_heap_alloc(heap: *mut c_void, size: u64, align: u64) -> u64 {
    if heap.is_null() { return u64::MAX; }
    let h = &*(heap as *mut MetalHeap);
    let align = align.max(1);
    loop {
        let used = h.used.load(std::sync::atomic::Ordering::Relaxed);
        let aligned = (used + align - 1) / align * align;
        let new_used = match aligned.checked_add(size) { Some(v) => v, None => return u64::MAX };
        if new_used > h.size { return u64::MAX; }
        if h.used.compare_exchange(used, new_used, std::sync::atomic::Ordering::SeqCst, std::sync::atomic::Ordering::Relaxed).is_ok() {
            return aligned;
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_create(device: *mut c_void) -> *mut c_void {
    if device.is_null() { return ptr::null_mut(); }
    Box::into_raw(Box::new(MetalResidencySet { device: device as *mut VulkanDevice, allocations: Vec::new(), committed: false })) as *mut c_void
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_destroy(set: *mut c_void) {
    if set.is_null() { return; }
    drop(Box::from_raw(set as *mut MetalResidencySet));
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_add(set: *mut c_void, allocation: *mut c_void) {
    if set.is_null() || allocation.is_null() { return; }
    let s = &mut *(set as *mut MetalResidencySet);
    if !s.allocations.contains(&allocation) { s.allocations.push(allocation); }
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_remove(set: *mut c_void, allocation: *mut c_void) {
    if set.is_null() || allocation.is_null() { return; }
    let s = &mut *(set as *mut MetalResidencySet);
    s.allocations.retain(|&p| p != allocation);
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_commit(set: *mut c_void) {
    if set.is_null() { return; }
    let s = &mut *(set as *mut MetalResidencySet);
    // Real residency action for this backend: ensure device memory is alive and touched.
    // Vulkan allocations are already bound; commit makes the set "resident" by pinning
    // tracked handles and issuing an idle barrier to guarantee memory is reachable by GPU.
    s.committed = true;
    if !s.device.is_null() {
        let dev = &*s.device;
        let _ = dev.wait_idle(); // ensure prior uploads/allocations are visible; residency is pinned by handle ownership
    }
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_request(set: *mut c_void) {
    if set.is_null() { return; }
    let s = &mut *(set as *mut MetalResidencySet);
    s.committed = true;
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_end(set: *mut c_void) {
    if set.is_null() { return; }
    let s = &mut *(set as *mut MetalResidencySet);
    s.committed = false;
}

// ---------------------------------------------------------------------------
// Shader libraries / functions
// ---------------------------------------------------------------------------

/// # Safety
/// `source` must be readable for `length` bytes when non-null.
#[no_mangle]
pub unsafe extern "C" fn navi3_library_compile(
    source: *const std::ffi::c_char,
    length: usize,
    errbuf: *mut std::ffi::c_char,
    errcap: usize,
) -> *mut c_void {
    write_errbuf(errbuf, errcap, "");
    if source.is_null() {
        let msg = "null shader source";
        set_error(msg);
        write_errbuf(errbuf, errcap, msg);
        return ptr::null_mut();
    }
    let bytes = std::slice::from_raw_parts(source as *const u8, length);
    let text = match std::str::from_utf8(bytes) {
        Ok(t) => t,
        Err(e) => {
            let msg = format!("shader source is not valid UTF-8: {e}");
            set_error(&msg);
            write_errbuf(errbuf, errcap, &msg);
            return ptr::null_mut();
        }
    };
    match ShaderLibrary::compile(text) {
        Ok(lib) => {
            clear_error();
            Box::into_raw(lib) as *mut c_void
        }
        Err(e) => {
            set_error(&e);
            write_errbuf(errbuf, errcap, &e);
            ptr::null_mut()
        }
    }
}

fn parse_n3spv(data: &[u8]) -> Result<(u32, String, Vec<u8>), String> {
    // N3SPV1: "N3SPV1" + u32 stage + u32 name_len + name + u32 spv_bytes + spv
    const MAGIC: &[u8; 6] = b"N3SPV1";
    if data.len() < 18 || &data[..6] != MAGIC { return Err("not an N3SPV1 container".into()); }
    let mut off = 6usize;
    let rd_u32 = |d: &[u8], o: &mut usize| -> Result<u32, String> {
        if *o + 4 > d.len() { return Err("truncated N3SPV1 container".into()); }
        let mut b = [0u8; 4]; b.copy_from_slice(&d[*o..*o+4]); *o += 4; Ok(u32::from_le_bytes(b))
    };
    let stage = rd_u32(data, &mut off)?;
    let name_len = rd_u32(data, &mut off)? as usize;
    if off + name_len > data.len() { return Err("truncated N3SPV1 name".into()); }
    let name = std::str::from_utf8(&data[off..off+name_len]).map_err(|e| format!("invalid N3SPV1 name: {e}"))?.to_string();
    off += name_len;
    let spv_len = rd_u32(data, &mut off)? as usize;
    if off + spv_len > data.len() || spv_len % 4 != 0 { return Err("truncated/invalid N3SPV1 SPIR-V payload".into()); }
    Ok((stage, if name.is_empty() { "main0".into() } else { name }, data[off..off+spv_len].to_vec()))
}

fn scan_embedded_bitcode(data: &[u8]) -> Vec<&[u8]> {
    let mut out = Vec::new();
    let mut i = 0usize;
    while i + 4 <= data.len() {
        let is_bc = data[i] == 0x42 && data[i+1] == 0x43 && data[i+2] == 0xC0 && data[i+3] == 0xDE;
        let is_wrap = data[i] == 0xDE && data[i+1] == 0xC0 && data[i+2] == 0x17 && data[i+3] == 0x0B;
        if is_bc || is_wrap {
            out.push(&data[i..]);
            // Skip ahead by 4; also avoid pathological duplicates by preferring 4-byte aligned hits.
            i += 4;
            continue;
        }
        i += 1;
    }
    out
}

fn try_compile_bitcode_blob(blob: &[u8]) -> Result<Box<ShaderLibrary>, String> {
    let scratch = std::env::temp_dir().join(format!("navi3_metallib_{}", std::process::id()));
    let _ = std::fs::create_dir_all(&scratch);
    let mut last_err = String::new();
    for stage in ["kernel", "vertex", "fragment"] {
        match crate::shader::compile(blob, stage, &scratch) {
            Ok(spv) => {
                let name = "main0".to_string();
                let stage_code = match stage { "vertex" => 0u32, "fragment" => 1u32, _ => 2u32 };
                let func = ShaderFunction::from_spirv(name.clone(), stage_code, spv)?;
                let mut by_name = std::collections::HashMap::new();
                by_name.insert(name, 0usize);
                return Ok(Box::new(ShaderLibrary { functions: vec![Box::new(func)], by_name }));
            }
            Err(e) => { last_err = format!("stage={stage}: {e:?}"); }
        }
    }
    Err(format!("embedded LLVM bitcode/AIR could not be compiled by Navi3 shader translator ({last_err})"))
}

fn fat_macho_slices(data: &[u8]) -> Vec<&[u8]> {
    if data.len() < 8 { return Vec::new(); }
    let magic = u32::from_be_bytes([data[0], data[1], data[2], data[3]]);
    let (is_fat, is_64) = match magic {
        0xCAFEBABE | 0xBEBAFECA => (true, false),
        0xCAFEBABF | 0xBFBAFECA => (true, true),
        _ => (false, false),
    };
    if !is_fat { return Vec::new(); }
    let nfat = u32::from_be_bytes([data[4], data[5], data[6], data[7]]) as usize;
    let mut out = Vec::new();
    if is_64 {
        let rec = 32usize;
        for i in 0..nfat {
            let off = 8 + i * rec;
            if off + rec > data.len() { break; }
            let offset = u64::from_be_bytes(data[off+8..off+16].try_into().unwrap()) as usize;
            let size = u64::from_be_bytes(data[off+16..off+24].try_into().unwrap()) as usize;
            if offset + size <= data.len() && size > 0 { out.push(&data[offset..offset+size]); }
        }
    } else {
        let rec = 20usize;
        for i in 0..nfat {
            let off = 8 + i * rec;
            if off + rec > data.len() { break; }
            let offset = u32::from_be_bytes(data[off+8..off+12].try_into().unwrap()) as usize;
            let size = u32::from_be_bytes(data[off+12..off+16].try_into().unwrap()) as usize;
            if offset + size <= data.len() && size > 0 { out.push(&data[offset..offset+size]); }
        }
    }
    out
}

fn try_load_apple_metallib(data: &[u8]) -> Result<Box<ShaderLibrary>, String> {
    let is_mtlb = data.len() >= 4 && &data[0..4] == b"MTLB";
    let magic = if data.len() >= 4 { u32::from_le_bytes([data[0],data[1],data[2],data[3]]) } else { 0 };
    let magic_be = if data.len() >= 4 { u32::from_be_bytes([data[0],data[1],data[2],data[3]]) } else { 0 };
    let is_macho = matches!(magic, 0xFEEDFACF | 0xFEEDFACE | 0xCEFAEDFE | 0xCEFAEDFE)
        || matches!(magic_be, 0xFEEDFACF | 0xFEEDFACE | 0xCAFEBABE | 0xBEBAFECA | 0xCAFEBABF | 0xBFBAFECA);
    if !is_mtlb && !is_macho { return Err("not an Apple metallib/Mach-O container".into()); }

    // For fat/universal Mach-O, scan each slice as well as the whole file.
    let mut candidates: Vec<&[u8]> = Vec::new();
    candidates.push(data);
    candidates.extend(fat_macho_slices(data));

    let mut last_err = String::new();
    let mut blob_count = 0usize;
    for cand in candidates {
        let blobs = scan_embedded_bitcode(cand);
        blob_count += blobs.len();
        for blob in blobs {
            match try_compile_bitcode_blob(blob) {
                Ok(lib) => return Ok(lib),
                Err(e) => last_err = e,
            }
        }
    }
    let kind = if is_mtlb { "Apple metallib (MTLB)" } else { "Mach-O/fat metallib" };
    Err(format!(
        "{kind} container detected ({} bytes) but no compilable embedded LLVM AIR bitcode blob was found (scanned {} bitcode candidate(s)). \
Supported by this backend: N3MSL UTF-8 source containers, N3SPV1 SPIR-V containers, raw LLVM bitcode/wrapper (AIR, requires llvm-dis+spirv-val), \
and Apple metallib containers only when they embed compilable LLVM AIR bitcode. \
Extraction is best-effort (no full Mach-O section parser / no native Apple AIR bytecode translator). Last error: {}",
        data.len(),
        blob_count,
        if last_err.is_empty() { "no LLVM bitcode magic (BC 0xC0DE / wrapper 0x0B17C0DE) found".into() } else { last_err }
    ))
}

/// Load a binary shader library from a supported container.
/// Supported: N3MSL (UTF-8 MSL source), N3SPV1 (single-function SPIR-V), UTF-8 MSL source,
/// LLVM bitcode/wrapper containing AIR (llvm-dis + Navi3 AIR translator), and Apple
/// metallib/Mach-O containers with embedded LLVM AIR bitcode (best-effort extraction).
///
/// # Safety
/// `data` must be readable for `length` bytes.
#[no_mangle]
pub unsafe extern "C" fn navi3_library_load_binary(
    data: *const u8,
    length: usize,
    errbuf: *mut std::ffi::c_char,
    errcap: usize,
) -> *mut c_void {
    write_errbuf(errbuf, errcap, "");
    if data.is_null() || length == 0 {
        let msg = "null or empty library data";
        set_error(msg); write_errbuf(errbuf, errcap, msg); return ptr::null_mut();
    }
    let bytes = std::slice::from_raw_parts(data, length);

    if bytes.len() > 9 && &bytes[..5] == b"N3MSL" {
        let mut sl = [0u8; 4]; sl.copy_from_slice(&bytes[5..9]);
        let slen = u32::from_le_bytes(sl) as usize;
        if 9 + slen <= bytes.len() {
            if let Ok(text) = std::str::from_utf8(&bytes[9..9+slen]) {
                return match ShaderLibrary::compile(text) {
                    Ok(lib) => { clear_error(); Box::into_raw(lib) as *mut c_void }
                    Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
                };
            }
        }
        let msg = "invalid N3MSL container"; set_error(msg); write_errbuf(errbuf, errcap, msg); return ptr::null_mut();
    }

    if bytes.len() >= 6 && &bytes[..6] == b"N3SPV1" {
        return match parse_n3spv(bytes) {
            Ok((stage, name, spv)) => match ShaderFunction::from_spirv(name.clone(), stage, spv) {
                Ok(func) => {
                    let mut by_name = std::collections::HashMap::new();
                    by_name.insert(name, 0usize);
                    clear_error();
                    Box::into_raw(Box::new(ShaderLibrary { functions: vec![Box::new(func)], by_name })) as *mut c_void
                }
                Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
            },
            Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
        };
    }

    if let Ok(text) = std::str::from_utf8(bytes) {
        let looks_like_msl = text.contains("vertex ") || text.contains("fragment ") || text.contains("kernel ") || text.contains("#include") || text.contains("using namespace metal");
        if looks_like_msl {
            return match ShaderLibrary::compile(text) {
                Ok(lib) => { clear_error(); Box::into_raw(lib) as *mut c_void }
                Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
            };
        }
    }

    let is_bc = bytes.len() >= 4 && bytes[0] == 0x42 && bytes[1] == 0x43 && bytes[2] == 0xC0 && bytes[3] == 0xDE;
    let is_wrap = bytes.len() >= 4 && bytes[0] == 0xDE && bytes[1] == 0xC0 && bytes[2] == 0x17 && bytes[3] == 0x0B;
    if is_bc || is_wrap {
        return match try_compile_bitcode_blob(bytes) {
            Ok(lib) => { clear_error(); Box::into_raw(lib) as *mut c_void }
            Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
        };
    }

    let is_mtlb = bytes.len() >= 4 && &bytes[0..4] == b"MTLB";
    let is_macho = bytes.len() >= 4 && (
        u32::from_le_bytes([bytes[0],bytes[1],bytes[2],bytes[3]]) == 0xFEEDFACF ||
        u32::from_le_bytes([bytes[0],bytes[1],bytes[2],bytes[3]]) == 0xFEEDFACE ||
        u32::from_be_bytes([bytes[0],bytes[1],bytes[2],bytes[3]]) == 0xFEEDFACF ||
        u32::from_be_bytes([bytes[0],bytes[1],bytes[2],bytes[3]]) == 0xFEEDFACE ||
        u32::from_le_bytes([bytes[0],bytes[1],bytes[2],bytes[3]]) == 0xCAFEBABE ||
        u32::from_be_bytes([bytes[0],bytes[1],bytes[2],bytes[3]]) == 0xCAFEBABE
    );
    if is_mtlb || is_macho {
        return match try_load_apple_metallib(bytes) {
            Ok(lib) => { clear_error(); Box::into_raw(lib) as *mut c_void }
            Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
        };
    }

    let msg = format!(
        "unsupported shader library binary format ({} bytes). Supported: N3MSL source container, N3SPV1 SPIR-V container, UTF-8 MSL source, LLVM bitcode/wrapper (AIR), Apple metallib/Mach-O with embedded LLVM AIR bitcode.",
        bytes.len()
    );
    set_error(&msg); write_errbuf(errbuf, errcap, &msg); ptr::null_mut()
}

/// # Safety
/// `library` must be null or a live handle from `navi3_library_compile`.
#[no_mangle]
pub unsafe extern "C" fn navi3_library_destroy(library: *mut c_void) {
    if !library.is_null() {
        drop(Box::from_raw(library as *mut ShaderLibrary));
    }
}

/// # Safety
/// `library` must be null or a live handle from `navi3_library_compile`.
#[no_mangle]
pub unsafe extern "C" fn navi3_library_function_count(library: *mut c_void) -> u32 {
    if library.is_null() {
        return 0;
    }
    (*(library as *mut ShaderLibrary)).functions.len() as u32
}

/// # Safety
/// `library` must be a live handle from `navi3_library_compile`.
#[no_mangle]
pub unsafe extern "C" fn navi3_library_function_at(
    library: *mut c_void,
    index: u32,
) -> *mut c_void {
    if library.is_null() {
        return ptr::null_mut();
    }
    let lib = &mut *(library as *mut ShaderLibrary);
    match lib.functions.get_mut(index as usize) {
        Some(f) => (&mut **f) as *mut ShaderFunction as *mut c_void,
        None => ptr::null_mut(),
    }
}

/// # Safety
/// `library` must be a live handle and `name` a NUL-terminated string.
#[no_mangle]
pub unsafe extern "C" fn navi3_library_function_named(
    library: *mut c_void,
    name: *const std::ffi::c_char,
) -> *mut c_void {
    if library.is_null() || name.is_null() {
        return ptr::null_mut();
    }
    let lib = &mut *(library as *mut ShaderLibrary);
    let search = match CStr::from_ptr(name).to_str() {
        Ok(s) => s,
        Err(_) => return ptr::null_mut(),
    };
    match lib.by_name.get(search) {
        Some(&idx) => (&mut *lib.functions[idx]) as *mut ShaderFunction as *mut c_void,
        None => ptr::null_mut(),
    }
}

/// # Safety
/// `function` must be null or a pointer from a live library.
#[no_mangle]
pub unsafe extern "C" fn navi3_function_name(function: *mut c_void) -> *const std::ffi::c_char {
    if function.is_null() {
        return ptr::null();
    }
    let f = &*(function as *const ShaderFunction);
    f.name_c.as_ptr()
}

/// # Safety
/// `function` must be null or a pointer from a live library.
#[no_mangle]
pub unsafe extern "C" fn navi3_function_stage(function: *mut c_void) -> u32 {
    if function.is_null() {
        return u32::MAX;
    }
    (*(function as *const ShaderFunction)).stage_code()
}

/// # Safety
/// `function` must be null or a pointer from a live library.
#[no_mangle]
pub unsafe extern "C" fn navi3_function_binding_count(function: *mut c_void) -> u32 {
    if function.is_null() {
        return 0;
    }
    (*(function as *const ShaderFunction)).compiled.bindings.len() as u32
}

// ---------------------------------------------------------------------------
// Pipelines
// ---------------------------------------------------------------------------

/// # Safety
/// `vk_device` must be a live handle and `desc` readable.
#[no_mangle]
pub unsafe extern "C" fn navi3_render_pipeline_create(
    vk_device: *mut c_void,
    desc: *const Navi3RenderPipelineDesc,
    errbuf: *mut std::ffi::c_char,
    errcap: usize,
) -> *mut c_void {
    write_errbuf(errbuf, errcap, "");
    if vk_device.is_null() || desc.is_null() {
        let msg = "null Vulkan device or pipeline descriptor";
        set_error(msg);
        write_errbuf(errbuf, errcap, msg);
        return ptr::null_mut();
    }
    match RenderPipeline::create(vk_device as *mut VulkanDevice, &*desc) {
        Ok(p) => {
            clear_error();
            Box::into_raw(p) as *mut c_void
        }
        Err(e) => {
            set_error(&e);
            write_errbuf(errbuf, errcap, &e);
            ptr::null_mut()
        }
    }
}

/// # Safety
/// `pipeline` must be null or a live handle from `navi3_render_pipeline_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_render_pipeline_destroy(pipeline: *mut c_void) {
    if !pipeline.is_null() {
        drop(Box::from_raw(pipeline as *mut RenderPipeline));
    }
}

/// # Safety
/// `vk_device` must be a live handle and `function` from a live library.
#[no_mangle]
pub unsafe extern "C" fn navi3_compute_pipeline_create(
    vk_device: *mut c_void,
    function: *mut c_void,
    errbuf: *mut std::ffi::c_char,
    errcap: usize,
) -> *mut c_void {
    write_errbuf(errbuf, errcap, "");
    if vk_device.is_null() || function.is_null() {
        let msg = "null Vulkan device or compute function";
        set_error(msg);
        write_errbuf(errbuf, errcap, msg);
        return ptr::null_mut();
    }
    let f = &*(function as *const ShaderFunction);
    match ComputePipeline::create(vk_device as *mut VulkanDevice, f) {
        Ok(p) => {
            clear_error();
            Box::into_raw(p) as *mut c_void
        }
        Err(e) => {
            set_error(&e);
            write_errbuf(errbuf, errcap, &e);
            ptr::null_mut()
        }
    }
}

/// # Safety
/// `pipeline` must be null or a live handle from `navi3_compute_pipeline_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_compute_pipeline_destroy(pipeline: *mut c_void) {
    if !pipeline.is_null() {
        drop(Box::from_raw(pipeline as *mut ComputePipeline));
    }
}

/// # Safety
/// `pipeline` must be a live handle and `out_size` must hold 3 u32s.
#[no_mangle]
pub unsafe extern "C" fn navi3_compute_pipeline_workgroup_size(
    pipeline: *mut c_void,
    out_size: *mut u32,
) {
    if pipeline.is_null() || out_size.is_null() {
        return;
    }
    let p = &*(pipeline as *const ComputePipeline);
    *out_size = p.workgroup_size[0];
    *out_size.add(1) = p.workgroup_size[1];
    *out_size.add(2) = p.workgroup_size[2];
}

/// # Safety
/// `pipeline` must be null or a live handle from `navi3_compute_pipeline_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_compute_pipeline_max_threads(pipeline: *mut c_void) -> u32 {
    if pipeline.is_null() {
        return 0;
    }
    let p = &*(pipeline as *const ComputePipeline);
    p.workgroup_size[0]
        .saturating_mul(p.workgroup_size[1])
        .saturating_mul(p.workgroup_size[2])
}

// ---------------------------------------------------------------------------
// Command recording helpers
// ---------------------------------------------------------------------------

unsafe fn cmd_slot<'a>(cmdbuf: *mut c_void) -> Option<&'a mut CommandBuffer> {
    if cmdbuf.is_null() {
        set_error("null command buffer");
        return None;
    }
    Some(&mut *(cmdbuf as *mut CommandBuffer))
}

unsafe fn require_state(cb: &mut CommandBuffer, state: EncodingState, what: &str) -> bool {
    if cb.state != state {
        let msg = format!("{what} requires an active matching command encoder");
        cb.set_error(msg.clone());
        set_error(msg);
        return false;
    }
    true
}

unsafe fn begin_encoder(cb: &mut CommandBuffer, state: EncodingState, cmd: Command) -> bool {
    if cb.state != EncodingState::None {
        let msg = "an encoder is already active; call endEncoding first".to_string();
        cb.set_error(msg.clone());
        set_error(msg);
        return false;
    }
    cb.push(cmd);
    cb.state = state;
    true
}

/// # Safety
/// `cmdbuf` must be a live command buffer and `desc` readable.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_begin_render_pass(
    cmdbuf: *mut c_void,
    desc: *const Navi3RenderPassDesc,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if desc.is_null() {
        let msg = "null render pass descriptor";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    let state = match render_pass_from_c(&*desc) {
        Ok(s) => s,
        Err(e) => {
            cb.set_error(e.clone());
            set_error(e);
            return;
        }
    };
    begin_encoder(cb, EncodingState::Render, Command::BeginRender(state));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_end_encoding(cmdbuf: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    cb.finish_encoding();
}

/// # Safety
/// `cmdbuf` must be a live command buffer and `pipeline` a render pipeline handle.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_render_pipeline(
    cmdbuf: *mut c_void,
    pipeline: *mut c_void,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setRenderPipelineState") {
        return;
    }
    if pipeline.is_null() {
        let msg = "null render pipeline";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    cb.push(Command::SetRenderPipeline(pipeline as *mut RenderPipeline));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_depth_stencil(
    cmdbuf: *mut c_void,
    state: *mut c_void,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setDepthStencilState") {
        return;
    }
    cb.push(Command::SetDepthStencil(state as *mut DepthStencilState));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_cull_mode(cmdbuf: *mut c_void, mode: u32) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setCullMode") {
        return;
    }
    cb.push(Command::SetCull(mode));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_winding(cmdbuf: *mut c_void, winding: u32) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setFrontFacingWinding") {
        return;
    }
    cb.push(Command::SetWinding(winding));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_triangle_fill_mode(cmdbuf: *mut c_void, mode: u32) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setTriangleFillMode") {
        return;
    }
    cb.push(Command::SetFill(mode));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_depth_clip_mode(cmdbuf: *mut c_void, mode: u32) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setDepthClipMode") {
        return;
    }
    cb.push(Command::SetDepthClip(mode));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_viewport(
    cmdbuf: *mut c_void,
    x: f32,
    y: f32,
    w: f32,
    h: f32,
    znear: f32,
    zfar: f32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setViewport") {
        return;
    }
    cb.push(Command::SetViewport { x, y, w, h, znear, zfar });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_scissor(
    cmdbuf: *mut c_void,
    x: i32,
    y: i32,
    w: u32,
    h: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setScissorRect") {
        return;
    }
    cb.push(Command::SetScissor { x, y, w, h });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_depth_bias(
    cmdbuf: *mut c_void,
    constant: f32,
    slope_scale: f32,
    clamp: f32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setDepthBias") {
        return;
    }
    cb.push(Command::SetDepthBias { constant, slope: slope_scale, clamp });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_blend_color(
    cmdbuf: *mut c_void,
    r: f32,
    g: f32,
    b: f32,
    a: f32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setBlendColor") {
        return;
    }
    cb.push(Command::SetBlendColor { r, g, b, a });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_stencil_reference(cmdbuf: *mut c_void, value: u32) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setStencilReferenceValue") {
        return;
    }
    cb.push(Command::SetStencilReference(value));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_bind_buffer(
    cmdbuf: *mut c_void,
    stage: u32,
    index: u32,
    buffer: *mut c_void,
    offset: u64,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !matches!(cb.state, EncodingState::Render | EncodingState::Compute) {
        let msg = "setBuffer requires an active render or compute encoder";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    if stage > 2 {
        let msg = format!("invalid binding stage {stage}");
        cb.set_error(msg.clone());
        set_error(msg);
        return;
    }
    cb.push(Command::BindBuffer {
        stage,
        index,
        buffer: buffer as *mut Buffer,
        offset,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_bind_texture(
    cmdbuf: *mut c_void,
    stage: u32,
    index: u32,
    texture: *mut c_void,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !matches!(cb.state, EncodingState::Render | EncodingState::Compute) {
        let msg = "setTexture requires an active render or compute encoder";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    if stage > 2 {
        let msg = format!("invalid binding stage {stage}");
        cb.set_error(msg.clone());
        set_error(msg);
        return;
    }
    cb.push(Command::BindTexture {
        stage,
        index,
        texture: texture as *mut Texture,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_bind_sampler(
    cmdbuf: *mut c_void,
    stage: u32,
    index: u32,
    sampler: *mut c_void,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !matches!(cb.state, EncodingState::Render | EncodingState::Compute) {
        let msg = "setSamplerState requires an active render or compute encoder";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    if stage > 2 {
        let msg = format!("invalid binding stage {stage}");
        cb.set_error(msg.clone());
        set_error(msg);
        return;
    }
    cb.push(Command::BindSampler {
        stage,
        index,
        sampler: sampler as *mut Sampler,
    });
}

/// Bind an argument buffer (Tier 2) and decode its resource slots into active bindings.
/// # Safety
/// `cmdbuf` and `buffer` must be live handles when non-null.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_bind_argument_buffer(
    cmdbuf: *mut c_void,
    stage: u32,
    index: u32,
    buffer: *mut c_void,
    offset: u64,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !matches!(cb.state, EncodingState::Render | EncodingState::Compute) {
        let msg = "bindArgumentBuffer requires an active render or compute encoder";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    if stage > 2 {
        let msg = format!("invalid binding stage {stage}");
        cb.set_error(msg.clone());
        set_error(msg);
        return;
    }
    cb.push(Command::BindArgumentBuffer {
        stage,
        index,
        buffer: buffer as *mut Buffer,
        offset,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_draw(
    cmdbuf: *mut c_void,
    primitive: u32,
    vertex_start: u32,
    vertex_count: u32,
    instance_count: u32,
    base_instance: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "drawPrimitives") {
        return;
    }
    cb.push(Command::Draw {
        primitive,
        vertex_start,
        vertex_count,
        instance_count,
        base_instance,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_draw_indexed(
    cmdbuf: *mut c_void,
    primitive: u32,
    index_count: u32,
    index_type: u32,
    index_buffer: *mut c_void,
    index_offset: u64,
    vertex_start: i32,
    instance_count: u32,
    base_instance: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "drawIndexedPrimitives") {
        return;
    }
    cb.push(Command::DrawIndexed {
        primitive,
        index_count,
        index_type,
        index_buffer: index_buffer as *mut Buffer,
        index_offset,
        vertex_start,
        instance_count,
        base_instance,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_begin_compute(cmdbuf: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    begin_encoder(cb, EncodingState::Compute, Command::BeginCompute);
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_compute_pipeline(
    cmdbuf: *mut c_void,
    pipeline: *mut c_void,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Compute, "setComputePipelineState") {
        return;
    }
    if pipeline.is_null() {
        let msg = "null compute pipeline";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    cb.push(Command::SetComputePipeline(pipeline as *mut ComputePipeline));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_dispatch(
    cmdbuf: *mut c_void,
    groups_x: u32,
    groups_y: u32,
    groups_z: u32,
    local_x: u32,
    local_y: u32,
    local_z: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Compute, "dispatchThreadgroups") {
        return;
    }
    cb.push(Command::Dispatch {
        groups: [groups_x, groups_y, groups_z],
        local: [local_x, local_y, local_z],
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_draw_indirect(
    cmdbuf: *mut c_void,
    buffer: *mut c_void,
    offset: u64,
    draw_count: u32,
    stride: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "drawIndirect") { return; }
    cb.push(Command::DrawIndirect { buffer: buffer as *mut Buffer, offset, draw_count, stride });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_draw_indexed_indirect(
    cmdbuf: *mut c_void,
    buffer: *mut c_void,
    offset: u64,
    draw_count: u32,
    stride: u32,
    index_buffer: *mut c_void,
    index_type: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "drawIndexedIndirect") { return; }
    cb.push(Command::DrawIndexedIndirect {
        buffer: buffer as *mut Buffer,
        offset,
        draw_count,
        stride,
        index_buffer: index_buffer as *mut Buffer,
        index_type,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_dispatch_indirect(
    cmdbuf: *mut c_void,
    buffer: *mut c_void,
    offset: u64,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Compute, "dispatchIndirect") { return; }
    cb.push(Command::DispatchIndirect { buffer: buffer as *mut Buffer, offset });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_begin_blit(cmdbuf: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    begin_encoder(cb, EncodingState::Blit, Command::BeginBlit);
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_copy_buffer(
    cmdbuf: *mut c_void,
    src: *mut c_void,
    src_offset: u64,
    dst: *mut c_void,
    dst_offset: u64,
    size: u64,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Blit, "copyFromBuffer") {
        return;
    }
    cb.push(Command::CopyBuffer {
        src: src as *mut Buffer,
        src_offset,
        dst: dst as *mut Buffer,
        dst_offset,
        size,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_fill_buffer(
    cmdbuf: *mut c_void,
    dst: *mut c_void,
    offset: u64,
    size: u64,
    value: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Blit, "fillBuffer") {
        return;
    }
    cb.push(Command::FillBuffer {
        dst: dst as *mut Buffer,
        offset,
        size,
        value,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn navi3_cmd_copy_texture(
    cmdbuf: *mut c_void,
    src: *mut c_void,
    src_slice: u32,
    src_level: u32,
    src_x: u32,
    src_y: u32,
    src_z: u32,
    width: u32,
    height: u32,
    depth: u32,
    dst: *mut c_void,
    dst_slice: u32,
    dst_level: u32,
    dst_x: u32,
    dst_y: u32,
    dst_z: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Blit, "copyFromTexture") {
        return;
    }
    cb.push(Command::CopyTexture {
        src: src as *mut Texture,
        src_slice,
        src_level,
        src_origin: [src_x, src_y, src_z],
        dst: dst as *mut Texture,
        dst_slice,
        dst_level,
        dst_origin: [dst_x, dst_y, dst_z],
        size: [width, height, depth],
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn navi3_cmd_copy_buffer_to_texture(
    cmdbuf: *mut c_void,
    src: *mut c_void,
    src_offset: u64,
    bytes_per_row: u64,
    bytes_per_image: u64,
    width: u32,
    height: u32,
    depth: u32,
    dst: *mut c_void,
    dst_slice: u32,
    dst_level: u32,
    dst_x: u32,
    dst_y: u32,
    dst_z: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Blit, "copyFromBuffer:toTexture") {
        return;
    }
    cb.push(Command::BufferToTexture {
        src: src as *mut Buffer,
        src_offset,
        bytes_per_row,
        bytes_per_image,
        size: [width, height, depth],
        dst: dst as *mut Texture,
        dst_slice,
        dst_level,
        dst_origin: [dst_x, dst_y, dst_z],
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn navi3_cmd_copy_texture_to_buffer(
    cmdbuf: *mut c_void,
    src: *mut c_void,
    src_slice: u32,
    src_level: u32,
    src_x: u32,
    src_y: u32,
    src_z: u32,
    width: u32,
    height: u32,
    depth: u32,
    dst: *mut c_void,
    dst_offset: u64,
    bytes_per_row: u64,
    bytes_per_image: u64,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Blit, "copyFromTexture:toBuffer") {
        return;
    }
    cb.push(Command::TextureToBuffer {
        src: src as *mut Texture,
        src_slice,
        src_level,
        src_origin: [src_x, src_y, src_z],
        size: [width, height, depth],
        dst: dst as *mut Buffer,
        dst_offset,
        bytes_per_row,
        bytes_per_image,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_generate_mipmaps(cmdbuf: *mut c_void, texture: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Blit, "generateMipmapsForTexture") {
        return;
    }
    if texture.is_null() {
        let msg = "null texture";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    cb.push(Command::GenerateMipmaps(texture as *mut Texture));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_present(cmdbuf: *mut c_void, texture: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if texture.is_null() {
        let msg = "null present texture";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    cb.push(Command::Present(texture as *mut Texture));
}

// ---------------------------------------------------------------------------
// Legacy fail-closed skeleton API
// ---------------------------------------------------------------------------

/// `navi3_submit` succeeded.
pub const NAVI3_SUBMIT_OK: i32 = 0;
/// Invalid arguments: null queue, null command array, or a null command.
pub const NAVI3_SUBMIT_INVALID: i32 = -1;
/// The call is valid, but the raw-handle submit bridge is not implemented.
pub const NAVI3_SUBMIT_UNSUPPORTED: i32 = -2;

/// Opaque handle pairing a VkDevice and VkQueue for the legacy plugin API.
pub struct QueueHandle {
    pub device: *mut c_void,
    pub queue: *mut c_void,
}

/// Legacy entry point from the early Metal plugin skeleton.
#[no_mangle]
pub extern "C" fn navi3_create_queue(
    vk_device: *mut c_void,
    vk_queue: *mut c_void,
) -> *mut c_void {
    if vk_device.is_null() || vk_queue.is_null() {
        return std::ptr::null_mut();
    }
    Box::into_raw(Box::new(QueueHandle { device: vk_device, queue: vk_queue }))
        as *mut c_void
}

/// Legacy raw-handle submit entry point. New code uses command buffers and
/// `navi3_cmdbuf_commit`; this entry point only validates and refuses.
#[no_mangle]
pub extern "C" fn navi3_submit(
    queue_handle: *mut c_void,
    cmds: *const *mut c_void,
    cmd_count: u32,
) -> i32 {
    if queue_handle.is_null() {
        return NAVI3_SUBMIT_INVALID;
    }
    let queue = unsafe { &*(queue_handle as *mut QueueHandle) };
    if queue.device.is_null() || queue.queue.is_null() {
        return NAVI3_SUBMIT_UNSUPPORTED;
    }
    if cmd_count == 0 {
        return NAVI3_SUBMIT_UNSUPPORTED;
    }
    if cmds.is_null() {
        return NAVI3_SUBMIT_INVALID;
    }
    for i in 0..cmd_count as usize {
        if unsafe { *cmds.add(i) }.is_null() {
            return NAVI3_SUBMIT_INVALID;
        }
    }
    NAVI3_SUBMIT_UNSUPPORTED
}

/// # Safety
/// `queue_handle` must be null or a pointer from `navi3_create_queue`.
#[no_mangle]
pub unsafe extern "C" fn navi3_destroy_queue(queue_handle: *mut c_void) {
    if !queue_handle.is_null() {
        drop(Box::from_raw(queue_handle as *mut QueueHandle));
    }
}

/// Unified feature support contract for optional/unsupported backend features.
/// 0=ray_tracing, 1=mesh_shaders, 2=tile_shaders, 3=iosurface_import,
/// 4=argument_buffers_tier2, 5=indirect_command_buffers.
#[no_mangle]
pub extern "C" fn navi3_feature_supported(feature: u32) -> u32 {
    match feature {
        3 => cfg!(target_os = "macos") as u32, // implementation exists; runtime also requires VK_EXT_metal_objects
        4 => 1, // Tier 2 argument-buffer materialization
        5 => 1, // Vulkan indirect draw/dispatch encoding/execution path
        _ => 0, // RT / mesh / native tile shaders are not fully implemented
    }
}

/// Returns a stable status string for a feature (including unsupported reason).
/// The returned value is the required byte count including NUL.
/// # Safety
/// `out` must be writable for `cap` bytes when non-null.
#[no_mangle]
pub unsafe extern "C" fn navi3_feature_status(feature: u32, out: *mut i8, cap: usize) -> usize {
    let msg = match feature {
        0 => "ray tracing: unsupported (no VK_KHR_acceleration_structure/ray-query/RT pipeline integration in Navi3 backend; feature-gated off)",
        1 => "mesh shaders: unsupported (no VK_EXT_mesh_shader pipeline creation/dispatch path in Navi3 backend; feature-gated off)",
        2 => "tile shaders: unsupported as native Metal tile shaders (limited compute-emulation only for kernel-stage compatible entry points; no tile attachments/imageblocks/memory)",
        3 => if cfg!(target_os = "macos") {
            "IOSurface import/present: backend path implemented on macOS; zero-copy requires VK_EXT_metal_objects at runtime, otherwise CPU readback fallback is used"
        } else {
            "IOSurface import/present: unsupported on this platform (macOS + VK_EXT_metal_objects required for zero-copy)"
        },
        4 => "argument buffers: Tier 2 supported (CPU-side N3A2/Navi3ArgSlot decode and Vulkan binding materialization; full Metal argument-buffer ABI/descriptor indexing remains incomplete)",
        5 => "indirect command buffers: partial support (CPU-side encoding + Vulkan indirect draw/dispatch; advanced ICB reset/optimization/inheritance features not fully implemented)",
        _ => "unknown feature: unsupported",
    };
    write_errbuf(out, cap, msg);
    msg.as_bytes().len() + 1
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ptr;

    #[test]
    fn queue_lifecycle() {
        let q = navi3_create_queue(ptr::null_mut(), ptr::null_mut());
        assert!(q.is_null());
        let vk_device = 1usize as *mut c_void;
        let vk_queue = 2usize as *mut c_void;
        let q = navi3_create_queue(vk_device, vk_queue);
        assert!(!q.is_null());
        assert_eq!(navi3_submit(q, ptr::null(), 0), NAVI3_SUBMIT_UNSUPPORTED);
        assert_eq!(
            navi3_submit(ptr::null_mut(), ptr::null(), 0),
            NAVI3_SUBMIT_INVALID
        );
        assert_eq!(navi3_submit(q, ptr::null(), 1), NAVI3_SUBMIT_INVALID);
        let mut cmds: [*mut c_void; 1] = [ptr::null_mut()];
        assert_eq!(navi3_submit(q, cmds.as_mut_ptr(), 1), NAVI3_SUBMIT_INVALID);
        let mut fake: [*mut c_void; 1] = [1 as *mut c_void];
        assert_eq!(
            navi3_submit(q, fake.as_mut_ptr(), 1),
            NAVI3_SUBMIT_UNSUPPORTED
        );
        unsafe { navi3_destroy_queue(q) };
        unsafe { navi3_destroy_queue(ptr::null_mut()) };
    }

    #[test]
    fn new_queue_requires_device() {
        assert!(unsafe { navi3_queue_create(ptr::null_mut()) }.is_null());
        let err = unsafe { CStr::from_ptr(navi3_last_error()) }.to_str().unwrap();
        assert!(err.contains("device"));
    }

    #[test]
    fn null_command_buffer_is_rejected() {
        assert_eq!(unsafe { navi3_cmdbuf_commit(ptr::null_mut()) }, -1);
        unsafe {
            navi3_cmd_begin_compute(ptr::null_mut());
            navi3_cmd_draw(ptr::null_mut(), 3, 0, 3, 1, 0);
        }
        assert!(unsafe { navi3_texture_format(ptr::null_mut()) } == 0);
        assert!(unsafe { navi3_buffer_contents(ptr::null_mut()) }.is_null());
        assert!(unsafe { navi3_sampler_create(ptr::null_mut(), ptr::null()) }.is_null());
        assert!(unsafe { navi3_depth_stencil_create(ptr::null_mut(), ptr::null()) }.is_null());
        assert!(unsafe { navi3_render_pipeline_create(ptr::null_mut(), ptr::null(), ptr::null_mut(), 0) }.is_null());
        assert!(unsafe { navi3_compute_pipeline_create(ptr::null_mut(), ptr::null_mut(), ptr::null_mut(), 0) }.is_null());
    }

    #[test]
    fn library_compile_and_metadata() {
        let src = r#"
            #include <metal_stdlib>
            using namespace metal;
            vertex float4 vs_main(uint vid [[vertex_id]]) {
                return float4(float(vid), 0.0, 0.0, 1.0);
            }
            fragment float4 fs_main(float4 pos [[position]]) {
                return float4(1.0, 0.0, 0.0, 1.0);
            }
            kernel void k_main(device float *out [[buffer(0)]], uint3 gid [[thread_position_in_grid]]) {
                out[gid.x] = 1.0;
            }
        "#;
        let mut err = [0i8; 256];
        let lib = unsafe {
            navi3_library_compile(
                src.as_ptr() as *const std::ffi::c_char,
                src.len(),
                err.as_mut_ptr(),
                err.len(),
            )
        };
        if lib.is_null() {
            let e = unsafe { CStr::from_ptr(err.as_ptr()) }.to_string_lossy().into_owned();
            panic!("library compile failed: {e}");
        }
        unsafe {
            assert_eq!(navi3_library_function_count(lib), 3);
            let f0 = navi3_library_function_at(lib, 0);
            assert!(!f0.is_null());
            let name = CStr::from_ptr(navi3_function_name(f0)).to_str().unwrap();
            assert_eq!(name, "vs_main");
            assert_eq!(navi3_function_stage(f0), 0);
            assert!(navi3_library_function_named(lib, b"fs_main\0".as_ptr() as *const _) != ptr::null_mut());
            assert!(navi3_library_function_named(lib, b"missing\0".as_ptr() as *const _).is_null());
            assert!(navi3_library_function_at(lib, 99).is_null());
            assert!(navi3_library_function_named(lib, ptr::null()).is_null());
            navi3_library_destroy(lib);
        }
        assert!(unsafe {
            navi3_library_compile(ptr::null(), 0, ptr::null_mut(), 0)
        }
        .is_null());
        assert!(unsafe {
            navi3_library_compile(
                b"not valid msl".as_ptr() as *const _,
                13,
                err.as_mut_ptr(),
                err.len(),
            )
        }
        .is_null());
        let msg = unsafe { CStr::from_ptr(err.as_ptr()) }.to_str().unwrap();
        assert!(!msg.is_empty());
    }

    #[test]
    fn last_error_tracks_thread_local_failures() {
        unsafe { navi3_depth_stencil_destroy(ptr::null_mut()) };
        assert!(unsafe { navi3_sampler_create(ptr::null_mut(), ptr::null()) }.is_null());
        let msg = unsafe { CStr::from_ptr(navi3_last_error()) }.to_str().unwrap();
        assert!(msg.contains("sampler"));
    }

    #[test]
    fn library_load_binary_n3msl_and_diagnostics() {
        let mut err = [0i8; 512];
        // null/empty rejected
        assert!(unsafe { navi3_library_load_binary(ptr::null(), 0, err.as_mut_ptr(), err.len()) }.is_null());
        let msg = unsafe { CStr::from_ptr(err.as_ptr()) }.to_str().unwrap();
        assert!(msg.contains("null or empty"));

        // N3MSL source container
        let src = b"#include <metal_stdlib>\nusing namespace metal;\nkernel void k(device uint* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) { out[gid]=gid; }\n";
        let mut blob = b"N3MSL".to_vec();
        blob.extend_from_slice(&(src.len() as u32).to_le_bytes());
        blob.extend_from_slice(src);
        let lib = unsafe { navi3_library_load_binary(blob.as_ptr(), blob.len(), err.as_mut_ptr(), err.len()) };
        assert!(!lib.is_null(), "N3MSL load failed: {}", unsafe { CStr::from_ptr(err.as_ptr()).to_str().unwrap() });
        unsafe {
            assert_eq!(navi3_library_function_count(lib), 1);
            navi3_library_destroy(lib);
        }

        // Apple metallib magic gives clear diagnostic (no embedded AIR bitcode here)
        let fake_mtlb = b"MTLBfake-metallib-without-bitcode";
        let lib2 = unsafe { navi3_library_load_binary(fake_mtlb.as_ptr(), fake_mtlb.len(), err.as_mut_ptr(), err.len()) };
        assert!(lib2.is_null());
        let msg2 = unsafe { CStr::from_ptr(err.as_ptr()) }.to_str().unwrap();
        assert!(msg2.contains("MTLB") || msg2.contains("metallib"), "unexpected msg: {msg2}");

        // Unknown format gives clear diagnostic
        let junk = b"\x00\x01\x02\x03garbage";
        let lib3 = unsafe { navi3_library_load_binary(junk.as_ptr(), junk.len(), err.as_mut_ptr(), err.len()) };
        assert!(lib3.is_null());
        let msg3 = unsafe { CStr::from_ptr(err.as_ptr()) }.to_str().unwrap();
        assert!(msg3.contains("unsupported shader library binary format"), "unexpected msg: {msg3}");
    }
}
