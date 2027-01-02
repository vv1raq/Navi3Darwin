/// # Safety
/// `vk_device` must be a live handle and `desc` readable.
#[no_mangle]
pub unsafe extern "C" fn navi3_render_pipeline_create(
    vk_device: *mut c_void,
    desc: *const Navi3RenderPipelineDesc,
    errbuf: *mut std::ffi::c_char,
    errcap: usize,
) -> *mut c_void {
    write_errbuf(errbuf, errcap, "");
    if vk_device.is_null() || desc.is_null() {
        let msg = "null Vulkan device or pipeline descriptor";
        set_error(msg);
        write_errbuf(errbuf, errcap, msg);
        return ptr::null_mut();
    }
    match RenderPipeline::create(vk_device as *mut VulkanDevice, &*desc) {
        Ok(p) => {
            clear_error();
            Box::into_raw(p) as *mut c_void
        }
        Err(e) => {
            set_error(&e);
            write_errbuf(errbuf, errcap, &e);
            ptr::null_mut()
        }
    }
}

/// # Safety
/// `pipeline` must be null or a live handle from `navi3_render_pipeline_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_render_pipeline_destroy(pipeline: *mut c_void) {
    if !pipeline.is_null() {
        drop(Box::from_raw(pipeline as *mut RenderPipeline));
    }
}

/// # Safety
/// `vk_device` must be a live handle and `function` from a live library.
#[no_mangle]
pub unsafe extern "C" fn navi3_compute_pipeline_create(
    vk_device: *mut c_void,
    function: *mut c_void,
    errbuf: *mut std::ffi::c_char,
    errcap: usize,
) -> *mut c_void {
    write_errbuf(errbuf, errcap, "");
    if vk_device.is_null() || function.is_null() {
        let msg = "null Vulkan device or compute function";
        set_error(msg);
        write_errbuf(errbuf, errcap, msg);
        return ptr::null_mut();
    }
    let f = &*(function as *const ShaderFunction);
    match ComputePipeline::create(vk_device as *mut VulkanDevice, f) {
        Ok(p) => {
            clear_error();
            Box::into_raw(p) as *mut c_void
        }
        Err(e) => {
            set_error(&e);
            write_errbuf(errbuf, errcap, &e);
            ptr::null_mut()
        }
    }
}

/// # Safety
/// `pipeline` must be null or a live handle from `navi3_compute_pipeline_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_compute_pipeline_destroy(pipeline: *mut c_void) {
    if !pipeline.is_null() {
        drop(Box::from_raw(pipeline as *mut ComputePipeline));
    }
}

/// # Safety
/// `pipeline` must be a live handle and `out_size` must hold 3 u32s.
#[no_mangle]
pub unsafe extern "C" fn navi3_compute_pipeline_workgroup_size(
    pipeline: *mut c_void,
    out_size: *mut u32,
) {
    if pipeline.is_null() || out_size.is_null() {
        return;
    }
    let p = &*(pipeline as *const ComputePipeline);
    *out_size = p.workgroup_size[0];
    *out_size.add(1) = p.workgroup_size[1];
    *out_size.add(2) = p.workgroup_size[2];
}

/// # Safety
/// `pipeline` must be null or a live handle from `navi3_compute_pipeline_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_compute_pipeline_max_threads(pipeline: *mut c_void) -> u32 {
    if pipeline.is_null() {
        return 0;
    }
    let p = &*(pipeline as *const ComputePipeline);
    p.workgroup_size[0]
        .saturating_mul(p.workgroup_size[1])
        .saturating_mul(p.workgroup_size[2])
}

// ---------------------------------------------------------------------------
// Command recording helpers
// ---------------------------------------------------------------------------

unsafe fn cmd_slot<'a>(cmdbuf: *mut c_void) -> Option<&'a mut CommandBuffer> {
    if cmdbuf.is_null() {
        set_error("null command buffer");
        return None;
    }
    Some(&mut *(cmdbuf as *mut CommandBuffer))
}

unsafe fn require_state(cb: &mut CommandBuffer, state: EncodingState, what: &str) -> bool {
    if cb.state != state {
        let msg = format!("{what} requires an active matching command encoder");
        cb.set_error(msg.clone());
        set_error(msg);
        return false;
    }
    true
}

unsafe fn begin_encoder(cb: &mut CommandBuffer, state: EncodingState, cmd: Command) -> bool {
    if cb.state != EncodingState::None {
        let msg = "an encoder is already active; call endEncoding first".to_string();
        cb.set_error(msg.clone());
        set_error(msg);
        return false;
    }
    cb.push(cmd);
    cb.state = state;
    true
}

