//! Vulkan instance/physical-device/logical-device bring-up for the RADV Darwin ICD.
//!
//! This module intentionally uses the system Vulkan loader. It does not emulate
//! a GPU: device creation succeeds only when the RADV ICD enumerates an AMD
//! physical device unless `create_any` is used for software ICD testing.
//! The native N48N kernel transport remains RADV's responsibility.

use ash::{vk, vk::Handle, Entry};
use std::{ffi::{CStr, CString}, fmt, sync::Mutex};

#[derive(Debug)]
pub enum VulkanError {
    Loader(String),
    Vk(vk::Result),
    VkContext { op: &'static str, result: vk::Result },
    NoDevice,
    NoAmdDevice,
    NoGraphicsQueue,
    Invalid(&'static str),
    Unsupported(String),
}
impl fmt::Display for VulkanError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Loader(s) => write!(f, "Vulkan loader: {s}"),
            Self::Vk(e) => write!(f, "Vulkan error: {e:?}"),
            Self::VkContext { op, result } => write!(f, "{op}: {result:?}"),
            Self::NoDevice => write!(f, "Vulkan loader enumerated no physical devices"),
            Self::NoAmdDevice => write!(f, "RADV did not enumerate an AMD (0x1002) device"),
            Self::NoGraphicsQueue => write!(f, "selected Vulkan device has no graphics queue family"),
            Self::Invalid(s) => write!(f, "{s}"),
            Self::Unsupported(s) => write!(f, "unsupported: {s}"),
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
    pub enabled_extensions: Vec<String>,
}

#[derive(Clone, Debug, Default)]
pub struct VulkanFeatures {
    pub portability_subset: bool,
    pub metal_objects: bool,
    pub timeline_semaphore: bool,
    pub synchronization2: bool,
    pub dynamic_rendering: bool,
    pub buffer_device_address: bool,
    pub acceleration_structure: bool,
    pub ray_tracing_pipeline: bool,
    pub mesh_shader: bool,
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
    memory: vk::PhysicalDeviceMemoryProperties,
    features: VulkanFeatures,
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
        // Enable portability enumeration only when the loader/instance supports it.
        let mut instance_exts: Vec<*const i8> = Vec::new();
        let available_instance_exts = unsafe { entry.enumerate_instance_extension_properties(None) }
            .unwrap_or_default();
        let portability_enum = CStr::from_bytes_with_nul(b"VK_KHR_portability_enumeration\0").unwrap();
        let has_portability_enum = available_instance_exts.iter().any(|e| unsafe {
            CStr::from_ptr(e.extension_name.as_ptr()) == portability_enum
        });
        if has_portability_enum {
            instance_exts.push(b"VK_KHR_portability_enumeration\0".as_ptr() as *const i8);
        }
        let mut instance_info = vk::InstanceCreateInfo::default().application_info(&app)
            .enabled_extension_names(&instance_exts);
        if has_portability_enum {
            instance_info = instance_info.flags(vk::InstanceCreateFlags::ENUMERATE_PORTABILITY_KHR);
        }
        let instance = unsafe { entry.create_instance(&instance_info, None) }
            .map_err(|e| VulkanError::VkContext { op: "vkCreateInstance", result: e })?;

