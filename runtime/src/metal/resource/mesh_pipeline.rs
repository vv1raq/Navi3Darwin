// Mesh shader pipelines (VK_EXT_mesh_shader) and tile-shader compute emulation.
// Included by `resource/mod.rs` (shares its module scope/imports).

pub struct MeshPipeline {
    pub device: *mut VulkanDevice,
    pub id: u64,
    pub pipeline: vk::Pipeline,
    pub layout: vk::PipelineLayout,
    pub set_layouts: Vec<vk::DescriptorSetLayout>,
    pub set_bindings: Vec<Vec<BindingMeta>>, // set 0
    pub max_total_threads: u32,
}

impl MeshPipeline {
    pub fn create(
        device_ptr: *mut VulkanDevice,
        desc: &crate::metal::Navi3MeshPipelineDesc,
    ) -> Result<Box<Self>, String> {
        if device_ptr.is_null() { return Err("null Vulkan device".into()); }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        if !device.has_extension("VK_EXT_mesh_shader") {
            return Err("mesh shaders require VK_EXT_mesh_shader".into());
        }
        if desc.mesh_shader.is_null() { return Err("mesh_shader is required".into()); }
        let ms = unsafe { &*(desc.mesh_shader as *const ShaderFunction) };
        if ms.compiled.stage != msl::Stage::Mesh { return Err("mesh_shader must be a mesh shader".into()); }
        let ts = if desc.object_shader.is_null() { None } else {
            let f = unsafe { &*(desc.object_shader as *const ShaderFunction) };
            if f.compiled.stage != msl::Stage::Object { return Err("object_shader must be an object/task shader".into()); }
            Some(f)
        };
        let fs = if desc.fragment_shader.is_null() { None } else {
            let f = unsafe { &*(desc.fragment_shader as *const ShaderFunction) };
            if f.compiled.stage != msl::Stage::Fragment { return Err("fragment_shader must be a fragment shader".into()); }
            Some(f)
        };

        let mut bindings = collect_bindings(&ms.compiled, 0);
        for f in [ts, fs].into_iter().flatten() {
            for b in collect_bindings(&f.compiled, 0) { if !bindings.iter().any(|x| x.binding == b.binding) { bindings.push(b); } }
        }
        bindings.sort_by_key(|b| b.binding);
        let stage_flags = vk::ShaderStageFlags::MESH_EXT | vk::ShaderStageFlags::TASK_EXT | vk::ShaderStageFlags::FRAGMENT;
        let set_layout = create_set_layout(device, &bindings, stage_flags)?;
        let set_layouts = vec![set_layout];
        let layout_info = vk::PipelineLayoutCreateInfo::default().set_layouts(&set_layouts);
        let layout = unsafe { d.create_pipeline_layout(&layout_info, None) }
            .map_err(|e| { unsafe { d.destroy_descriptor_set_layout(set_layout,None); } format!("vkCreatePipelineLayout: {e:?}") })?;

        let mut modules: Vec<vk::ShaderModule> = Vec::new();
        let mut stages: Vec<vk::PipelineShaderStageCreateInfo> = Vec::new();
        let mut name_bufs: Vec<CString> = Vec::new();
        let mut push_stage = |f: &ShaderFunction, stage: vk::ShaderStageFlags| -> Result<(), String> {
            let words = spirv_words(&f.compiled.spirv)?;
            let info = vk::ShaderModuleCreateInfo::default().code(&words);
            let module = unsafe { d.create_shader_module(&info, None) }.map_err(|e| format!("vkCreateShaderModule: {e:?}"))?;
            let name = CString::new(f.compiled.entry_point.as_str()).map_err(|_| "bad entry point name".to_string())?;
            let name_ptr = name.as_ptr();
            name_bufs.push(name);
            modules.push(module);
            stages.push(vk::PipelineShaderStageCreateInfo::default().stage(stage).module(module).name(unsafe { CStr::from_ptr(name_ptr) }));
            Ok(())
        };
        if let Some(f) = ts { if let Err(e)=push_stage(f, vk::ShaderStageFlags::TASK_EXT) { unsafe{for m in &modules{d.destroy_shader_module(*m,None);} d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None);} return Err(e);} }
        if let Err(e)=push_stage(ms, vk::ShaderStageFlags::MESH_EXT) { unsafe{for m in &modules{d.destroy_shader_module(*m,None);} d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None);} return Err(e);} 
        if let Some(f) = fs { if let Err(e)=push_stage(f, vk::ShaderStageFlags::FRAGMENT) { unsafe{for m in &modules{d.destroy_shader_module(*m,None);} d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None);} return Err(e);} }

        // Minimal raster state; real rendering requires a compatible render pass / dynamic rendering.
        let viewport_state = vk::PipelineViewportStateCreateInfo::default().viewport_count(1).scissor_count(1);
        let raster = vk::PipelineRasterizationStateCreateInfo::default().polygon_mode(vk::PolygonMode::FILL).cull_mode(vk::CullModeFlags::NONE).front_face(vk::FrontFace::COUNTER_CLOCKWISE).line_width(1.0);
        let msaa = vk::PipelineMultisampleStateCreateInfo::default().rasterization_samples(vk::SampleCountFlags::TYPE_1);
        let depth = vk::PipelineDepthStencilStateCreateInfo::default();
        let color_blend_attachment = [vk::PipelineColorBlendAttachmentState::default().color_write_mask(vk::ColorComponentFlags::RGBA)];
        let color_blend = vk::PipelineColorBlendStateCreateInfo::default().attachments(&color_blend_attachment);
        let dyn_states = [vk::DynamicState::VIEWPORT, vk::DynamicState::SCISSOR];
        let dyn_state = vk::PipelineDynamicStateCreateInfo::default().dynamic_states(&dyn_states);

        // Prefer dynamic rendering when available (no render pass required).
        let mut rendering_info = vk::PipelineRenderingCreateInfo::default();
        let mut create_info = vk::GraphicsPipelineCreateInfo::default()
            .stages(&stages)
            .viewport_state(&viewport_state)
            .rasterization_state(&raster)
            .multisample_state(&msaa)
            .depth_stencil_state(&depth)
            .color_blend_state(&color_blend)
            .dynamic_state(&dyn_state)
            .layout(layout);
        let use_dynamic = device.has_extension("VK_KHR_dynamic_rendering");
        if use_dynamic {
            // no color/depth formats; caller must use compatible dynamic rendering setup
            create_info = create_info.push_next(&mut rendering_info);
        } else {
            // No render pass available here; mesh pipeline creation needs dynamic rendering support.
            unsafe { for m in &modules { d.destroy_shader_module(*m, None);} d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None); }
            return Err("mesh pipeline creation requires VK_KHR_dynamic_rendering (not enabled)".into());
        }

        let pipelines = unsafe { d.create_graphics_pipelines(vk::PipelineCache::null(), &[create_info], None) }
            .map_err(|(_, e)| { unsafe { for m in &modules { d.destroy_shader_module(*m,None);} d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None);} format!("vkCreateGraphicsPipelines(mesh): {e:?}") })?;
        let pipeline = pipelines[0];
        unsafe { for m in &modules { d.destroy_shader_module(*m, None); } }

        Ok(Box::new(Self {
            device: device_ptr,
            id: next_id(),
            pipeline,
            layout,
            set_layouts,
            set_bindings: vec![bindings],
            max_total_threads: desc.max_total_threads,
        }))
    }
}

