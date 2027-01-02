// ---------------------------------------------------------------------------
// Render pipeline
// ---------------------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct VertexBinding {
    pub binding: u32,
    pub stride: u32,
    pub input_rate: i32,
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct VertexAttribute {
    pub location: u32,
    pub binding: u32,
    pub format: i32,
    pub offset: u32,
}

#[derive(Clone, Debug)]
pub struct ColorAttachment {
    pub format: i32,
    pub write_mask: u32,
    pub blend_enable: u32,
    pub src_rgb: u32,
    pub dst_rgb: u32,
    pub op_rgb: u32,
    pub src_a: u32,
    pub dst_a: u32,
    pub op_a: u32,
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct PipelineKey {
    pub render_pass: RenderPassKey,
    pub depth: DepthStencilDesc,
    pub cull: u32,
    pub winding: u32,
    pub fill: u32,
    pub topology: u32,
    pub depth_clip: u32,
}

fn combine_depth_stencil(
    depth: Option<vk::Format>,
    stencil: Option<vk::Format>,
) -> Result<Option<vk::Format>, String> {
    Ok(match (depth, stencil) {
        (None, None) => None,
        (Some(d), None) => Some(d),
        (None, Some(s)) => Some(s),
        (Some(d), Some(s)) => {
            if d == s {
                Some(d)
            } else {
                match (d, s) {
                    (vk::Format::D16_UNORM, vk::Format::S8_UINT) => {
                        Some(vk::Format::D16_UNORM_S8_UINT)
                    }
                    (vk::Format::D32_SFLOAT, vk::Format::S8_UINT) => {
                        Some(vk::Format::D32_SFLOAT_S8_UINT)
                    }
                    (vk::Format::X8_D24_UNORM_PACK32, vk::Format::S8_UINT) => {
                        Some(vk::Format::D24_UNORM_S8_UINT)
                    }
                    (vk::Format::D24_UNORM_S8_UINT, vk::Format::S8_UINT) => {
                        Some(vk::Format::D24_UNORM_S8_UINT)
                    }
                    (vk::Format::D32_SFLOAT_S8_UINT, vk::Format::S8_UINT) => {
                        Some(vk::Format::D32_SFLOAT_S8_UINT)
                    }
                    _ => {
                        return Err(format!(
                            "unsupported depth/stencil format combination {d:?}/{s:?}"
                        ))
                    }
                }
            }
        }
    })
}

pub struct RenderPipeline {
    pub device: *mut VulkanDevice,
    pub id: u64,
    pub vs_module: vk::ShaderModule,
    pub fs_module: vk::ShaderModule,
    pub vs_entry: CString,
    pub fs_entry: CString,
    pub set_layouts: Vec<vk::DescriptorSetLayout>,
    pub layout: vk::PipelineLayout,
    pub set_bindings: [Vec<BindingMeta>; 2],
    pub colors: Vec<ColorAttachment>,
    pub depth_format: Option<vk::Format>,
    pub stencil_format: Option<vk::Format>,
    pub sample_count: u32,
    pub alpha_to_coverage: bool,
    pub alpha_to_one: bool,
    pub rasterization_enabled: bool,
    pub vertex_bindings: Vec<VertexBinding>,
    pub vertex_attributes: Vec<VertexAttribute>,
    pub pipelines: Mutex<HashMap<PipelineKey, usize>>,
}

impl RenderPipeline {
    pub fn create(
        device_ptr: *mut VulkanDevice,
        desc: &crate::metal::Navi3RenderPipelineDesc,
    ) -> Result<Box<Self>, String> {
        if device_ptr.is_null() {
            return Err("null Vulkan device".into());
        }
        if desc.vertex_function.is_null() || desc.fragment_function.is_null() {
            return Err("render pipeline requires vertex and fragment functions".into());
        }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        let vs = unsafe { &*(desc.vertex_function as *const ShaderFunction) };
        if vs.compiled.stage != msl::Stage::Vertex {
            return Err("vertex_function is not a vertex shader".into());
        }
        let fs = unsafe { &*(desc.fragment_function as *const ShaderFunction) };
        if fs.compiled.stage != msl::Stage::Fragment {
            return Err("fragment_function is not a fragment shader".into());
        }
        let vs_words = spirv_words(&vs.compiled.spirv)?;
        let fs_words = spirv_words(&fs.compiled.spirv)?;
        let vs_entry = CString::new(vs.compiled.entry_point.as_str())
            .map_err(|_| "bad vertex entry name".to_string())?;
        let fs_entry = CString::new(fs.compiled.entry_point.as_str())
            .map_err(|_| "bad fragment entry name".to_string())?;

        // Validate and translate the whole descriptor before creating any
        // Vulkan object so error paths cannot leak or leave partial state.
        if desc.color_count as usize > crate::metal::NAVI3_MAX_COLOR_ATTACHMENTS {
            return Err("too many color attachments".into());
        }
        if desc.color_count > 0 && desc.colors.is_null() {
            return Err("color attachment array is null".into());
        }
        let mut colors = Vec::new();
        for i in 0..desc.color_count as usize {
            let c = unsafe { &*desc.colors.add(i) };
            let format = mtl_pixel_format(c.pixel_format)?;
            let _ = blend_factor(c.source_rgb)?;
            let _ = blend_factor(c.destination_rgb)?;
            let _ = blend_factor(c.source_alpha)?;
            let _ = blend_factor(c.destination_alpha)?;
            let _ = blend_op(c.rgb_operation)?;
            let _ = blend_op(c.alpha_operation)?;
            colors.push(ColorAttachment {
                format: format.as_raw(),
                write_mask: color_write_mask(c.write_mask).as_raw(),
                blend_enable: c.blending_enabled,
                src_rgb: c.source_rgb,
                dst_rgb: c.destination_rgb,
                op_rgb: c.rgb_operation,
                src_a: c.source_alpha,
                dst_a: c.destination_alpha,
                op_a: c.alpha_operation,
            });
        }

        let depth_vk = if desc.depth_format != 0 {
            Some(mtl_pixel_format(desc.depth_format)?)
        } else {
            None
        };
        let stencil_vk = if desc.stencil_format != 0 {
            Some(mtl_pixel_format(desc.stencil_format)?)
        } else {
            None
        };
        let depth_format = combine_depth_stencil(depth_vk, stencil_vk)?;
        let stencil_format = stencil_vk;

        if desc.vertex_binding_count > 0 && desc.vertex_bindings.is_null() {
            return Err("vertex binding array is null".into());
        }
        let mut vertex_bindings = Vec::new();
        for i in 0..desc.vertex_binding_count as usize {
            let b = unsafe { &*desc.vertex_bindings.add(i) };
            let input_rate = match b.step_function {
                0 => vk::VertexInputRate::INSTANCE,
                1 => vk::VertexInputRate::VERTEX,
                2 => vk::VertexInputRate::INSTANCE,
                other => return Err(format!("unsupported MTLVertexStepFunction {other}")),
            };
            let stride = if b.step_function == 0 { 0 } else { b.stride };
            if stride % 4 != 0 {
                return Err(format!("vertex stride {stride} must be a multiple of 4"));
            }
            vertex_bindings.push(VertexBinding {
                binding: b.index,
                stride,
                input_rate: input_rate.as_raw(),
            });
        }
        if desc.vertex_attribute_count > 0 && desc.vertex_attributes.is_null() {
            return Err("vertex attribute array is null".into());
        }
        let mut vertex_attributes = Vec::new();
        for i in 0..desc.vertex_attribute_count as usize {
            let a = unsafe { &*desc.vertex_attributes.add(i) };
            let format = mtl_vertex_format(a.format)?;
            if !vertex_bindings.iter().any(|b| b.binding == a.binding) {
                return Err(format!(
                    "vertex attribute {} references missing buffer binding {}",
                    a.location, a.binding
                ));
            }
            vertex_attributes.push(VertexAttribute {
                location: a.location,
                binding: a.binding,
                format: format.as_raw(),
                offset: a.offset,
            });
        }
        let sample_count = if desc.sample_count != 0 {
            desc.sample_count
        } else if desc.raster_sample_count != 0 {
            desc.raster_sample_count
        } else {
            1
        };
        let _ = sample_count_flags(sample_count)?;

        let set_bindings = [
            collect_bindings(&vs.compiled, 0),
            collect_bindings(&fs.compiled, 1),
        ];

        let vs_module = unsafe {
            let info = vk::ShaderModuleCreateInfo::default().code(&vs_words);
            d.create_shader_module(&info, None)
                .map_err(|e| format!("vkCreateShaderModule(vertex): {e:?}"))?
        };
        let fs_module = match unsafe {
            let info = vk::ShaderModuleCreateInfo::default().code(&fs_words);
            d.create_shader_module(&info, None)
        } {
            Ok(m) => m,
            Err(e) => {
                unsafe { d.destroy_shader_module(vs_module, None) };
                return Err(format!("vkCreateShaderModule(fragment): {e:?}"));
            }
        };

        let set_layouts = match (|| -> Result<Vec<vk::DescriptorSetLayout>, String> {
            let mut v = Vec::new();
            for (i, bindings) in set_bindings.iter().enumerate() {
                let stage = if i == 0 {
                    vk::ShaderStageFlags::VERTEX
                } else {
                    vk::ShaderStageFlags::FRAGMENT
                };
                match create_set_layout(device, bindings, stage) {
                    Ok(l) => v.push(l),
                    Err(e) => {
                        for existing in &v {
                            unsafe { d.destroy_descriptor_set_layout(*existing, None) };
                        }
                        return Err(e);
                    }
                }
            }
            Ok(v)
        })() {
            Ok(v) => v,
            Err(e) => {
                unsafe {
                    d.destroy_shader_module(vs_module, None);
                    d.destroy_shader_module(fs_module, None);
                }
                return Err(e);
            }
        };
        let layout_info = vk::PipelineLayoutCreateInfo::default().set_layouts(&set_layouts);
        let layout = match unsafe { d.create_pipeline_layout(&layout_info, None) } {
            Ok(l) => l,
            Err(e) => {
                unsafe {
                    for l in &set_layouts {
                        d.destroy_descriptor_set_layout(*l, None);
                    }
                    d.destroy_shader_module(vs_module, None);
                    d.destroy_shader_module(fs_module, None);
                }
                return Err(format!("vkCreatePipelineLayout: {e:?}"));
            }
        };

        Ok(Box::new(Self {
            device: device_ptr,
            id: next_id(),
            vs_module,
            fs_module,
            vs_entry,
            fs_entry,
            set_layouts,
            layout,
            set_bindings,
            colors,
            depth_format,
            stencil_format,
            sample_count,
            alpha_to_coverage: desc.alpha_to_coverage != 0,
            alpha_to_one: desc.alpha_to_one != 0,
            rasterization_enabled: desc.rasterization_enabled != 0,
            vertex_bindings,
            vertex_attributes,
            pipelines: Mutex::new(HashMap::new()),
        }))
    }