        let result = unsafe { instance.enumerate_physical_devices() };
        let physical_devices = match result {
            Ok(v) => v,
            Err(e) => { unsafe { instance.destroy_instance(None) }; return Err(VulkanError::VkContext { op: "vkEnumeratePhysicalDevices", result: e }); }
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

        // Negotiate optional device extensions.
        let available_exts = unsafe { instance.enumerate_device_extension_properties(physical) }
            .unwrap_or_default();
        let has_ext = |name: &[u8]| available_exts.iter().any(|e| {
            let s = unsafe { CStr::from_ptr(e.extension_name.as_ptr()) };
            s.to_bytes() == &name[..name.len()-1]
        });
        let mut enabled_ext_names: Vec<&'static [u8]> = Vec::new();
        let mut features = VulkanFeatures::default();
        for (name, flag) in [
            (b"VK_KHR_portability_subset\0".as_slice(), "portability_subset"),
            (b"VK_EXT_metal_objects\0".as_slice(), "metal_objects"),
            (b"VK_KHR_timeline_semaphore\0".as_slice(), "timeline_semaphore"),
            (b"VK_KHR_synchronization2\0".as_slice(), "synchronization2"),
            (b"VK_KHR_dynamic_rendering\0".as_slice(), "dynamic_rendering"),
        ] {
            if has_ext(name) {
                enabled_ext_names.push(name);
                match flag {
                    "portability_subset" => features.portability_subset = true,
                    "metal_objects" => features.metal_objects = true,
                    "timeline_semaphore" => features.timeline_semaphore = true,
                    "synchronization2" => features.synchronization2 = true,
                    "dynamic_rendering" => features.dynamic_rendering = true,
                    _ => {}
                }
            }
        }

        // RT/mesh feature negotiation (optional).
        let has_bda = has_ext(b"VK_KHR_buffer_device_address\0");
        let has_accel = has_ext(b"VK_KHR_acceleration_structure\0");
        let has_rt = has_ext(b"VK_KHR_ray_tracing_pipeline\0");
        let has_dho = has_ext(b"VK_KHR_deferred_host_operations\0");
        let has_mesh = has_ext(b"VK_EXT_mesh_shader\0");
        // Query feature support before enabling.
        let mut feat2 = vk::PhysicalDeviceFeatures2::default();
        let mut bda_feat = vk::PhysicalDeviceBufferDeviceAddressFeatures::default();
        let mut accel_feat = vk::PhysicalDeviceAccelerationStructureFeaturesKHR::default();
        let mut rt_feat = vk::PhysicalDeviceRayTracingPipelineFeaturesKHR::default();
        let mut mesh_feat = vk::PhysicalDeviceMeshShaderFeaturesEXT::default();
        feat2 = feat2.push_next(&mut bda_feat).push_next(&mut accel_feat).push_next(&mut rt_feat).push_next(&mut mesh_feat);
        unsafe { instance.get_physical_device_features2(physical, &mut feat2); }

        let can_rt = has_bda && has_accel && has_rt && has_dho
            && bda_feat.buffer_device_address == vk::TRUE
            && accel_feat.acceleration_structure == vk::TRUE
            && rt_feat.ray_tracing_pipeline == vk::TRUE;
        let can_mesh = has_mesh && mesh_feat.mesh_shader == vk::TRUE;

        let mut enabled_bda = vk::PhysicalDeviceBufferDeviceAddressFeatures::default();
        let mut enabled_accel = vk::PhysicalDeviceAccelerationStructureFeaturesKHR::default();
        let mut enabled_rt = vk::PhysicalDeviceRayTracingPipelineFeaturesKHR::default();
        let mut enabled_mesh = vk::PhysicalDeviceMeshShaderFeaturesEXT::default();
        if can_rt {
            for name in [b"VK_KHR_buffer_device_address\0".as_slice(), b"VK_KHR_acceleration_structure\0".as_slice(), b"VK_KHR_ray_tracing_pipeline\0".as_slice(), b"VK_KHR_deferred_host_operations\0".as_slice()] {
                if !enabled_ext_names.iter().any(|n| *n == name) { enabled_ext_names.push(name); }
            }
            enabled_bda.buffer_device_address = vk::TRUE;
            enabled_accel.acceleration_structure = vk::TRUE;
            enabled_rt.ray_tracing_pipeline = vk::TRUE;
            features.buffer_device_address = true;
            features.acceleration_structure = true;
            features.ray_tracing_pipeline = true;
        }
        if can_mesh {
            let name = b"VK_EXT_mesh_shader\0".as_slice();
            if !enabled_ext_names.iter().any(|n| *n == name) { enabled_ext_names.push(name); }
            enabled_mesh.mesh_shader = vk::TRUE;
            if mesh_feat.task_shader == vk::TRUE { enabled_mesh.task_shader = vk::TRUE; }
            features.mesh_shader = true;
        }

        // Variable pointers (core 1.1) let MSL helpers take `device`/`threadgroup` pointers.
        let mut pointer_feat = vk::PhysicalDeviceVariablePointersFeatures::default();
        {
            let mut query = vk::PhysicalDeviceFeatures2::default().push_next(&mut pointer_feat);
            unsafe { instance.get_physical_device_features2(physical, &mut query) };
        }
        let mut enabled_pointers = vk::PhysicalDeviceVariablePointersFeatures::default()
            .variable_pointers_storage_buffer(pointer_feat.variable_pointers_storage_buffer == vk::TRUE)
            .variable_pointers(pointer_feat.variable_pointers == vk::TRUE);

        let enabled_ext_ptrs: Vec<*const i8> = enabled_ext_names.iter().map(|n| n.as_ptr() as *const i8).collect();
        let mut device_info = vk::DeviceCreateInfo::default()
            .queue_create_infos(&queue_info)
            .enabled_extension_names(&enabled_ext_ptrs);
        // Enable robust baseline features when available.
        let supported = unsafe { instance.get_physical_device_features(physical) };
        let mut enabled = vk::PhysicalDeviceFeatures::default();
        if supported.sampler_anisotropy == vk::TRUE { enabled.sampler_anisotropy = vk::TRUE; }
        if supported.fill_mode_non_solid == vk::TRUE { enabled.fill_mode_non_solid = vk::TRUE; }
        if supported.wide_lines == vk::TRUE { enabled.wide_lines = vk::TRUE; }
        if supported.independent_blend == vk::TRUE { enabled.independent_blend = vk::TRUE; }
        if supported.vertex_pipeline_stores_and_atomics == vk::TRUE { enabled.vertex_pipeline_stores_and_atomics = vk::TRUE; }
        if supported.fragment_stores_and_atomics == vk::TRUE { enabled.fragment_stores_and_atomics = vk::TRUE; }
        if supported.image_cube_array == vk::TRUE { enabled.image_cube_array = vk::TRUE; }
        if supported.multi_draw_indirect == vk::TRUE { enabled.multi_draw_indirect = vk::TRUE; }
        if supported.draw_indirect_first_instance == vk::TRUE { enabled.draw_indirect_first_instance = vk::TRUE; }
        if supported.geometry_shader == vk::TRUE { enabled.geometry_shader = vk::TRUE; }
        if supported.tessellation_shader == vk::TRUE { enabled.tessellation_shader = vk::TRUE; }
        // shaderInt64 may be needed for some RT flows; enable opportunistically.
        if supported.shader_int64 == vk::TRUE { enabled.shader_int64 = vk::TRUE; }
        device_info = device_info.enabled_features(&enabled);
        device_info = device_info.push_next(&mut enabled_pointers);
        if features.ray_tracing_pipeline {
            device_info = device_info.push_next(&mut enabled_bda).push_next(&mut enabled_accel).push_next(&mut enabled_rt);
        } else if features.buffer_device_address {
            device_info = device_info.push_next(&mut enabled_bda);
        }
        if features.mesh_shader {
            device_info = device_info.push_next(&mut enabled_mesh);
        }

        let device = match unsafe { instance.create_device(physical, &device_info, None) } {
            Ok(v) => v,
            Err(e) => { unsafe { instance.destroy_instance(None) }; return Err(VulkanError::VkContext { op: "vkCreateDevice", result: e }); }
        };
        let queue = unsafe { device.get_device_queue(queue_family, 0) };
        let name = unsafe { CStr::from_ptr(props.device_name.as_ptr()) }.to_string_lossy().into_owned();
        let memory = unsafe { instance.get_physical_device_memory_properties(physical) };
        let memory_heaps = memory.memory_heaps[..memory.memory_heap_count as usize]
            .iter().map(|h| (h.size, h.flags)).collect();
        let enabled_extensions = enabled_ext_names.iter()
            .map(|n| unsafe { CStr::from_ptr(n.as_ptr() as *const i8) }.to_string_lossy().into_owned())
            .collect();
        let info = VulkanDeviceInfo {
            name, vendor_id: props.vendor_id, device_id: props.device_id,
            device_type: props.device_type,
            api_version: props.api_version, driver_version: props.driver_version,
            queue_family, queue_count: family_props.queue_count, memory_heaps,
            enabled_extensions,
        };
        Ok(Self { _entry: entry, instance, physical, device, queue, queue_family,
                  submit_lock: Mutex::new(()), memory, features, info })
    }

