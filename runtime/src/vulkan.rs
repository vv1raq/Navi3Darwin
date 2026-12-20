//! Vulkan instance/physical-device/logical-device bring-up for the RADV Darwin ICD.
//!
//! This module intentionally uses the system Vulkan loader. It does not emulate
//! a GPU: device creation succeeds only when the RADV ICD enumerates an AMD
//! physical device. The native N48N kernel transport remains RADV's responsibility.

use ash::{vk, vk::Handle, Entry};
use std::{ffi::{CStr, CString}, fmt, sync::Mutex};

#[derive(Debug)]
pub enum VulkanError {
    Loader(String),
    Vk(vk::Result),
    NoDevice,
    NoAmdDevice,
    NoGraphicsQueue,
    Invalid(&'static str),
}
impl fmt::Display for VulkanError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Loader(s) => write!(f, "Vulkan loader: {s}"),
            Self::Vk(e) => write!(f, "Vulkan error: {e:?}"),
            Self::NoDevice => write!(f, "Vulkan loader enumerated no physical devices"),
            Self::NoAmdDevice => write!(f, "RADV did not enumerate an AMD (0x1002) device"),
            Self::NoGraphicsQueue => write!(f, "AMD Vulkan device has no graphics queue family"),
            Self::Invalid(s) => write!(f, "{s}"),
        }
    }
}
impl std::error::Error for VulkanError {}
impl From<vk::Result> for VulkanError { fn from(v: vk::Result) -> Self { Self::Vk(v) } }

#[derive(Clone, Debug)]
pub struct VulkanDeviceInfo {
    pub name: String,
    pub vendor_id: u32,
    pub device_id: u32,
    pub device_type: vk::PhysicalDeviceType,
    pub api_version: u32,
    pub driver_version: u32,
    pub queue_family: u32,
    pub queue_count: u32,
    pub memory_heaps: Vec<(u64, vk::MemoryHeapFlags)>,
}

/// Owns the Vulkan loader, instance and logical device. Drop order is device -> instance.
pub struct VulkanDevice {
    _entry: Entry,
    instance: ash::Instance,
    physical: vk::PhysicalDevice,
    device: ash::Device,
    queue: vk::Queue,
    queue_family: u32,
    submit_lock: Mutex<()>,
    pub info: VulkanDeviceInfo,
}
unsafe impl Send for VulkanDevice {}
unsafe impl Sync for VulkanDevice {}

impl VulkanDevice {
    /// Load the installed Vulkan loader and create a RADV-backed AMD logical device.
    /// `device_index` selects among AMD adapters only (0 = first AMD adapter).
    pub fn create(device_index: usize) -> Result<Self, VulkanError> {
        Self::create_impl(device_index, false)
    }

    /// Load the installed Vulkan loader and create a logical device on any
    /// enumerated adapter. Unlike [`create`], this also accepts non-AMD
    /// software implementations (Mesa lavapipe, SwiftShader) so the Vulkan
    /// path can be exercised on hosts without an AMD GPU. Test-only.
    pub fn create_any(device_index: usize) -> Result<Self, VulkanError> {
        Self::create_impl(device_index, true)
    }