    pub fn get_or_create_pipeline(
        &self,
        render_pass: vk::RenderPass,
        key: &PipelineKey,
        render_pass_key: &RenderPassKey,
    ) -> Result<vk::Pipeline, String> {
        if let Ok(map) = self.pipelines.lock() {
            if let Some(raw) = map.get(key) {
                return Ok(vk::Pipeline::from_raw(*raw as u64));
            }
        }
        let device = unsafe { dev(self.device) };
        let d = device.device();
        let topology = mtl_primitive_topology(key.topology)?;
        let cull = cull_mode(key.cull)?;
        let front_face = front_face(key.winding)?;

        let vs_stage = vk::PipelineShaderStageCreateInfo::default()
            .stage(vk::ShaderStageFlags::VERTEX)
            .module(self.vs_module)
            .name(&self.vs_entry);
        let fs_stage = vk::PipelineShaderStageCreateInfo::default()
            .stage(vk::ShaderStageFlags::FRAGMENT)
            .module(self.fs_module)
            .name(&self.fs_entry);
        let stages = [vs_stage, fs_stage];

        let bindings: Vec<vk::VertexInputBindingDescription> = self
            .vertex_bindings
            .iter()
            .map(|b| vk::VertexInputBindingDescription {
                binding: b.binding,
                stride: b.stride,
                input_rate: vk::VertexInputRate::from_raw(b.input_rate),
            })
            .collect();
        let attributes: Vec<vk::VertexInputAttributeDescription> = self
            .vertex_attributes
            .iter()
            .map(|a| vk::VertexInputAttributeDescription {
                location: a.location,
                binding: a.binding,
                format: vk::Format::from_raw(a.format),
                offset: a.offset,
            })
            .collect();
        let vertex_input = vk::PipelineVertexInputStateCreateInfo::default()
            .vertex_binding_descriptions(&bindings)
            .vertex_attribute_descriptions(&attributes);
        let input_assembly = vk::PipelineInputAssemblyStateCreateInfo::default()
            .topology(topology)
            .primitive_restart_enable(false);
        let viewport_state = vk::PipelineViewportStateCreateInfo::default()
            .viewport_count(1)
            .scissor_count(1);
        let raster = vk::PipelineRasterizationStateCreateInfo::default()
            .depth_clamp_enable(key.depth_clip != 0)
            .rasterizer_discard_enable(!self.rasterization_enabled)
            .polygon_mode(if key.fill == 1 { vk::PolygonMode::LINE } else { vk::PolygonMode::FILL })
            .cull_mode(cull)
            .front_face(front_face)
            .depth_bias_enable(true)
            .depth_bias_constant_factor(0.0)
            .depth_bias_clamp(0.0)
            .depth_bias_slope_factor(0.0)
            .line_width(1.0);
        let multisample = vk::PipelineMultisampleStateCreateInfo::default()
            .rasterization_samples(sample_count_flags(self.sample_count)?)
            .sample_shading_enable(false)
            .alpha_to_coverage_enable(self.alpha_to_coverage)
            .alpha_to_one_enable(self.alpha_to_one);

        let has_depth = render_pass_key.depth.is_some();
        let has_stencil = render_pass_key
            .depth
            .as_ref()
            .map(|d| d.4)
            .unwrap_or(false);
        let depth_compare = compare_op(key.depth.depth_compare_function)?;
        let depth_test = has_depth;
        let depth_write = has_depth && key.depth.depth_write_enabled != 0;
        let front = vk::StencilOpState {
            fail_op: stencil_op(key.depth.front.stencil_failure_operation)?,
            pass_op: stencil_op(key.depth.front.depth_stencil_pass_operation)?,
            depth_fail_op: stencil_op(key.depth.front.depth_failure_operation)?,
            compare_op: compare_op(key.depth.front.compare_function)?,
            compare_mask: key.depth.front.read_mask,
            write_mask: key.depth.front.write_mask,
            reference: 0,
        };
        let back = vk::StencilOpState {
            fail_op: stencil_op(key.depth.back.stencil_failure_operation)?,
            pass_op: stencil_op(key.depth.back.depth_stencil_pass_operation)?,
            depth_fail_op: stencil_op(key.depth.back.depth_failure_operation)?,
            compare_op: compare_op(key.depth.back.compare_function)?,
            compare_mask: key.depth.back.read_mask,
            write_mask: key.depth.back.write_mask,
            reference: 0,
        };
        let depth_stencil = vk::PipelineDepthStencilStateCreateInfo::default()
            .depth_test_enable(depth_test)
            .depth_write_enable(depth_write)
            .depth_compare_op(depth_compare)
            .depth_bounds_test_enable(false)
            .stencil_test_enable(has_stencil && key.depth.stencil_enabled != 0)
            .front(front)
            .back(back)
            .min_depth_bounds(0.0)
            .max_depth_bounds(1.0);

        let blend_attachments: Vec<vk::PipelineColorBlendAttachmentState> = self
            .colors
            .iter()
            .map(|c| -> Result<vk::PipelineColorBlendAttachmentState, String> {
                Ok(vk::PipelineColorBlendAttachmentState::default()
                    .blend_enable(c.blend_enable != 0)
                    .src_color_blend_factor(blend_factor(c.src_rgb)?)
                    .dst_color_blend_factor(blend_factor(c.dst_rgb)?)
                    .color_blend_op(blend_op(c.op_rgb)?)
                    .src_alpha_blend_factor(blend_factor(c.src_a)?)
                    .dst_alpha_blend_factor(blend_factor(c.dst_a)?)
                    .alpha_blend_op(blend_op(c.op_a)?)
                    .color_write_mask(vk::ColorComponentFlags::from_raw(c.write_mask as u32)))
            })
            .collect::<Result<Vec<_>, _>>()?;
        let color_blend = vk::PipelineColorBlendStateCreateInfo::default()
            .logic_op_enable(false)
            .logic_op(vk::LogicOp::COPY)
            .attachments(&blend_attachments)
            .blend_constants([0.0, 0.0, 0.0, 0.0]);
        let dynamic_states = [
            vk::DynamicState::VIEWPORT,
            vk::DynamicState::SCISSOR,
            vk::DynamicState::DEPTH_BIAS,
            vk::DynamicState::BLEND_CONSTANTS,
            vk::DynamicState::LINE_WIDTH,
            vk::DynamicState::STENCIL_REFERENCE,
        ];
        let dynamic_state = vk::PipelineDynamicStateCreateInfo::default().dynamic_states(&dynamic_states);

        let create_info = vk::GraphicsPipelineCreateInfo::default()
            .stages(&stages)
            .vertex_input_state(&vertex_input)
            .input_assembly_state(&input_assembly)
            .viewport_state(&viewport_state)
            .rasterization_state(&raster)
            .multisample_state(&multisample)
            .depth_stencil_state(&depth_stencil)
            .color_blend_state(&color_blend)
            .dynamic_state(&dynamic_state)
            .layout(self.layout)
            .render_pass(render_pass)
            .subpass(0);
        let pipeline = unsafe {
            d.create_graphics_pipelines(vk::PipelineCache::null(), &[create_info], None)
                .map_err(|(_, e)| format!("vkCreateGraphicsPipelines: {e:?}"))?
        }
        .into_iter()
        .next()
        .ok_or_else(|| "vkCreateGraphicsPipelines returned no pipeline".to_string())?;
        if let Ok(mut map) = self.pipelines.lock() {
            map.insert(key.clone(), pipeline.as_raw() as usize);
        }
        Ok(pipeline)
    }
}

impl Drop for RenderPipeline {
    fn drop(&mut self) {
        unsafe {
            let d = dev(self.device).device();
            let _ = d.device_wait_idle();
            if let Ok(mut map) = self.pipelines.lock() {
                for (_, raw) in map.drain() {
                    d.destroy_pipeline(vk::Pipeline::from_raw(raw as u64), None);
                }
            }
            d.destroy_pipeline_layout(self.layout, None);
            for l in &self.set_layouts {
                d.destroy_descriptor_set_layout(*l, None);
            }
            d.destroy_shader_module(self.vs_module, None);
            d.destroy_shader_module(self.fs_module, None);
        }
    }
}

// ---------------------------------------------------------------------------
// Compute pipeline
// ---------------------------------------------------------------------------

pub struct ComputePipeline {
    pub device: *mut VulkanDevice,
    pub id: u64,
    pub set_layout: vk::DescriptorSetLayout,
    pub layout: vk::PipelineLayout,
    pub bindings: Vec<BindingMeta>,
    pub spirv: Vec<u8>,
    pub entry: CString,
    pub workgroup_size: [u32; 3],
    pub threadgroup_slots: Vec<msl::ThreadgroupSlot>,
    shared_limit: u32,
    pub pipelines: Mutex<HashMap<([u32; 3], Vec<u32>), usize>>,
}

impl ComputePipeline {
    pub fn create(device_ptr: *mut VulkanDevice, function: &ShaderFunction) -> Result<Box<Self>, String> {
        if device_ptr.is_null() {
            return Err("null Vulkan device".into());
        }
        match function.compiled.stage {
            msl::Stage::Kernel => {}
            msl::Stage::Tile => {
                // Native Metal tile shaders are not implemented as Vulkan subpass inputs/imageblocks.
                // We accept tile-stage entry points only when lowered as compute-like kernels.
            }
            msl::Stage::Mesh | msl::Stage::Object => {
                return Err("mesh/object shaders are unsupported by Navi3 compute pipeline backend (no VK_EXT_mesh_shader pipeline path)".into());
            }
            msl::Stage::RayGeneration | msl::Stage::Intersection | msl::Stage::AnyHit
            | msl::Stage::ClosestHit | msl::Stage::Miss | msl::Stage::Callable => {
                return Err("ray tracing shaders are unsupported by Navi3 compute pipeline backend (no VK_KHR_ray_tracing_pipeline/acceleration structure integration)".into());
            }
            _ => return Err("compute pipeline requires a kernel (or tile-emulated kernel) function".into()),
        }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        let bindings = collect_bindings(&function.compiled, 0);
        let set_layout = create_set_layout(device, &bindings, vk::ShaderStageFlags::COMPUTE)?;
        let set_layouts = [set_layout];
        let layout_info = vk::PipelineLayoutCreateInfo::default().set_layouts(&set_layouts);
        let layout = match unsafe { d.create_pipeline_layout(&layout_info, None) } {
            Ok(l) => l,
            Err(e) => {
                unsafe { d.destroy_descriptor_set_layout(set_layout, None) };
                return Err(format!("vkCreatePipelineLayout: {e:?}"));
            }
        };
        let entry = CString::new(function.compiled.entry_point.as_str())
            .map_err(|_| "bad kernel entry name")?;
        let wg = function.compiled.workgroup_size;
        let workgroup_size = [wg[0].max(1), wg[1].max(1), wg[2].max(1)];
        Ok(Box::new(Self {
            device: device_ptr,
            id: next_id(),
            set_layout,
            layout,
            bindings,
            spirv: function.compiled.spirv.clone(),
            entry,
            workgroup_size,
            threadgroup_slots: function.compiled.threadgroup_slots.clone(),
            shared_limit: unsafe { device.instance().get_physical_device_properties(device.physical_device()) }
                .limits.max_compute_shared_memory_size,
            pipelines: Mutex::new(HashMap::new()),
        }))
    }