impl Drop for MeshPipeline {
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

/// Tile shader "pipeline" implemented as compute-emulation.
/// Native Metal tile shaders (imageblocks/tile memory/framebuffer fetch) have no
/// Vulkan equivalent in this backend. We accept Tile/Kernel stage shaders and
/// dispatch them as compute work.
pub struct TilePipeline {
    pub device: *mut VulkanDevice,
    pub id: u64,
    pub pipeline: vk::Pipeline,
    pub layout: vk::PipelineLayout,
    pub set_layout: vk::DescriptorSetLayout,
    pub bindings: Vec<BindingMeta>,
    pub workgroup_size: [u32; 3],
}

impl TilePipeline {
    pub fn create(
        device_ptr: *mut VulkanDevice,
        desc: &crate::metal::Navi3TilePipelineDesc,
    ) -> Result<Box<Self>, String> {
        if device_ptr.is_null() { return Err("null Vulkan device".into()); }
        if desc.tile_shader.is_null() { return Err("tile_shader is required (compute-emulation path expects a tile/kernel ShaderFunction)".into()); }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        let f = unsafe { &*(desc.tile_shader as *const ShaderFunction) };
        match f.compiled.stage {
            msl::Stage::Tile | msl::Stage::Kernel => {}
            _ => return Err("tile pipeline requires a tile or kernel shader (compute-emulation; no native Vulkan tile shaders)".into()),
        }
        let bindings = collect_bindings(&f.compiled, 0);
        let set_layout = create_set_layout(device, &bindings, vk::ShaderStageFlags::COMPUTE)?;
        let set_layouts = [set_layout];
        let layout_info = vk::PipelineLayoutCreateInfo::default().set_layouts(&set_layouts);
        let layout = unsafe { d.create_pipeline_layout(&layout_info, None) }
            .map_err(|e| { unsafe { d.destroy_descriptor_set_layout(set_layout,None); } format!("vkCreatePipelineLayout(tile): {e:?}") })?;

        let words = spirv_words(&f.compiled.spirv)?;
        let sm_info = vk::ShaderModuleCreateInfo::default().code(&words);
        let module = unsafe { d.create_shader_module(&sm_info, None) }
            .map_err(|e| { unsafe { d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None);} format!("vkCreateShaderModule(tile): {e:?}") })?;
        let entry = CString::new(f.compiled.entry_point.as_str()).map_err(|_| "bad tile entry name".to_string())?;
        let stage = vk::PipelineShaderStageCreateInfo::default().stage(vk::ShaderStageFlags::COMPUTE).module(module).name(&entry);
        let cp = vk::ComputePipelineCreateInfo::default().stage(stage).layout(layout);
        let pipelines = unsafe { d.create_compute_pipelines(vk::PipelineCache::null(), &[cp], None) }
            .map_err(|(_, e)| { unsafe { d.destroy_shader_module(module,None); d.destroy_pipeline_layout(layout,None); d.destroy_descriptor_set_layout(set_layout,None);} format!("vkCreateComputePipelines(tile): {e:?}") })?;
        let pipeline = pipelines[0];
        unsafe { d.destroy_shader_module(module, None); }
        let wg = f.compiled.workgroup_size;
        let workgroup_size = [wg[0].max(1), wg[1].max(1), wg[2].max(1)];
        Ok(Box::new(Self { device: device_ptr, id: next_id(), pipeline, layout, set_layout, bindings, workgroup_size }))
    }
}

impl Drop for TilePipeline {
    fn drop(&mut self) {
        unsafe {
            let d = dev(self.device).device();
            let _ = d.device_wait_idle();
            if self.pipeline != vk::Pipeline::null() { d.destroy_pipeline(self.pipeline, None); }
            if self.layout != vk::PipelineLayout::null() { d.destroy_pipeline_layout(self.layout, None); }
            if self.set_layout != vk::DescriptorSetLayout::null() { d.destroy_descriptor_set_layout(self.set_layout, None); }
        }
    }
}
