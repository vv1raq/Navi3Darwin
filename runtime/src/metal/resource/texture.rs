pub struct Texture {
    pub device: *mut VulkanDevice,
    pub image: vk::Image,
    pub memory: vk::DeviceMemory,
    pub view: vk::ImageView,
    pub view_type: vk::ImageViewType,
    pub format: vk::Format,
    pub mtl_format: u32,
    pub extent: vk::Extent3D,
    pub mip_levels: u32,
    pub array_layers: u32,
    pub samples: vk::SampleCountFlags,
    pub image_type: vk::ImageType,
    pub aspect: vk::ImageAspectFlags,
    pub layout: Arc<Mutex<vk::ImageLayout>>,
    pub owns_image: bool,
    pub parent: *mut Texture,
    pub base_mip: u32,
    pub mip_count: u32,
    pub base_layer: u32,
    pub layer_count: u32,
    pub mtl_type: u32,
    pub iosurface_backed: bool,
    pub id: u64,
}

pub fn swizzle_component(s: u32) -> vk::ComponentSwizzle {
    match s {
        0 => vk::ComponentSwizzle::ZERO,
        1 => vk::ComponentSwizzle::ONE,
        2 => vk::ComponentSwizzle::R,
        3 => vk::ComponentSwizzle::G,
        4 => vk::ComponentSwizzle::B,
        5 => vk::ComponentSwizzle::A,
        _ => vk::ComponentSwizzle::IDENTITY,
    }
}

fn image_view_type(mtl_type: u32, array_layers: u32) -> Result<vk::ImageViewType, String> {
    Ok(match mtl_type {
        0 => vk::ImageViewType::TYPE_1D,
        1 => vk::ImageViewType::TYPE_1D_ARRAY,
        2 => vk::ImageViewType::TYPE_2D,
        3 => vk::ImageViewType::TYPE_2D_ARRAY,
        4 => vk::ImageViewType::TYPE_2D,
        5 => vk::ImageViewType::CUBE,
        6 => vk::ImageViewType::CUBE_ARRAY,
        7 => vk::ImageViewType::TYPE_3D,
        8 => vk::ImageViewType::TYPE_2D_ARRAY,
        other => return Err(format!("unsupported MTLTextureType {other}")),
    })
    .map(|t| match (t, array_layers) {
        // A 2D texture descriptor with arrayLength > 1 is an array view.
        (vk::ImageViewType::TYPE_2D, n) if n > 1 => vk::ImageViewType::TYPE_2D_ARRAY,
        _ => t,
    })
}

