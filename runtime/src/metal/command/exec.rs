fn create_descriptor_pool(
    device: &VulkanDevice,
    commands: &[Command],
) -> Result<vk::DescriptorPool, String> {
    let mut total_sets: u32 = 0;
    let mut counts: HashMap<vk::DescriptorType, u32> = HashMap::new();
    let mut record_set = |counts: &mut HashMap<vk::DescriptorType, u32>, sets: &mut u32, metas: &[BindingMeta]| {
        if metas.is_empty() {
            return;
        }
        *sets = sets.saturating_add(1);
        for m in metas {
            let e = counts.entry(m.descriptor_type).or_insert(0);
            *e = e.saturating_add(1);
        }
    };
    let mut current_render: Option<*const RenderPipeline> = None;
    let mut current_compute: Option<*const ComputePipeline> = None;
    let mut current_rt: Option<*const RayTracingPipeline> = None;
    let mut current_mesh: Option<*const MeshPipeline> = None;
    let mut current_tile: Option<*const TilePipeline> = None;
    for cmd in commands {
        match cmd {
            Command::BeginRender(_) => current_render = None,
            Command::EndRender => current_render = None,
            Command::SetRenderPipeline(p) => {
                current_render = if p.is_null() { None } else { Some(*p as *const _) };
            }
            Command::Draw { .. } | Command::DrawIndexed { .. } | Command::DrawIndirect { .. } | Command::DrawIndexedIndirect { .. } => {
                if let Some(p) = current_render {
                    let pipeline = unsafe { &*p };
                    for set in &pipeline.set_bindings { record_set(&mut counts, &mut total_sets, set); }
                }
            }
            Command::BeginCompute => current_compute = None,
            Command::EndCompute => current_compute = None,
            Command::SetComputePipeline(p) => {
                current_compute = if p.is_null() { None } else { Some(*p as *const _) };
            }
            Command::Dispatch { .. } | Command::DispatchIndirect { .. } => {
                if let Some(p) = current_compute {
                    let pipeline = unsafe { &*p };
                    record_set(&mut counts, &mut total_sets, &pipeline.bindings);
                }
            }
            Command::BeginRayTracing => current_rt = None,
            Command::EndRayTracing => current_rt = None,
            Command::SetRayTracingPipeline(p) => { current_rt = if p.is_null() { None } else { Some(*p as *const _) }; }
            Command::TraceRays { .. } => {
                if let Some(p) = current_rt {
                    let pipeline = unsafe { &*p };
                    for set in &pipeline.set_bindings { record_set(&mut counts, &mut total_sets, set); }
                }
            }
            Command::BeginMesh => current_mesh = None,
            Command::EndMesh => current_mesh = None,
            Command::SetMeshPipeline(p) => { current_mesh = if p.is_null() { None } else { Some(*p as *const _) }; }
            Command::DrawMeshTasks { .. } | Command::DrawMeshTasksIndirect { .. } => {
                if let Some(p) = current_mesh {
                    let pipeline = unsafe { &*p };
                    for set in &pipeline.set_bindings { record_set(&mut counts, &mut total_sets, set); }
                }
            }
            Command::BeginTile => current_tile = None,
            Command::EndTile => current_tile = None,
            Command::SetTilePipeline(p) => { current_tile = if p.is_null() { None } else { Some(*p as *const _) }; }
            Command::DispatchTileGroups { .. } => {
                if let Some(p) = current_tile {
                    let pipeline = unsafe { &*p };
                    record_set(&mut counts, &mut total_sets, &pipeline.bindings);
                }
            }
            _ => {}
        }
    }
    let max_sets = total_sets.max(1).saturating_add(1);
    let mut sizes: Vec<vk::DescriptorPoolSize> = counts
        .into_iter()
        .map(|(ty, count)| vk::DescriptorPoolSize {
            ty,
            descriptor_count: count.max(1).saturating_add(2),
        })
        .collect();
    if sizes.is_empty() {
        sizes.push(vk::DescriptorPoolSize {
            ty: vk::DescriptorType::UNIFORM_BUFFER,
            descriptor_count: 1,
        });
    }
    let info = vk::DescriptorPoolCreateInfo::default()
        .max_sets(max_sets)
        .pool_sizes(&sizes);
    unsafe {
        device
            .device()
            .create_descriptor_pool(&info, None)
            .map_err(|e| format!("vkCreateDescriptorPool: {e:?}"))
    }
}

fn transition_texture(
    device: &VulkanDevice,
    cmd: vk::CommandBuffer,
    texture: &Texture,
    new_layout: vk::ImageLayout,
) -> Result<(), String> {
    let mut guard = texture
        .layout
        .lock()
        .map_err(|_| "texture layout lock poisoned".to_string())?;
    let old = *guard;
    if old == new_layout {
        return Ok(());
    }
    let barrier = vk::ImageMemoryBarrier::default()
        .old_layout(old)
        .new_layout(new_layout)
        .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
        .dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
        .image(texture.image)
        .subresource_range(texture.subresource_range())
        .src_access_mask(vk::AccessFlags::MEMORY_READ | vk::AccessFlags::MEMORY_WRITE)
        .dst_access_mask(vk::AccessFlags::MEMORY_READ | vk::AccessFlags::MEMORY_WRITE);
    unsafe {
        device.device().cmd_pipeline_barrier(
            cmd,
            vk::PipelineStageFlags::ALL_COMMANDS,
            vk::PipelineStageFlags::ALL_COMMANDS,
            vk::DependencyFlags::empty(),
            &[],
            &[],
            &[barrier],
        );
    }
    *guard = new_layout;
    Ok(())
}

struct RenderState {
    key: RenderPassKey,
    render_pass: vk::RenderPass,
    framebuffer: vk::Framebuffer,
    area: (u32, u32),
}

#[derive(Clone, Copy, PartialEq, Eq, Hash)]
enum ResourceKey {
    Buffer(u32),
    Texture(u32),
    Sampler(u32),
    Argument(u32,u32),
}

impl ResourceKey {
    fn for_binding(meta: &BindingMeta) -> Self {
        let n = meta.msl_index;
        if let Some(parent) = meta.argument_buffer { return Self::Argument(parent,n); }
        match meta.kind {
            BindingKind::StorageBuffer | BindingKind::UniformBuffer => Self::Buffer(n),
            BindingKind::StorageImage | BindingKind::SampledImage => Self::Texture(n),
            BindingKind::Sampler => Self::Sampler(n),
        }
    }
}

struct Exec<'a> {
    device: &'a VulkanDevice,
    cmd: vk::CommandBuffer,
    desc_pool: vk::DescriptorPool,
    bindings: [HashMap<ResourceKey, Bound>; 3],
    render: Option<RenderState>,
    render_pipeline: Option<*mut RenderPipeline>,
    depth_state: Option<*mut DepthStencilState>,
    cull: u32,
    winding: u32,
    fill: u32,
    depth_clip: u32,
    viewport: (f32, f32, f32, f32, f32, f32),
    scissor: (i32, i32, u32, u32),
    depth_bias: (f32, f32, f32),
    blend_color: [f32; 4],
    stencil_reference: u32,
    compute_pipeline: Option<*mut ComputePipeline>,
    threadgroup_bytes: HashMap<u32,u32>,
    in_compute: bool,
    in_blit: bool,
    rt_pipeline: Option<*mut RayTracingPipeline>,
    in_ray_tracing: bool,
    mesh_pipeline: Option<*mut MeshPipeline>,
    in_mesh: bool,
    tile_pipeline: Option<*mut TilePipeline>,
    in_tile: bool,
}

impl<'a> Exec<'a> {
    fn new(device: &'a VulkanDevice, cmd: vk::CommandBuffer, desc_pool: vk::DescriptorPool) -> Self {
        Self {
            device,
            cmd,
            desc_pool,
            bindings: [HashMap::new(), HashMap::new(), HashMap::new()],
            render: None,
            render_pipeline: None,
            depth_state: None,
            cull: 0,
            winding: 0,
            fill: 0,
            depth_clip: 0,
            viewport: (0.0, 0.0, 0.0, 0.0, 0.0, 1.0),
            scissor: (0, 0, 0, 0),
            depth_bias: (0.0, 0.0, 0.0),
            blend_color: [0.0; 4],
            stencil_reference: 0,
            compute_pipeline: None,
            threadgroup_bytes: HashMap::new(),
            in_compute: false,
            in_blit: false,
            rt_pipeline: None,
            in_ray_tracing: false,
            mesh_pipeline: None,
            in_mesh: false,
            tile_pipeline: None,
            in_tile: false,
        }
    }

    fn cleanup(&mut self) {
        if self.render.is_some() {
            let _ = self.end_render();
        }
        if self.in_compute {
            self.in_compute = false;
        }
        if self.in_blit {
            self.in_blit = false;
        }
        if self.in_ray_tracing {
            self.in_ray_tracing = false;
            self.rt_pipeline = None;
        }
        if self.in_mesh {
            self.in_mesh = false;
            self.mesh_pipeline = None;
        }
        if self.in_tile {
            self.in_tile = false;
            self.tile_pipeline = None;
        }
    }

