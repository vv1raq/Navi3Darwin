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
    cmd_count: u32,
) -> i32 {
    if queue_handle.is_null() || cmds.is_null() { return -1; }
    // Real impl: vkQueueSubmit(handle.queue, cmd_count, ...).
    0
}