impl Texture {
    pub fn create(device_ptr: *mut VulkanDevice, desc: &crate::metal::Navi3TextureDesc) -> Result<Box<Self>, String> {
        if device_ptr.is_null() {
            return Err("null Vulkan device".into());
        }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        let format = mtl_pixel_format(desc.pixel_format)?;
        let aspect = format_aspect(format);
        let depth_stencil = format_is_depth_stencil(format);
        let width = desc.width.max(1);
        let height = desc.height.max(1);
        let depth = desc.depth.max(1);
        let mip_levels = desc.mipmap_level_count.max(1);
        let array_length = desc.array_length.max(1);
        let samples = sample_count_flags(desc.sample_count)?;
        let mtl_type = desc.texture_type;

        let (image_type, extent, array_layers, view_type, flags) = match mtl_type {
            0 => (
                vk::ImageType::TYPE_1D,
                vk::Extent3D { width, height: 1, depth: 1 },
                1,
                vk::ImageViewType::TYPE_1D,
                vk::ImageCreateFlags::empty(),
            ),
            1 => (
                vk::ImageType::TYPE_1D,
                vk::Extent3D { width, height: 1, depth: 1 },
                array_length,
                vk::ImageViewType::TYPE_1D_ARRAY,
                vk::ImageCreateFlags::empty(),
            ),
            2 => (
                vk::ImageType::TYPE_2D,
                vk::Extent3D { width, height, depth: 1 },
                array_length,
                image_view_type(2, array_length)?,
                vk::ImageCreateFlags::empty(),
            ),
            3 => (
                vk::ImageType::TYPE_2D,
                vk::Extent3D { width, height, depth: 1 },
                array_length,
                vk::ImageViewType::TYPE_2D_ARRAY,
                vk::ImageCreateFlags::empty(),
            ),
            4 => (
                vk::ImageType::TYPE_2D,
                vk::Extent3D { width, height, depth: 1 },
                1,
                vk::ImageViewType::TYPE_2D,
                vk::ImageCreateFlags::empty(),
            ),
            5 => (
                vk::ImageType::TYPE_2D,
                vk::Extent3D { width, height, depth: 1 },
                6,
                vk::ImageViewType::CUBE,
                vk::ImageCreateFlags::CUBE_COMPATIBLE,
            ),
            6 => (
                vk::ImageType::TYPE_2D,
                vk::Extent3D { width, height, depth: 1 },
                6 * array_length,
                vk::ImageViewType::CUBE_ARRAY,
                vk::ImageCreateFlags::CUBE_COMPATIBLE,
            ),
            7 => (
                vk::ImageType::TYPE_3D,
                vk::Extent3D { width, height, depth },
                1,
                vk::ImageViewType::TYPE_3D,
                vk::ImageCreateFlags::empty(),
            ),
            8 => (
                vk::ImageType::TYPE_2D,
                vk::Extent3D { width, height, depth: 1 },
                array_length,
                vk::ImageViewType::TYPE_2D_ARRAY,
                vk::ImageCreateFlags::empty(),
            ),
            other => return Err(format!("unsupported MTLTextureType {other}")),
        };

        let mut usage = vk::ImageUsageFlags::TRANSFER_SRC | vk::ImageUsageFlags::TRANSFER_DST;
        let u = desc.usage;
        if u == 0 {
            usage |= vk::ImageUsageFlags::SAMPLED;
            if depth_stencil {
                usage |= vk::ImageUsageFlags::DEPTH_STENCIL_ATTACHMENT;
            } else {
                usage |= vk::ImageUsageFlags::COLOR_ATTACHMENT;
            }
        } else {
            if u & 0x1 != 0 {
                usage |= vk::ImageUsageFlags::SAMPLED;
            }
            if u & 0x2 != 0 {
                usage |= vk::ImageUsageFlags::STORAGE;
            }
            if u & 0x4 != 0 {
                if depth_stencil {
                    usage |= vk::ImageUsageFlags::DEPTH_STENCIL_ATTACHMENT;
                } else {
                    usage |= vk::ImageUsageFlags::COLOR_ATTACHMENT;
                }
            }
        }
        if depth_stencil {
            usage |= vk::ImageUsageFlags::DEPTH_STENCIL_ATTACHMENT;
        }

        unsafe {
            let info = vk::ImageCreateInfo::default()
                .flags(flags | vk::ImageCreateFlags::MUTABLE_FORMAT)
                .image_type(image_type)
                .format(format)
                .extent(extent)
                .mip_levels(mip_levels)
                .array_layers(array_layers)
                .samples(samples)
                .tiling(vk::ImageTiling::OPTIMAL)
                .usage(usage)
                .sharing_mode(vk::SharingMode::EXCLUSIVE)
                .initial_layout(vk::ImageLayout::UNDEFINED);
            let image = d
                .create_image(&info, None)
                .map_err(|e| format!("vkCreateImage: {e:?}"))?;
            let req = d.get_image_memory_requirements(image);
            let type_index = match find_memory_type(
                device,
                req.memory_type_bits,
                &[
                    vk::MemoryPropertyFlags::DEVICE_LOCAL,
                    vk::MemoryPropertyFlags::empty(),
                ],
            ) {
                Some(t) => t,
                None => {
                    d.destroy_image(image, None);
                    return Err("no suitable Vulkan memory type for image".into());
                }
            };
            let alloc = vk::MemoryAllocateInfo::default()
                .allocation_size(req.size)
                .memory_type_index(type_index);
            let memory = match d.allocate_memory(&alloc, None) {
                Ok(m) => m,
                Err(e) => {
                    d.destroy_image(image, None);
                    return Err(format!("vkAllocateMemory(image): {e:?}"));
                }
            };
            if let Err(e) = d.bind_image_memory(image, memory, 0) {
                d.free_memory(memory, None);
                d.destroy_image(image, None);
                return Err(format!("vkBindImageMemory: {e:?}"));
            }
            let swizzle = vk::ComponentMapping {
                r: swizzle_component(desc.swizzle_r),
                g: swizzle_component(desc.swizzle_g),
                b: swizzle_component(desc.swizzle_b),
                a: swizzle_component(desc.swizzle_a),
            };
            let view_info = vk::ImageViewCreateInfo::default()
                .image(image)
                .view_type(view_type)
                .format(format)
                .components(swizzle)
                .subresource_range(vk::ImageSubresourceRange {
                    aspect_mask: aspect,
                    base_mip_level: 0,
                    level_count: mip_levels,
                    base_array_layer: 0,
                    layer_count: array_layers,
                });
            let view = match d.create_image_view(&view_info, None) {
                Ok(v) => v,
                Err(e) => {
                    d.free_memory(memory, None);
                    d.destroy_image(image, None);
                    return Err(format!("vkCreateImageView: {e:?}"));
                }
            };
            Ok(Box::new(Self {
                device: device_ptr,
                image,
                memory,
                view,
                view_type,
                format,
                mtl_format: desc.pixel_format,
                extent,
                mip_levels,
                array_layers,
                samples,
                image_type,
                aspect,
                layout: Arc::new(Mutex::new(vk::ImageLayout::UNDEFINED)),
                owns_image: true,
                parent: std::ptr::null_mut(),
                base_mip: 0,
                mip_count: mip_levels,
                base_layer: 0,
                layer_count: array_layers,
                mtl_type,
                iosurface_backed: false,
                id: next_id(),
            }))
        }
    }

