pub struct Sampler {
    pub device: *mut VulkanDevice,
    pub handle: vk::Sampler,
    pub id: u64,
}

fn address_mode(m: u32) -> Result<vk::SamplerAddressMode, String> {
    Ok(match m {
        0 => vk::SamplerAddressMode::CLAMP_TO_EDGE,
        1 => vk::SamplerAddressMode::MIRROR_CLAMP_TO_EDGE,
        2 => vk::SamplerAddressMode::REPEAT,
        3 => vk::SamplerAddressMode::MIRRORED_REPEAT,
        4 | 5 => vk::SamplerAddressMode::CLAMP_TO_BORDER,
        other => return Err(format!("unsupported MTLSamplerAddressMode {other}")),
    })
}

fn border_color(desc: &crate::metal::Navi3SamplerDesc) -> vk::BorderColor {
    if desc.s_address == 4 || desc.s_address == 5 {
        match desc.border_color {
            0 => vk::BorderColor::FLOAT_TRANSPARENT_BLACK,
            1 => vk::BorderColor::FLOAT_OPAQUE_BLACK,
            2 => vk::BorderColor::FLOAT_OPAQUE_WHITE,
            _ => vk::BorderColor::FLOAT_TRANSPARENT_BLACK,
        }
    } else {
        vk::BorderColor::FLOAT_TRANSPARENT_BLACK
    }
}

impl Sampler {
    pub fn create(
        device_ptr: *mut VulkanDevice,
        desc: &crate::metal::Navi3SamplerDesc,
    ) -> Result<Box<Self>, String> {
        if device_ptr.is_null() {
            return Err("null Vulkan device".into());
        }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        let filter = |f: u32| match f {
            0 => vk::Filter::NEAREST,
            _ => vk::Filter::LINEAR,
        };
        let mip = match desc.mip_filter {
            0 => vk::SamplerMipmapMode::NEAREST,
            1 => vk::SamplerMipmapMode::NEAREST,
            _ => vk::SamplerMipmapMode::LINEAR,
        };
        let max_aniso = desc.max_anisotropy.max(1).min(16) as f32;
        let compare = desc.compare_enabled != 0;
        let min_lod = desc.lod_min_clamp.max(0.0);
        let max_lod = if desc.mip_filter == 0 {
            if desc.lod_max_clamp > 0.0 {
                0.0f32.max(min_lod)
            } else {
                0.0
            }
        } else {
            desc.lod_max_clamp.max(min_lod)
        };
        let info = vk::SamplerCreateInfo::default()
            .min_filter(filter(desc.min_filter))
            .mag_filter(filter(desc.mag_filter))
            .mipmap_mode(mip)
            .address_mode_u(address_mode(desc.s_address)?)
            .address_mode_v(address_mode(desc.t_address)?)
            .address_mode_w(address_mode(desc.r_address)?)
            .mip_lod_bias(0.0)
            .anisotropy_enable(
                desc.max_anisotropy > 1
                    && desc.min_filter == 1
                    && desc.mag_filter == 1,
            )
            .max_anisotropy(max_aniso)
            .compare_enable(compare)
            .compare_op(if compare {
                compare_op(desc.compare_function)?
            } else {
                vk::CompareOp::ALWAYS
            })
            .min_lod(min_lod)
            .max_lod(max_lod)
            .border_color(border_color(desc))
            .unnormalized_coordinates(desc.normalized_coordinates == 0);
        unsafe {
            let handle = d
                .create_sampler(&info, None)
                .map_err(|e| format!("vkCreateSampler: {e:?}"))?;
            Ok(Box::new(Self {
                device: device_ptr,
                handle,
                id: next_id(),
            }))
        }
    }
}

impl Drop for Sampler {
    fn drop(&mut self) {
        unsafe {
            let d = dev(self.device).device();
            let _ = d.device_wait_idle();
            d.destroy_sampler(self.handle, None);
        }
    }
}