    /// Low-level Vulkan dispatch table for resource, descriptor and pipeline creation.
    /// Callers must obey Vulkan's external-synchronization requirements.
    pub fn device(&self) -> &ash::Device { &self.device }
    pub fn instance(&self) -> &ash::Instance { &self.instance }
    pub fn raw_device(&self) -> vk::Device { self.device.handle() }
    pub fn raw_queue(&self) -> vk::Queue { self.queue }
    pub fn physical_device(&self) -> vk::PhysicalDevice { self.physical }
    pub fn queue_family_index(&self) -> u32 { self.queue_family }
    pub fn memory_properties(&self) -> vk::PhysicalDeviceMemoryProperties { self.memory }
    pub fn enabled_extensions(&self) -> &[String] { &self.info.enabled_extensions }
    pub fn has_extension(&self, name: &str) -> bool { self.info.enabled_extensions.iter().any(|e| e == name) }
    pub fn features(&self) -> &VulkanFeatures { &self.features }

    pub fn format_properties(&self, format: vk::Format) -> vk::FormatProperties {
        unsafe { self.instance.get_physical_device_format_properties(self.physical, format) }
    }

    /// Submit already-recorded Vulkan command buffers to the graphics queue.
    pub fn submit(&self, command_buffers: &[vk::CommandBuffer], fence: vk::Fence) -> Result<(), VulkanError> {
        if command_buffers.is_empty() || command_buffers.iter().any(|c| *c == vk::CommandBuffer::null()) {
            return Err(VulkanError::Invalid("submit requires non-null command buffers"));
        }
        let _guard = self.submit_lock.lock().map_err(|_| VulkanError::Invalid("queue lock poisoned"))?;
        let submits = [vk::SubmitInfo::default().command_buffers(command_buffers)];
        unsafe { self.device.queue_submit(self.queue, &submits, fence) }
            .map_err(|e| VulkanError::VkContext { op: "vkQueueSubmit", result: e })?;
        Ok(())
    }