/// # Safety
/// `cmdbuf` must be a live command buffer and `desc` readable.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_begin_render_pass(
    cmdbuf: *mut c_void,
    desc: *const Navi3RenderPassDesc,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if desc.is_null() {
        let msg = "null render pass descriptor";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    let state = match render_pass_from_c(&*desc) {
        Ok(s) => s,
        Err(e) => {
            cb.set_error(e.clone());
            set_error(e);
            return;
        }
    };
    begin_encoder(cb, EncodingState::Render, Command::BeginRender(state));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_end_encoding(cmdbuf: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    cb.finish_encoding();
}

/// # Safety
/// `cmdbuf` must be a live command buffer and `pipeline` a render pipeline handle.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_render_pipeline(
    cmdbuf: *mut c_void,
    pipeline: *mut c_void,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setRenderPipelineState") {
        return;
    }
    if pipeline.is_null() {
        let msg = "null render pipeline";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    cb.push(Command::SetRenderPipeline(pipeline as *mut RenderPipeline));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_depth_stencil(
    cmdbuf: *mut c_void,
    state: *mut c_void,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setDepthStencilState") {
        return;
    }
    cb.push(Command::SetDepthStencil(state as *mut DepthStencilState));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_cull_mode(cmdbuf: *mut c_void, mode: u32) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setCullMode") {
        return;
    }
    cb.push(Command::SetCull(mode));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_winding(cmdbuf: *mut c_void, winding: u32) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setFrontFacingWinding") {
        return;
    }
    cb.push(Command::SetWinding(winding));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_triangle_fill_mode(cmdbuf: *mut c_void, mode: u32) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setTriangleFillMode") {
        return;
    }
    cb.push(Command::SetFill(mode));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_depth_clip_mode(cmdbuf: *mut c_void, mode: u32) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setDepthClipMode") {
        return;
    }
    cb.push(Command::SetDepthClip(mode));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_viewport(
    cmdbuf: *mut c_void,
    x: f32,
    y: f32,
    w: f32,
    h: f32,
    znear: f32,
    zfar: f32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setViewport") {
        return;
    }
    cb.push(Command::SetViewport { x, y, w, h, znear, zfar });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_scissor(
    cmdbuf: *mut c_void,
    x: i32,
    y: i32,
    w: u32,
    h: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setScissorRect") {
        return;
    }
    cb.push(Command::SetScissor { x, y, w, h });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_depth_bias(
    cmdbuf: *mut c_void,
    constant: f32,
    slope_scale: f32,
    clamp: f32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setDepthBias") {
        return;
    }
    cb.push(Command::SetDepthBias { constant, slope: slope_scale, clamp });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_blend_color(
    cmdbuf: *mut c_void,
    r: f32,
    g: f32,
    b: f32,
    a: f32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setBlendColor") {
        return;
    }
    cb.push(Command::SetBlendColor { r, g, b, a });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_stencil_reference(cmdbuf: *mut c_void, value: u32) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "setStencilReferenceValue") {
        return;
    }
    cb.push(Command::SetStencilReference(value));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_bind_buffer(
    cmdbuf: *mut c_void,
    stage: u32,
    index: u32,
    buffer: *mut c_void,
    offset: u64,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !matches!(cb.state, EncodingState::Render | EncodingState::Compute) {
        let msg = "setBuffer requires an active render or compute encoder";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    if stage > 2 {
        let msg = format!("invalid binding stage {stage}");
        cb.set_error(msg.clone());
        set_error(msg);
        return;
    }
    cb.push(Command::BindBuffer {
        stage,
        index,
        buffer: buffer as *mut Buffer,
        offset,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_bind_texture(
    cmdbuf: *mut c_void,
    stage: u32,
    index: u32,
    texture: *mut c_void,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !matches!(cb.state, EncodingState::Render | EncodingState::Compute) {
        let msg = "setTexture requires an active render or compute encoder";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    if stage > 2 {
        let msg = format!("invalid binding stage {stage}");
        cb.set_error(msg.clone());
        set_error(msg);
        return;
    }
    cb.push(Command::BindTexture {
        stage,
        index,
        texture: texture as *mut Texture,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_bind_sampler(
    cmdbuf: *mut c_void,
    stage: u32,
    index: u32,
    sampler: *mut c_void,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !matches!(cb.state, EncodingState::Render | EncodingState::Compute) {
        let msg = "setSamplerState requires an active render or compute encoder";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    if stage > 2 {
        let msg = format!("invalid binding stage {stage}");
        cb.set_error(msg.clone());
        set_error(msg);
        return;
    }
    cb.push(Command::BindSampler {
        stage,
        index,
        sampler: sampler as *mut Sampler,
    });
}

/// Bind an argument buffer (Tier 2) and decode its resource slots into active bindings.
/// # Safety
/// `cmdbuf` and `buffer` must be live handles when non-null.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_bind_argument_buffer(
    cmdbuf: *mut c_void,
    stage: u32,
    index: u32,
    buffer: *mut c_void,
    offset: u64,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !matches!(cb.state, EncodingState::Render | EncodingState::Compute) {
        let msg = "bindArgumentBuffer requires an active render or compute encoder";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    if stage > 2 {
        let msg = format!("invalid binding stage {stage}");
        cb.set_error(msg.clone());
        set_error(msg);
        return;
    }
    cb.push(Command::BindArgumentBuffer {
        stage,
        index,
        buffer: buffer as *mut Buffer,
        offset,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_draw(
    cmdbuf: *mut c_void,
    primitive: u32,
    vertex_start: u32,
    vertex_count: u32,
    instance_count: u32,
    base_instance: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "drawPrimitives") {
        return;
    }
    cb.push(Command::Draw {
        primitive,
        vertex_start,
        vertex_count,
        instance_count,
        base_instance,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_draw_indexed(
    cmdbuf: *mut c_void,
    primitive: u32,
    index_count: u32,
    index_type: u32,
    index_buffer: *mut c_void,
    index_offset: u64,
    vertex_start: i32,
    instance_count: u32,
    base_instance: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "drawIndexedPrimitives") {
        return;
    }
    cb.push(Command::DrawIndexed {
        primitive,
        index_count,
        index_type,
        index_buffer: index_buffer as *mut Buffer,
        index_offset,
        vertex_start,
        instance_count,
        base_instance,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_begin_compute(cmdbuf: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    begin_encoder(cb, EncodingState::Compute, Command::BeginCompute);
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_compute_pipeline(
    cmdbuf: *mut c_void,
    pipeline: *mut c_void,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Compute, "setComputePipelineState") {
        return;
    }
    if pipeline.is_null() {
        let msg = "null compute pipeline";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    cb.push(Command::SetComputePipeline(pipeline as *mut ComputePipeline));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_threadgroup_memory(cmdbuf: *mut c_void, index: u64, length: u64) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Compute, "setThreadgroupMemoryLength") { return; }
    let (Ok(index), Ok(bytes)) = (u32::try_from(index), u32::try_from(length)) else {
        let msg = "threadgroup index or length exceeds 32 bits";
        cb.set_error(msg);
        set_error(msg);
        return;
    };
    cb.push(Command::SetThreadgroupMemory { index, bytes });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_compute_barrier(cmdbuf: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if require_state(cb, EncodingState::Compute, "memoryBarrier") {
        cb.push(Command::ComputeBarrier);
    }
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_dispatch(
    cmdbuf: *mut c_void,
    groups_x: u32,
    groups_y: u32,
    groups_z: u32,
    local_x: u32,
    local_y: u32,
    local_z: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Compute, "dispatchThreadgroups") {
        return;
    }
    cb.push(Command::Dispatch {
        groups: [groups_x, groups_y, groups_z],
        local: [local_x, local_y, local_z],
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_draw_indirect(
    cmdbuf: *mut c_void,
    buffer: *mut c_void,
    offset: u64,
    draw_count: u32,
    stride: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "drawIndirect") { return; }
    cb.push(Command::DrawIndirect { buffer: buffer as *mut Buffer, offset, draw_count, stride });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_draw_indexed_indirect(
    cmdbuf: *mut c_void,
    buffer: *mut c_void,
    offset: u64,
    draw_count: u32,
    stride: u32,
    index_buffer: *mut c_void,
    index_type: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Render, "drawIndexedIndirect") { return; }
    cb.push(Command::DrawIndexedIndirect {
        buffer: buffer as *mut Buffer,
        offset,
        draw_count,
        stride,
        index_buffer: index_buffer as *mut Buffer,
        index_type,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_dispatch_indirect(
    cmdbuf: *mut c_void,
    buffer: *mut c_void,
    offset: u64,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Compute, "dispatchIndirect") { return; }
    cb.push(Command::DispatchIndirect { buffer: buffer as *mut Buffer, offset, local: None });
}

/// # Safety
/// The command buffer and indirect buffer must remain live through submission.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_dispatch_indirect_local(
    cmdbuf: *mut c_void, buffer: *mut c_void, offset: u64, x: u32, y: u32, z: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if require_state(cb, EncodingState::Compute, "dispatchIndirect") {
        cb.push(Command::DispatchIndirect {
            buffer: buffer as *mut Buffer, offset, local: Some([x, y, z]),
        });
    }
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_begin_blit(cmdbuf: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    begin_encoder(cb, EncodingState::Blit, Command::BeginBlit);
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_copy_buffer(
    cmdbuf: *mut c_void,
    src: *mut c_void,
    src_offset: u64,
    dst: *mut c_void,
    dst_offset: u64,
    size: u64,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Blit, "copyFromBuffer") {
        return;
    }
    cb.push(Command::CopyBuffer {
        src: src as *mut Buffer,
        src_offset,
        dst: dst as *mut Buffer,
        dst_offset,
        size,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_fill_buffer(
    cmdbuf: *mut c_void,
    dst: *mut c_void,
    offset: u64,
    size: u64,
    value: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Blit, "fillBuffer") {
        return;
    }
    cb.push(Command::FillBuffer {
        dst: dst as *mut Buffer,
        offset,
        size,
        value,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn navi3_cmd_copy_texture(
    cmdbuf: *mut c_void,
    src: *mut c_void,
    src_slice: u32,
    src_level: u32,
    src_x: u32,
    src_y: u32,
    src_z: u32,
    width: u32,
    height: u32,
    depth: u32,
    dst: *mut c_void,
    dst_slice: u32,
    dst_level: u32,
    dst_x: u32,
    dst_y: u32,
    dst_z: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Blit, "copyFromTexture") {
        return;
    }
    cb.push(Command::CopyTexture {
        src: src as *mut Texture,
        src_slice,
        src_level,
        src_origin: [src_x, src_y, src_z],
        dst: dst as *mut Texture,
        dst_slice,
        dst_level,
        dst_origin: [dst_x, dst_y, dst_z],
        size: [width, height, depth],
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn navi3_cmd_copy_buffer_to_texture(
    cmdbuf: *mut c_void,
    src: *mut c_void,
    src_offset: u64,
    bytes_per_row: u64,
    bytes_per_image: u64,
    width: u32,
    height: u32,
    depth: u32,
    dst: *mut c_void,
    dst_slice: u32,
    dst_level: u32,
    dst_x: u32,
    dst_y: u32,
    dst_z: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Blit, "copyFromBuffer:toTexture") {
        return;
    }
    cb.push(Command::BufferToTexture {
        src: src as *mut Buffer,
        src_offset,
        bytes_per_row,
        bytes_per_image,
        size: [width, height, depth],
        dst: dst as *mut Texture,
        dst_slice,
        dst_level,
        dst_origin: [dst_x, dst_y, dst_z],
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
#[allow(clippy::too_many_arguments)]
pub unsafe extern "C" fn navi3_cmd_copy_texture_to_buffer(
    cmdbuf: *mut c_void,
    src: *mut c_void,
    src_slice: u32,
    src_level: u32,
    src_x: u32,
    src_y: u32,
    src_z: u32,
    width: u32,
    height: u32,
    depth: u32,
    dst: *mut c_void,
    dst_offset: u64,
    bytes_per_row: u64,
    bytes_per_image: u64,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Blit, "copyFromTexture:toBuffer") {
        return;
    }
    cb.push(Command::TextureToBuffer {
        src: src as *mut Texture,
        src_slice,
        src_level,
        src_origin: [src_x, src_y, src_z],
        size: [width, height, depth],
        dst: dst as *mut Buffer,
        dst_offset,
        bytes_per_row,
        bytes_per_image,
    });
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_generate_mipmaps(cmdbuf: *mut c_void, texture: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Blit, "generateMipmapsForTexture") {
        return;
    }
    if texture.is_null() {
        let msg = "null texture";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    cb.push(Command::GenerateMipmaps(texture as *mut Texture));
}

/// # Safety
/// `cmdbuf` must be a live command buffer.
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_present(cmdbuf: *mut c_void, texture: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if texture.is_null() {
        let msg = "null present texture";
        cb.set_error(msg);
        set_error(msg);
        return;
    }
    cb.push(Command::Present(texture as *mut Texture));
}

// ---------------------------------------------------------------------------
// Legacy fail-closed skeleton API
// ---------------------------------------------------------------------------

/// `navi3_submit` succeeded.
pub const NAVI3_SUBMIT_OK: i32 = 0;
/// Invalid arguments: null queue, null command array, or a null command.
pub const NAVI3_SUBMIT_INVALID: i32 = -1;
/// The call is valid, but the raw-handle submit bridge is not implemented.
pub const NAVI3_SUBMIT_UNSUPPORTED: i32 = -2;

/// Opaque handle pairing a VkDevice and VkQueue for the legacy plugin API.
pub struct QueueHandle {
    pub device: *mut c_void,
    pub queue: *mut c_void,
}

/// Legacy entry point from the early Metal plugin skeleton.
#[no_mangle]
pub extern "C" fn navi3_create_queue(
    vk_device: *mut c_void,
    vk_queue: *mut c_void,
) -> *mut c_void {
    if vk_device.is_null() || vk_queue.is_null() {
        return std::ptr::null_mut();
    }
    Box::into_raw(Box::new(QueueHandle { device: vk_device, queue: vk_queue }))
        as *mut c_void
}

/// Legacy raw-handle submit entry point. New code uses command buffers and
/// `navi3_cmdbuf_commit`; this entry point only validates and refuses.
#[no_mangle]
pub extern "C" fn navi3_submit(
    queue_handle: *mut c_void,
    cmds: *const *mut c_void,
    cmd_count: u32,
) -> i32 {
    if queue_handle.is_null() {
        return NAVI3_SUBMIT_INVALID;
    }
    let queue = unsafe { &*(queue_handle as *mut QueueHandle) };
    if queue.device.is_null() || queue.queue.is_null() {
        return NAVI3_SUBMIT_UNSUPPORTED;
    }
    if cmd_count == 0 {
        return NAVI3_SUBMIT_UNSUPPORTED;
    }
    if cmds.is_null() {
        return NAVI3_SUBMIT_INVALID;
    }
    for i in 0..cmd_count as usize {
        if unsafe { *cmds.add(i) }.is_null() {
            return NAVI3_SUBMIT_INVALID;
        }
    }
    NAVI3_SUBMIT_UNSUPPORTED
}

/// # Safety
/// `queue_handle` must be null or a pointer from `navi3_create_queue`.
#[no_mangle]
pub unsafe extern "C" fn navi3_destroy_queue(queue_handle: *mut c_void) {
    if !queue_handle.is_null() {
        drop(Box::from_raw(queue_handle as *mut QueueHandle));
    }
}

// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// Ray tracing / mesh / tile / acceleration-structure FFI
// ---------------------------------------------------------------------------

/// # Safety
/// `vk_device` must be a live handle and `desc` readable.
#[no_mangle]
pub unsafe extern "C" fn navi3_rt_pipeline_create(
    vk_device: *mut c_void,
    desc: *const Navi3RayTracingPipelineDesc,
    errbuf: *mut std::ffi::c_char,
    errcap: usize,
) -> *mut c_void {
    write_errbuf(errbuf, errcap, "");
    if vk_device.is_null() || desc.is_null() {
        let msg = "null Vulkan device or ray tracing pipeline descriptor";
        set_error(msg);
        write_errbuf(errbuf, errcap, msg);
        return ptr::null_mut();
    }
    match RayTracingPipeline::create(vk_device as *mut VulkanDevice, &*desc) {
        Ok(p) => { clear_error(); Box::into_raw(p) as *mut c_void }
        Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
    }
}

/// # Safety
/// `pipeline` must be null or a live handle from `navi3_rt_pipeline_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_rt_pipeline_destroy(pipeline: *mut c_void) {
    if !pipeline.is_null() { drop(Box::from_raw(pipeline as *mut RayTracingPipeline)); }
}

/// # Safety
/// `vk_device` must be a live handle and `desc` readable.
#[no_mangle]
pub unsafe extern "C" fn navi3_mesh_pipeline_create(
    vk_device: *mut c_void,
    desc: *const Navi3MeshPipelineDesc,
    errbuf: *mut std::ffi::c_char,
    errcap: usize,
) -> *mut c_void {
    write_errbuf(errbuf, errcap, "");
    if vk_device.is_null() || desc.is_null() {
        let msg = "null Vulkan device or mesh pipeline descriptor";
        set_error(msg);
        write_errbuf(errbuf, errcap, msg);
        return ptr::null_mut();
    }
    match MeshPipeline::create(vk_device as *mut VulkanDevice, &*desc) {
        Ok(p) => { clear_error(); Box::into_raw(p) as *mut c_void }
        Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
    }
}

/// # Safety
/// `pipeline` must be null or a live handle from `navi3_mesh_pipeline_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_mesh_pipeline_destroy(pipeline: *mut c_void) {
    if !pipeline.is_null() { drop(Box::from_raw(pipeline as *mut MeshPipeline)); }
}

/// # Safety
/// `vk_device` must be a live handle and `desc` readable.
#[no_mangle]
pub unsafe extern "C" fn navi3_tile_pipeline_create(
    vk_device: *mut c_void,
    desc: *const Navi3TilePipelineDesc,
    errbuf: *mut std::ffi::c_char,
    errcap: usize,
) -> *mut c_void {
    write_errbuf(errbuf, errcap, "");
    if vk_device.is_null() || desc.is_null() {
        let msg = "null Vulkan device or tile pipeline descriptor";
        set_error(msg);
        write_errbuf(errbuf, errcap, msg);
        return ptr::null_mut();
    }
    match TilePipeline::create(vk_device as *mut VulkanDevice, &*desc) {
        Ok(p) => { clear_error(); Box::into_raw(p) as *mut c_void }
        Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
    }
}

/// # Safety
/// `pipeline` must be null or a live handle from `navi3_tile_pipeline_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_tile_pipeline_destroy(pipeline: *mut c_void) {
    if !pipeline.is_null() { drop(Box::from_raw(pipeline as *mut TilePipeline)); }
}

/// # Safety
/// `vk_device` must be a live handle and `info` readable.
#[no_mangle]
pub unsafe extern "C" fn navi3_acceleration_structure_create(
    vk_device: *mut c_void,
    info: *const Navi3AccelerationStructureBuildInfo,
    errbuf: *mut std::ffi::c_char,
    errcap: usize,
) -> *mut c_void {
    write_errbuf(errbuf, errcap, "");
    if vk_device.is_null() || info.is_null() {
        let msg = "null Vulkan device or acceleration structure build info";
        set_error(msg);
        write_errbuf(errbuf, errcap, msg);
        return ptr::null_mut();
    }
    match AccelerationStructure::create(vk_device as *mut VulkanDevice, &*info) {
        Ok(p) => { clear_error(); Box::into_raw(p) as *mut c_void }
        Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
    }
}

/// # Safety
/// `as_handle` must be null or a live handle from `navi3_acceleration_structure_create`.
#[no_mangle]
pub unsafe extern "C" fn navi3_acceleration_structure_destroy(as_handle: *mut c_void) {
    if !as_handle.is_null() { drop(Box::from_raw(as_handle as *mut AccelerationStructure)); }
}

// ---------------------------------------------------------------------------
// RT/mesh/tile command encoding FFI
// ---------------------------------------------------------------------------

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_begin_ray_tracing(cmdbuf: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    begin_encoder(cb, EncodingState::RayTracing, Command::BeginRayTracing);
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_rt_pipeline(cmdbuf: *mut c_void, pipeline: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::RayTracing, "setRayTracingPipeline") { return; }
    if pipeline.is_null() { let msg="null ray tracing pipeline"; cb.set_error(msg); set_error(msg); return; }
    cb.push(Command::SetRayTracingPipeline(pipeline as *mut RayTracingPipeline));
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_build_acceleration_structure(
    cmdbuf: *mut c_void,
    info: *const Navi3AccelerationStructureBuildInfo,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::RayTracing, "buildAccelerationStructure") { return; }
    if info.is_null() { let msg="null acceleration structure build info"; cb.set_error(msg); set_error(msg); return; }
    cb.push(Command::BuildAccelerationStructure(*info));
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_refit_acceleration_structure(
    cmdbuf: *mut c_void,
    info: *const Navi3AccelerationStructureBuildInfo,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::RayTracing, "refitAccelerationStructure") { return; }
    if info.is_null() { let msg="null acceleration structure build info"; cb.set_error(msg); set_error(msg); return; }
    cb.push(Command::RefitAccelerationStructure(*info));
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_copy_acceleration_structure(
    cmdbuf: *mut c_void,
    src: *mut c_void,
    dst: *mut c_void,
    compact: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::RayTracing, "copyAccelerationStructure") { return; }
    cb.push(Command::CopyAccelerationStructure { src: src as *mut AccelerationStructure, dst: dst as *mut AccelerationStructure, mode: compact });
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_write_acceleration_structure_size(
    cmdbuf: *mut c_void,
    src: *mut c_void,
    dst_buffer: *mut c_void,
    offset: u64,
    size_data_type: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::RayTracing, "writeAccelerationStructureSize") { return; }
    cb.push(Command::WriteAccelerationStructureSizes { src: src as *mut AccelerationStructure, dst_buffer: dst_buffer as *mut Buffer, offset, size_data_type });
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_trace_rays(
    cmdbuf: *mut c_void,
    raygen_sbt_buffer: *mut c_void, raygen_offset: u64, raygen_stride: u64,
    miss_sbt_buffer: *mut c_void, miss_offset: u64, miss_stride: u64, miss_count: u32,
    hit_sbt_buffer: *mut c_void, hit_offset: u64, hit_stride: u64, hit_count: u32,
    callable_sbt_buffer: *mut c_void, callable_offset: u64, callable_stride: u64, callable_count: u32,
    width: u32, height: u32, depth: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::RayTracing, "traceRays") { return; }
    cb.push(Command::TraceRays {
        raygen_sbt_buffer: raygen_sbt_buffer as *mut Buffer, raygen_offset, raygen_stride,
        miss_sbt_buffer: miss_sbt_buffer as *mut Buffer, miss_offset, miss_stride, miss_count,
        hit_sbt_buffer: hit_sbt_buffer as *mut Buffer, hit_offset, hit_stride, hit_count,
        callable_sbt_buffer: callable_sbt_buffer as *mut Buffer, callable_offset, callable_stride, callable_count,
        width, height, depth,
    });
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_begin_mesh(cmdbuf: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    begin_encoder(cb, EncodingState::Mesh, Command::BeginMesh);
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_mesh_pipeline(cmdbuf: *mut c_void, pipeline: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Mesh, "setMeshPipeline") { return; }
    if pipeline.is_null() { let msg="null mesh pipeline"; cb.set_error(msg); set_error(msg); return; }
    cb.push(Command::SetMeshPipeline(pipeline as *mut MeshPipeline));
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_draw_mesh_threadgroups(
    cmdbuf: *mut c_void, groups_x: u32, groups_y: u32, groups_z: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Mesh, "drawMeshThreadgroups") { return; }
    cb.push(Command::DrawMeshTasks { group_count_x: groups_x, group_count_y: groups_y, group_count_z: groups_z });
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_draw_mesh_threadgroups_indirect(
    cmdbuf: *mut c_void, buffer: *mut c_void, offset: u64, draw_count: u32, stride: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Mesh, "drawMeshThreadgroupsIndirect") { return; }
    cb.push(Command::DrawMeshTasksIndirect { buffer: buffer as *mut Buffer, offset, draw_count, stride });
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_begin_tile(cmdbuf: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    begin_encoder(cb, EncodingState::Tile, Command::BeginTile);
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_set_tile_pipeline(cmdbuf: *mut c_void, pipeline: *mut c_void) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Tile, "setTilePipeline") { return; }
    if pipeline.is_null() { let msg="null tile pipeline"; cb.set_error(msg); set_error(msg); return; }
    cb.push(Command::SetTilePipeline(pipeline as *mut TilePipeline));
}

/// # Safety
#[no_mangle]
pub unsafe extern "C" fn navi3_cmd_dispatch_tile(
    cmdbuf: *mut c_void, groups_x: u32, groups_y: u32, groups_z: u32,
) {
    let Some(cb) = cmd_slot(cmdbuf) else { return };
    if !require_state(cb, EncodingState::Tile, "dispatchTile") { return; }
    cb.push(Command::DispatchTileGroups { groups: [groups_x, groups_y, groups_z] });
}

// ---------------------------------------------------------------------------
// Unified feature support contract
// 0=ray_tracing, 1=mesh_shaders, 2=tile_shaders, 3=iosurface_import,
// 4=argument_buffers_tier2, 5=indirect_command_buffers.
// ---------------------------------------------------------------------------

#[no_mangle]
pub extern "C" fn navi3_feature_supported(feature: u32) -> u32 {
    match feature {
        0 => 1, // RT path implemented (VK_KHR_acceleration_structure + VK_KHR_ray_tracing_pipeline) when device supports it
        1 => 1, // Mesh path implemented (VK_EXT_mesh_shader) when device supports it
        2 => 1, // Tile shaders supported via compute-emulation (limited; no tile memory/imageblocks)
        3 => cfg!(target_os = "macos") as u32,
        4 => 1,
        5 => 1,
        _ => 0,
    }
}

/// Returns a stable status string for a feature (including unsupported reason).
/// The returned value is the required byte count including NUL.
/// # Safety
/// `out` must be writable for `cap` bytes when non-null.
#[no_mangle]
pub unsafe extern "C" fn navi3_feature_status(feature: u32, out: *mut i8, cap: usize) -> usize {
    let msg = match feature {
        0 => "ray tracing: implemented via VK_KHR_acceleration_structure + VK_KHR_ray_tracing_pipeline (requires device support; feature-gated at runtime)",
        1 => "mesh shaders: implemented via VK_EXT_mesh_shader (requires device support; feature-gated at runtime)",
        2 => "tile shaders: compute-emulation only (no native Vulkan tile shaders/imageblocks/tile memory/framebuffer fetch); kernel/tile-stage entry point is dispatched as compute",
        3 => if cfg!(target_os = "macos") {
            "IOSurface import/present: backend path implemented on macOS; zero-copy requires VK_EXT_metal_objects at runtime, otherwise CPU readback fallback is used"
        } else {
            "IOSurface import/present: unsupported on this platform (macOS + VK_EXT_metal_objects required for zero-copy)"
        },
        4 => "argument buffers: Tier 2 supported (CPU-side N3A2/Navi3ArgSlot decode and Vulkan binding materialization; full Metal argument-buffer ABI/descriptor indexing remains incomplete)",
        5 => "indirect command buffers: partial support (CPU-side encoding + Vulkan indirect draw/dispatch; advanced ICB reset/optimization/inheritance features not fully implemented)",
        _ => "unknown feature: unsupported",
    };
    write_errbuf(out, cap, msg);
    msg.as_bytes().len() + 1
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ptr;

    #[test]
    fn queue_lifecycle() {
        let q = navi3_create_queue(ptr::null_mut(), ptr::null_mut());
        assert!(q.is_null());
        let vk_device = 1usize as *mut c_void;
        let vk_queue = 2usize as *mut c_void;
        let q = navi3_create_queue(vk_device, vk_queue);
        assert!(!q.is_null());
        assert_eq!(navi3_submit(q, ptr::null(), 0), NAVI3_SUBMIT_UNSUPPORTED);
        assert_eq!(
            navi3_submit(ptr::null_mut(), ptr::null(), 0),
            NAVI3_SUBMIT_INVALID
        );
        assert_eq!(navi3_submit(q, ptr::null(), 1), NAVI3_SUBMIT_INVALID);
        let mut cmds: [*mut c_void; 1] = [ptr::null_mut()];
        assert_eq!(navi3_submit(q, cmds.as_mut_ptr(), 1), NAVI3_SUBMIT_INVALID);
        let mut fake: [*mut c_void; 1] = [1 as *mut c_void];
        assert_eq!(
            navi3_submit(q, fake.as_mut_ptr(), 1),
            NAVI3_SUBMIT_UNSUPPORTED
        );
        unsafe { navi3_destroy_queue(q) };
        unsafe { navi3_destroy_queue(ptr::null_mut()) };
    }

    #[test]
    fn new_queue_requires_device() {
        assert!(unsafe { navi3_queue_create(ptr::null_mut()) }.is_null());
        let err = unsafe { CStr::from_ptr(navi3_last_error()) }.to_str().unwrap();
        assert!(err.contains("device"));
    }

    #[test]
    fn null_command_buffer_is_rejected() {
        assert_eq!(unsafe { navi3_cmdbuf_commit(ptr::null_mut()) }, -1);
        unsafe {
            navi3_cmd_begin_compute(ptr::null_mut());
            navi3_cmd_draw(ptr::null_mut(), 3, 0, 3, 1, 0);
        }
        assert!(unsafe { navi3_texture_format(ptr::null_mut()) } == 0);
        assert!(unsafe { navi3_buffer_contents(ptr::null_mut()) }.is_null());
        assert!(unsafe { navi3_sampler_create(ptr::null_mut(), ptr::null()) }.is_null());
        assert!(unsafe { navi3_depth_stencil_create(ptr::null_mut(), ptr::null()) }.is_null());
        assert!(unsafe { navi3_render_pipeline_create(ptr::null_mut(), ptr::null(), ptr::null_mut(), 0) }.is_null());
        assert!(unsafe { navi3_compute_pipeline_create(ptr::null_mut(), ptr::null_mut(), ptr::null_mut(), 0) }.is_null());
    }

    #[test]
    fn library_compile_and_metadata() {
        let src = r#"
            #include <metal_stdlib>
            using namespace metal;
            vertex float4 vs_main(uint vid [[vertex_id]]) {
                return float4(float(vid), 0.0, 0.0, 1.0);
            }
            fragment float4 fs_main(float4 pos [[position]]) {
                return float4(1.0, 0.0, 0.0, 1.0);
            }
            kernel void k_main(device float *out [[buffer(0)]], uint3 gid [[thread_position_in_grid]]) {
                out[gid.x] = 1.0;
            }
        "#;
        let mut err = [0i8; 256];
        let lib = unsafe {
            navi3_library_compile(
                src.as_ptr() as *const std::ffi::c_char,
                src.len(),
                err.as_mut_ptr(),
                err.len(),
            )
        };
        if lib.is_null() {
            let e = unsafe { CStr::from_ptr(err.as_ptr()) }.to_string_lossy().into_owned();
            panic!("library compile failed: {e}");
        }
        unsafe {
            assert_eq!(navi3_library_function_count(lib), 3);
            let f0 = navi3_library_function_at(lib, 0);
            assert!(!f0.is_null());
            let name = CStr::from_ptr(navi3_function_name(f0)).to_str().unwrap();
            assert_eq!(name, "vs_main");
            assert_eq!(navi3_function_stage(f0), 0);
            assert!(navi3_library_function_named(lib, b"fs_main\0".as_ptr() as *const _) != ptr::null_mut());
            assert!(navi3_library_function_named(lib, b"missing\0".as_ptr() as *const _).is_null());
            assert!(navi3_library_function_at(lib, 99).is_null());
            assert!(navi3_library_function_named(lib, ptr::null()).is_null());
            navi3_library_destroy(lib);
        }
        assert!(unsafe {
            navi3_library_compile(ptr::null(), 0, ptr::null_mut(), 0)
        }
        .is_null());
        assert!(unsafe {
            navi3_library_compile(
                b"not valid msl".as_ptr() as *const _,
                13,
                err.as_mut_ptr(),
                err.len(),
            )
        }
        .is_null());
        let msg = unsafe { CStr::from_ptr(err.as_ptr()) }.to_str().unwrap();
        assert!(!msg.is_empty());
    }

    #[test]
    fn last_error_tracks_thread_local_failures() {
        unsafe { navi3_depth_stencil_destroy(ptr::null_mut()) };
        assert!(unsafe { navi3_sampler_create(ptr::null_mut(), ptr::null()) }.is_null());
        let msg = unsafe { CStr::from_ptr(navi3_last_error()) }.to_str().unwrap();
        assert!(msg.contains("sampler"));
    }

    #[test]
    fn library_load_binary_n3msl_and_diagnostics() {
        let mut err = [0i8; 512];
        // null/empty rejected
        assert!(unsafe { navi3_library_load_binary(ptr::null(), 0, err.as_mut_ptr(), err.len()) }.is_null());
        let msg = unsafe { CStr::from_ptr(err.as_ptr()) }.to_str().unwrap();
        assert!(msg.contains("null or empty"));

        // N3MSL source container
        let src = b"#include <metal_stdlib>\nusing namespace metal;\nkernel void k(device uint* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) { out[gid]=gid; }\n";
        let mut blob = b"N3MSL".to_vec();
        blob.extend_from_slice(&(src.len() as u32).to_le_bytes());
        blob.extend_from_slice(src);
        let lib = unsafe { navi3_library_load_binary(blob.as_ptr(), blob.len(), err.as_mut_ptr(), err.len()) };
        assert!(!lib.is_null(), "N3MSL load failed: {}", unsafe { CStr::from_ptr(err.as_ptr()).to_str().unwrap() });
        unsafe {
            assert_eq!(navi3_library_function_count(lib), 1);
            navi3_library_destroy(lib);
        }

        // Apple metallib magic gives clear diagnostic (no embedded AIR bitcode here)
        let fake_mtlb = b"MTLBfake-metallib-without-bitcode";
        let lib2 = unsafe { navi3_library_load_binary(fake_mtlb.as_ptr(), fake_mtlb.len(), err.as_mut_ptr(), err.len()) };
        assert!(lib2.is_null());
        let msg2 = unsafe { CStr::from_ptr(err.as_ptr()) }.to_str().unwrap();
        assert!(msg2.contains("MTLB") || msg2.contains("metallib"), "unexpected msg: {msg2}");

        // Unknown format gives clear diagnostic
        let junk = b"\x00\x01\x02\x03garbage";
        let lib3 = unsafe { navi3_library_load_binary(junk.as_ptr(), junk.len(), err.as_mut_ptr(), err.len()) };
        assert!(lib3.is_null());
        let msg3 = unsafe { CStr::from_ptr(err.as_ptr()) }.to_str().unwrap();
        assert!(msg3.contains("unsupported shader library binary format"), "unexpected msg: {msg3}");
    }
}