    fn create_impl(device_index: usize, allow_any_vendor: bool) -> Result<Self, VulkanError> {
        let entry = unsafe { Entry::load().map_err(|e| VulkanError::Loader(e.to_string()))? };
        let app_name = CString::new("Navi3Darwin").unwrap();
        let engine_name = CString::new("Navi3Darwin Runtime").unwrap();
        let app = vk::ApplicationInfo::default()
            .application_name(&app_name)
            .application_version(vk::make_api_version(0, 1, 0, 0))
            .engine_name(&engine_name)
            .engine_version(vk::make_api_version(0, 1, 0, 0))
            .api_version(vk::API_VERSION_1_1);
        let instance_info = vk::InstanceCreateInfo::default().application_info(&app);
        let instance = unsafe { entry.create_instance(&instance_info, None)? };

        let result = unsafe { instance.enumerate_physical_devices() };
        let physical_devices = match result {
            Ok(v) => v,
            Err(e) => { unsafe { instance.destroy_instance(None) }; return Err(e.into()); }
        };
        let mut candidates = Vec::new();
        for physical in physical_devices {
            let props = unsafe { instance.get_physical_device_properties(physical) };
            if allow_any_vendor || props.vendor_id == 0x1002 { candidates.push((physical, props)); }
        }
        let (physical, props) = match candidates.into_iter().nth(device_index) {
            Some(v) => v,
            None => {
                unsafe { instance.destroy_instance(None) };
                return Err(if allow_any_vendor { VulkanError::NoDevice } else { VulkanError::NoAmdDevice });
            }
        };
        let families = unsafe { instance.get_physical_device_queue_family_properties(physical) };
        let selected = families.iter().enumerate().find(|(_, q)| {
            q.queue_count > 0 && q.queue_flags.contains(vk::QueueFlags::GRAPHICS)
        });
        let (queue_family, family_props) = match selected {
            Some((i, q)) => (i as u32, *q),
            None => { unsafe { instance.destroy_instance(None) }; return Err(VulkanError::NoGraphicsQueue); }
        };
        let priorities = [1.0f32];
        let queue_info = [vk::DeviceQueueCreateInfo::default()
            .queue_family_index(queue_family).queue_priorities(&priorities)];
        let device_info = vk::DeviceCreateInfo::default().queue_create_infos(&queue_info);
        let device = match unsafe { instance.create_device(physical, &device_info, None) } {
            Ok(v) => v,
            Err(e) => { unsafe { instance.destroy_instance(None) }; return Err(e.into()); }
        };
        let queue = unsafe { device.get_device_queue(queue_family, 0) };
        let name = unsafe { CStr::from_ptr(props.device_name.as_ptr()) }.to_string_lossy().into_owned();
        let mem = unsafe { instance.get_physical_device_memory_properties(physical) };
        let memory_heaps = mem.memory_heaps[..mem.memory_heap_count as usize]
            .iter().map(|h| (h.size, h.flags)).collect();
        let info = VulkanDeviceInfo {
            name, vendor_id: props.vendor_id, device_id: props.device_id,
            device_type: props.device_type,
            api_version: props.api_version, driver_version: props.driver_version,
            queue_family, queue_count: family_props.queue_count, memory_heaps,
        };
        Ok(Self { _entry: entry, instance, physical, device, queue, queue_family,
                  submit_lock: Mutex::new(()), info })
    }

    /// Low-level Vulkan dispatch table for resource, descriptor and pipeline creation.
    /// Callers must obey Vulkan's external-synchronization requirements.
    pub fn device(&self) -> &ash::Device { &self.device }
    pub fn instance(&self) -> &ash::Instance { &self.instance }
    pub fn raw_device(&self) -> vk::Device { self.device.handle() }
    pub fn raw_queue(&self) -> vk::Queue { self.queue }
    pub fn physical_device(&self) -> vk::PhysicalDevice { self.physical }
    pub fn queue_family_index(&self) -> u32 { self.queue_family }
    pub fn memory_properties(&self) -> vk::PhysicalDeviceMemoryProperties {
        unsafe { self.instance.get_physical_device_memory_properties(self.physical) }
    }

    /// Submit already-recorded Vulkan command buffers to the RADV graphics queue.
    pub fn submit(&self, command_buffers: &[vk::CommandBuffer], fence: vk::Fence) -> Result<(), VulkanError> {
        if command_buffers.is_empty() || command_buffers.iter().any(|c| *c == vk::CommandBuffer::null()) {
            return Err(VulkanError::Invalid("submit requires non-null command buffers"));
        }
        let _guard = self.submit_lock.lock().map_err(|_| VulkanError::Invalid("queue lock poisoned"))?;
        let submits = [vk::SubmitInfo::default().command_buffers(command_buffers)];
        unsafe { self.device.queue_submit(self.queue, &submits, fence)?; }
        Ok(())
    }

    pub fn wait_idle(&self) -> Result<(), VulkanError> {
        unsafe { self.device.device_wait_idle()?; }
        Ok(())
    }

    pub fn create_command_pool(&self) -> Result<vk::CommandPool, VulkanError> {
        let info = vk::CommandPoolCreateInfo::default()
            .queue_family_index(self.queue_family)
            .flags(vk::CommandPoolCreateFlags::RESET_COMMAND_BUFFER);
        Ok(unsafe { self.device.create_command_pool(&info, None)? })
    }