    fn run(&mut self, commands: &[Command]) -> Result<(), String> {
        for cmd in commands {
            match cmd {
                Command::BeginRender(state) => self.begin_render(state)?,
                Command::EndRender => self.end_render()?,
                Command::SetRenderPipeline(p) => {
                    if (*p).is_null() {
                        return Err("null render pipeline".into());
                    }
                    self.render_pipeline = Some(*p);
                }
                Command::SetDepthStencil(s) => self.depth_state = Some(*s),
                Command::SetCull(v) => self.cull = *v,
                Command::SetWinding(v) => self.winding = *v,
                Command::SetFill(v) => self.fill = *v,
                Command::SetDepthClip(v) => self.depth_clip = *v,
                Command::SetViewport { x, y, w, h, znear, zfar } => {
                    self.viewport = (*x, *y, *w, *h, *znear, *zfar);
                }
                Command::SetScissor { x, y, w, h } => {
                    self.scissor = (*x, *y, *w, *h);
                }
                Command::SetDepthBias { constant, slope, clamp } => {
                    self.depth_bias = (*constant, *slope, *clamp);
                }
                Command::SetBlendColor { r, g, b, a } => {
                    self.blend_color = [*r, *g, *b, *a];
                }
                Command::SetStencilReference(v) => self.stencil_reference = *v,
                Command::BindBuffer { stage, index, buffer, offset } => {
                    if *stage > 2 {
                        return Err(format!("invalid buffer stage {stage}"));
                    }
                    let map = &mut self.bindings[*stage as usize];
                    map.retain(|key,_| !matches!(key, ResourceKey::Argument(parent,_) if parent == index));
                    if (*buffer).is_null() {
                        map.remove(&ResourceKey::Buffer(*index));
                    } else {
                        map.insert(ResourceKey::Buffer(*index), Bound::Buffer(*buffer, *offset));
                        let b = unsafe { &**buffer };
                        let slots = b.arguments.lock().map_err(|_| "argument buffer lock failed")?;
                        for (&addr, &value) in slots.iter() {
                            let Some(delta) = addr.checked_sub(*offset) else { continue };
                            if delta % 32 == 0 && delta / 32 < 256 {
                                map.insert(ResourceKey::Argument(*index,(delta/32) as u32),value);
                            }
                        }
                    }
                }
                Command::BindTexture { stage, index, texture } => {
                    if *stage > 2 {
                        return Err(format!("invalid texture stage {stage}"));
                    }
                    let map = &mut self.bindings[*stage as usize];
                    if (*texture).is_null() {
                        map.remove(&ResourceKey::Texture(*index));
                    } else {
                        map.insert(ResourceKey::Texture(*index), Bound::Texture(*texture));
                    }
                }
                Command::BindSampler { stage, index, sampler } => {
                    if *stage > 2 {
                        return Err(format!("invalid sampler stage {stage}"));
                    }
                    let map = &mut self.bindings[*stage as usize];
                    if (*sampler).is_null() {
                        map.remove(&ResourceKey::Sampler(*index));
                    } else {
                        map.insert(ResourceKey::Sampler(*index), Bound::Sampler(*sampler));
                    }
                }
                Command::BindArgumentBuffer { stage, index, buffer, offset } => {
                    if *stage > 2 {
                        return Err(format!("invalid argument buffer stage {stage}"));
                    }
                    if (*buffer).is_null() {
                        return Err("null argument buffer".into());
                    }
                    self.bindings[*stage as usize].retain(|k,_| !matches!(k,ResourceKey::Argument(parent,_) if parent==index));
                    // Decode Tier 2 argument slots from host-visible buffer contents.
                    // Slot layout (32 bytes): u64 kind, u64 value(handle), u64 offset, u64 length
                    // kind: 0=buffer, 1=texture, 2=sampler, 3=constant bytes inline (no descriptor binding)
                    //       0xFFFF_FFFF_FFFF_FFFF=end marker.
                    // This is Navi3's Tier-2 materialization contract (not full Metal argument-buffer ABI).
                    unsafe {
                        let b = &*(*buffer);
                        let base = b.mapped as *const u8;
                        if base.is_null() {
                            return Err("argument buffer must be host-visible/mapped for Tier 2 decoding (CPU-side materialization)".into());
                        }
                        let total = b.size as u64;
                        let mut off = *offset;
                        if off > total { return Err(format!("argument buffer offset {off} is outside buffer size {total}")); }
                        let slot_size: u64 = 32;
                        // Read up to 256 slots max for safety.
                        for slot_idx in 0u32..256u32 {
                            if total - off < slot_size { break; }
                            let slot = ResourceKey::Argument(*index,slot_idx);
                            let p = base.add(off as usize);
                            let mut raw = [0u8; 32];
                            std::ptr::copy_nonoverlapping(p, raw.as_mut_ptr(), 32);
                            let kind = u64::from_le_bytes(raw[0..8].try_into().unwrap());
                            let value = u64::from_le_bytes(raw[8..16].try_into().unwrap());
                            let aoff = u64::from_le_bytes(raw[16..24].try_into().unwrap());
                            let alen = u64::from_le_bytes(raw[24..32].try_into().unwrap());
                            match kind {
                                0 => { // buffer
                                    if value != 0 {
                                        if alen != 0 {
                                            let end = aoff.checked_add(alen).ok_or_else(|| "argument buffer slot has overflowing buffer range".to_string())?;
                                            let buf = &*(value as *mut Buffer);
                                            if end > buf.size { return Err(format!("argument buffer slot {slot_idx} range [{aoff},{end}) exceeds buffer size {}", buf.size)); }
                                        }
                                        self.bindings[*stage as usize].insert(slot, Bound::Buffer(value as *mut Buffer, aoff));
                                    }
                                }
                                1 => { // texture
                                    if value != 0 {
                                        self.bindings[*stage as usize].insert(slot, Bound::Texture(value as *mut Texture));
                                    }
                                }
                                2 => { // sampler
                                    if value != 0 {
                                        self.bindings[*stage as usize].insert(slot, Bound::Sampler(value as *mut Sampler));
                                    }
                                }
                                3 => { /* constant bytes inline: no descriptor binding materialized */ }
                                0xFFFF_FFFF_FFFF_FFFF => break, // end marker
                                _ => break, // unknown kind: stop decoding (forward-compatible)
                            }
                            off = off.checked_add(slot_size).ok_or_else(|| "argument buffer slot offset overflow".to_string())?;
                        }
                    }
                }
                Command::Draw { primitive, vertex_start, vertex_count, instance_count, base_instance } => {
                    self.draw(*primitive, *vertex_start, *vertex_count, *instance_count, *base_instance)?;
                }
                Command::DrawIndexed {
                    primitive,
                    index_count,
                    index_type,
                    index_buffer,
                    index_offset,
                    vertex_start,
                    instance_count,
                    base_instance,
                } => {
                    self.draw_indexed(
                        *primitive,
                        *index_count,
                        *index_type,
                        *index_buffer,
                        *index_offset,
                        *vertex_start,
                        *instance_count,
                        *base_instance,
                    )?;
                }
                Command::DrawIndirect { buffer, offset, draw_count, stride } => {
                    self.draw_indirect(*buffer, *offset, *draw_count, *stride)?;
                }
                Command::DrawIndexedIndirect { buffer, offset, draw_count, stride, index_buffer, index_type } => {
                    self.draw_indexed_indirect(*buffer, *offset, *draw_count, *stride, *index_buffer, *index_type)?;
                }
                Command::DispatchIndirect { buffer, offset, local } => {
                    self.dispatch_indirect(*buffer, *offset, *local)?;
                }
                Command::BeginCompute => {
                    if self.render.is_some() {
                        return Err("cannot begin compute inside a render encoder".into());
                    }
                    self.in_compute = true;
                    self.threadgroup_bytes.clear();
                    self.compute_pipeline = None;
                    self.bindings[2].clear();
                }
                Command::ComputeBarrier => {
                    if !self.in_compute {
                        return Err("memory barrier outside a compute encoder".into());
                    }
                    // Cover storage resources and shader-generated indirect arguments.
                    let barrier = vk::MemoryBarrier::default()
                        .src_access_mask(vk::AccessFlags::MEMORY_WRITE)
                        .dst_access_mask(vk::AccessFlags::MEMORY_READ | vk::AccessFlags::MEMORY_WRITE);
                    unsafe {
                        self.device.device().cmd_pipeline_barrier(
                            self.cmd,
                            vk::PipelineStageFlags::ALL_COMMANDS,
                            vk::PipelineStageFlags::ALL_COMMANDS,
                            vk::DependencyFlags::empty(),
                            &[barrier], &[], &[],
                        );
                    }
                }
                Command::EndCompute => {
                    self.in_compute = false;
                    self.compute_pipeline = None;
                }
                Command::SetThreadgroupMemory { index, bytes } => {
                    if !self.in_compute { return Err("threadgroup memory outside compute encoder".into()); }
                    self.threadgroup_bytes.insert(*index,*bytes);
                }
                Command::SetComputePipeline(p) => {
                    if (*p).is_null() {
                        return Err("null compute pipeline".into());
                    }
                    self.compute_pipeline = Some(*p);
                }
                Command::Dispatch { groups, local } => self.dispatch(*groups, *local)?,
                Command::BeginBlit => {
                    if self.render.is_some() {
                        return Err("cannot begin blit inside a render encoder".into());
                    }
                    self.in_blit = true;
                }
                Command::EndBlit => self.in_blit = false,
                Command::CopyBuffer { src, src_offset, dst, dst_offset, size } => {
                    self.copy_buffer(*src, *src_offset, *dst, *dst_offset, *size)?;
                }
                Command::FillBuffer { dst, offset, size, value } => {
                    self.fill_buffer(*dst, *offset, *size, *value)?;
                }
                Command::CopyTexture {
                    src,
                    src_slice,
                    src_level,
                    src_origin,
                    dst,
                    dst_slice,
                    dst_level,
                    dst_origin,
                    size,
                } => {
                    self.copy_texture(
                        *src, *src_slice, *src_level, *src_origin,
                        *dst, *dst_slice, *dst_level, *dst_origin, *size,
                    )?;
                }
                Command::BufferToTexture {
                    src,
                    src_offset,
                    bytes_per_row,
                    bytes_per_image,
                    size,
                    dst,
                    dst_slice,
                    dst_level,
                    dst_origin,
                } => {
                    self.copy_buffer_to_texture(
                        *src, *src_offset, *bytes_per_row, *bytes_per_image, *size,
                        *dst, *dst_slice, *dst_level, *dst_origin,
                    )?;
                }
                Command::TextureToBuffer {
                    src,
                    src_slice,
                    src_level,
                    src_origin,
                    size,
                    dst,
                    dst_offset,
                    bytes_per_row,
                    bytes_per_image,
                } => {
                    self.copy_texture_to_buffer(
                        *src, *src_slice, *src_level, *src_origin, *size,
                        *dst, *dst_offset, *bytes_per_row, *bytes_per_image,
                    )?;
                }
                Command::GenerateMipmaps(tex) => self.generate_mipmaps(*tex)?,
                // ---- Ray tracing ----
                Command::BeginRayTracing => {
                    if self.render.is_some() || self.in_compute || self.in_mesh || self.in_tile || self.in_ray_tracing {
                        return Err("cannot begin ray tracing inside another encoder".into());
                    }
                    self.in_ray_tracing = true;
                    self.rt_pipeline = None;
                }
                Command::EndRayTracing => {
                    if !self.in_ray_tracing { return Err("endRayTracing without active ray tracing encoder".into()); }
                    self.in_ray_tracing = false;
                    self.rt_pipeline = None;
                }
                Command::SetRayTracingPipeline(p) => {
                    if !self.in_ray_tracing { return Err("setRayTracingPipeline requires an active ray tracing encoder".into()); }
                    if (*p).is_null() { return Err("null ray tracing pipeline".into()); }
                    self.rt_pipeline = Some(*p);
                }
                Command::BuildAccelerationStructure(info) => {
                    self.encode_as_build(*info, false)?;
                }
                Command::RefitAccelerationStructure(info) => {
                    self.encode_as_build(*info, true)?;
                }
                Command::CopyAccelerationStructure { src, dst, mode } => {
                    if !self.in_ray_tracing { return Err("copyAccelerationStructure requires an active ray tracing encoder".into()); }
                    if (*src).is_null() || (*dst).is_null() { return Err("copyAccelerationStructure requires src and dst".into()); }
                    let s = unsafe { &*(*src) };
                    let d_as = unsafe { &*(*dst) };
                    let as_dev = ash::khr::acceleration_structure::Device::new(self.device.instance(), self.device.device());
                    let copy_mode = if *mode == 1 { vk::CopyAccelerationStructureModeKHR::COMPACT } else { vk::CopyAccelerationStructureModeKHR::CLONE };
                    let info = vk::CopyAccelerationStructureInfoKHR::default()
                        .src(s.handle)
                        .dst(d_as.handle)
                        .mode(copy_mode);
                    unsafe { as_dev.cmd_copy_acceleration_structure(self.cmd, &info) };
                }
                Command::WriteAccelerationStructureSizes { src, dst_buffer, offset, size_data_type } => {
                    if !self.in_ray_tracing { return Err("writeAccelerationStructureSizes requires an active ray tracing encoder".into()); }
                    if (*src).is_null() || (*dst_buffer).is_null() { return Err("writeAccelerationStructureSizes requires src and dst_buffer".into()); }
                    let s = unsafe { &*(*src) };
                    let b = unsafe { &*(*dst_buffer) };
                    let as_dev = ash::khr::acceleration_structure::Device::new(self.device.instance(), self.device.device());
                    let query_pool_info = vk::QueryPoolCreateInfo::default()
                        .query_type(vk::QueryType::ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR)
                        .query_count(1);
                    let d = self.device.device();
                    let qp = unsafe { d.create_query_pool(&query_pool_info, None) }.map_err(|e| format!("vkCreateQueryPool(AS size): {e:?}"))?;
                    unsafe { d.cmd_reset_query_pool(self.cmd, qp, 0, 1) };
                    unsafe { as_dev.cmd_write_acceleration_structures_properties(self.cmd, &[s.handle], vk::QueryType::ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, qp, 0) };
                    // Copy query result into buffer (u64 or u32).
                    let flags = if *size_data_type == 1 { vk::QueryResultFlags::empty() } else { vk::QueryResultFlags::TYPE_64 };
                    let stride = if *size_data_type == 1 { 4u64 } else { 8u64 };
                    unsafe { d.cmd_copy_query_pool_results(self.cmd, qp, 0, 1, b.handle, *offset, stride, flags | vk::QueryResultFlags::WAIT) };
                    unsafe { d.destroy_query_pool(qp, None) };
                }
                Command::TraceRays {
                    raygen_sbt_buffer, raygen_offset, raygen_stride,
                    miss_sbt_buffer, miss_offset, miss_stride, miss_count: _,
                    hit_sbt_buffer, hit_offset, hit_stride, hit_count: _,
                    callable_sbt_buffer, callable_offset, callable_stride, callable_count: _,
                    width, height, depth,
                } => {
                    if !self.in_ray_tracing { return Err("traceRays requires an active ray tracing encoder".into()); }
                    let pipeline_ptr = self.rt_pipeline.ok_or_else(|| "traceRays requires a ray tracing pipeline to be set".to_string())?;
                    let pipeline = unsafe { &*pipeline_ptr };
                    let d = self.device.device();
                    let bda = ash::khr::buffer_device_address::Device::new(self.device.instance(), d);
                    let rt_dev = ash::khr::ray_tracing_pipeline::Device::new(self.device.instance(), d);
                    unsafe { d.cmd_bind_pipeline(self.cmd, vk::PipelineBindPoint::RAY_TRACING_KHR, pipeline.pipeline); }
                    if !pipeline.set_bindings.is_empty() && !pipeline.set_bindings[0].is_empty() {
                        let set = self.build_descriptor_set(pipeline.set_layouts[0], &pipeline.set_bindings[0], &self.bindings[2])?;
                        if !set.is_null() {
                            unsafe { d.cmd_bind_descriptor_sets(self.cmd, vk::PipelineBindPoint::RAY_TRACING_KHR, pipeline.layout, 0, &[set], &[]); }
                        }
                    }
                    let addr = |buf: *mut Buffer, off: u64| -> Result<u64, String> {
                        if buf.is_null() { return Ok(0); }
                        let b = unsafe { &*buf };
                        Ok(unsafe { bda.get_buffer_device_address(&vk::BufferDeviceAddressInfo::default().buffer(b.handle)) } + off)
                    };
                    let rg = vk::StridedDeviceAddressRegionKHR { device_address: addr(*raygen_sbt_buffer, *raygen_offset)?, stride: *raygen_stride, size: *raygen_stride };
                    let ms = vk::StridedDeviceAddressRegionKHR { device_address: addr(*miss_sbt_buffer, *miss_offset)?, stride: *miss_stride, size: (*miss_stride).saturating_mul(1) };
                    let hg = vk::StridedDeviceAddressRegionKHR { device_address: addr(*hit_sbt_buffer, *hit_offset)?, stride: *hit_stride, size: (*hit_stride).saturating_mul(1) };
                    let cg = vk::StridedDeviceAddressRegionKHR { device_address: addr(*callable_sbt_buffer, *callable_offset)?, stride: *callable_stride, size: (*callable_stride).saturating_mul(1) };
                    unsafe { rt_dev.cmd_trace_rays(self.cmd, &rg, &ms, &hg, &cg, *width, *height, *depth); }
                }
                // ---- Mesh shaders ----
                Command::BeginMesh => {
                    if self.render.is_some() || self.in_compute || self.in_ray_tracing || self.in_tile || self.in_mesh {
                        return Err("cannot begin mesh inside another encoder".into());
                    }
                    self.in_mesh = true;
                    self.mesh_pipeline = None;
                }
                Command::EndMesh => {
                    if !self.in_mesh { return Err("endMesh without active mesh encoder".into()); }
                    self.in_mesh = false;
                    self.mesh_pipeline = None;
                }
                Command::SetMeshPipeline(p) => {
                    if !self.in_mesh && self.render.is_none() { return Err("setMeshPipeline requires an active mesh or render encoder".into()); }
                    if (*p).is_null() { return Err("null mesh pipeline".into()); }
                    self.mesh_pipeline = Some(*p);
                }
                Command::DrawMeshTasks { group_count_x, group_count_y, group_count_z } => {
                    if !self.in_mesh && self.render.is_none() { return Err("drawMeshTasks requires an active mesh or render encoder".into()); }
                    let pipeline_ptr = self.mesh_pipeline.ok_or_else(|| "drawMeshTasks requires a mesh pipeline to be set".to_string())?;
                    let pipeline = unsafe { &*pipeline_ptr };
                    let d = self.device.device();
                    unsafe { d.cmd_bind_pipeline(self.cmd, vk::PipelineBindPoint::GRAPHICS, pipeline.pipeline); }
                    if !pipeline.set_bindings.is_empty() && !pipeline.set_bindings[0].is_empty() {
                        let set = self.build_descriptor_set(pipeline.set_layouts[0], &pipeline.set_bindings[0], &self.bindings[2])?;
                        if !set.is_null() {
                            unsafe { d.cmd_bind_descriptor_sets(self.cmd, vk::PipelineBindPoint::GRAPHICS, pipeline.layout, 0, &[set], &[]); }
                        }
                    }
                    let mesh_dev = ash::ext::mesh_shader::Device::new(self.device.instance(), d);
                    unsafe { mesh_dev.cmd_draw_mesh_tasks(self.cmd, *group_count_x, *group_count_y, *group_count_z); }
                }
                Command::DrawMeshTasksIndirect { buffer, offset, draw_count, stride } => {
                    if !self.in_mesh && self.render.is_none() { return Err("drawMeshTasksIndirect requires an active mesh or render encoder".into()); }
                    let pipeline_ptr = self.mesh_pipeline.ok_or_else(|| "drawMeshTasksIndirect requires a mesh pipeline to be set".to_string())?;
                    let pipeline = unsafe { &*pipeline_ptr };
                    if (*buffer).is_null() { return Err("drawMeshTasksIndirect requires a buffer".into()); }
                    let d = self.device.device();
                    unsafe { d.cmd_bind_pipeline(self.cmd, vk::PipelineBindPoint::GRAPHICS, pipeline.pipeline); }
                    if !pipeline.set_bindings.is_empty() && !pipeline.set_bindings[0].is_empty() {
                        let set = self.build_descriptor_set(pipeline.set_layouts[0], &pipeline.set_bindings[0], &self.bindings[2])?;
                        if !set.is_null() {
                            unsafe { d.cmd_bind_descriptor_sets(self.cmd, vk::PipelineBindPoint::GRAPHICS, pipeline.layout, 0, &[set], &[]); }
                        }
                    }
                    let mesh_dev = ash::ext::mesh_shader::Device::new(self.device.instance(), d);
                    let b = unsafe { &*(*buffer) };
                    unsafe { mesh_dev.cmd_draw_mesh_tasks_indirect(self.cmd, b.handle, *offset, *draw_count, *stride); }
                }
                // ---- Tile shaders (compute-emulation path) ----
                Command::BeginTile => {
                    if self.render.is_some() || self.in_compute || self.in_ray_tracing || self.in_mesh || self.in_tile {
                        return Err("cannot begin tile shading inside another encoder".into());
                    }
                    self.in_tile = true;
                    self.tile_pipeline = None;
                }
                Command::EndTile => {
                    if !self.in_tile { return Err("endTile without active tile encoder".into()); }
                    self.in_tile = false;
                    self.tile_pipeline = None;
                }
                Command::SetTilePipeline(p) => {
                    if !self.in_tile { return Err("setTilePipeline requires an active tile encoder".into()); }
                    if (*p).is_null() { return Err("null tile pipeline".into()); }
                    self.tile_pipeline = Some(*p);
                }
                Command::DispatchTileGroups { groups } => {
                    if !self.in_tile { return Err("dispatchTileGroups requires an active tile encoder".into()); }
                    let pipeline_ptr = self.tile_pipeline.ok_or_else(|| "dispatchTileGroups requires a tile pipeline to be set (compute-emulation)".to_string())?;
                    let pipeline = unsafe { &*pipeline_ptr };
                    let d = self.device.device();
                    unsafe { d.cmd_bind_pipeline(self.cmd, vk::PipelineBindPoint::COMPUTE, pipeline.pipeline); }
                    if !pipeline.bindings.is_empty() {
                        let set = self.build_descriptor_set(pipeline.set_layout, &pipeline.bindings, &self.bindings[2])?;
                        if !set.is_null() {
                            unsafe { d.cmd_bind_descriptor_sets(self.cmd, vk::PipelineBindPoint::COMPUTE, pipeline.layout, 0, &[set], &[]); }
                        }
                    }
                    unsafe { d.cmd_dispatch(self.cmd, groups[0].max(1), groups[1].max(1), groups[2].max(1)); }
                }
                Command::Present(tex) => {
                    if (*tex).is_null() {
                        return Err("present has no texture".into());
                    }
                    // Presentation to a real drawable is handled by the plugin
                    // (readback/scanout); the command itself only ensures the
                    // GPU work producing the texture has completed before the
                    // queue fence is waited on.
                }
            }
        }
        Ok(())
    }