    /// Import an IOSurface as a Vulkan image for zero-copy scanout/present.
    ///
    /// This requires a Vulkan device that exposes VK_EXT_metal_objects and a
    /// driver (e.g. MoltenVK) that can import IOSurfaces. When unavailable the
    /// caller should fall back to CPU readback.
    pub fn create_from_iosurface(
        device_ptr: *mut VulkanDevice,
        desc: &crate::metal::Navi3TextureDesc,
        iosurface: *mut std::ffi::c_void,
        _plane: u32,
    ) -> Result<Box<Self>, String> {
        if device_ptr.is_null() { return Err("null Vulkan device".into()); }
        if iosurface.is_null() { return Err("null IOSurface".into()); }
        #[cfg(target_os = "macos")]
        unsafe { return Self::create_from_iosurface_macos(device_ptr, desc, iosurface, _plane); }
        #[cfg(not(target_os = "macos"))]
        { let _ = (device_ptr, desc, iosurface, _plane); Err("IOSurface import is only supported on macOS".into()) }
    }

    #[cfg(target_os = "macos")]
    unsafe fn create_from_iosurface_macos(
        device_ptr: *mut VulkanDevice,
        desc: &crate::metal::Navi3TextureDesc,
        iosurface: *mut std::ffi::c_void,
        _plane: u32,
    ) -> Result<Box<Self>, String> {
        use std::ffi::CStr;
        let device = dev(device_ptr);
        let d = device.device();
        let physical = device.physical_device();
        let inst = device.instance();
        let ext_name = CStr::from_bytes_with_nul_unchecked(b"VK_EXT_metal_objects\0");
        let supported = inst
            .enumerate_device_extension_properties(physical)
            .map_err(|e| format!("vkEnumerateDeviceExtensionProperties: {e:?}"))?
            .iter()
            .any(|p| CStr::from_ptr(p.extension_name.as_ptr()) == ext_name);
        if !supported {
            return Err("VK_EXT_metal_objects is not supported by the selected Vulkan physical device; zero-copy IOSurface import unavailable (use CPU readback fallback)".into());
        }
        if !device.has_extension("VK_EXT_metal_objects") {
            return Err("VK_EXT_metal_objects was not enabled on the Vulkan logical device; zero-copy IOSurface import unavailable (use CPU readback fallback)".into());
        }
        // We attempt image creation directly; if driver rejects IOSurface import the caller can fall back to CPU readback.
        let format = mtl_pixel_format(desc.pixel_format)?;
        let aspect = format_aspect(format);
        let mtl_type = desc.texture_type;
        let image_type = match mtl_type { 0 | 1 => vk::ImageType::TYPE_1D, _ => vk::ImageType::TYPE_2D };
        let extent = vk::Extent3D { width: desc.width.max(1), height: desc.height.max(1), depth: if image_type == vk::ImageType::TYPE_3D { desc.depth.max(1) } else { 1 } };
        let array_layers = match mtl_type { 1 | 3 => desc.array_length.max(1), 5 => 6, _ => 1 };
        let mip_levels = desc.mipmap_level_count.max(1);
        let samples = match desc.sample_count { 4 => vk::SampleCountFlags::TYPE_4, 2 => vk::SampleCountFlags::TYPE_2, _ => vk::SampleCountFlags::TYPE_1 };
        let view_type = image_view_type(mtl_type, array_layers)?;

        #[repr(C)]
        struct VkImportMetalIOSurfaceInfoEXT { s_type: vk::StructureType, p_next: *const std::ffi::c_void, io_surface: *mut std::ffi::c_void }
        let mut import_info = VkImportMetalIOSurfaceInfoEXT { s_type: vk::StructureType::from_raw(1000218005), p_next: std::ptr::null(), io_surface: iosurface };

        let mut usage = vk::ImageUsageFlags::SAMPLED | vk::ImageUsageFlags::TRANSFER_SRC | vk::ImageUsageFlags::TRANSFER_DST | vk::ImageUsageFlags::COLOR_ATTACHMENT;
        if aspect.contains(vk::ImageAspectFlags::DEPTH) || aspect.contains(vk::ImageAspectFlags::STENCIL) {
            usage = vk::ImageUsageFlags::SAMPLED | vk::ImageUsageFlags::TRANSFER_SRC | vk::ImageUsageFlags::TRANSFER_DST | vk::ImageUsageFlags::DEPTH_STENCIL_ATTACHMENT;
        }

        let mut info = vk::ImageCreateInfo::default()
            .image_type(image_type).format(format).extent(extent)
            .mip_levels(mip_levels).array_layers(array_layers).samples(samples)
            .tiling(vk::ImageTiling::OPTIMAL).usage(usage)
            .sharing_mode(vk::SharingMode::EXCLUSIVE).initial_layout(vk::ImageLayout::UNDEFINED);
        info.p_next = &import_info as *const VkImportMetalIOSurfaceInfoEXT as *const std::ffi::c_void;

        let image = d.create_image(&info, None).map_err(|e| format!("vkCreateImage(import IOSurface): {e:?}"))?;
        let memory = vk::DeviceMemory::null();
        let swizzle = vk::ComponentMapping { r: swizzle_component(desc.swizzle_r), g: swizzle_component(desc.swizzle_g), b: swizzle_component(desc.swizzle_b), a: swizzle_component(desc.swizzle_a) };
        let view_info = vk::ImageViewCreateInfo::default().image(image).view_type(view_type).format(format).components(swizzle)
            .subresource_range(vk::ImageSubresourceRange { aspect_mask: aspect, base_mip_level: 0, level_count: mip_levels, base_array_layer: 0, layer_count: array_layers });
        let view = match d.create_image_view(&view_info, None) { Ok(v) => v, Err(e) => { d.destroy_image(image, None); return Err(format!("vkCreateImageView(imported IOSurface): {e:?}")); } };

        Ok(Box::new(Self {
            device: device_ptr, image, memory, view, view_type, format,
            mtl_format: desc.pixel_format, extent, mip_levels, array_layers, samples, image_type, aspect,
            layout: Arc::new(Mutex::new(vk::ImageLayout::UNDEFINED)), owns_image: true, parent: std::ptr::null_mut(),
            base_mip: 0, mip_count: mip_levels, base_layer: 0, layer_count: array_layers, mtl_type,
            iosurface_backed: true, id: next_id(),
        }))
    }

