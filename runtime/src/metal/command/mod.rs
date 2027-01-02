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
    ComputeBarrier,
    EndCompute,
    SetComputePipeline(*mut ComputePipeline),
    SetThreadgroupMemory { index: u32, bytes: u32 },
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
        local: Option<[u32; 3]>,
        buffer: *mut Buffer,
        offset: u64,
    },
    // ---- Ray tracing (VK_KHR_acceleration_structure / VK_KHR_ray_tracing_pipeline) ----
    BeginRayTracing,
    EndRayTracing,
    SetRayTracingPipeline(*mut RayTracingPipeline),
    BuildAccelerationStructure(crate::metal::Navi3AccelerationStructureBuildInfo),
    RefitAccelerationStructure(crate::metal::Navi3AccelerationStructureBuildInfo),
    CopyAccelerationStructure {
        src: *mut AccelerationStructure,
        dst: *mut AccelerationStructure,
        mode: u32, // 0=clone,1=compact
    },
    WriteAccelerationStructureSizes {
        src: *mut AccelerationStructure,
        dst_buffer: *mut Buffer,
        offset: u64,
        size_data_type: u32, // 0=u64,1=u32
    },
    TraceRays {
        raygen_sbt_buffer: *mut Buffer,
        raygen_offset: u64,
        raygen_stride: u64,
        miss_sbt_buffer: *mut Buffer,
        miss_offset: u64,
        miss_stride: u64,
        miss_count: u32,
        hit_sbt_buffer: *mut Buffer,
        hit_offset: u64,
        hit_stride: u64,
        hit_count: u32,
        callable_sbt_buffer: *mut Buffer,
        callable_offset: u64,
        callable_stride: u64,
        callable_count: u32,
        width: u32,
        height: u32,
        depth: u32,
    },
    // ---- Mesh shaders (VK_EXT_mesh_shader) ----
    BeginMesh,
    EndMesh,
    SetMeshPipeline(*mut MeshPipeline),
    DrawMeshTasks {
        group_count_x: u32,
        group_count_y: u32,
        group_count_z: u32,
    },
    DrawMeshTasksIndirect {
        buffer: *mut Buffer,
        offset: u64,
        draw_count: u32,
        stride: u32,
    },
    // ---- Tile shaders (compute-emulation path) ----
    BeginTile,
    EndTile,
    SetTilePipeline(*mut TilePipeline),
    DispatchTileGroups {
        groups: [u32; 3],
    },
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum EncodingState {
    None,
    Render,
    Compute,
    Blit,
    RayTracing,
    Mesh,
    Tile,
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
            EncodingState::Render => { self.commands.push(Command::EndRender); }
            EncodingState::Compute => { self.commands.push(Command::EndCompute); }
            EncodingState::Blit => { self.commands.push(Command::EndBlit); }
            EncodingState::RayTracing => { self.commands.push(Command::EndRayTracing); }
            EncodingState::Mesh => { self.commands.push(Command::EndMesh); }
            EncodingState::Tile => { self.commands.push(Command::EndTile); }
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

include!("exec.rs");
include!("helpers.rs");
