//! High-level recorded command stream and its Vulkan translation.

use ash::vk;
use ash::vk::Handle;
use std::collections::HashMap;
use std::ffi::c_void;
use std::sync::atomic::{AtomicU64, Ordering};

use crate::metal::resource::*;
use crate::metal::Navi3RenderPassDesc;
use crate::shader::msl::BindingKind;
use crate::vulkan::VulkanDevice;

#[derive(Clone, Copy, Debug)]
pub struct RenderAttachment {
    pub texture: *mut Texture,
    pub load_action: u32,
    pub store_action: u32,
    pub clear: [f64; 4],
}

#[derive(Clone, Debug)]
pub struct RenderPassState {
    pub colors: Vec<RenderAttachment>,
    pub depth: Option<RenderAttachment>,
    pub has_stencil: bool,
    pub stencil_texture: *mut Texture,
    pub stencil_load_action: u32,
    pub stencil_store_action: u32,
    pub clear_depth: f32,
    pub clear_stencil: u32,
    pub width: u32,
    pub height: u32,
    pub layers: u32,
}

#[derive(Clone, Copy, Debug)]
pub enum Bound {
    Buffer(*mut Buffer, u64),
    Texture(*mut Texture),
    Sampler(*mut Sampler),
}

#[derive(Clone, Debug)]
pub enum Command {
    BeginRender(RenderPassState),
    EndRender,
    SetRenderPipeline(*mut RenderPipeline),
    SetDepthStencil(*mut DepthStencilState),
    SetCull(u32),
    SetWinding(u32),
    SetFill(u32),
    SetDepthClip(u32),
    SetViewport { x: f32, y: f32, w: f32, h: f32, znear: f32, zfar: f32 },
    SetScissor { x: i32, y: i32, w: u32, h: u32 },
    SetDepthBias { constant: f32, slope: f32, clamp: f32 },
    SetBlendColor { r: f32, g: f32, b: f32, a: f32 },
    SetStencilReference(u32),
    BindBuffer { stage: u32, index: u32, buffer: *mut Buffer, offset: u64 },
    BindTexture { stage: u32, index: u32, texture: *mut Texture },
    BindSampler { stage: u32, index: u32, sampler: *mut Sampler },
    /// Tier 2 argument buffer: decode N3A2/Navi3ArgSlot records from a buffer and apply bindings.
    BindArgumentBuffer { stage: u32, index: u32, buffer: *mut Buffer, offset: u64 },
    Draw {
        primitive: u32,
        vertex_start: u32,
        vertex_count: u32,
        instance_count: u32,
        base_instance: u32,
    },
    DrawIndexed {
        primitive: u32,
        index_count: u32,
        index_type: u32,
        index_buffer: *mut Buffer,
        index_offset: u64,
        vertex_start: i32,
        instance_count: u32,
        base_instance: u32,
    },
    BeginCompute,
    EndCompute,
    SetComputePipeline(*mut ComputePipeline),
    Dispatch {
        groups: [u32; 3],
        local: [u32; 3],
    },
    BeginBlit,
    EndBlit,
    CopyBuffer {
        src: *mut Buffer,
        src_offset: u64,
        dst: *mut Buffer,
        dst_offset: u64,
        size: u64,
    },
    FillBuffer {
        dst: *mut Buffer,
        offset: u64,
        size: u64,
        value: u32,
    },
    CopyTexture {
        src: *mut Texture,
        src_slice: u32,
        src_level: u32,
        src_origin: [u32; 3],
        dst: *mut Texture,
        dst_slice: u32,
        dst_level: u32,
        dst_origin: [u32; 3],
        size: [u32; 3],
    },
    BufferToTexture {
        src: *mut Buffer,
        src_offset: u64,
        bytes_per_row: u64,
        bytes_per_image: u64,
        size: [u32; 3],
        dst: *mut Texture,
        dst_slice: u32,
        dst_level: u32,
        dst_origin: [u32; 3],
    },
    TextureToBuffer {
        src: *mut Texture,
        src_slice: u32,
        src_level: u32,
        src_origin: [u32; 3],
        size: [u32; 3],
        dst: *mut Buffer,
        dst_offset: u64,
        bytes_per_row: u64,
        bytes_per_image: u64,
    },
    GenerateMipmaps(*mut Texture),
    Present(*mut Texture),
    DrawIndirect {
        buffer: *mut Buffer,
        offset: u64,
        draw_count: u32,
        stride: u32,
    },
    DrawIndexedIndirect {
        buffer: *mut Buffer,
        offset: u64,
        draw_count: u32,
        stride: u32,
        index_buffer: *mut Buffer,
        index_type: u32,
    },
    DispatchIndirect {
        buffer: *mut Buffer,
        offset: u64,
    },
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum EncodingState {
    None,
    Render,
    Compute,
    Blit,
}

pub struct CommandBuffer {
    pub queue: *mut MetalQueue,
    pub commands: Vec<Command>,
    pub state: EncodingState,
    pub encode_error: Option<String>,
    pub committed: bool,
    pub id: u64,
}

impl CommandBuffer {
    pub fn create(queue: *mut MetalQueue) -> Result<Box<Self>, String> {
        if queue.is_null() {
            return Err("null Metal queue".into());
        }
        Ok(Box::new(Self {
            queue,
            commands: Vec::new(),
            state: EncodingState::None,
            encode_error: None,
            committed: false,
            id: next_id(),
        }))
    }