    fn begin_render(&mut self, state: &RenderPassState) -> Result<(), String> {
        if self.render.is_some() {
            return Err("render encoder already active".into());
        }
        if state.colors.is_empty() && state.depth.is_none() {
            return Err("render pass has no attachments".into());
        }
        if state.width == 0 || state.height == 0 {
            return Err("render pass has zero extent".into());
        }
        let device = self.device;
        let d = device.device();
        let mut color_keys = Vec::new();
        let mut color_textures = Vec::new();
        for att in &state.colors {
            if att.texture.is_null() {
                return Err("render pass color attachment is null".into());
            }
            let tex = unsafe { &*att.texture };
            if tex.samples == vk::SampleCountFlags::TYPE_1 || true {
                color_keys.push((
                    tex.format.as_raw() as i32,
                    tex.samples.as_raw() as u32,
                    att.load_action,
                    att.store_action,
                ));
            }
            color_textures.push((att.texture, att.load_action, att.store_action, att.clear));
        }
        let depth_key = if let Some(depth_att) = &state.depth {
            if depth_att.texture.is_null() {
                return Err("render pass depth attachment is null".into());
            }
            let tex = unsafe { &*depth_att.texture };
            let has_stencil = tex.aspect.contains(vk::ImageAspectFlags::STENCIL);
            if state.has_stencil && !state.stencil_texture.is_null() && state.stencil_texture != depth_att.texture {
                return Err("separate depth and stencil textures are not supported".into());
            }
            Some((
                tex.format.as_raw() as i32,
                tex.samples.as_raw() as u32,
                depth_att.load_action,
                depth_att.store_action,
                has_stencil,
                state.stencil_load_action,
                state.stencil_store_action,
            ))
        } else {
            if !state.stencil_texture.is_null() {
                return Err("stencil attachment without depth attachment".into());
            }
            None
        };
        let key = RenderPassKey {
            colors: color_keys,
            depth: depth_key,
        };
        let render_pass = get_or_create_render_pass(self.device as *const VulkanDevice as *mut VulkanDevice, &key)?;
        // Transition attachments into the layouts expected by the render pass.
        for (ptr, _, _, _) in &color_textures {
            let tex = unsafe { &**ptr };
            transition_texture(device, self.cmd, tex, vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL)?;
        }
        if let Some(att) = &state.depth {
            let tex = unsafe { &*att.texture };
            transition_texture(device, self.cmd, tex, vk::ImageLayout::DEPTH_STENCIL_ATTACHMENT_OPTIMAL)?;
        }
        let mut views: Vec<vk::ImageView> = color_textures
            .iter()
            .map(|(p, _, _, _)| unsafe { (**p).view })
            .collect();
        if let Some(att) = &state.depth {
            views.push(unsafe { (*att.texture).view });
        }
        let fb_info = vk::FramebufferCreateInfo::default()
            .render_pass(render_pass)
            .attachments(&views)
            .width(state.width)
            .height(state.height)
            .layers(state.layers.max(1));
        let framebuffer = unsafe {
            d.create_framebuffer(&fb_info, None)
                .map_err(|e| format!("vkCreateFramebuffer: {e:?}"))?
        };
        let mut clear_values: Vec<vk::ClearValue> = color_textures
            .iter()
            .map(|(_, _, _, clear)| {
                vk::ClearValue {
                    color: vk::ClearColorValue {
                        float32: [clear[0] as f32, clear[1] as f32, clear[2] as f32, clear[3] as f32],
                    },
                }
            })
            .collect();
        if state.depth.is_some() {
            clear_values.push(vk::ClearValue {
                depth_stencil: vk::ClearDepthStencilValue {
                    depth: state.clear_depth,
                    stencil: state.clear_stencil,
                },
            });
        }
        let rp_begin = vk::RenderPassBeginInfo::default()
            .render_pass(render_pass)
            .framebuffer(framebuffer)
            .render_area(vk::Rect2D {
                offset: vk::Offset2D { x: 0, y: 0 },
                extent: vk::Extent2D { width: state.width, height: state.height },
            })
            .clear_values(&clear_values);
        unsafe {
            d.cmd_begin_render_pass(self.cmd, &rp_begin, vk::SubpassContents::INLINE);
        }
        self.render = Some(RenderState {
            key,
            render_pass,
            framebuffer,
            area: (state.width, state.height),
        });
        self.render_pipeline = None;
        self.depth_state = None;
        self.cull = 0;
        self.winding = 0;
        self.fill = 0;
        self.depth_clip = 0;
        self.viewport = (0.0, 0.0, state.width as f32, state.height as f32, 0.0, 1.0);
        self.scissor = (0, 0, state.width, state.height);
        self.depth_bias = (0.0, 0.0, 0.0);
        self.blend_color = [0.0; 4];
        self.stencil_reference = 0;
        self.bindings[0].clear();
        self.bindings[1].clear();
        Ok(())
    }