    pub fn create_view(
        parent: &mut Texture,
        pixel_format: u32,
        texture_type: u32,
        base_mip: u32,
        mip_count: u32,
        base_layer: u32,
        layer_count: u32,
        swizzle: [u32; 4],
    ) -> Result<Box<Self>, String> {
        let format = mtl_pixel_format(pixel_format)?;
        let aspect = format_aspect(format);
        let device = unsafe { dev(parent.device) };
        let d = device.device();
        let mip_count = mip_count.max(1);
        let layer_count = layer_count.max(1);
        if base_mip + mip_count > parent.mip_levels || base_layer + layer_count > parent.array_layers {
            return Err("texture view range exceeds parent texture".into());
        }
        let view_type = match texture_type {
            0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 => {
                let effective_layers = if texture_type == 3 || texture_type == 6 || texture_type == 8 {
                    layer_count
                } else {
                    1
                };
                match texture_type {
                    0 => vk::ImageViewType::TYPE_1D,
                    1 => vk::ImageViewType::TYPE_1D_ARRAY,
                    2 => if effective_layers > 1 { vk::ImageViewType::TYPE_2D_ARRAY } else { vk::ImageViewType::TYPE_2D },
                    3 => vk::ImageViewType::TYPE_2D_ARRAY,
                    4 => vk::ImageViewType::TYPE_2D,
                    5 => vk::ImageViewType::CUBE,
                    6 => vk::ImageViewType::CUBE_ARRAY,
                    7 => vk::ImageViewType::TYPE_3D,
                    8 => vk::ImageViewType::TYPE_2D_ARRAY,
                    _ => unreachable!(),
                }
            }
            other => return Err(format!("unsupported texture view type {other}")),
        };
        let components = vk::ComponentMapping {
            r: swizzle_component(swizzle[0]),
            g: swizzle_component(swizzle[1]),
            b: swizzle_component(swizzle[2]),
            a: swizzle_component(swizzle[3]),
        };
        unsafe {
            let info = vk::ImageViewCreateInfo::default()
                .image(parent.image)
                .view_type(view_type)
                .format(format)
                .components(components)
                .subresource_range(vk::ImageSubresourceRange {
                    aspect_mask: aspect,
                    base_mip_level: base_mip,
                    level_count: mip_count,
                    base_array_layer: base_layer,
                    layer_count,
                });
            let view = d
                .create_image_view(&info, None)
                .map_err(|e| format!("vkCreateImageView(view): {e:?}"))?;
            let parent_ptr: *mut Texture = parent;
            Ok(Box::new(Self {
                device: parent.device,
                image: parent.image,
                memory: parent.memory,
                view,
                view_type,
                format,
                mtl_format: pixel_format,
                extent: parent.extent,
                mip_levels: mip_count,
                array_layers: layer_count,
                samples: parent.samples,
                image_type: parent.image_type,
                aspect,
                layout: Arc::clone(&parent.layout),
                owns_image: false,
                parent: parent_ptr,
                base_mip,
                mip_count,
                base_layer,
                layer_count,
                mtl_type: texture_type,
                iosurface_backed: false,
                id: next_id(),
            }))
        }
    }