    pub fn wait_idle(&self) -> Result<(), VulkanError> {
        unsafe { self.device.device_wait_idle() }
            .map_err(|e| VulkanError::VkContext { op: "vkDeviceWaitIdle", result: e })
    }

    pub fn create_fence(&self, signaled: bool) -> Result<vk::Fence, VulkanError> {
        let mut flags = vk::FenceCreateFlags::empty();
        if signaled { flags |= vk::FenceCreateFlags::SIGNALED; }
        let info = vk::FenceCreateInfo::default().flags(flags);
        unsafe { self.device.create_fence(&info, None) }
            .map_err(|e| VulkanError::VkContext { op: "vkCreateFence", result: e })
    }
    pub fn destroy_fence(&self, fence: vk::Fence) {
        if fence != vk::Fence::null() { unsafe { self.device.destroy_fence(fence, None) }; }
    }
    pub fn wait_for_fences(&self, fences: &[vk::Fence], wait_all: bool, timeout_ns: u64) -> Result<(), VulkanError> {
        if fences.is_empty() { return Ok(()); }
        unsafe { self.device.wait_for_fences(fences, wait_all, timeout_ns) }
            .map_err(|e| VulkanError::VkContext { op: "vkWaitForFences", result: e })
    }
    pub fn reset_fences(&self, fences: &[vk::Fence]) -> Result<(), VulkanError> {
        if fences.is_empty() { return Ok(()); }
        unsafe { self.device.reset_fences(fences) }
            .map_err(|e| VulkanError::VkContext { op: "vkResetFences", result: e })
    }

    pub fn create_command_pool(&self) -> Result<vk::CommandPool, VulkanError> {
        let info = vk::CommandPoolCreateInfo::default()
            .queue_family_index(self.queue_family)
            .flags(vk::CommandPoolCreateFlags::RESET_COMMAND_BUFFER);
        unsafe { self.device.create_command_pool(&info, None) }
            .map_err(|e| VulkanError::VkContext { op: "vkCreateCommandPool", result: e })
    }

    pub fn allocate_primary(&self, pool: vk::CommandPool, count: u32) -> Result<Vec<vk::CommandBuffer>, VulkanError> {
        if count == 0 { return Err(VulkanError::Invalid("command buffer count must be non-zero")); }
        let info = vk::CommandBufferAllocateInfo::default().command_pool(pool)
            .level(vk::CommandBufferLevel::PRIMARY).command_buffer_count(count);
        unsafe { self.device.allocate_command_buffers(&info) }
            .map_err(|e| VulkanError::VkContext { op: "vkAllocateCommandBuffers", result: e })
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
        assert!(VulkanError::VkContext { op: "vkCreateDevice", result: vk::Result::ERROR_INITIALIZATION_FAILED }.to_string().contains("vkCreateDevice"));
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
