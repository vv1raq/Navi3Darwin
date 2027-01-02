pub struct Buffer {
    // Resources recorded by the argument encoder. Never interpret ordinary
    // setBuffer contents as native handles.
    pub arguments: Mutex<HashMap<u64, crate::metal::command::Bound>>,
    pub device: *mut VulkanDevice,
    pub handle: vk::Buffer,
    pub memory: vk::DeviceMemory,
    pub size: u64,
    pub mapped: *mut c_void,
    pub host_visible: bool,
    pub id: u64,
}

impl Buffer {
    pub fn create(
        device_ptr: *mut VulkanDevice,
        length: u64,
        options: u32,
    ) -> Result<Box<Self>, String> {
        if device_ptr.is_null() {
            return Err("null Vulkan device".into());
        }
        if length == 0 {
            return Err("buffer length must be non-zero".into());
        }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        let storage = (options >> 4) & 0xf;
        let host_visible = storage != 2 && storage != 3; // private/memoryless
        let usage = vk::BufferUsageFlags::TRANSFER_SRC
            | vk::BufferUsageFlags::TRANSFER_DST
            | vk::BufferUsageFlags::VERTEX_BUFFER
            | vk::BufferUsageFlags::INDEX_BUFFER
            | vk::BufferUsageFlags::UNIFORM_BUFFER
            | vk::BufferUsageFlags::STORAGE_BUFFER
            | vk::BufferUsageFlags::INDIRECT_BUFFER;
        unsafe {
            let info = vk::BufferCreateInfo::default()
                .size(length)
                .usage(usage)
                .sharing_mode(vk::SharingMode::EXCLUSIVE);
            let handle = d
                .create_buffer(&info, None)
                .map_err(|e| format!("vkCreateBuffer: {e:?}"))?;
            let req = d.get_buffer_memory_requirements(handle);
            let type_index = if host_visible {
                find_memory_type(
                    device,
                    req.memory_type_bits,
                    &[
                        vk::MemoryPropertyFlags::HOST_VISIBLE
                            | vk::MemoryPropertyFlags::HOST_COHERENT
                            | vk::MemoryPropertyFlags::DEVICE_LOCAL,
                        vk::MemoryPropertyFlags::HOST_VISIBLE
                            | vk::MemoryPropertyFlags::HOST_COHERENT,
                        vk::MemoryPropertyFlags::HOST_VISIBLE,
                    ],
                )
            } else {
                find_memory_type(
                    device,
                    req.memory_type_bits,
                    &[
                        vk::MemoryPropertyFlags::DEVICE_LOCAL,
                        vk::MemoryPropertyFlags::empty(),
                    ],
                )
            };
            let type_index = match type_index {
                Some(t) => t,
                None => {
                    d.destroy_buffer(handle, None);
                    return Err("no suitable Vulkan memory type for buffer".into());
                }
            };
            let alloc = vk::MemoryAllocateInfo::default()
                .allocation_size(req.size)
                .memory_type_index(type_index);
            let memory = match d.allocate_memory(&alloc, None) {
                Ok(m) => m,
                Err(e) => {
                    d.destroy_buffer(handle, None);
                    return Err(format!("vkAllocateMemory(buffer): {e:?}"));
                }
            };
            if let Err(e) = d.bind_buffer_memory(handle, memory, 0) {
                d.free_memory(memory, None);
                d.destroy_buffer(handle, None);
                return Err(format!("vkBindBufferMemory: {e:?}"));
            }
            let mut mapped = std::ptr::null_mut();
            if host_visible {
                match d.map_memory(memory, 0, req.size, vk::MemoryMapFlags::empty()) {
                    Ok(p) => mapped = p,
                    Err(e) => {
                        d.free_memory(memory, None);
                        d.destroy_buffer(handle, None);
                        return Err(format!("vkMapMemory(buffer): {e:?}"));
                    }
                }
            }
            Ok(Box::new(Self {
                arguments: Mutex::new(HashMap::new()),
                device: device_ptr,
                handle,
                memory,
                size: length,
                mapped,
                host_visible,
                id: next_id(),
            }))
        }
    }
}

impl Drop for Buffer {
    fn drop(&mut self) {
        unsafe {
            let device = dev(self.device);
            let d = device.device();
            let _ = d.device_wait_idle();
            if !self.mapped.is_null() {
                d.unmap_memory(self.memory);
            }
            d.destroy_buffer(self.handle, None);
            d.free_memory(self.memory, None);
        }
    }
}

// ---------------------------------------------------------------------------
// Texture
// ---------------------------------------------------------------------------

