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

