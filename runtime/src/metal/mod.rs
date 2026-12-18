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

use std::cell::RefCell;
use std::ffi::{c_void, CStr, CString};
use std::ptr;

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
}
