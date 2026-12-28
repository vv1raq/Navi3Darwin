// ---------------------------------------------------------------------------
// Render pass cache
// ---------------------------------------------------------------------------

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct RenderPassKey {
    pub colors: Vec<(i32, u32, u32, u32)>, // format, samples bits, load op, store op
    pub depth: Option<(i32, u32, u32, u32, bool, u32, u32)>, // format, samples, load, store, has_stencil, stencil load, store
}

static RENDER_PASS_CACHE: OnceLock<Mutex<HashMap<usize, HashMap<RenderPassKey, usize>>>> =
    OnceLock::new();

fn cache() -> &'static Mutex<HashMap<usize, HashMap<RenderPassKey, usize>>> {
    RENDER_PASS_CACHE.get_or_init(|| Mutex::new(HashMap::new()))
}

pub fn get_or_create_render_pass(
    device_ptr: *mut VulkanDevice,
    key: &RenderPassKey,
) -> Result<vk::RenderPass, String> {
    {
        let map = cache().lock().map_err(|_| "render pass cache poisoned".to_string())?;
        if let Some(dev_map) = map.get(&(device_ptr as usize)) {
            if let Some(raw) = dev_map.get(key) {
                return Ok(vk::RenderPass::from_raw(*raw as u64));
            }
        }
    }
    let device = unsafe { dev(device_ptr) };
    let d = device.device();
    let mut attachments = Vec::new();
    for (format_raw, samples_raw, load_op, store_op) in &key.colors {
        attachments.push(vk::AttachmentDescription::default()
            .format(vk::Format::from_raw(*format_raw))
            .samples(vk::SampleCountFlags::from_raw(*samples_raw))
            .load_op(if *load_op == 1 { vk::AttachmentLoadOp::CLEAR } else if *load_op == 2 { vk::AttachmentLoadOp::LOAD } else { vk::AttachmentLoadOp::DONT_CARE })
            .store_op(if *store_op == 1 { vk::AttachmentStoreOp::STORE } else { vk::AttachmentStoreOp::DONT_CARE })
            .stencil_load_op(vk::AttachmentLoadOp::DONT_CARE)
            .stencil_store_op(vk::AttachmentStoreOp::DONT_CARE)
            .initial_layout(vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL)
            .final_layout(vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL));
    }
    let depth_attachment_index = key.depth.as_ref().map(|_| attachments.len() as u32);
    if let Some((format_raw, samples_raw, load_op, store_op, has_stencil, stencil_load, stencil_store)) = &key.depth {
        attachments.push(vk::AttachmentDescription::default()
            .format(vk::Format::from_raw(*format_raw))
            .samples(vk::SampleCountFlags::from_raw(*samples_raw))
            .load_op(if *load_op == 1 { vk::AttachmentLoadOp::CLEAR } else if *load_op == 2 { vk::AttachmentLoadOp::LOAD } else { vk::AttachmentLoadOp::DONT_CARE })
            .store_op(if *store_op == 1 { vk::AttachmentStoreOp::STORE } else { vk::AttachmentStoreOp::DONT_CARE })
            .stencil_load_op(if *has_stencil {
                if *stencil_load == 1 { vk::AttachmentLoadOp::CLEAR } else if *stencil_load == 2 { vk::AttachmentLoadOp::LOAD } else { vk::AttachmentLoadOp::DONT_CARE }
            } else {
                vk::AttachmentLoadOp::DONT_CARE
            })
            .stencil_store_op(if *has_stencil {
                if *stencil_store == 1 { vk::AttachmentStoreOp::STORE } else { vk::AttachmentStoreOp::DONT_CARE }
            } else {
                vk::AttachmentStoreOp::DONT_CARE
            })
            .initial_layout(vk::ImageLayout::DEPTH_STENCIL_ATTACHMENT_OPTIMAL)
            .final_layout(vk::ImageLayout::DEPTH_STENCIL_ATTACHMENT_OPTIMAL));
    }
    let color_refs: Vec<vk::AttachmentReference> = (0..key.colors.len())
        .map(|i| vk::AttachmentReference::default()
            .attachment(i as u32)
            .layout(vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL))
        .collect();
    let depth_ref = depth_attachment_index.map(|i| {
        vk::AttachmentReference::default()
            .attachment(i)
            .layout(vk::ImageLayout::DEPTH_STENCIL_ATTACHMENT_OPTIMAL)
    });
    let mut subpass = vk::SubpassDescription::default()
        .pipeline_bind_point(vk::PipelineBindPoint::GRAPHICS)
        .color_attachments(&color_refs);
    if let Some(ref r) = depth_ref {
        subpass = subpass.depth_stencil_attachment(r);
    }
    let dependencies = [vk::SubpassDependency::default()
        .src_subpass(vk::SUBPASS_EXTERNAL)
        .dst_subpass(0)
        .src_stage_mask(vk::PipelineStageFlags::COLOR_ATTACHMENT_OUTPUT | vk::PipelineStageFlags::EARLY_FRAGMENT_TESTS | vk::PipelineStageFlags::LATE_FRAGMENT_TESTS)
        .dst_stage_mask(vk::PipelineStageFlags::COLOR_ATTACHMENT_OUTPUT | vk::PipelineStageFlags::EARLY_FRAGMENT_TESTS | vk::PipelineStageFlags::LATE_FRAGMENT_TESTS)
        .src_access_mask(vk::AccessFlags::empty())
        .dst_access_mask(vk::AccessFlags::COLOR_ATTACHMENT_WRITE | vk::AccessFlags::DEPTH_STENCIL_ATTACHMENT_WRITE)
        .dependency_flags(vk::DependencyFlags::BY_REGION)];
    let info = vk::RenderPassCreateInfo::default()
        .attachments(&attachments)
        .subpasses(std::slice::from_ref(&subpass))
        .dependencies(&dependencies);
    let render_pass = unsafe {
        d.create_render_pass(&info, None)
            .map_err(|e| format!("vkCreateRenderPass: {e:?}"))?
    };
    let mut map = cache().lock().map_err(|_| "render pass cache poisoned".to_string())?;
    map.entry(device_ptr as usize)
        .or_default()
        .insert(key.clone(), render_pass.as_raw() as usize);
    Ok(render_pass)
}

/// Destroy cached render passes for a Vulkan device. Must be called before
/// `navi3_vk_device_destroy` once all pipelines have been released.
pub unsafe fn shutdown_device_cache(device_ptr: *mut VulkanDevice) {
    if device_ptr.is_null() {
        return;
    }
    if let Ok(mut map) = cache().lock() {
        if let Some(dev_map) = map.remove(&(device_ptr as usize)) {
            let device = dev(device_ptr);
            let d = device.device();
            let _ = d.device_wait_idle();
            for (_, raw) in dev_map {
                d.destroy_render_pass(vk::RenderPass::from_raw(raw as u64), None);
            }
        }
    }
}
