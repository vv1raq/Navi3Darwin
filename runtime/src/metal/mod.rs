//! Metal-to-Vulkan bridge exposed to the Objective-C plugin bundle.
//!
//! This is a fail-closed skeleton: no Vulkan device/queue is created by the
//! Metal plugin yet. It refuses queue creation without real Vulkan handles and
//! never reports an empty or non-empty command buffer as completed GPU work.

use std::ffi::c_void;

/// `navi3_submit` succeeded.
pub const NAVI3_SUBMIT_OK: i32 = 0;
/// Invalid arguments: null queue, null command array, or a null command.
pub const NAVI3_SUBMIT_INVALID: i32 = -1;
/// The call is valid, but the Vulkan submit bridge is not implemented.
pub const NAVI3_SUBMIT_UNSUPPORTED: i32 = -2;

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
    // A queue without both Vulkan objects is not a usable GPU queue. Never
    // manufacture a handle that can make an empty/no-op submission look real.
    if vk_device.is_null() || vk_queue.is_null() {
        return std::ptr::null_mut();
    }
    Box::into_raw(Box::new(QueueHandle { device: vk_device, queue: vk_queue }))
        as *mut c_void
}

/// Called when Metal submits a command buffer.
///
/// `cmds` is an array of `VkCommandBuffer` handles (opaque). The function
/// validates caller arguments, then refuses work until a real Vulkan
/// `vkQueueSubmit` dispatch is connected.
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
        // Empty command buffers are not evidence that a GPU submit occurred.
        return NAVI3_SUBMIT_UNSUPPORTED;
    }
    if cmds.is_null() {
        return NAVI3_SUBMIT_INVALID;
    }
    // Validate the array before refusing. A null handle is a caller bug even
    // when the submit itself is not implemented.
    for i in 0..cmd_count as usize {
        if unsafe { *cmds.add(i) }.is_null() {
            return NAVI3_SUBMIT_INVALID;
        }
    }
    NAVI3_SUBMIT_UNSUPPORTED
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
        assert!(q.is_null());
        let vk_device = 1usize as *mut c_void;
        let vk_queue = 2usize as *mut c_void;
        let q = navi3_create_queue(vk_device, vk_queue);
        assert!(!q.is_null());
        // An empty command buffer is not a completed GPU submission.
        assert_eq!(navi3_submit(q, ptr::null(), 0), NAVI3_SUBMIT_UNSUPPORTED);
        assert_eq!(
            navi3_submit(ptr::null_mut(), ptr::null(), 0),
            NAVI3_SUBMIT_INVALID
        );
        // A null array or a null command is rejected before the bridge check.
        assert_eq!(navi3_submit(q, ptr::null(), 1), NAVI3_SUBMIT_INVALID);
        let mut cmds: [*mut c_void; 1] = [ptr::null_mut()];
        assert_eq!(navi3_submit(q, cmds.as_mut_ptr(), 1), NAVI3_SUBMIT_INVALID);
        // Real work is refused until a Vulkan submit bridge exists.
        let mut fake: [*mut c_void; 1] = [1 as *mut c_void];
        assert_eq!(
            navi3_submit(q, fake.as_mut_ptr(), 1),
            NAVI3_SUBMIT_UNSUPPORTED
        );
        unsafe { navi3_destroy_queue(q) };
        unsafe { navi3_destroy_queue(ptr::null_mut()) };
    }
}
