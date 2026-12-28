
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