    pub fn get_or_create_pipeline(&self, local_size: [u32; 3], sizes: &HashMap<u32,u32>) -> Result<vk::Pipeline, String> {
        let local = [local_size[0].max(1), local_size[1].max(1), local_size[2].max(1)];
        let counts = threadgroup_counts(&self.threadgroup_slots,sizes,self.shared_limit)?;
        let key = (local, counts);
        let mut map = self.pipelines.lock().map_err(|_| "compute pipeline cache poisoned")?;
        if let Some(raw) = map.get(&key) {
            return Ok(vk::Pipeline::from_raw(*raw as u64));
        }
        let device = unsafe { dev(self.device) };
        let d = device.device();
        let mut words = spirv_words(&self.spirv)?;
        if local != self.workgroup_size {
            patch_local_size(&mut words, local);
        }
        let module = unsafe {
            let info = vk::ShaderModuleCreateInfo::default().code(&words);
            d.create_shader_module(&info, None)
                .map_err(|e| format!("vkCreateShaderModule(compute): {e:?}"))?
        };
        let entries: Vec<_> = self.threadgroup_slots.iter().enumerate().map(|(i,slot)| {
            vk::SpecializationMapEntry::default().constant_id(slot.spec_id).offset((i*4) as u32).size(4)
        }).collect();
        let data: Vec<_> = key.1.iter().flat_map(|v|v.to_ne_bytes()).collect();
        let spec = vk::SpecializationInfo::default().map_entries(&entries).data(&data);
        let mut stage = vk::PipelineShaderStageCreateInfo::default()
            .stage(vk::ShaderStageFlags::COMPUTE)
            .module(module)
            .name(&self.entry);
        if !entries.is_empty() { stage = stage.specialization_info(&spec); }
        let ci = vk::ComputePipelineCreateInfo::default()
            .stage(stage)
            .layout(self.layout);
        let result = unsafe {
            d.create_compute_pipelines(vk::PipelineCache::null(), &[ci], None)
        };
        unsafe { d.destroy_shader_module(module, None) };
        let pipeline = match result {
            Ok(mut v) => v.pop().ok_or_else(|| "vkCreateComputePipelines returned no pipeline".to_string())?,
            Err((_, e)) => return Err(format!("vkCreateComputePipelines: {e:?}")),
        };
        map.insert(key, pipeline.as_raw() as usize);
        Ok(pipeline)
    }
}

fn threadgroup_counts(slots: &[msl::ThreadgroupSlot], sizes: &HashMap<u32,u32>, limit: u32) -> Result<Vec<u32>,String> {
    let mut remaining = limit;
    slots.iter().map(|slot| {
        let &bytes = sizes.get(&slot.index).ok_or_else(|| format!("missing size for threadgroup({})",slot.index))?;
        remaining = remaining.checked_sub(bytes).ok_or("threadgroup memory exceeds Vulkan device limit")?;
        slot.elements(bytes)
    }).collect()
}

#[test]
fn shared_memory_specialization_limits() {
    let slots = [
        msl::ThreadgroupSlot { index: 2, stride: 16, spec_id: 65538 },
        msl::ThreadgroupSlot { index: 0, stride: 4, spec_id: 65536 },
    ];
    let sizes = HashMap::from([(0, 12), (2, 32)]);
    assert_eq!(threadgroup_counts(&slots, &sizes, 44).unwrap(), [2, 3]);
    assert!(threadgroup_counts(&slots, &sizes, 43).is_err());
    assert!(threadgroup_counts(&slots, &HashMap::from([(2, 32)]), 64).is_err());
    for invalid in [0, 15, 17] {
        assert!(threadgroup_counts(&slots, &HashMap::from([(2, invalid), (0, 4)]), 64).is_err());
    }
}

impl Drop for ComputePipeline {
    fn drop(&mut self) {
        unsafe {
            let d = dev(self.device).device();
            let _ = d.device_wait_idle();
            if let Ok(mut map) = self.pipelines.lock() {
                for (_, raw) in map.drain() {
                    d.destroy_pipeline(vk::Pipeline::from_raw(raw as u64), None);
                }
            }
            d.destroy_pipeline_layout(self.layout, None);
            d.destroy_descriptor_set_layout(self.set_layout, None);
        }
    }
}

// ---------------------------------------------------------------------------
// Queue
// ---------------------------------------------------------------------------