    fn end_render(&mut self) -> Result<(), String> {
        let Some(render) = self.render.take() else {
            return Err("end render encoder without active render pass".into());
        };
        let d = self.device.device();
        unsafe {
            d.cmd_end_render_pass(self.cmd);
            d.destroy_framebuffer(render.framebuffer, None);
        }
        self.render_pipeline = None;
        Ok(())
    }

    fn build_descriptor_set(
        &self,
        layout: vk::DescriptorSetLayout,
        bindings_meta: &[BindingMeta],
        stage_bound: &HashMap<ResourceKey, Bound>,
    ) -> Result<vk::DescriptorSet, String> {
        if bindings_meta.is_empty() {
            return Ok(vk::DescriptorSet::null());
        }
        let d = self.device.device();
        let layouts = [layout];
        let alloc = vk::DescriptorSetAllocateInfo::default()
            .descriptor_pool(self.desc_pool)
            .set_layouts(&layouts);
        let sets = unsafe {
            d.allocate_descriptor_sets(&alloc)
                .map_err(|e| format!("vkAllocateDescriptorSets: {e:?}"))?
        };
        let desc_set = sets[0];
        let mut buffer_infos: Vec<vk::DescriptorBufferInfo> = Vec::with_capacity(bindings_meta.len());
        let mut image_infos: Vec<vk::DescriptorImageInfo> = Vec::with_capacity(bindings_meta.len());
        enum InfoRef {
            Buffer(usize),
            Image(usize),
        }
        struct WriteRef {
            binding: u32,
            ty: vk::DescriptorType,
            info: InfoRef,
        }
        let mut writes = Vec::with_capacity(bindings_meta.len());
        for meta in bindings_meta {
            match meta.kind {
                BindingKind::UniformBuffer | BindingKind::StorageBuffer => {
                    let bound = stage_bound
                        .get(&ResourceKey::for_binding(meta))
                        .ok_or_else(|| format!("missing buffer binding {}", meta.binding))?;
                    let Bound::Buffer(ptr, offset) = *bound else {
                        return Err(format!("binding {} is not a buffer", meta.binding));
                    };
                    if ptr.is_null() {
                        return Err(format!("binding {} has a null buffer", meta.binding));
                    }
                    let buffer = unsafe { &*ptr };
                    if offset >= buffer.size {
                        return Err(format!(
                            "buffer binding {} offset {} exceeds buffer size {}",
                            meta.binding, offset, buffer.size
                        ));
                    }
                    let idx = buffer_infos.len();
                    buffer_infos.push(vk::DescriptorBufferInfo {
                        buffer: buffer.handle,
                        offset,
                        range: buffer.size - offset,
                    });
                    writes.push(WriteRef {
                        binding: meta.binding,
                        ty: meta.descriptor_type,
                        info: InfoRef::Buffer(idx),
                    });
                }
                BindingKind::SampledImage | BindingKind::StorageImage => {
                    let bound = stage_bound
                        .get(&ResourceKey::for_binding(meta))
                        .ok_or_else(|| format!("missing texture binding {}", meta.binding))?;
                    let Bound::Texture(ptr) = *bound else {
                        return Err(format!("binding {} is not a texture", meta.binding));
                    };
                    if ptr.is_null() {
                        return Err(format!("binding {} has a null texture", meta.binding));
                    }
                    let tex = unsafe { &*ptr };
                    let layout = if meta.kind == BindingKind::StorageImage {
                        vk::ImageLayout::GENERAL
                    } else {
                        vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL
                    };
                    transition_texture(self.device, self.cmd, tex, layout)?;
                    let idx = image_infos.len();
                    image_infos.push(vk::DescriptorImageInfo {
                        sampler: vk::Sampler::null(),
                        image_view: tex.view,
                        image_layout: layout,
                    });
                    writes.push(WriteRef {
                        binding: meta.binding,
                        ty: meta.descriptor_type,
                        info: InfoRef::Image(idx),
                    });
                }
                BindingKind::Sampler => {
                    let bound = stage_bound
                        .get(&ResourceKey::for_binding(meta))
                        .ok_or_else(|| format!("missing sampler binding {}", meta.binding))?;
                    let Bound::Sampler(ptr) = *bound else {
                        return Err(format!("binding {} is not a sampler", meta.binding));
                    };
                    if ptr.is_null() {
                        return Err(format!("binding {} has a null sampler", meta.binding));
                    }
                    let sampler = unsafe { &*ptr };
                    let idx = image_infos.len();
                    image_infos.push(vk::DescriptorImageInfo {
                        sampler: sampler.handle,
                        image_view: vk::ImageView::null(),
                        image_layout: vk::ImageLayout::UNDEFINED,
                    });
                    writes.push(WriteRef {
                        binding: meta.binding,
                        ty: meta.descriptor_type,
                        info: InfoRef::Image(idx),
                    });
                }
            }
        }
        let write_sets: Vec<vk::WriteDescriptorSet> = writes
            .iter()
            .map(|w| {
                let mut ws = vk::WriteDescriptorSet::default()
                    .dst_set(desc_set)
                    .dst_binding(w.binding)
                    .dst_array_element(0)
                    .descriptor_count(1)
                    .descriptor_type(w.ty);
                match w.info {
                    InfoRef::Buffer(i) => {
                        ws.p_buffer_info = &buffer_infos[i] as *const _;
                    }
                    InfoRef::Image(i) => {
                        ws.p_image_info = &image_infos[i] as *const _;
                    }
                }
                ws
            })
            .collect();
        unsafe {
            d.update_descriptor_sets(&write_sets, &[]);
        }
        Ok(desc_set)
    }

