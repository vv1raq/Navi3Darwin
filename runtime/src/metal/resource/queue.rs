pub struct MetalQueue {
    pub device: *mut VulkanDevice,
    pub command_pool: vk::CommandPool,
    pub fence: vk::Fence,
    pub lock: Mutex<()>,
}

impl MetalQueue {
    pub fn create(device_ptr: *mut VulkanDevice) -> Result<Box<Self>, String> {
        if device_ptr.is_null() {
            return Err("null Vulkan device".into());
        }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        unsafe {
            let pool = device.create_command_pool().map_err(|e| format!("{e}"))?;
            let fence = match d.create_fence(&vk::FenceCreateInfo::default(), None) {
                Ok(f) => f,
                Err(e) => {
                    d.destroy_command_pool(pool, None);
                    return Err(format!("vkCreateFence: {e:?}"));
                }
            };
            Ok(Box::new(Self {
                device: device_ptr,
                command_pool: pool,
                fence,
                lock: Mutex::new(()),
            }))
        }
    }
}

impl Drop for MetalQueue {
    fn drop(&mut self) {
        unsafe {
            let device = dev(self.device);
            let d = device.device();
            let _ = d.device_wait_idle();
            d.destroy_fence(self.fence, None);
            d.destroy_command_pool(self.command_pool, None);
        }
    }
}