    pub fn push(&mut self, cmd: Command) {
        if self.committed {
            self.encode_error = Some("command buffer is already committed".into());
            return;
        }
        self.commands.push(cmd);
    }

    pub fn set_error(&mut self, msg: impl Into<String>) {
        if self.encode_error.is_none() {
            self.encode_error = Some(msg.into());
        }
    }

    pub fn finish_encoding(&mut self) {
        match self.state {
            EncodingState::Render => {
                self.commands.push(Command::EndRender);
            }
            EncodingState::Compute => {
                self.commands.push(Command::EndCompute);
            }
            EncodingState::Blit => {
                self.commands.push(Command::EndBlit);
            }
            EncodingState::None => {}
        }
        self.state = EncodingState::None;
    }

    pub fn commit(&mut self) -> Result<(), String> {
        if self.committed {
            return Err("command buffer has already been committed".into());
        }
        self.committed = true;
        self.finish_encoding();
        if let Some(e) = &self.encode_error {
            return Err(e.clone());
        }
        if self.queue.is_null() {
            return Err("command buffer has no queue".into());
        }
        let queue = unsafe { &*self.queue };
        let device = unsafe { dev(queue.device) };
        let d = device.device();
        let _queue_guard = queue
            .lock
            .lock()
            .map_err(|_| "queue lock poisoned".to_string())?;
        unsafe {
            let alloc = vk::CommandBufferAllocateInfo::default()
                .command_pool(queue.command_pool)
                .level(vk::CommandBufferLevel::PRIMARY)
                .command_buffer_count(1);
            let buffers = d
                .allocate_command_buffers(&alloc)
                .map_err(|e| format!("vkAllocateCommandBuffers: {e:?}"))?;
            let cb = buffers[0];
            let begin = vk::CommandBufferBeginInfo::default()
                .flags(vk::CommandBufferUsageFlags::ONE_TIME_SUBMIT);
            if let Err(e) = d.begin_command_buffer(cb, &begin) {
                d.free_command_buffers(queue.command_pool, &buffers);
                return Err(format!("vkBeginCommandBuffer: {e:?}"));
            }
            let desc_pool = match create_descriptor_pool(device, &self.commands) {
                Ok(p) => p,
                Err(e) => {
                    let _ = d.end_command_buffer(cb);
                    d.free_command_buffers(queue.command_pool, &buffers);
                    return Err(e);
                }
            };
            let mut exec = Exec::new(device, cb, desc_pool);
            let run_result = exec.run(&self.commands);
            exec.cleanup();
            let submit_result = match run_result {
                Ok(()) => {
                    match d.end_command_buffer(cb) {
                        Ok(()) => {
                            let fence = queue.fence;
                            // Previously signalled fence must be reset before reuse.
                            let submit = (|| -> Result<(), String> {
                                let _guard = SUBMIT_LOCK
                                    .lock()
                                    .map_err(|_| "submission lock poisoned".to_string())?;
                                d.reset_fences(&[fence])
                                    .map_err(|e| format!("vkResetFences: {e:?}"))?;
                                device
                                    .submit(&[cb], fence)
                                    .map_err(|e| format!("vkQueueSubmit: {e}"))?;
                                d.wait_for_fences(&[fence], true, u64::MAX)
                                    .map_err(|e| format!("vkWaitForFences: {e:?}"))?;
                                Ok(())
                            })();
                            submit
                        }
                        Err(e) => Err(format!("vkEndCommandBuffer: {e:?}")),
                    }
                }
                Err(e) => Err(e),
            };
            // The device is idle for this command buffer now (or it was never
            // submitted); both the descriptor pool and command buffer are safe
            // to release.
            d.destroy_descriptor_pool(desc_pool, None);
            d.free_command_buffers(queue.command_pool, &buffers);
            submit_result
        }
    }
}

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
    for cmd in commands {
        match cmd {
            Command::BeginRender(_) => current_render = None,
            Command::EndRender => current_render = None,
            Command::SetRenderPipeline(p) => {
                current_render = if p.is_null() { None } else { Some(*p as *const _) };
            }
            Command::Draw { .. } | Command::DrawIndexed { .. } => {
                if let Some(p) = current_render {
                    let pipeline = unsafe { &*p };
                    for set in &pipeline.set_bindings {
                        record_set(&mut counts, &mut total_sets, set);
                    }
                }
            }
            Command::BeginCompute => current_compute = None,
            Command::EndCompute => current_compute = None,
            Command::SetComputePipeline(p) => {
                current_compute = if p.is_null() { None } else { Some(*p as *const _) };
            }
            Command::Dispatch { .. } => {
                if let Some(p) = current_compute {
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

struct Exec<'a> {
    device: &'a VulkanDevice,
    cmd: vk::CommandBuffer,
    desc_pool: vk::DescriptorPool,
    bindings: [HashMap<u32, Bound>; 3],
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
    in_compute: bool,
    in_blit: bool,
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
            in_compute: false,
            in_blit: false,
        }
    }

    fn cleanup(&mut self) {
        if self.render.is_some() {
            let _ = self.end_render();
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
                    if (*buffer).is_null() {
                        map.remove(index);
                    } else {
                        map.insert(*index, Bound::Buffer(*buffer, *offset));
                    }
                }
                Command::BindTexture { stage, index, texture } => {
                    if *stage > 2 {
                        return Err(format!("invalid texture stage {stage}"));
                    }
                    let map = &mut self.bindings[*stage as usize];
                    if (*texture).is_null() {
                        map.remove(index);
                    } else {
                        map.insert(*index, Bound::Texture(*texture));
                    }
                }
                Command::BindSampler { stage, index, sampler } => {
                    if *stage > 2 {
                        return Err(format!("invalid sampler stage {stage}"));
                    }
                    let map = &mut self.bindings[*stage as usize];
                    if (*sampler).is_null() {
                        map.remove(index);
                    } else {
                        map.insert(*index, Bound::Sampler(*sampler));
                    }
                }
                Command::BindArgumentBuffer { stage, index: _index, buffer, offset } => {
                    if *stage > 2 {
                        return Err(format!("invalid argument buffer stage {stage}"));
                    }
                    if (*buffer).is_null() {
                        return Err("null argument buffer".into());
                    }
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
                            if off + slot_size > total { break; }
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
                                        self.bindings[*stage as usize].insert(slot_idx, Bound::Buffer(value as *mut Buffer, aoff));
                                    }
                                }
                                1 => { // texture
                                    if value != 0 {
                                        self.bindings[*stage as usize].insert(slot_idx, Bound::Texture(value as *mut Texture));
                                    }
                                }
                                2 => { // sampler
                                    if value != 0 {
                                        self.bindings[*stage as usize].insert(slot_idx, Bound::Sampler(value as *mut Sampler));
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
                Command::DispatchIndirect { buffer, offset } => {
                    self.dispatch_indirect(*buffer, *offset)?;
                }
                Command::BeginCompute => {
                    if self.render.is_some() {
                        return Err("cannot begin compute inside a render encoder".into());
                    }
                    self.in_compute = true;
                    self.compute_pipeline = None;
                    self.bindings[2].clear();
                }
                Command::EndCompute => {
                    self.in_compute = false;
                    self.compute_pipeline = None;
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
        stage_bound: &HashMap<u32, Bound>,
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
                        .get(&meta.msl_index)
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
                BindingKind::SampledImage => {
                    let bound = stage_bound
                        .get(&meta.msl_index)
                        .ok_or_else(|| format!("missing texture binding {}", meta.binding))?;
                    let Bound::Texture(ptr) = *bound else {
                        return Err(format!("binding {} is not a texture", meta.binding));
                    };
                    if ptr.is_null() {
                        return Err(format!("binding {} has a null texture", meta.binding));
                    }
                    let tex = unsafe { &*ptr };
                    transition_texture(self.device, self.cmd, tex, vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL)?;
                    let idx = image_infos.len();
                    image_infos.push(vk::DescriptorImageInfo {
                        sampler: vk::Sampler::null(),
                        image_view: tex.view,
                        image_layout: vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL,
                    });
                    writes.push(WriteRef {
                        binding: meta.binding,
                        ty: meta.descriptor_type,
                        info: InfoRef::Image(idx),
                    });
                }
                BindingKind::Sampler => {
                    let bound = stage_bound
                        .get(&meta.msl_index)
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
                    .get(&vb.binding)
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
                    .get(&vb.binding)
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
                    .get(&vb.binding)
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

    fn dispatch_indirect(&mut self, buffer: *mut Buffer, offset: u64) -> Result<(), String> {
        if !self.in_compute { return Err("dispatch_indirect outside a compute encoder".into()); }
        if buffer.is_null() { return Err("indirect dispatch buffer is null".into()); }
        let pipeline_ptr = self.compute_pipeline.ok_or_else(|| "dispatch_indirect without a compute pipeline".to_string())?;
        let pipeline = unsafe { &*pipeline_ptr };
        let vk_pipeline = pipeline.get_or_create_pipeline(pipeline.workgroup_size)?;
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
            [local_in[0].max(1), local_in[1].max(1), local_in[2].max(1)]
        };
        let vk_pipeline = pipeline.get_or_create_pipeline(local)?;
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
        if bytes_per_row < size[0] as u64 * block_bytes || bytes_per_row % block_bytes != 0 {
            return Err("invalid bytesPerRow for buffer-to-texture copy".into());
        }
        let total = if size[2] > 1 || bytes_per_image != 0 {
            if bytes_per_image < bytes_per_row * size[1] as u64 {
                return Err("bytesPerImage too small".into());
            }
            bytes_per_image * size[2] as u64
        } else {
            bytes_per_row * size[1] as u64
        };
        if src_offset.checked_add(total).map(|e| e > buffer.size).unwrap_or(true) {
            return Err("buffer range for texture copy out of bounds".into());
        }
        transition_texture(self.device, self.cmd, tex, vk::ImageLayout::TRANSFER_DST_OPTIMAL)?;
        let row_len = (bytes_per_row / block_bytes) as u32;
        let image_height = if size[2] > 1 || bytes_per_image != 0 {
            (bytes_per_image / bytes_per_row) as u32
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
        if bytes_per_row < size[0] as u64 * block_bytes || bytes_per_row % block_bytes != 0 {
            return Err("invalid bytesPerRow for texture-to-buffer copy".into());
        }
        let total = if size[2] > 1 || bytes_per_image != 0 {
            if bytes_per_image < bytes_per_row * size[1] as u64 {
                return Err("bytesPerImage too small".into());
            }
            bytes_per_image * size[2] as u64
        } else {
            bytes_per_row * size[1] as u64
        };
        if dst_offset.checked_add(total).map(|e| e > buffer.size).unwrap_or(true) {
            return Err("buffer range for texture copy out of bounds".into());
        }
        transition_texture(self.device, self.cmd, tex, vk::ImageLayout::TRANSFER_SRC_OPTIMAL)?;
        let row_len = (bytes_per_row / block_bytes) as u32;
        let image_height = if size[2] > 1 || bytes_per_image != 0 {
            (bytes_per_image / bytes_per_row) as u32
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

fn check_texture_region(
    tex: &Texture,
    slice: u32,
    level: u32,
    origin: [u32; 3],
    size: [u32; 3],
) -> Result<(), String> {
    if level >= tex.mip_levels {
        return Err(format!("texture mip level {level} out of range"));
    }
    let max_slice = if tex.image_type == vk::ImageType::TYPE_3D {
        1
    } else if tex.mtl_type == 5 || tex.mtl_type == 6 {
        // Cube views: slice counts individual faces/layers in the underlying image.
        tex.array_layers
    } else {
        tex.array_layers
    };
    if slice >= max_slice {
        return Err(format!("texture slice {slice} out of range"));
    }
    let extent = tex.level_extent(level);
    if origin[0].checked_add(size[0]).map(|e| e > extent.width).unwrap_or(true)
        || origin[1].checked_add(size[1]).map(|e| e > extent.height).unwrap_or(true)
        || origin[2].checked_add(size[2]).map(|e| e > extent.depth).unwrap_or(true)
    {
        return Err("texture region exceeds texture extent".into());
    }
    Ok(())
}

/// Create a render pass state from the C ABI descriptor.
pub fn render_pass_from_c(desc: &Navi3RenderPassDesc) -> Result<RenderPassState, String> {
    if desc.color_count > 8 {
        return Err("too many color attachments".into());
    }
    let mut colors = Vec::new();
    for i in 0..desc.color_count as usize {
        let a = &desc.colors[i];
        if a.texture.is_null() {
            return Err(format!("color attachment {i} has null texture"));
        }
        if a.load_action > 2 || a.store_action > 1 {
            return Err("invalid render attachment load/store action".into());
        }
        colors.push(RenderAttachment {
            texture: a.texture as *mut Texture,
            load_action: a.load_action,
            store_action: a.store_action,
            clear: [a.clear_r, a.clear_g, a.clear_b, a.clear_a],
        });
    }
    let depth = if desc.has_depth != 0 {
        if desc.depth_texture.is_null() {
            return Err("depth attachment enabled but texture is null".into());
        }
        if desc.depth_load_action > 2 || desc.depth_store_action > 1 {
            return Err("invalid depth attachment load/store action".into());
        }
        if desc.stencil_load_action > 2 || desc.stencil_store_action > 1 {
            return Err("invalid stencil attachment load/store action".into());
        }
        Some(RenderAttachment {
            texture: desc.depth_texture as *mut Texture,
            load_action: desc.depth_load_action,
            store_action: desc.depth_store_action,
            clear: [desc.clear_depth as f64, 0.0, 0.0, 0.0],
        })
    } else {
        None
    };
    Ok(RenderPassState {
        colors,
        depth,
        has_stencil: desc.has_stencil != 0,
        stencil_texture: desc.stencil_texture as *mut Texture,
        stencil_load_action: desc.stencil_load_action,
        stencil_store_action: desc.stencil_store_action,
        clear_depth: desc.clear_depth,
        clear_stencil: desc.clear_stencil,
        width: desc.width,
        height: desc.height,
        layers: desc.layers.max(1),
    })
}

pub fn _unused_import_marker(_: *mut c_void, _: &AtomicU64, _: Ordering) {}

impl CommandBuffer {
    /// Encode recorded commands into a native GFX11 PM4 indirect buffer (best-effort subset).
    /// This is the native backend alongside the Vulkan translation path.
    pub fn encode_gfx11_ib(&self, fence_addr: Option<u64>, fence_value: u64) -> Result<Vec<u32>, String> {
        use crate::metal::gfx11;
        let mut ib = gfx11::Gfx11Ib::new();
        let mut saw = false;
        for cmd in &self.commands {
            match cmd {
                Command::Dispatch { groups, .. } => {
                    let c = gfx11::encode_compute_dispatch(0, 0, 0, [1,1,1], *groups, None, 0);
                    ib.dwords.extend_from_slice(&c.dwords);
                    saw = true;
                }
                Command::DrawIndexed { index_count, .. } => {
                    let r = gfx11::encode_render_draw([0.0,0.0,0.0,0.0],[0,0,0,0], *index_count, None, 0);
                    ib.dwords.extend_from_slice(&r.dwords);
                    saw = true;
                }
                Command::Draw { vertex_count, .. } => {
                    let r = gfx11::encode_render_draw([0.0,0.0,0.0,0.0],[0,0,0,0], *vertex_count, None, 0);
                    ib.dwords.extend_from_slice(&r.dwords);
                    saw = true;
                }
                _ => {}
            }
        }
        if !saw { return Err("no encodable GFX11 commands".into()); }
        if let Some(addr) = fence_addr { ib.release_mem_fence(addr, fence_value); }
        Ok(ib.dwords)
    }
}