    #[allow(clippy::too_many_arguments)]
    fn draw(
        &mut self,
        primitive: u32,
        vertex_start: u32,
        vertex_count: u32,
        instance_count: u32,
        base_instance: u32,
    ) -> Result<(), String> {
        let render = self.render.as_ref().ok_or_else(|| "draw outside a render encoder".to_string())?;
        let pipeline_ptr = self.render_pipeline.ok_or_else(|| "draw without a render pipeline".to_string())?;
        let pipeline = unsafe { &*pipeline_ptr };
        self.validate_pipeline_formats(pipeline, &render.key)?;
        let depth_desc = match self.depth_state {
            Some(p) if !p.is_null() => unsafe { (*p).desc },
            _ => DepthStencilDesc::default(),
        };
        let key = PipelineKey {
            render_pass: render.key.clone(),
            depth: depth_desc,
            cull: self.cull,
            winding: self.winding,
            fill: self.fill,
            topology: primitive,
            depth_clip: self.depth_clip,
        };
        let render_pass_handle = render.render_pass;
        let rp_key = render.key.clone();
        let vk_pipeline = pipeline.get_or_create_pipeline(render_pass_handle, &key, &rp_key)?;
        let d = self.device.device();
        if self.viewport.2 <= 0.0 || self.viewport.3 <= 0.0 || self.scissor.2 == 0 || self.scissor.3 == 0 {
            return Ok(());
        }
        unsafe {
            d.cmd_bind_pipeline(self.cmd, vk::PipelineBindPoint::GRAPHICS, vk_pipeline);
            let vp = [vk::Viewport {
                x: self.viewport.0,
                // Metal clip space has +Y up with a top-left viewport origin;
                // Vulkan NDC has +Y down. A negative viewport height (core in
                // Vulkan 1.1) reproduces Metal's screen orientation.
                y: self.viewport.1 + self.viewport.3,
                width: self.viewport.2,
                height: -self.viewport.3,
                min_depth: self.viewport.4,
                max_depth: self.viewport.5,
            }];
            d.cmd_set_viewport(self.cmd, 0, &vp);
            let area_w = render.area.0 as i32;
            let area_h = render.area.1 as i32;
            let sx = self.scissor.0.max(0);
            let sy = self.scissor.1.max(0);
            let sw = (self.scissor.0 + self.scissor.2 as i32 - sx).max(0).min(area_w - sx).max(0) as u32;
            let sh = (self.scissor.1 + self.scissor.3 as i32 - sy).max(0).min(area_h - sy).max(0) as u32;
            if sw == 0 || sh == 0 {
                return Ok(());
            }
            let sc = [vk::Rect2D {
                offset: vk::Offset2D { x: sx, y: sy },
                extent: vk::Extent2D { width: sw, height: sh },
            }];
            d.cmd_set_scissor(self.cmd, 0, &sc);
            d.cmd_set_depth_bias(self.cmd, self.depth_bias.0, self.depth_bias.2, self.depth_bias.1);
            d.cmd_set_blend_constants(self.cmd, &self.blend_color);
            d.cmd_set_stencil_reference(self.cmd, vk::StencilFaceFlags::FRONT_AND_BACK, self.stencil_reference);
            // Vertex buffers.
            for vb in &pipeline.vertex_bindings {
                let bound = self.bindings[0]
                    .get(&ResourceKey::Buffer(vb.binding))
                    .ok_or_else(|| format!("missing vertex buffer binding {}", vb.binding))?;
                let Bound::Buffer(ptr, offset) = *bound else {
                    return Err(format!("vertex binding {} is not a buffer", vb.binding));
                };
                if ptr.is_null() {
                    return Err(format!("vertex binding {} has a null buffer", vb.binding));
                }
                let buffer = unsafe { &*ptr };
                if offset >= buffer.size {
                    return Err(format!("vertex buffer offset {} out of range", offset));
                }
                d.cmd_bind_vertex_buffers(self.cmd, vb.binding, &[buffer.handle], &[offset]);
            }
            // Descriptor sets.
            let mut sets: Vec<vk::DescriptorSet> = Vec::new();
            let mut first_set = 0u32;
            let set0 = self.build_descriptor_set(
                pipeline.set_layouts[0],
                &pipeline.set_bindings[0],
                &self.bindings[0],
            )?;
            let set1 = self.build_descriptor_set(
                pipeline.set_layouts[1],
                &pipeline.set_bindings[1],
                &self.bindings[1],
            )?;
            if !set0.is_null() {
                sets.push(set0);
            }
            if !set1.is_null() {
                if sets.is_empty() {
                    first_set = 1;
                }
                sets.push(set1);
            }
            if !sets.is_empty() {
                d.cmd_bind_descriptor_sets(
                    self.cmd,
                    vk::PipelineBindPoint::GRAPHICS,
                    pipeline.layout,
                    first_set,
                    &sets,
                    &[],
                );
            }
        }
        if vertex_count == 0 || instance_count == 0 {
            return Ok(());
        }
        unsafe {
            d.cmd_draw(self.cmd, vertex_count, instance_count, vertex_start, base_instance);
        }
        Ok(())
    }

