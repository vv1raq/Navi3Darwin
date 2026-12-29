// Ray tracing pipeline and acceleration structures.
// Backed by VK_KHR_acceleration_structure and VK_KHR_ray_tracing_pipeline.
// Included by `resource/mod.rs` (shares its module scope/imports).

pub struct RayTracingPipeline {
    pub device: *mut VulkanDevice,
    pub id: u64,
    pub pipeline: vk::Pipeline,
    pub layout: vk::PipelineLayout,
    pub set_layouts: Vec<vk::DescriptorSetLayout>,
    pub set_bindings: Vec<Vec<BindingMeta>>, // set 0
    pub group_count: u32,
    pub max_recursion_depth: u32,
}

impl RayTracingPipeline {
    pub fn create(
        device_ptr: *mut VulkanDevice,
        desc: &crate::metal::Navi3RayTracingPipelineDesc,
    ) -> Result<Box<Self>, String> {
        if device_ptr.is_null() { return Err("null Vulkan device".into()); }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        if !device.has_extension("VK_KHR_acceleration_structure")
            || !device.has_extension("VK_KHR_ray_tracing_pipeline")
            || !device.has_extension("VK_KHR_deferred_host_operations")
        {
            return Err("ray tracing requires VK_KHR_acceleration_structure + VK_KHR_ray_tracing_pipeline + VK_KHR_deferred_host_operations".into());
        }
        if desc.raygen_shader.is_null() { return Err("ray tracing pipeline requires a raygen shader".into()); }
        let rg = unsafe { &*(desc.raygen_shader as *const ShaderFunction) };
        if rg.compiled.stage != msl::Stage::RayGeneration {
            return Err("raygen_shader must be a raygeneration shader".into());
        }
        let miss = if desc.miss_shader.is_null() { None } else {
            let f = unsafe { &*(desc.miss_shader as *const ShaderFunction) };
            if f.compiled.stage != msl::Stage::Miss { return Err("miss_shader must be a miss shader".into()); }
            Some(f)
        };
        let chit = if desc.closest_hit_shader.is_null() { None } else {
            let f = unsafe { &*(desc.closest_hit_shader as *const ShaderFunction) };
            if f.compiled.stage != msl::Stage::ClosestHit { return Err("closest_hit_shader must be a closesthit shader".into()); }
            Some(f)
        };
        let ahit = if desc.any_hit_shader.is_null() { None } else {
            let f = unsafe { &*(desc.any_hit_shader as *const ShaderFunction) };
            if f.compiled.stage != msl::Stage::AnyHit { return Err("any_hit_shader must be an anyhit shader".into()); }
            Some(f)
        };
        let isect = if desc.intersection_shader.is_null() { None } else {
            let f = unsafe { &*(desc.intersection_shader as *const ShaderFunction) };
            if f.compiled.stage != msl::Stage::Intersection { return Err("intersection_shader must be an intersection shader".into()); }
            Some(f)
        };
        let callable = if desc.callable_shader.is_null() { None } else {
            let f = unsafe { &*(desc.callable_shader as *const ShaderFunction) };
            if f.compiled.stage != msl::Stage::Callable { return Err("callable_shader must be a callable shader".into()); }
            Some(f)
        };

        // Descriptor set layout from all shader bindings (set 0).
        let mut bindings = collect_bindings(&rg.compiled, 0);
        for f in [miss, chit, ahit, isect, callable].into_iter().flatten() {
            for b in collect_bindings(&f.compiled, 0) {
                if !bindings.iter().any(|x| x.binding == b.binding) { bindings.push(b); }
            }
        }
        bindings.sort_by_key(|b| b.binding);
        let set_layout = create_set_layout(device, &bindings, vk::ShaderStageFlags::RAYGEN_KHR | vk::ShaderStageFlags::MISS_KHR | vk::ShaderStageFlags::CLOSEST_HIT_KHR | vk::ShaderStageFlags::ANY_HIT_KHR | vk::ShaderStageFlags::INTERSECTION_KHR | vk::ShaderStageFlags::CALLABLE_KHR)?;
        let set_layouts = vec![set_layout];
        let layout_info = vk::PipelineLayoutCreateInfo::default().set_layouts(&set_layouts);
        let layout = unsafe { d.create_pipeline_layout(&layout_info, None) }
            .map_err(|e| { unsafe{ d.destroy_descriptor_set_layout(set_layout, None); } format!("vkCreatePipelineLayout: {e:?}") })?;

        let mut modules: Vec<vk::ShaderModule> = Vec::new();
        let mut stages: Vec<vk::PipelineShaderStageCreateInfo> = Vec::new();
        let mut name_bufs: Vec<CString> = Vec::new();
        let mut push_stage = |f: &ShaderFunction, stage: vk::ShaderStageFlags, modules: &mut Vec<vk::ShaderModule>, stages: &mut Vec<vk::PipelineShaderStageCreateInfo>, name_bufs: &mut Vec<CString>| -> Result<u32, String> {
            let words = spirv_words(&f.compiled.spirv)?;
            let info = vk::ShaderModuleCreateInfo::default().code(&words);
            let module = unsafe { d.create_shader_module(&info, None) }.map_err(|e| format!("vkCreateShaderModule: {e:?}"))?;
            let idx = stages.len() as u32;
            let name = CString::new(f.compiled.entry_point.as_str()).map_err(|_| "bad entry point name".to_string())?;
            // name must outlive create call; we keep in name_bufs
            let name_ptr = name.as_ptr();
            name_bufs.push(name);
            modules.push(module);
            stages.push(vk::PipelineShaderStageCreateInfo::default().stage(stage).module(module).name(unsafe { CStr::from_ptr(name_ptr) }));
            Ok(idx)
        };

        let mut groups: Vec<vk::RayTracingShaderGroupCreateInfoKHR> = Vec::new();
        let rg_idx = match push_stage(rg, vk::ShaderStageFlags::RAYGEN_KHR, &mut modules, &mut stages, &mut name_bufs) {
            Ok(i) => i,
            Err(e) => { unsafe { d.destroy_pipeline_layout(layout, None); d.destroy_descriptor_set_layout(set_layout, None); } return Err(e); }
        };
        groups.push(vk::RayTracingShaderGroupCreateInfoKHR::default()
            .ty(vk::RayTracingShaderGroupTypeKHR::GENERAL)
            .general_shader(rg_idx)
            .closest_hit_shader(vk::SHADER_UNUSED_KHR)
            .any_hit_shader(vk::SHADER_UNUSED_KHR)
            .intersection_shader(vk::SHADER_UNUSED_KHR));

        if let Some(f) = miss {
            match push_stage(f, vk::ShaderStageFlags::MISS_KHR, &mut modules, &mut stages, &mut name_bufs) {
                Ok(i) => groups.push(vk::RayTracingShaderGroupCreateInfoKHR::default().ty(vk::RayTracingShaderGroupTypeKHR::GENERAL).general_shader(i).closest_hit_shader(vk::SHADER_UNUSED_KHR).any_hit_shader(vk::SHADER_UNUSED_KHR).intersection_shader(vk::SHADER_UNUSED_KHR)),
                Err(e) => { unsafe { for m in &modules { d.destroy_shader_module(*m, None);} d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None);} return Err(e); }
            }
        }
        // Hit group (optional)
        let mut chit_idx = vk::SHADER_UNUSED_KHR;
        let mut ahit_idx = vk::SHADER_UNUSED_KHR;
        let mut isect_idx = vk::SHADER_UNUSED_KHR;
        let mut has_hit = false;
        if let Some(f) = chit { match push_stage(f, vk::ShaderStageFlags::CLOSEST_HIT_KHR, &mut modules, &mut stages, &mut name_bufs) { Ok(i)=>{chit_idx=i; has_hit=true;}, Err(e)=>{ unsafe{for m in &modules{d.destroy_shader_module(*m,None);} d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None);} return Err(e);} } }
        if let Some(f) = ahit { match push_stage(f, vk::ShaderStageFlags::ANY_HIT_KHR, &mut modules, &mut stages, &mut name_bufs) { Ok(i)=>{ahit_idx=i; has_hit=true;}, Err(e)=>{ unsafe{for m in &modules{d.destroy_shader_module(*m,None);} d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None);} return Err(e);} } }
        if let Some(f) = isect { match push_stage(f, vk::ShaderStageFlags::INTERSECTION_KHR, &mut modules, &mut stages, &mut name_bufs) { Ok(i)=>{isect_idx=i; has_hit=true;}, Err(e)=>{ unsafe{for m in &modules{d.destroy_shader_module(*m,None);} d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None);} return Err(e);} } }
        if has_hit {
            let ty = if isect_idx != vk::SHADER_UNUSED_KHR { vk::RayTracingShaderGroupTypeKHR::PROCEDURAL_HIT_GROUP } else { vk::RayTracingShaderGroupTypeKHR::TRIANGLES_HIT_GROUP };
            groups.push(vk::RayTracingShaderGroupCreateInfoKHR::default().ty(ty).general_shader(vk::SHADER_UNUSED_KHR).closest_hit_shader(chit_idx).any_hit_shader(ahit_idx).intersection_shader(isect_idx));
        }
        if let Some(f) = callable {
            match push_stage(f, vk::ShaderStageFlags::CALLABLE_KHR, &mut modules, &mut stages, &mut name_bufs) {
                Ok(i) => groups.push(vk::RayTracingShaderGroupCreateInfoKHR::default().ty(vk::RayTracingShaderGroupTypeKHR::GENERAL).general_shader(i).closest_hit_shader(vk::SHADER_UNUSED_KHR).any_hit_shader(vk::SHADER_UNUSED_KHR).intersection_shader(vk::SHADER_UNUSED_KHR)),
                Err(e) => { unsafe { for m in &modules { d.destroy_shader_module(*m, None);} d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None);} return Err(e); }
            }
        }

        let create_info = vk::RayTracingPipelineCreateInfoKHR::default()
            .stages(&stages)
            .groups(&groups)
            .max_pipeline_ray_recursion_depth(desc.max_recursion_depth.max(1))
            .layout(layout);
        let rt_dev = ash::khr::ray_tracing_pipeline::Device::new(device.instance(), d);
        let pipelines = unsafe { rt_dev.create_ray_tracing_pipelines(vk::DeferredOperationKHR::null(), vk::PipelineCache::null(), &[create_info], None) }
            .map_err(|(_, e)| { unsafe { for m in &modules { d.destroy_shader_module(*m, None);} d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None);} format!("vkCreateRayTracingPipelinesKHR: {e:?}") })?;
        let pipeline = pipelines[0];
        unsafe { for m in &modules { d.destroy_shader_module(*m, None); } }

        Ok(Box::new(Self {
            device: device_ptr,
            id: next_id(),
            pipeline,
            layout,
            set_layouts,
            set_bindings: vec![bindings],
            group_count: groups.len() as u32,
            max_recursion_depth: desc.max_recursion_depth.max(1),
        }))
    }
}