    pub fn allocate_primary(&self, pool: vk::CommandPool, count: u32) -> Result<Vec<vk::CommandBuffer>, VulkanError> {
        if count == 0 { return Err(VulkanError::Invalid("command buffer count must be non-zero")); }
        let info = vk::CommandBufferAllocateInfo::default().command_pool(pool)
            .level(vk::CommandBufferLevel::PRIMARY).command_buffer_count(count);
        Ok(unsafe { self.device.allocate_command_buffers(&info)? })
    }

    pub fn free_command_buffers(&self, pool: vk::CommandPool, buffers: &[vk::CommandBuffer]) {
        if !buffers.is_empty() { unsafe { self.device.free_command_buffers(pool, buffers); } }
    }

    pub fn destroy_command_pool(&self, pool: vk::CommandPool) {
        if pool != vk::CommandPool::null() { unsafe { self.device.destroy_command_pool(pool, None); } }
    }
}
impl Drop for VulkanDevice {
    fn drop(&mut self) {
        unsafe {
            let _ = self.device.device_wait_idle();
            self.device.destroy_device(None);
            self.instance.destroy_instance(None);
        }
    }
}

/// Opaque C handle used by Objective-C / C clients. A null result is failure.
#[no_mangle]
pub extern "C" fn navi3_vk_device_create(amd_device_index: u32) -> *mut std::ffi::c_void {
    match VulkanDevice::create(amd_device_index as usize) {
        Ok(d) => Box::into_raw(Box::new(d)) as *mut std::ffi::c_void,
        Err(_) => std::ptr::null_mut(),
    }
}

/// Destroy a handle returned by `navi3_vk_device_create`.
/// # Safety
/// `handle` must be null or a live handle returned by this module, exactly once.
#[no_mangle]
pub unsafe extern "C" fn navi3_vk_device_destroy(handle: *mut std::ffi::c_void) {
    if !handle.is_null() { drop(Box::from_raw(handle as *mut VulkanDevice)); }
}

/// Copy the selected adapter name into caller storage; returns required bytes including NUL.
/// # Safety
/// `handle` must be a live VulkanDevice handle; `out` must point to `capacity` writable bytes.
#[no_mangle]
pub unsafe extern "C" fn navi3_vk_device_name(handle: *mut std::ffi::c_void, out: *mut u8, capacity: usize) -> usize {
    if handle.is_null() { return 0; }
    let d = &*(handle as *mut VulkanDevice);
    let bytes = d.info.name.as_bytes();
    let required = bytes.len() + 1;
    if !out.is_null() && capacity >= required {
        std::ptr::copy_nonoverlapping(bytes.as_ptr(), out, bytes.len());
        *out.add(bytes.len()) = 0;
    }
    required
}

/// Return the raw VkDevice dispatchable handle for interop with the existing Metal bridge.
/// # Safety
/// `handle` must be a live handle returned by `navi3_vk_device_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_vk_device_raw(handle: *mut std::ffi::c_void) -> *mut std::ffi::c_void {
    if handle.is_null() { return std::ptr::null_mut(); }
    let d = &*(handle as *mut VulkanDevice);
    d.device.handle().as_raw() as usize as *mut std::ffi::c_void
}

/// Return the raw VkQueue dispatchable handle for interop with the existing Metal bridge.
/// # Safety
/// `handle` must be a live handle returned by `navi3_vk_device_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_vk_queue_raw(handle: *mut std::ffi::c_void) -> *mut std::ffi::c_void {
    if handle.is_null() { return std::ptr::null_mut(); }
    let d = &*(handle as *mut VulkanDevice);
    d.queue.as_raw() as usize as *mut std::ffi::c_void
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn error_display_is_stable() {
        assert!(VulkanError::NoDevice.to_string().contains("no physical devices"));
        assert!(VulkanError::NoAmdDevice.to_string().contains("AMD"));
        assert!(VulkanError::NoGraphicsQueue.to_string().contains("graphics"));
    }
    #[test]
    fn rejects_empty_submit_without_hardware() {
        // Validation occurs before any Vulkan call.
        assert!(matches!(validate_submit(&[]), Err(VulkanError::Invalid(_))));
    }
}
fn validate_submit(cbs: &[vk::CommandBuffer]) -> Result<(), VulkanError> {
    if cbs.is_empty() || cbs.iter().any(|c| *c == vk::CommandBuffer::null()) {
        Err(VulkanError::Invalid("submit requires non-null command buffers"))
    } else { Ok(()) }
}