    fn validate_pipeline_formats(
        &self,
        pipeline: &RenderPipeline,
        key: &RenderPassKey,
    ) -> Result<(), String> {
        if pipeline.colors.len() != key.colors.len() {
            return Err(format!(
                "pipeline has {} color attachments but render pass has {}",
                pipeline.colors.len(),
                key.colors.len()
            ));
        }
        for (i, color) in pipeline.colors.iter().enumerate() {
            if color.format != key.colors[i].0 {
                return Err(format!(
                    "pipeline color attachment {i} format {} does not match render pass format {}",
                    color.format, key.colors[i].0
                ));
            }
        }
        let _ = pipeline.stencil_format;
        let pipeline_depth = pipeline.depth_format.map(|f| f.as_raw() as i32);
        match (&key.depth, pipeline_depth) {
            (Some((fmt, _, _, _, _, _, _)), Some(pfmt)) if *fmt == pfmt => {}
            (None, None) => {}
            (Some((fmt, _, _, _, _, _, _)), Some(pfmt)) => {
                return Err(format!(
                    "pipeline depth format {pfmt} does not match render pass format {fmt}"
                ))
            }
            (Some(_), None) => {
                return Err("pipeline has no depth attachment format but render pass has depth".into())
            }
            (None, Some(_)) => {
                return Err("pipeline expects a depth attachment but render pass has none".into())
            }
        }
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn draw_indexed(
        &mut self,
        primitive: u32,
        index_count: u32,
        index_type_raw: u32,
        index_buffer: *mut Buffer,
        index_offset: u64,
        vertex_start: i32,
        instance_count: u32,
        base_instance: u32,
    ) -> Result<(), String> {
        if index_count == 0 || instance_count == 0 {
            return Ok(());
        }
        if index_buffer.is_null() {
            return Err("indexed draw with null index buffer".into());
        }
        let ib = unsafe { &*index_buffer };
        let element_size = match index_type_raw {
            0 => 2u64,
            1 => 4u64,
            other => return Err(format!("unsupported MTLIndexType {other}")),
        };
        let needed = index_count as u64 * element_size;
        if index_offset.checked_add(needed).map(|end| end > ib.size).unwrap_or(true) {
            return Err("index buffer range out of bounds".into());
        }
        // Record index binding through the same path as a normal draw so all
        // state validation is shared. We bind the index buffer right before
        // the indexed draw call.
        let render_key = self
            .render
            .as_ref()
            .ok_or_else(|| "indexed draw outside a render encoder".to_string())?
            .key
            .clone();
        let pipeline_ptr = self
            .render_pipeline
            .ok_or_else(|| "indexed draw without a render pipeline".to_string())?;
        let pipeline = unsafe { &*pipeline_ptr };
        self.validate_pipeline_formats(pipeline, &render_key)?;
        let depth_desc = match self.depth_state {
            Some(p) if !p.is_null() => unsafe { (*p).desc },
            _ => DepthStencilDesc::default(),
        };
        let key = PipelineKey {
            render_pass: render_key.clone(),
            depth: depth_desc,
            cull: self.cull,
            winding: self.winding,
            fill: self.fill,
            topology: primitive,
            depth_clip: self.depth_clip,
        };
        let render = self.render.as_ref().unwrap();
        let vk_pipeline = pipeline.get_or_create_pipeline(render.render_pass, &key, &render_key)?;
        let d = self.device.device();
        if self.viewport.2 <= 0.0 || self.viewport.3 <= 0.0 || self.scissor.2 == 0 || self.scissor.3 == 0 {
            return Ok(());
        }
        unsafe {
            d.cmd_bind_pipeline(self.cmd, vk::PipelineBindPoint::GRAPHICS, vk_pipeline);
            let vp = [vk::Viewport {
                x: self.viewport.0,
                // Metal clip space has +Y up with a top-left viewport origin;
                // Vulkan NDC has +Y down. A negative viewport height (core in
                // Vulkan 1.1) reproduces Metal's screen orientation.
                y: self.viewport.1 + self.viewport.3,
                width: self.viewport.2,
                height: -self.viewport.3,
                min_depth: self.viewport.4,
                max_depth: self.viewport.5,
            }];
            d.cmd_set_viewport(self.cmd, 0, &vp);
            let area_w = render.area.0 as i32;
            let area_h = render.area.1 as i32;
            let sx = self.scissor.0.max(0);
            let sy = self.scissor.1.max(0);
            let sw = (self.scissor.0 + self.scissor.2 as i32 - sx).max(0).min(area_w - sx).max(0) as u32;
            let sh = (self.scissor.1 + self.scissor.3 as i32 - sy).max(0).min(area_h - sy).max(0) as u32;
            if sw == 0 || sh == 0 {
                return Ok(());
            }
            let sc = [vk::Rect2D {
                offset: vk::Offset2D { x: sx, y: sy },
                extent: vk::Extent2D { width: sw, height: sh },
            }];
            d.cmd_set_scissor(self.cmd, 0, &sc);
            d.cmd_set_depth_bias(self.cmd, self.depth_bias.0, self.depth_bias.2, self.depth_bias.1);
            d.cmd_set_blend_constants(self.cmd, &self.blend_color);
            d.cmd_set_stencil_reference(self.cmd, vk::StencilFaceFlags::FRONT_AND_BACK, self.stencil_reference);
            for vb in &pipeline.vertex_bindings {
                let bound = self.bindings[0]
                    .get(&ResourceKey::Buffer(vb.binding))
                    .ok_or_else(|| format!("missing vertex buffer binding {}", vb.binding))?;
                let Bound::Buffer(ptr, offset) = *bound else {
                    return Err(format!("vertex binding {} is not a buffer", vb.binding));
                };
                if ptr.is_null() {
                    return Err(format!("vertex binding {} has a null buffer", vb.binding));
                }
                let buffer = unsafe { &*ptr };
                if offset >= buffer.size {
                    return Err(format!("vertex buffer offset {} out of range", offset));
                }
                d.cmd_bind_vertex_buffers(self.cmd, vb.binding, &[buffer.handle], &[offset]);
            }
            let mut sets: Vec<vk::DescriptorSet> = Vec::new();
            let mut first_set = 0u32;
            let set0 = self.build_descriptor_set(
                pipeline.set_layouts[0],
                &pipeline.set_bindings[0],
                &self.bindings[0],
            )?;
            let set1 = self.build_descriptor_set(
                pipeline.set_layouts[1],
                &pipeline.set_bindings[1],
                &self.bindings[1],
            )?;
            if !set0.is_null() {
                sets.push(set0);
            }
            if !set1.is_null() {
                if sets.is_empty() {
                    first_set = 1;
                }
                sets.push(set1);
            }
            if !sets.is_empty() {
                d.cmd_bind_descriptor_sets(
                    self.cmd,
                    vk::PipelineBindPoint::GRAPHICS,
                    pipeline.layout,
                    first_set,
                    &sets,
                    &[],
                );
            }
            let it = index_type(index_type_raw)?;
            d.cmd_bind_index_buffer(self.cmd, ib.handle, index_offset, it);
            d.cmd_draw_indexed(
                self.cmd,
                index_count,
                instance_count,
                0,
                vertex_start,
                base_instance,
            );
        }
        Ok(())
    }

    fn bind_graphics_state(&mut self, primitive: u32) -> Result<(*mut RenderPipeline, vk::Pipeline), String> {
        let render = self.render.as_ref().ok_or_else(|| "draw outside a render encoder".to_string())?;
        let pipeline_ptr = self.render_pipeline.ok_or_else(|| "draw without a render pipeline".to_string())?;
        let pipeline = unsafe { &*pipeline_ptr };
        self.validate_pipeline_formats(pipeline, &render.key)?;
        let depth_desc = match self.depth_state {
            Some(p) if !p.is_null() => unsafe { (*p).desc },
            _ => DepthStencilDesc::default(),
        };
        let key = PipelineKey {
            render_pass: render.key.clone(),
            depth: depth_desc,
            cull: self.cull,
            winding: self.winding,
            fill: self.fill,
            topology: primitive,
            depth_clip: self.depth_clip,
        };
        let render_pass_handle = render.render_pass;
        let rp_key = render.key.clone();
        let vk_pipeline = pipeline.get_or_create_pipeline(render_pass_handle, &key, &rp_key)?;
        let d = self.device.device();
        unsafe {
            d.cmd_bind_pipeline(self.cmd, vk::PipelineBindPoint::GRAPHICS, vk_pipeline);
            let vp = [vk::Viewport {
                x: self.viewport.0,
                y: self.viewport.1 + self.viewport.3,
                width: self.viewport.2,
                height: -self.viewport.3,
                min_depth: self.viewport.4,
                max_depth: self.viewport.5,
            }];
            d.cmd_set_viewport(self.cmd, 0, &vp);
            let area_w = render.area.0 as i32;
            let area_h = render.area.1 as i32;
            let sx = self.scissor.0.max(0);
            let sy = self.scissor.1.max(0);
            let sw = (self.scissor.0 + self.scissor.2 as i32 - sx).max(0).min(area_w - sx).max(0) as u32;
            let sh = (self.scissor.1 + self.scissor.3 as i32 - sy).max(0).min(area_h - sy).max(0) as u32;
            let sc = [vk::Rect2D {
                offset: vk::Offset2D { x: sx, y: sy },
                extent: vk::Extent2D { width: sw, height: sh },
            }];
            d.cmd_set_scissor(self.cmd, 0, &sc);
            d.cmd_set_depth_bias(self.cmd, self.depth_bias.0, self.depth_bias.2, self.depth_bias.1);
            d.cmd_set_blend_constants(self.cmd, &self.blend_color);
            d.cmd_set_stencil_reference(self.cmd, vk::StencilFaceFlags::FRONT_AND_BACK, self.stencil_reference);
            for vb in &pipeline.vertex_bindings {
                let bound = self.bindings[0]
                    .get(&ResourceKey::Buffer(vb.binding))
                    .ok_or_else(|| format!("missing vertex buffer binding {}", vb.binding))?;
                let Bound::Buffer(ptr, offset) = *bound else {
                    return Err(format!("vertex binding {} is not a buffer", vb.binding));
                };
                if ptr.is_null() { return Err(format!("vertex binding {} has a null buffer", vb.binding)); }
                let buffer = &*ptr;
                if offset >= buffer.size { return Err(format!("vertex buffer offset {} out of range", offset)); }
                d.cmd_bind_vertex_buffers(self.cmd, vb.binding, &[buffer.handle], &[offset]);
            }
            let mut sets: Vec<vk::DescriptorSet> = Vec::new();
            let mut first_set = 0u32;
            let set0 = self.build_descriptor_set(pipeline.set_layouts[0], &pipeline.set_bindings[0], &self.bindings[0])?;
            let set1 = self.build_descriptor_set(pipeline.set_layouts[1], &pipeline.set_bindings[1], &self.bindings[1])?;
            if !set0.is_null() { sets.push(set0); }
            if !set1.is_null() { if sets.is_empty() { first_set = 1; } sets.push(set1); }
            if !sets.is_empty() {
                d.cmd_bind_descriptor_sets(self.cmd, vk::PipelineBindPoint::GRAPHICS, pipeline.layout, first_set, &sets, &[]);
            }
        }
        Ok((pipeline_ptr, vk_pipeline))
    }

    fn draw_indirect(&mut self, buffer: *mut Buffer, offset: u64, draw_count: u32, stride: u32) -> Result<(), String> {
        if buffer.is_null() { return Err("indirect draw buffer is null".into()); }
        if draw_count == 0 { return Ok(()); }
        if self.viewport.2 <= 0.0 || self.viewport.3 <= 0.0 || self.scissor.2 == 0 || self.scissor.3 == 0 { return Ok(()); }
        // Use current primitive topology 3 (triangle) as default for indirect; pipeline key uses it.
        let _ = self.bind_graphics_state(3)?; // triangle
        let b = unsafe { &*buffer };
        let d = self.device.device();
        let stride = if stride == 0 { 16 } else { stride };
        unsafe { d.cmd_draw_indirect(self.cmd, b.handle, offset, draw_count, stride); }
        Ok(())
    }

    fn draw_indexed_indirect(&mut self, buffer: *mut Buffer, offset: u64, draw_count: u32, stride: u32, index_buffer: *mut Buffer, index_type_raw: u32) -> Result<(), String> {
        if buffer.is_null() || index_buffer.is_null() { return Err("indirect indexed draw buffer is null".into()); }
        if draw_count == 0 { return Ok(()); }
        if self.viewport.2 <= 0.0 || self.viewport.3 <= 0.0 || self.scissor.2 == 0 || self.scissor.3 == 0 { return Ok(()); }
        let _ = self.bind_graphics_state(3)?;
        let b = unsafe { &*buffer };
        let ib = unsafe { &*index_buffer };
        let it = index_type(index_type_raw)?;
        let d = self.device.device();
        let stride = if stride == 0 { 20 } else { stride };
        unsafe {
            d.cmd_bind_index_buffer(self.cmd, ib.handle, 0, it);
            d.cmd_draw_indexed_indirect(self.cmd, b.handle, offset, draw_count, stride);
        }
        Ok(())
    }

    fn dispatch_indirect(&mut self, buffer: *mut Buffer, offset: u64, local: Option<[u32; 3]>) -> Result<(), String> {
        if !self.in_compute { return Err("dispatch_indirect outside a compute encoder".into()); }
        if buffer.is_null() { return Err("indirect dispatch buffer is null".into()); }
        let size = unsafe { (*buffer).size };
        if offset % 4 != 0 || size.saturating_sub(offset) < 12 {
            return Err("invalid indirect dispatch argument range".into());
        }
        let pipeline_ptr = self.compute_pipeline.ok_or_else(|| "dispatch_indirect without a compute pipeline".to_string())?;
        let pipeline = unsafe { &*pipeline_ptr };
        let local = local.unwrap_or(pipeline.workgroup_size);
        if local.contains(&0) { return Err("invalid indirect workgroup dimensions".into()); }
        let vk_pipeline = pipeline.get_or_create_pipeline(local, &self.threadgroup_bytes)?;
        let d = self.device.device();
        unsafe {
            d.cmd_bind_pipeline(self.cmd, vk::PipelineBindPoint::COMPUTE, vk_pipeline);
            let set = self.build_descriptor_set(
                pipeline.set_layout,
                &pipeline.bindings,
                &self.bindings[2],
            )?;
            if !set.is_null() {
                d.cmd_bind_descriptor_sets(
                    self.cmd,
                    vk::PipelineBindPoint::COMPUTE,
                    pipeline.layout,
                    0,
                    &[set],
                    &[],
                );
            }
            let b = &*buffer;
            d.cmd_dispatch_indirect(self.cmd, b.handle, offset);
        }
        Ok(())
    }

    fn dispatch(&mut self, groups: [u32; 3], local_in: [u32; 3]) -> Result<(), String> {
        if !self.in_compute {
            return Err("dispatch outside a compute encoder".into());
        }
        let pipeline_ptr = self
            .compute_pipeline
            .ok_or_else(|| "dispatch without a compute pipeline".to_string())?;
        let pipeline = unsafe { &*pipeline_ptr };
        let local = if local_in == [0, 0, 0] {
            pipeline.workgroup_size
        } else {
            if local_in.contains(&0) {
                return Err("invalid compute workgroup dimensions".into());
            }
            local_in
        };
        let vk_pipeline = pipeline.get_or_create_pipeline(local, &self.threadgroup_bytes)?;
        let d = self.device.device();
        if groups[0] == 0 || groups[1] == 0 || groups[2] == 0 {
            return Ok(());
        }
        unsafe {
            d.cmd_bind_pipeline(self.cmd, vk::PipelineBindPoint::COMPUTE, vk_pipeline);
            let set = self.build_descriptor_set(
                pipeline.set_layout,
                &pipeline.bindings,
                &self.bindings[2],
            )?;
            if !set.is_null() {
                d.cmd_bind_descriptor_sets(
                    self.cmd,
                    vk::PipelineBindPoint::COMPUTE,
                    pipeline.layout,
                    0,
                    &[set],
                    &[],
                );
            }
            d.cmd_dispatch(self.cmd, groups[0], groups[1], groups[2]);
        }
        Ok(())
    }

    fn copy_buffer(
        &mut self,
        src: *mut Buffer,
        src_offset: u64,
        dst: *mut Buffer,
        dst_offset: u64,
        size: u64,
    ) -> Result<(), String> {
        if src.is_null() || dst.is_null() {
            return Err("copy_buffer with null buffer".into());
        }
        let s = unsafe { &*src };
        let t = unsafe { &*dst };
        if size == 0 {
            return Ok(());
        }
        if src_offset.checked_add(size).map(|e| e > s.size).unwrap_or(true)
            || dst_offset.checked_add(size).map(|e| e > t.size).unwrap_or(true)
        {
            return Err("copy_buffer range out of bounds".into());
        }
        if src_offset % 4 != 0 || dst_offset % 4 != 0 || size % 4 != 0 {
            // Vulkan core buffer copies require 4-byte aligned offsets/size.
            // Fall back to a CPU copy for shared buffers (the queue is idle
            // between submissions, so this is race-free).
            if s.host_visible && t.host_visible && !s.mapped.is_null() && !t.mapped.is_null() {
                unsafe {
                    std::ptr::copy(
                        (s.mapped as *const u8).add(src_offset as usize),
                        (t.mapped as *mut u8).add(dst_offset as usize),
                        size as usize,
                    );
                }
                return Ok(());
            }
            return Err("copy_buffer offsets and size must be multiples of 4".into());
        }
        unsafe {
            self.device.device().cmd_copy_buffer(
                self.cmd,
                s.handle,
                t.handle,
                &[vk::BufferCopy {
                    src_offset,
                    dst_offset,
                    size,
                }],
            );
        }
        Ok(())
    }

    fn fill_buffer(&mut self, dst: *mut Buffer, offset: u64, size: u64, value: u32) -> Result<(), String> {
        if dst.is_null() {
            return Err("fill_buffer with null buffer".into());
        }
        let buffer = unsafe { &*dst };
        if size == 0 {
            return Ok(());
        }
        if offset.checked_add(size).map(|e| e > buffer.size).unwrap_or(true) {
            return Err("fill_buffer range out of bounds".into());
        }
        let byte = (value & 0xff) as u8;
        if offset % 4 == 0 && size % 4 == 0 {
            let data = u32::from_ne_bytes([byte; 4]);
            unsafe {
                self.device
                    .device()
                    .cmd_fill_buffer(self.cmd, buffer.handle, offset, size, data);
            }
            Ok(())
        } else if buffer.host_visible && !buffer.mapped.is_null() {
            unsafe {
                std::ptr::write_bytes((buffer.mapped as *mut u8).add(offset as usize), byte, size as usize);
            }
            Ok(())
        } else {
            Err("fill_buffer range must be 4-byte aligned for device-only buffers".into())
        }
    }

    fn copy_texture(
        &mut self,
        src: *mut Texture,
        src_slice: u32,
        src_level: u32,
        src_origin: [u32; 3],
        dst: *mut Texture,
        dst_slice: u32,
        dst_level: u32,
        dst_origin: [u32; 3],
        size: [u32; 3],
    ) -> Result<(), String> {
        if src.is_null() || dst.is_null() {
            return Err("copy_texture with null texture".into());
        }
        let s = unsafe { &*src };
        let t = unsafe { &*dst };
        if s.format != t.format {
            return Err("copy_texture requires identical pixel formats".into());
        }
        if size[0] == 0 || size[1] == 0 || size[2] == 0 {
            return Ok(());
        }
        check_texture_region(s, src_slice, src_level, src_origin, size)?;
        check_texture_region(t, dst_slice, dst_level, dst_origin, size)?;
        transition_texture(self.device, self.cmd, s, vk::ImageLayout::TRANSFER_SRC_OPTIMAL)?;
        transition_texture(self.device, self.cmd, t, vk::ImageLayout::TRANSFER_DST_OPTIMAL)?;
        let src_layer = if s.image_type == vk::ImageType::TYPE_3D { 0 } else { src_slice };
        let dst_layer = if t.image_type == vk::ImageType::TYPE_3D { 0 } else { dst_slice };
        let region = vk::ImageCopy {
            src_subresource: vk::ImageSubresourceLayers {
                aspect_mask: s.aspect,
                mip_level: src_level,
                base_array_layer: src_layer,
                layer_count: 1,
            },
            src_offset: vk::Offset3D {
                x: src_origin[0] as i32,
                y: src_origin[1] as i32,
                z: src_origin[2] as i32,
            },
            dst_subresource: vk::ImageSubresourceLayers {
                aspect_mask: t.aspect,
                mip_level: dst_level,
                base_array_layer: dst_layer,
                layer_count: 1,
            },
            dst_offset: vk::Offset3D {
                x: dst_origin[0] as i32,
                y: dst_origin[1] as i32,
                z: dst_origin[2] as i32,
            },
            extent: vk::Extent3D {
                width: size[0],
                height: size[1],
                depth: size[2],
            },
        };
        unsafe {
            self.device.device().cmd_copy_image(
                self.cmd,
                s.image,
                vk::ImageLayout::TRANSFER_SRC_OPTIMAL,
                t.image,
                vk::ImageLayout::TRANSFER_DST_OPTIMAL,
                &[region],
            );
        }
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn copy_buffer_to_texture(
        &mut self,
        src: *mut Buffer,
        src_offset: u64,
        bytes_per_row: u64,
        bytes_per_image: u64,
        size: [u32; 3],
        dst: *mut Texture,
        dst_slice: u32,
        dst_level: u32,
        dst_origin: [u32; 3],
    ) -> Result<(), String> {
        if src.is_null() || dst.is_null() {
            return Err("copy_buffer_to_texture with null resource".into());
        }
        let buffer = unsafe { &*src };
        let tex = unsafe { &*dst };
        if size[0] == 0 || size[1] == 0 || size[2] == 0 {
            return Ok(());
        }
        check_texture_region(tex, dst_slice, dst_level, dst_origin, size)?;
        let (_, _, block_bytes) = texel_block(tex.format)
            .ok_or_else(|| "unsupported texture format for buffer copy".to_string())?;
        let min_row = (size[0] as u64).checked_mul(block_bytes)
            .ok_or_else(|| "texture row size overflow".to_string())?;
        if bytes_per_row < min_row || bytes_per_row % block_bytes != 0 {
            return Err("invalid bytesPerRow for buffer-to-texture copy".into());
        }
        let min_image = bytes_per_row.checked_mul(size[1] as u64)
            .ok_or_else(|| "texture image size overflow".to_string())?;
        let total = if size[2] > 1 || bytes_per_image != 0 {
            if bytes_per_image < min_image {
                return Err("bytesPerImage too small".into());
            }
            bytes_per_image.checked_mul(size[2] as u64)
                .ok_or_else(|| "texture copy size overflow".to_string())?
        } else {
            min_image
        };
        if src_offset.checked_add(total).map(|e| e > buffer.size).unwrap_or(true) {
            return Err("buffer range for texture copy out of bounds".into());
        }
        transition_texture(self.device, self.cmd, tex, vk::ImageLayout::TRANSFER_DST_OPTIMAL)?;
        let row_len = u32::try_from(bytes_per_row / block_bytes)
            .map_err(|_| "texture row length exceeds Vulkan limit".to_string())?;
        let image_height = if size[2] > 1 || bytes_per_image != 0 {
            u32::try_from(bytes_per_image / bytes_per_row)
                .map_err(|_| "texture image height exceeds Vulkan limit".to_string())?
        } else {
            0
        };
        let layer = if tex.image_type == vk::ImageType::TYPE_3D { 0 } else { dst_slice };
        let region = vk::BufferImageCopy {
            buffer_offset: src_offset,
            buffer_row_length: row_len,
            buffer_image_height: image_height,
            image_subresource: vk::ImageSubresourceLayers {
                aspect_mask: tex.aspect,
                mip_level: dst_level,
                base_array_layer: layer,
                layer_count: 1,
            },
            image_offset: vk::Offset3D {
                x: dst_origin[0] as i32,
                y: dst_origin[1] as i32,
                z: dst_origin[2] as i32,
            },
            image_extent: vk::Extent3D {
                width: size[0],
                height: size[1],
                depth: size[2],
            },
        };
        unsafe {
            self.device.device().cmd_copy_buffer_to_image(
                self.cmd,
                buffer.handle,
                tex.image,
                vk::ImageLayout::TRANSFER_DST_OPTIMAL,
                &[region],
            );
        }
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn copy_texture_to_buffer(
        &mut self,
        src: *mut Texture,
        src_slice: u32,
        src_level: u32,
        src_origin: [u32; 3],
        size: [u32; 3],
        dst: *mut Buffer,
        dst_offset: u64,
        bytes_per_row: u64,
        bytes_per_image: u64,
    ) -> Result<(), String> {
        if src.is_null() || dst.is_null() {
            return Err("copy_texture_to_buffer with null resource".into());
        }
        let tex = unsafe { &*src };
        let buffer = unsafe { &*dst };
        if size[0] == 0 || size[1] == 0 || size[2] == 0 {
            return Ok(());
        }
        check_texture_region(tex, src_slice, src_level, src_origin, size)?;
        let (_, _, block_bytes) = texel_block(tex.format)
            .ok_or_else(|| "unsupported texture format for buffer copy".to_string())?;
        let min_row = (size[0] as u64).checked_mul(block_bytes)
            .ok_or_else(|| "texture row size overflow".to_string())?;
        if bytes_per_row < min_row || bytes_per_row % block_bytes != 0 {
            return Err("invalid bytesPerRow for texture-to-buffer copy".into());
        }
        let min_image = bytes_per_row.checked_mul(size[1] as u64)
            .ok_or_else(|| "texture image size overflow".to_string())?;
        let total = if size[2] > 1 || bytes_per_image != 0 {
            if bytes_per_image < min_image {
                return Err("bytesPerImage too small".into());
            }
            bytes_per_image.checked_mul(size[2] as u64)
                .ok_or_else(|| "texture copy size overflow".to_string())?
        } else {
            min_image
        };
        if dst_offset.checked_add(total).map(|e| e > buffer.size).unwrap_or(true) {
            return Err("buffer range for texture copy out of bounds".into());
        }
        transition_texture(self.device, self.cmd, tex, vk::ImageLayout::TRANSFER_SRC_OPTIMAL)?;
        let row_len = u32::try_from(bytes_per_row / block_bytes)
            .map_err(|_| "texture row length exceeds Vulkan limit".to_string())?;
        let image_height = if size[2] > 1 || bytes_per_image != 0 {
            u32::try_from(bytes_per_image / bytes_per_row)
                .map_err(|_| "texture image height exceeds Vulkan limit".to_string())?
        } else {
            0
        };
        let layer = if tex.image_type == vk::ImageType::TYPE_3D { 0 } else { src_slice };
        let region = vk::BufferImageCopy {
            buffer_offset: dst_offset,
            buffer_row_length: row_len,
            buffer_image_height: image_height,
            image_subresource: vk::ImageSubresourceLayers {
                aspect_mask: tex.aspect,
                mip_level: src_level,
                base_array_layer: layer,
                layer_count: 1,
            },
            image_offset: vk::Offset3D {
                x: src_origin[0] as i32,
                y: src_origin[1] as i32,
                z: src_origin[2] as i32,
            },
            image_extent: vk::Extent3D {
                width: size[0],
                height: size[1],
                depth: size[2],
            },
        };
        unsafe {
            self.device.device().cmd_copy_image_to_buffer(
                self.cmd,
                tex.image,
                vk::ImageLayout::TRANSFER_SRC_OPTIMAL,
                buffer.handle,
                &[region],
            );
        }
        Ok(())
    }

    fn generate_mipmaps(&mut self, texture: *mut Texture) -> Result<(), String> {
        if texture.is_null() {
            return Err("generate_mipmaps with null texture".into());
        }
        let tex = unsafe { &*texture };
        if tex.mip_levels <= 1 {
            return Ok(());
        }
        if tex.aspect != vk::ImageAspectFlags::COLOR {
            return Err("generateMipmaps only supports color textures".into());
        }
        if tex.format == vk::Format::UNDEFINED {
            return Err("generateMipmaps on invalid format".into());
        }
        transition_texture(self.device, self.cmd, tex, vk::ImageLayout::GENERAL)?;
        let d = self.device.device();
        let layers = if tex.image_type == vk::ImageType::TYPE_3D {
            1
        } else {
            tex.array_layers
        };
        for level in 1..tex.mip_levels {
            let src = tex.level_extent(level - 1);
            let dst = tex.level_extent(level);
            let barrier = vk::ImageMemoryBarrier::default()
                .old_layout(vk::ImageLayout::GENERAL)
                .new_layout(vk::ImageLayout::GENERAL)
                .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .image(tex.image)
                .subresource_range(vk::ImageSubresourceRange {
                    aspect_mask: vk::ImageAspectFlags::COLOR,
                    base_mip_level: level,
                    level_count: 1,
                    base_array_layer: 0,
                    layer_count: tex.array_layers,
                })
                .src_access_mask(vk::AccessFlags::TRANSFER_READ)
                .dst_access_mask(vk::AccessFlags::TRANSFER_WRITE);
            unsafe {
                d.cmd_pipeline_barrier(
                    self.cmd,
                    vk::PipelineStageFlags::TRANSFER,
                    vk::PipelineStageFlags::TRANSFER,
                    vk::DependencyFlags::empty(),
                    &[],
                    &[],
                    &[barrier],
                );
            }
            let region = vk::ImageBlit {
                src_subresource: vk::ImageSubresourceLayers {
                    aspect_mask: vk::ImageAspectFlags::COLOR,
                    mip_level: level - 1,
                    base_array_layer: 0,
                    layer_count: layers,
                },
                src_offsets: [
                    vk::Offset3D { x: 0, y: 0, z: 0 },
                    vk::Offset3D {
                        x: src.width as i32,
                        y: src.height as i32,
                        z: if tex.image_type == vk::ImageType::TYPE_3D { src.depth as i32 } else { 1 },
                    },
                ],
                dst_subresource: vk::ImageSubresourceLayers {
                    aspect_mask: vk::ImageAspectFlags::COLOR,
                    mip_level: level,
                    base_array_layer: 0,
                    layer_count: layers,
                },
                dst_offsets: [
                    vk::Offset3D { x: 0, y: 0, z: 0 },
                    vk::Offset3D {
                        x: dst.width as i32,
                        y: dst.height as i32,
                        z: if tex.image_type == vk::ImageType::TYPE_3D { dst.depth as i32 } else { 1 },
                    },
                ],
            };
            // Linear filtering is only valid for filterable formats; common
            // renderable/sampled color formats are filterable, everything else
            // falls back to nearest.
            let filter = if matches!(
                tex.format,
                vk::Format::R8G8B8A8_UNORM
                    | vk::Format::R8G8B8A8_SRGB
                    | vk::Format::B8G8R8A8_UNORM
                    | vk::Format::B8G8R8A8_SRGB
                    | vk::Format::R16G16B16A16_SFLOAT
                    | vk::Format::R16G16B16A16_UNORM
                    | vk::Format::R32G32B32A32_SFLOAT
            ) {
                vk::Filter::LINEAR
            } else {
                vk::Filter::NEAREST
            };
            unsafe {
                d.cmd_blit_image(
                    self.cmd,
                    tex.image,
                    vk::ImageLayout::GENERAL,
                    tex.image,
                    vk::ImageLayout::GENERAL,
                    &[region],
                    filter,
                );
            }
            // Make the newly written level readable by the next iteration.
            let barrier2 = vk::ImageMemoryBarrier::default()
                .old_layout(vk::ImageLayout::GENERAL)
                .new_layout(vk::ImageLayout::GENERAL)
                .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .image(tex.image)
                .subresource_range(vk::ImageSubresourceRange {
                    aspect_mask: vk::ImageAspectFlags::COLOR,
                    base_mip_level: level,
                    level_count: 1,
                    base_array_layer: 0,
                    layer_count: tex.array_layers,
                })
                .src_access_mask(vk::AccessFlags::TRANSFER_WRITE)
                .dst_access_mask(vk::AccessFlags::TRANSFER_READ);
            unsafe {
                d.cmd_pipeline_barrier(
                    self.cmd,
                    vk::PipelineStageFlags::TRANSFER,
                    vk::PipelineStageFlags::TRANSFER,
                    vk::DependencyFlags::empty(),
                    &[],
                    &[],
                    &[barrier2],
                );
            }
        }
        transition_texture(self.device, self.cmd, tex, vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL)?;
        Ok(())
    }
}

impl<'a> Exec<'a> {
    fn encode_as_build(&mut self, info: crate::metal::Navi3AccelerationStructureBuildInfo, refit: bool) -> Result<(), String> {
        if !self.in_ray_tracing { return Err(if refit { "refitAccelerationStructure requires an active ray tracing encoder".into() } else { "buildAccelerationStructure requires an active ray tracing encoder".into() }); }
        if info.dst_as.is_null() { return Err("acceleration structure build/refit requires dst_as".into()); }
        let dst = unsafe { &*(info.dst_as as *mut AccelerationStructure) };
        let scratch = if info.scratch_buffer.is_null() { None } else { Some(unsafe { &*(info.scratch_buffer as *mut Buffer) }) };
        let d = self.device.device();
        let as_dev = ash::khr::acceleration_structure::Device::new(self.device.instance(), d);
        let bda = ash::khr::buffer_device_address::Device::new(self.device.instance(), d);

        let mut geometries: Vec<vk::AccelerationStructureGeometryKHR> = Vec::new();
        let mut ranges: Vec<vk::AccelerationStructureBuildRangeInfoKHR> = Vec::new();
        if info.kind == 1 {
            let inst_buf = if info.instances_buffer.is_null() { return Err("TLAS build requires instances_buffer".into()); } else { unsafe { &*(info.instances_buffer as *mut Buffer) } };
            let inst_addr = unsafe { bda.get_buffer_device_address(&vk::BufferDeviceAddressInfo::default().buffer(inst_buf.handle)) } + info.instances_offset;
            let instances = vk::AccelerationStructureGeometryInstancesDataKHR::default()
                .array_of_pointers(false)
                .data(vk::DeviceOrHostAddressConstKHR { device_address: inst_addr });
            let geom = vk::AccelerationStructureGeometryKHR::default()
                .geometry_type(vk::GeometryTypeKHR::INSTANCES)
                .geometry(vk::AccelerationStructureGeometryDataKHR { instances });
            geometries.push(geom);
            ranges.push(vk::AccelerationStructureBuildRangeInfoKHR { primitive_count: info.instance_count, primitive_offset: 0, first_vertex: 0, transform_offset: 0 });
        } else {
            let vb = if info.vertex_buffer.is_null() { return Err("BLAS build requires vertex_buffer".into()); } else { unsafe { &*(info.vertex_buffer as *mut Buffer) } };
            let v_addr = unsafe { bda.get_buffer_device_address(&vk::BufferDeviceAddressInfo::default().buffer(vb.handle)) } + info.vertex_offset;
            let (i_addr, i_type, prim_count) = if !info.index_buffer.is_null() && info.index_count > 0 {
                let ib = unsafe { &*(info.index_buffer as *mut Buffer) };
                let a = unsafe { bda.get_buffer_device_address(&vk::BufferDeviceAddressInfo::default().buffer(ib.handle)) } + info.index_offset;
                let t = if info.index_type == 1 { vk::IndexType::UINT16 } else { vk::IndexType::UINT32 };
                (a, t, info.index_count / 3)
            } else {
                (0u64, vk::IndexType::NONE_KHR, info.vertex_count / 3)
            };
            let t_addr = if !info.transform_buffer.is_null() {
                let tb = unsafe { &*(info.transform_buffer as *mut Buffer) };
                (unsafe { bda.get_buffer_device_address(&vk::BufferDeviceAddressInfo::default().buffer(tb.handle)) }) + info.transform_offset
            } else { 0u64 };
            let triangles = vk::AccelerationStructureGeometryTrianglesDataKHR::default()
                .vertex_format(vk::Format::R32G32B32_SFLOAT)
                .vertex_data(vk::DeviceOrHostAddressConstKHR { device_address: v_addr })
                .vertex_stride(info.vertex_stride.max(12))
                .max_vertex(info.vertex_count.saturating_sub(1))
                .index_type(i_type)
                .index_data(vk::DeviceOrHostAddressConstKHR { device_address: i_addr })
                .transform_data(vk::DeviceOrHostAddressConstKHR { device_address: t_addr });
            let geom = vk::AccelerationStructureGeometryKHR::default()
                .geometry_type(vk::GeometryTypeKHR::TRIANGLES)
                .geometry(vk::AccelerationStructureGeometryDataKHR { triangles });
            geometries.push(geom);
            ranges.push(vk::AccelerationStructureBuildRangeInfoKHR { primitive_count: prim_count.max(1), primitive_offset: 0, first_vertex: 0, transform_offset: 0 });
        }
        let scratch_addr = if let Some(sb) = scratch {
            (unsafe { bda.get_buffer_device_address(&vk::BufferDeviceAddressInfo::default().buffer(sb.handle)) }) + info.scratch_offset
        } else { 0u64 };
        let ty = if info.kind == 1 { vk::AccelerationStructureTypeKHR::TOP_LEVEL } else { vk::AccelerationStructureTypeKHR::BOTTOM_LEVEL };
        let mode = if refit { vk::BuildAccelerationStructureModeKHR::UPDATE } else { vk::BuildAccelerationStructureModeKHR::BUILD };
        let mut build = vk::AccelerationStructureBuildGeometryInfoKHR::default()
            .ty(ty)
            .flags(vk::BuildAccelerationStructureFlagsKHR::PREFER_FAST_TRACE)
            .mode(mode)
            .dst_acceleration_structure(dst.handle)
            .geometries(&geometries)
            .scratch_data(vk::DeviceOrHostAddressKHR { device_address: scratch_addr });
        if refit {
            build = build.src_acceleration_structure(dst.handle);
        }
        let range_infos = [ranges.as_slice()];
        unsafe { as_dev.cmd_build_acceleration_structures(self.cmd, &[build], &range_infos) };
        Ok(())
    }
}