impl Drop for RayTracingPipeline {
    fn drop(&mut self) {
        unsafe {
            let d = dev(self.device).device();
            let _ = d.device_wait_idle();
            if self.pipeline != vk::Pipeline::null() { d.destroy_pipeline(self.pipeline, None); }
            if self.layout != vk::PipelineLayout::null() { d.destroy_pipeline_layout(self.layout, None); }
            for &l in &self.set_layouts { if l != vk::DescriptorSetLayout::null() { d.destroy_descriptor_set_layout(l, None); } }
        }
    }
}

pub struct AccelerationStructure {
    pub device: *mut VulkanDevice,
    pub id: u64,
    pub handle: vk::AccelerationStructureKHR,
    pub buffer: vk::Buffer,
    pub memory: vk::DeviceMemory,
    pub size: u64,
}

impl AccelerationStructure {
    pub fn create(
        device_ptr: *mut VulkanDevice,
        info: &crate::metal::Navi3AccelerationStructureBuildInfo,
    ) -> Result<Box<Self>, String> {
        if device_ptr.is_null() { return Err("null Vulkan device".into()); }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        if !device.has_extension("VK_KHR_acceleration_structure") {
            return Err("acceleration structures require VK_KHR_acceleration_structure".into());
        }
        let as_dev = ash::khr::acceleration_structure::Device::new(device.instance(), d);

        let ty = if info.kind == 1 { vk::AccelerationStructureTypeKHR::TOP_LEVEL } else { vk::AccelerationStructureTypeKHR::BOTTOM_LEVEL };
        // Build a minimal geometry description for size query.
        let mut geometries: Vec<vk::AccelerationStructureGeometryKHR> = Vec::new();
        let mut max_primitive_counts: Vec<u32> = Vec::new();
        if info.kind == 1 {
            // TLAS instances
            let instances = vk::AccelerationStructureGeometryInstancesDataKHR::default()
                .array_of_pointers(false)
                .data(vk::DeviceOrHostAddressConstKHR { device_address: 0 });
            let geom = vk::AccelerationStructureGeometryKHR::default()
                .geometry_type(vk::GeometryTypeKHR::INSTANCES)
                .geometry(vk::AccelerationStructureGeometryDataKHR { instances })
                .flags(vk::GeometryFlagsKHR::OPAQUE);
            geometries.push(geom);
            max_primitive_counts.push(info.instance_count.max(1));
        } else {
            // BLAS triangles
            let triangles = vk::AccelerationStructureGeometryTrianglesDataKHR::default()
                .vertex_format(vk::Format::R32G32B32_SFLOAT)
                .vertex_data(vk::DeviceOrHostAddressConstKHR { device_address: 0 })
                .vertex_stride(info.vertex_stride.max(12))
                .max_vertex(info.vertex_count.saturating_sub(1))
                .index_type(if info.index_type == 1 { vk::IndexType::UINT16 } else if info.index_type == 2 { vk::IndexType::UINT32 } else { vk::IndexType::NONE_KHR })
                .index_data(vk::DeviceOrHostAddressConstKHR { device_address: 0 })
                .transform_data(vk::DeviceOrHostAddressConstKHR { device_address: 0 });
            let geom = vk::AccelerationStructureGeometryKHR::default()
                .geometry_type(vk::GeometryTypeKHR::TRIANGLES)
                .geometry(vk::AccelerationStructureGeometryDataKHR { triangles })
                .flags(vk::GeometryFlagsKHR::OPAQUE);
            geometries.push(geom);
            let prims = if info.index_count > 0 { info.index_count / 3 } else { info.vertex_count / 3 };
            max_primitive_counts.push(prims.max(1));
        }
        let build_info = vk::AccelerationStructureBuildGeometryInfoKHR::default()
            .ty(ty)
            .flags(vk::BuildAccelerationStructureFlagsKHR::PREFER_FAST_TRACE)
            .mode(vk::BuildAccelerationStructureModeKHR::BUILD)
            .geometries(&geometries);
        let mut size_info = vk::AccelerationStructureBuildSizesInfoKHR::default();
        unsafe {
            as_dev.get_acceleration_structure_build_sizes(
                vk::AccelerationStructureBuildTypeKHR::DEVICE,
                &build_info,
                &max_primitive_counts,
                &mut size_info,
            );
        }
        let size = size_info.acceleration_structure_size.max(256);

        let buffer_info = vk::BufferCreateInfo::default()
            .size(size)
            .usage(vk::BufferUsageFlags::ACCELERATION_STRUCTURE_STORAGE_KHR | vk::BufferUsageFlags::SHADER_DEVICE_ADDRESS)
            .sharing_mode(vk::SharingMode::EXCLUSIVE);
        let buffer = unsafe { d.create_buffer(&buffer_info, None) }.map_err(|e| format!("vkCreateBuffer(AS): {e:?}"))?;
        let req = unsafe { d.get_buffer_memory_requirements(buffer) };
        let mem_index = find_memory_type(device, req.memory_type_bits, &[
            vk::MemoryPropertyFlags::DEVICE_LOCAL,
            vk::MemoryPropertyFlags::empty(),
        ]).ok_or_else(|| { unsafe { d.destroy_buffer(buffer, None); } "no suitable memory type for acceleration structure".to_string() })?;
        let mut alloc_flags = vk::MemoryAllocateFlagsInfo::default().flags(vk::MemoryAllocateFlags::DEVICE_ADDRESS);
        let alloc_info = vk::MemoryAllocateInfo::default().allocation_size(req.size).memory_type_index(mem_index).push_next(&mut alloc_flags);
        let memory = unsafe { d.allocate_memory(&alloc_info, None) }.map_err(|e| { unsafe { d.destroy_buffer(buffer,None); } format!("vkAllocateMemory(AS): {e:?}") })?;
        unsafe { d.bind_buffer_memory(buffer, memory, 0) }.map_err(|e| { unsafe { d.destroy_buffer(buffer,None); d.free_memory(memory,None);} format!("vkBindBufferMemory(AS): {e:?}") })?;

        let create_info = vk::AccelerationStructureCreateInfoKHR::default()
            .buffer(buffer)
            .offset(0)
            .size(size)
            .ty(ty);
        let handle = unsafe { as_dev.create_acceleration_structure(&create_info, None) }
            .map_err(|e| { unsafe { d.destroy_buffer(buffer,None); d.free_memory(memory,None);} format!("vkCreateAccelerationStructureKHR: {e:?}") })?;

        Ok(Box::new(Self { device: device_ptr, id: next_id(), handle, buffer, memory, size }))
    }

    pub fn device_address(&self) -> u64 {
        let device = unsafe { dev(self.device) };
        let as_dev = ash::khr::acceleration_structure::Device::new(device.instance(), device.device());
        let info = vk::AccelerationStructureDeviceAddressInfoKHR::default().acceleration_structure(self.handle);
        unsafe { as_dev.get_acceleration_structure_device_address(&info) }
    }
}

impl Drop for AccelerationStructure {
    fn drop(&mut self) {
        unsafe {
            let device = dev(self.device);
            let d = device.device();
            let _ = d.device_wait_idle();
            if self.handle != vk::AccelerationStructureKHR::null() {
                let as_dev = ash::khr::acceleration_structure::Device::new(device.instance(), d);
                as_dev.destroy_acceleration_structure(self.handle, None);
            }
            if self.buffer != vk::Buffer::null() { d.destroy_buffer(self.buffer, None); }
            if self.memory != vk::DeviceMemory::null() { d.free_memory(self.memory, None); }
        }
    }
}
