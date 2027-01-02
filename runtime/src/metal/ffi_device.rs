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
/// The destination and all non-null resources must be live handles of the
/// indicated kind and remain alive through command completion.
#[no_mangle]
pub unsafe extern "C" fn navi3_buffer_set_argument(
    buffer: *mut c_void, byte_offset: u64, kind: u32, resource: *mut c_void, offset: u64,
) {
    use command::Bound;
    let Some(dst) = (buffer as *const Buffer).as_ref() else { return };
    if byte_offset > dst.size || dst.size-byte_offset < 32 { return; }
    let Ok(mut slots) = dst.arguments.lock() else { return };
    slots.remove(&byte_offset);
    if resource.is_null() { return; }
    let value = match kind {
        0 => Bound::Buffer(resource.cast(), offset),
        1 => Bound::Texture(resource.cast()),
        2 => Bound::Sampler(resource.cast()),
        _ => return,
    };
    slots.insert(byte_offset, value);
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