    pub fn level_extent(&self, mip: u32) -> vk::Extent3D {
        vk::Extent3D {
            width: (self.extent.width >> mip).max(1),
            height: (self.extent.height >> mip).max(1),
            depth: (self.extent.depth >> mip).max(1),
        }
    }

    pub fn subresource_range(&self) -> vk::ImageSubresourceRange {
        if self.owns_image {
            vk::ImageSubresourceRange {
                aspect_mask: self.aspect,
                base_mip_level: 0,
                level_count: self.mip_levels,
                base_array_layer: 0,
                layer_count: self.array_layers,
            }
        } else {
            vk::ImageSubresourceRange {
                aspect_mask: self.aspect,
                base_mip_level: self.base_mip,
                level_count: self.mip_count,
                base_array_layer: self.base_layer,
                layer_count: self.layer_count,
            }
        }
    }

    pub fn replace_region(
        &mut self,
        x: u32,
        y: u32,
        z: u32,
        width: u32,
        height: u32,
        depth: u32,
        mip: u32,
        slice: u32,
        bytes: &[u8],
        bytes_per_row: u64,
        bytes_per_image: u64,
    ) -> Result<(), String> {
        if self.samples != vk::SampleCountFlags::TYPE_1 {
            return Err("replaceRegion is not supported on multisampled textures".into());
        }
        if mip >= self.mip_levels || slice >= self.array_layers {
            return Err("texture region mip/slice out of range".into());
        }
        let extent = self.level_extent(mip);
        let (_, _, block_bytes) =
            texel_block(self.format).ok_or_else(|| "unsupported format for replaceRegion".to_string())?;
        let width = width.max(1);
        let height = height.max(1);
        let depth = depth.max(1);
        if width == 0 || height == 0 || depth == 0 {
            return Ok(());
        }
        if x.checked_add(width).map(|v| v > extent.width).unwrap_or(true)
            || y.checked_add(height).map(|v| v > extent.height).unwrap_or(true)
            || z.checked_add(depth).map(|v| v > extent.depth).unwrap_or(true)
        {
            return Err("texture region out of bounds".into());
        }
        let min_row = (width as u64).checked_mul(block_bytes)
            .ok_or_else(|| "texture row size overflow".to_string())?;
        if bytes_per_row < min_row {
            return Err("bytesPerRow is smaller than the region row".into());
        }
        if bytes_per_row % block_bytes != 0 {
            return Err("bytesPerRow must be a multiple of the texel size".into());
        }
        let min_image = bytes_per_row.checked_mul(height as u64)
            .ok_or_else(|| "texture image size overflow".to_string())?;
        let total = if depth > 1 || bytes_per_image != 0 {
            if bytes_per_image < min_image {
                return Err("bytesPerImage is smaller than the region image".into());
            }
            bytes_per_image.checked_mul(depth as u64)
                .ok_or_else(|| "texture region size overflow".to_string())?
        } else {
            min_image
        };
        if (bytes.len() as u64) < total {
            return Err("source buffer is smaller than the region".into());
        }
        let staging = Buffer::create(self.device, total, 0)?;
        if staging.mapped.is_null() {
            return Err("staging buffer is not host visible".into());
        }
        unsafe {
            std::ptr::copy_nonoverlapping(bytes.as_ptr(), staging.mapped as *mut u8, total as usize);
        }
        let prev = *self.layout.lock().map_err(|_| "texture layout lock poisoned".to_string())?;
        let dst_layout = if prev == vk::ImageLayout::UNDEFINED {
            vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL
        } else {
            prev
        };
        let range = self.subresource_range();
        let row_len = u32::try_from(bytes_per_row / block_bytes)
            .map_err(|_| "texture row length exceeds Vulkan limit".to_string())?;
        let img_height = if depth > 1 || bytes_per_image != 0 {
            if bytes_per_row > 0 {
                u32::try_from(bytes_per_image / bytes_per_row)
                    .map_err(|_| "texture image height exceeds Vulkan limit".to_string())?
            } else {
                0
            }
        } else {
            0
        };
        let result = run_one_shot(self.device, |device, cb| {
            let d = device.device();
            let barrier = vk::ImageMemoryBarrier::default()
                .old_layout(vk::ImageLayout::UNDEFINED)
                .new_layout(vk::ImageLayout::TRANSFER_DST_OPTIMAL)
                .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .image(self.image)
                .subresource_range(range)
                .src_access_mask(vk::AccessFlags::empty())
                .dst_access_mask(vk::AccessFlags::TRANSFER_WRITE);
            // Always transition from the tracked previous layout.
            let barrier = barrier.old_layout(prev);
            let barriers = [barrier];
            unsafe {
                d.cmd_pipeline_barrier(
                    cb,
                    vk::PipelineStageFlags::ALL_COMMANDS,
                    vk::PipelineStageFlags::TRANSFER,
                    vk::DependencyFlags::empty(),
                    &[],
                    &[],
                    &barriers,
                );
            }
            let region = vk::BufferImageCopy::default()
                .buffer_offset(0)
                .buffer_row_length(row_len)
                .buffer_image_height(img_height)
                .image_subresource(vk::ImageSubresourceLayers {
                    aspect_mask: self.aspect,
                    mip_level: mip,
                    base_array_layer: slice,
                    layer_count: 1,
                })
                .image_offset(vk::Offset3D {
                    x: x as i32,
                    y: y as i32,
                    z: z as i32,
                })
                .image_extent(vk::Extent3D { width, height, depth });
            unsafe {
                d.cmd_copy_buffer_to_image(
                    cb,
                    staging.handle,
                    self.image,
                    vk::ImageLayout::TRANSFER_DST_OPTIMAL,
                    &[region],
                );
            }
            let restore = vk::ImageMemoryBarrier::default()
                .old_layout(vk::ImageLayout::TRANSFER_DST_OPTIMAL)
                .new_layout(dst_layout)
                .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .image(self.image)
                .subresource_range(range)
                .src_access_mask(vk::AccessFlags::TRANSFER_WRITE)
                .dst_access_mask(vk::AccessFlags::SHADER_READ | vk::AccessFlags::COLOR_ATTACHMENT_WRITE | vk::AccessFlags::DEPTH_STENCIL_ATTACHMENT_WRITE);
            let restore_barriers = [restore];
            unsafe {
                d.cmd_pipeline_barrier(
                    cb,
                    vk::PipelineStageFlags::TRANSFER,
                    vk::PipelineStageFlags::ALL_COMMANDS,
                    vk::DependencyFlags::empty(),
                    &[],
                    &[],
                    &restore_barriers,
                );
            }
        });
        if result.is_ok() {
            *self.layout.lock().map_err(|_| "texture layout lock poisoned".to_string())? = dst_layout;
        }
        result
    }

