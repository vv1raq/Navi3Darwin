//! Metal-to-Vulkan bridge exposed to the Objective-C plugin bundle.
//! macOS only, compiled with `accel`.

use std::ffi::c_void;

/// Opaque handle pairing a VkDevice and VkQueue for the plugin.
pub struct QueueHandle {
    pub device: *mut c_void,
    pub queue: *mut c_void,
}

/// Called from `Navi3MetalDevice.m` when Metal creates a command queue.
#[no_mangle]
pub extern "C" fn navi3_create_queue(
    vk_device: *mut c_void,
    vk_queue: *mut c_void,
) -> *mut c_void {
    Box::into_raw(Box::new(QueueHandle { device: vk_device, queue: vk_queue }))
        as *mut c_void
}

/// Called when Metal submits a command buffer.
/// `cmds` is an array of VkCommandBuffer handles (opaque).
#[no_mangle]
pub extern "C" fn navi3_submit(
    queue_handle: *mut c_void,
    cmds: *const *mut c_void,
    _cmd_count: u32,
) -> i32 {
    // An empty submit (`_cmd_count == 0`) is valid: the command buffer
    // calls it at bring-up to exercise the queue path.
    if queue_handle.is_null() || cmds.is_null() { return -1; }
    // Real impl: vkQueueSubmit(handle.queue, cmd_count, ...).
    0
}

/// Called when the Metal command queue is deallocated. Frees the handle
/// returned by `navi3_create_queue`; null is ignored.
///
/// # Safety
/// `queue_handle` must be null or a pointer obtained from
/// `navi3_create_queue` that has not been destroyed yet.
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
        assert!(!q.is_null());
        let mut cmds: [*mut c_void; 1] = [ptr::null_mut()];
        assert_eq!(navi3_submit(q, cmds.as_mut_ptr(), 0), 0);
        assert_eq!(navi3_submit(ptr::null_mut(), cmds.as_mut_ptr(), 0), -1);
        assert_eq!(navi3_submit(q, ptr::null(), 0), -1);
        unsafe { navi3_destroy_queue(q) };
        unsafe { navi3_destroy_queue(ptr::null_mut()) };
    }
}
