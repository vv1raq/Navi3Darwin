//! Metal-to-Vulkan bridge exposed to the Objective-C plugin bundle.
//!
//! This is a skeleton: no Vulkan device or queue is attached yet. An empty
//! submission (used to exercise the queue path during bring-up) succeeds, but a
//! non-empty submission is refused instead of being reported as completed.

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
    Box::into_raw(Box::new(QueueHandle { device: vk_device, queue: vk_queue }))
        as *mut c_void
}

/// Called when Metal submits a command buffer.
///
/// `cmds` is an array of `VkCommandBuffer` handles (opaque). An empty submit
/// (`cmd_count == 0`) is accepted: the command buffer uses it at bring-up to
/// exercise the queue path. A non-empty submit returns
/// [`NAVI3_SUBMIT_UNSUPPORTED`] because no Vulkan device/queue is attached yet;
/// pretending that real work completed would hide the gap from the caller.
#[no_mangle]
pub extern "C" fn navi3_submit(
    queue_handle: *mut c_void,
    cmds: *const *mut c_void,
    cmd_count: u32,
) -> i32 {
    if queue_handle.is_null() {
        return NAVI3_SUBMIT_INVALID;
    }
    if cmd_count == 0 {
        return NAVI3_SUBMIT_OK;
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
        assert!(!q.is_null());
        // An empty submit needs no command array.
        assert_eq!(navi3_submit(q, ptr::null(), 0), NAVI3_SUBMIT_OK);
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