    pub fn get_bytes(
        &mut self,
        x: u32,
        y: u32,
        z: u32,
        width: u32,
        height: u32,
        depth: u32,
        mip: u32,
        slice: u32,
        out: &mut [u8],
        bytes_per_row: u64,
        bytes_per_image: u64,
    ) -> Result<(), String> {
        if self.samples != vk::SampleCountFlags::TYPE_1 {
            return Err("getBytes is not supported on multisampled textures".into());
        }
        if mip >= self.mip_levels || slice >= self.array_layers {
            return Err("texture region mip/slice out of range".into());
        }
        let extent = self.level_extent(mip);
        let (_, _, block_bytes) =
            texel_block(self.format).ok_or_else(|| "unsupported format for getBytes".to_string())?;
        let width = width.max(1);
        let height = height.max(1);
        let depth = depth.max(1);
        if x.checked_add(width).map(|v| v > extent.width).unwrap_or(true)
            || y.checked_add(height).map(|v| v > extent.height).unwrap_or(true)
            || z.checked_add(depth).map(|v| v > extent.depth).unwrap_or(true)
        {
            return Err("texture region out of bounds".into());
        }
        let min_row = (width as u64).checked_mul(block_bytes)
            .ok_or_else(|| "texture row size overflow".to_string())?;
        if bytes_per_row < min_row {
            return Err("bytesPerRow is smaller than the region row".into());
        }
        if bytes_per_row % block_bytes != 0 {
            return Err("bytesPerRow must be a multiple of the texel size".into());
        }
        let min_image = bytes_per_row.checked_mul(height as u64)
            .ok_or_else(|| "texture image size overflow".to_string())?;
        let total = if depth > 1 || bytes_per_image != 0 {
            if bytes_per_image < min_image {
                return Err("bytesPerImage is smaller than the region image".into());
            }
            bytes_per_image.checked_mul(depth as u64)
                .ok_or_else(|| "texture region size overflow".to_string())?
        } else {
            min_image
        };
        if (out.len() as u64) < total {
            return Err("destination buffer is smaller than the region".into());
        }
        let staging = Buffer::create(self.device, total, 0)?;
        let prev = *self.layout.lock().map_err(|_| "texture layout lock poisoned".to_string())?;
        let restore = if prev == vk::ImageLayout::UNDEFINED {
            vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL
        } else {
            prev
        };
        let range = self.subresource_range();
        let row_len = u32::try_from(bytes_per_row / block_bytes)
            .map_err(|_| "texture row length exceeds Vulkan limit".to_string())?;
        let img_height = if depth > 1 || bytes_per_image != 0 {
            if bytes_per_row > 0 {
                u32::try_from(bytes_per_image / bytes_per_row)
                    .map_err(|_| "texture image height exceeds Vulkan limit".to_string())?
            } else {
                0
            }
        } else {
            0
        };
        let result = run_one_shot(self.device, |device, cb| {
            let d = device.device();
            let barrier = vk::ImageMemoryBarrier::default()
                .old_layout(prev)
                .new_layout(vk::ImageLayout::TRANSFER_SRC_OPTIMAL)
                .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .image(self.image)
                .subresource_range(range)
                .src_access_mask(vk::AccessFlags::empty())
                .dst_access_mask(vk::AccessFlags::TRANSFER_READ);
            unsafe {
                d.cmd_pipeline_barrier(
                    cb,
                    vk::PipelineStageFlags::ALL_COMMANDS,
                    vk::PipelineStageFlags::TRANSFER,
                    vk::DependencyFlags::empty(),
                    &[],
                    &[],
                    &[barrier],
                );
            }
            let region = vk::BufferImageCopy::default()
                .buffer_offset(0)
                .buffer_row_length(row_len)
                .buffer_image_height(img_height)
                .image_subresource(vk::ImageSubresourceLayers {
                    aspect_mask: self.aspect,
                    mip_level: mip,
                    base_array_layer: slice,
                    layer_count: 1,
                })
                .image_offset(vk::Offset3D {
                    x: x as i32,
                    y: y as i32,
                    z: z as i32,
                })
                .image_extent(vk::Extent3D { width, height, depth });
            unsafe {
                d.cmd_copy_image_to_buffer(
                    cb,
                    self.image,
                    vk::ImageLayout::TRANSFER_SRC_OPTIMAL,
                    staging.handle,
                    &[region],
                );
            }
            let restore_barrier = vk::ImageMemoryBarrier::default()
                .old_layout(vk::ImageLayout::TRANSFER_SRC_OPTIMAL)
                .new_layout(restore)
                .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .image(self.image)
                .subresource_range(range)
                .src_access_mask(vk::AccessFlags::TRANSFER_READ)
                .dst_access_mask(vk::AccessFlags::empty());
            unsafe {
                d.cmd_pipeline_barrier(
                    cb,
                    vk::PipelineStageFlags::TRANSFER,
                    vk::PipelineStageFlags::ALL_COMMANDS,
                    vk::DependencyFlags::empty(),
                    &[],
                    &[],
                    &[restore_barrier],
                );
            }
        });
        if result.is_ok() {
            unsafe {
                std::ptr::copy_nonoverlapping(staging.mapped as *const u8, out.as_mut_ptr(), total as usize);
            }
            *self.layout.lock().map_err(|_| "texture layout lock poisoned".to_string())? = restore;
        }
        result
    }
}

impl Drop for Texture {
    fn drop(&mut self) {
        unsafe {
            let device = dev(self.device);
            let d = device.device();
            let _ = d.device_wait_idle();
            d.destroy_image_view(self.view, None);
            if self.owns_image {
                d.destroy_image(self.image, None);
                d.free_memory(self.memory, None);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Sampler
// ---------------------------------------------------------------------------

