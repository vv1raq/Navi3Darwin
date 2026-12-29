//! Vulkan resource wrappers, format translation and pipeline objects used by
//! the Metal-to-Vulkan bridge.

use ash::vk;
use ash::vk::Handle;
use std::collections::HashMap;
use std::ffi::{c_void, CStr, CString};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex, OnceLock};

use crate::shader::msl::{self, BindingKind, CompiledMsl};
use crate::vulkan::VulkanDevice;

static NEXT_ID: AtomicU64 = AtomicU64::new(1);
pub fn next_id() -> u64 {
    NEXT_ID.fetch_add(1, Ordering::Relaxed)
}

/// Serializes queue submission + fence wait across queues and one-shot helpers.
/// Vulkan requires external synchronization of queue submissions and this keeps
/// resource destruction and texture staging deadlock-free.
pub static SUBMIT_LOCK: Mutex<()> = Mutex::new(());

pub unsafe fn dev<'a>(p: *mut VulkanDevice) -> &'a VulkanDevice {
    &*p
}

// ---------------------------------------------------------------------------
// MTL -> Vulkan translation tables
// ---------------------------------------------------------------------------

pub fn sample_count_flags(n: u32) -> Result<vk::SampleCountFlags, String> {
    match n {
        0 | 1 => Ok(vk::SampleCountFlags::TYPE_1),
        2 => Ok(vk::SampleCountFlags::TYPE_2),
        4 => Ok(vk::SampleCountFlags::TYPE_4),
        8 => Ok(vk::SampleCountFlags::TYPE_8),
        16 => Ok(vk::SampleCountFlags::TYPE_16),
        32 => Ok(vk::SampleCountFlags::TYPE_32),
        64 => Ok(vk::SampleCountFlags::TYPE_64),
        other => Err(format!("unsupported sample count {other}")),
    }
}

pub fn sample_count_from_u32(n: u32) -> Result<u32, String> {
    sample_count_flags(n).map(|f| f.as_raw())
}

pub fn mtl_pixel_format(format: u32) -> Result<vk::Format, String> {
    let f = match format {
        10 => vk::Format::R8_UNORM,
        11 => vk::Format::R8_SRGB,
        12 => vk::Format::R8_SNORM,
        13 => vk::Format::R8_UINT,
        14 => vk::Format::R8_SINT,
        20 => vk::Format::R16_UNORM,
        22 => vk::Format::R16_SNORM,
        23 => vk::Format::R16_UINT,
        24 => vk::Format::R16_SINT,
        25 => vk::Format::R16_SFLOAT,
        30 => vk::Format::R8G8_UNORM,
        31 => vk::Format::R8G8_SRGB,
        32 => vk::Format::R8G8_SNORM,
        33 => vk::Format::R8G8_UINT,
        34 => vk::Format::R8G8_SINT,
        40 => vk::Format::B5G6R5_UNORM_PACK16,
        41 => vk::Format::A1R5G5B5_UNORM_PACK16,
        42 => vk::Format::A4R4G4B4_UNORM_PACK16,
        43 => vk::Format::B5G5R5A1_UNORM_PACK16,
        53 => vk::Format::R32_UINT,
        54 => vk::Format::R32_SINT,
        55 => vk::Format::R32_SFLOAT,
        60 => vk::Format::R16G16_UNORM,
        62 => vk::Format::R16G16_SNORM,
        63 => vk::Format::R16G16_UINT,
        64 => vk::Format::R16G16_SINT,
        65 => vk::Format::R16G16_SFLOAT,
        70 => vk::Format::R8G8B8A8_UNORM,
        71 => vk::Format::R8G8B8A8_SRGB,
        72 => vk::Format::R8G8B8A8_SNORM,
        73 => vk::Format::R8G8B8A8_UINT,
        74 => vk::Format::R8G8B8A8_SINT,
        80 => vk::Format::B8G8R8A8_UNORM,
        81 => vk::Format::B8G8R8A8_SRGB,
        90 => vk::Format::A2B10G10R10_UNORM_PACK32,
        91 => vk::Format::A2B10G10R10_UINT_PACK32,
        92 => vk::Format::B10G11R11_UFLOAT_PACK32,
        93 => vk::Format::E5B9G9R9_UFLOAT_PACK32,
        94 => vk::Format::A2R10G10B10_UNORM_PACK32,
        103 => vk::Format::R32G32_UINT,
        104 => vk::Format::R32G32_SINT,
        105 => vk::Format::R32G32_SFLOAT,
        110 => vk::Format::R16G16B16A16_UNORM,
        112 => vk::Format::R16G16B16A16_SNORM,
        113 => vk::Format::R16G16B16A16_UINT,
        114 => vk::Format::R16G16B16A16_SINT,
        115 => vk::Format::R16G16B16A16_SFLOAT,
        123 => vk::Format::R32G32B32A32_UINT,
        124 => vk::Format::R32G32B32A32_SINT,
        125 => vk::Format::R32G32B32A32_SFLOAT,
        250 => vk::Format::D16_UNORM,
        252 => vk::Format::D32_SFLOAT,
        253 => vk::Format::S8_UINT,
        255 => vk::Format::D24_UNORM_S8_UINT,
        260 => vk::Format::D32_SFLOAT_S8_UINT,
        261 => vk::Format::D32_SFLOAT_S8_UINT,
        262 => vk::Format::D24_UNORM_S8_UINT,
        other => return Err(format!("unsupported MTLPixelFormat {other}")),
    };
    Ok(f)
}

pub fn mtl_vertex_format(format: u32) -> Result<vk::Format, String> {
    let f = match format {
        1 => vk::Format::R8G8_UINT,
        2 => vk::Format::R8G8B8_UINT,
        3 => vk::Format::R8G8B8A8_UINT,
        4 => vk::Format::R8G8_SINT,
        5 => vk::Format::R8G8B8_SINT,
        6 => vk::Format::R8G8B8A8_SINT,
        7 => vk::Format::R8G8_UNORM,
        8 => vk::Format::R8G8B8_UNORM,
        9 => vk::Format::R8G8B8A8_UNORM,
        10 => vk::Format::R8G8_SNORM,
        11 => vk::Format::R8G8B8_SNORM,
        12 => vk::Format::R8G8B8A8_SNORM,
        13 => vk::Format::R16G16_UINT,
        14 => vk::Format::R16G16B16_UINT,
        15 => vk::Format::R16G16B16A16_UINT,
        16 => vk::Format::R16G16_SINT,
        17 => vk::Format::R16G16B16_SINT,
        18 => vk::Format::R16G16B16A16_SINT,
        19 => vk::Format::R16G16_UNORM,
        20 => vk::Format::R16G16B16_UNORM,
        21 => vk::Format::R16G16B16A16_UNORM,
        22 => vk::Format::R16G16_SNORM,
        23 => vk::Format::R16G16B16_SNORM,
        24 => vk::Format::R16G16B16A16_SNORM,
        25 => vk::Format::R16G16_SFLOAT,
        26 => vk::Format::R16G16B16_SFLOAT,
        27 => vk::Format::R16G16B16A16_SFLOAT,
        28 => vk::Format::R32_SFLOAT,
        29 => vk::Format::R32G32_SFLOAT,
        30 => vk::Format::R32G32B32_SFLOAT,
        31 => vk::Format::R32G32B32A32_SFLOAT,
        32 => vk::Format::R32_SINT,
        33 => vk::Format::R32G32_SINT,
        34 => vk::Format::R32G32B32_SINT,
        35 => vk::Format::R32G32B32A32_SINT,
        36 => vk::Format::R32_UINT,
        37 => vk::Format::R32G32_UINT,
        38 => vk::Format::R32G32B32_UINT,
        39 => vk::Format::R32G32B32A32_UINT,
        40 => vk::Format::A2B10G10R10_SNORM_PACK32,
        41 => vk::Format::A2B10G10R10_UNORM_PACK32,
        42 => vk::Format::B8G8R8A8_UNORM,
        45 => vk::Format::R8_UINT,
        46 => vk::Format::R8_SINT,
        47 => vk::Format::R8_UNORM,
        48 => vk::Format::R8_SNORM,
        49 => vk::Format::R16_UINT,
        50 => vk::Format::R16_SINT,
        51 => vk::Format::R16_UNORM,
        52 => vk::Format::R16_SNORM,
        53 => vk::Format::R16_SFLOAT,
        54 => vk::Format::B10G11R11_UFLOAT_PACK32,
        55 => vk::Format::E5B9G9R9_UFLOAT_PACK32,
        other => return Err(format!("unsupported MTLVertexFormat {other}")),
    };
    Ok(f)
}

/// (texel block width, block height, block bytes) for the formats we support
/// in row-strided texture transfers. Returns None for unsupported/compressed.
pub fn texel_block(format: vk::Format) -> Option<(u32, u32, u64)> {
    use vk::Format;
    let bytes = if format == Format::R8_UNORM
        || format == Format::R8_SRGB
        || format == Format::R8_SNORM
        || format == Format::R8_UINT
        || format == Format::R8_SINT
    {
        1
    } else if format == Format::R16_UNORM
        || format == Format::R16_SNORM
        || format == Format::R16_UINT
        || format == Format::R16_SINT
        || format == Format::R16_SFLOAT
        || format == Format::R8G8_UNORM
        || format == Format::R8G8_SRGB
        || format == Format::R8G8_SNORM
        || format == Format::R8G8_UINT
        || format == Format::R8G8_SINT
        || format == Format::R5G6B5_UNORM_PACK16
        || format == Format::B5G6R5_UNORM_PACK16
        || format == Format::A1R5G5B5_UNORM_PACK16
        || format == Format::R5G5B5A1_UNORM_PACK16
        || format == Format::B5G5R5A1_UNORM_PACK16
        || format == Format::A4R4G4B4_UNORM_PACK16
        || format == Format::R4G4B4A4_UNORM_PACK16
        || format == Format::B4G4R4A4_UNORM_PACK16
        || format == Format::A4B4G4R4_UNORM_PACK16
    {
        2
    } else if format == Format::R32_UINT
        || format == Format::R32_SINT
        || format == Format::R32_SFLOAT
        || format == Format::R16G16_UNORM
        || format == Format::R16G16_SNORM
        || format == Format::R16G16_UINT
        || format == Format::R16G16_SINT
        || format == Format::R16G16_SFLOAT
        || format == Format::R8G8B8A8_UNORM
        || format == Format::R8G8B8A8_SRGB
        || format == Format::R8G8B8A8_SNORM
        || format == Format::R8G8B8A8_UINT
        || format == Format::R8G8B8A8_SINT
        || format == Format::B8G8R8A8_UNORM
        || format == Format::B8G8R8A8_SRGB
        || format == Format::B8G8R8A8_SNORM
        || format == Format::B8G8R8A8_UINT
        || format == Format::B8G8R8A8_SINT
        || format == Format::A2B10G10R10_UNORM_PACK32
        || format == Format::A2B10G10R10_UINT_PACK32
        || format == Format::A2B10G10R10_SNORM_PACK32
        || format == Format::A2B10G10R10_SINT_PACK32
        || format == Format::B10G11R11_UFLOAT_PACK32
        || format == Format::E5B9G9R9_UFLOAT_PACK32
        || format == Format::A2R10G10B10_UNORM_PACK32
        || format == Format::A2R10G10B10_UINT_PACK32
        || format == Format::A2R10G10B10_SNORM_PACK32
        || format == Format::A2R10G10B10_SINT_PACK32
        || format == Format::D16_UNORM
        || format == Format::D32_SFLOAT
        || format == Format::S8_UINT
        || format == Format::X8_D24_UNORM_PACK32
        || format == Format::D24_UNORM_S8_UINT
    {
        4
    } else if format == Format::R32G32_UINT
        || format == Format::R32G32_SINT
        || format == Format::R32G32_SFLOAT
        || format == Format::R16G16B16A16_UNORM
        || format == Format::R16G16B16A16_SNORM
        || format == Format::R16G16B16A16_UINT
        || format == Format::R16G16B16A16_SINT
        || format == Format::R16G16B16A16_SFLOAT
        || format == Format::D32_SFLOAT_S8_UINT
    {
        8
    } else if format == Format::R32G32B32A32_UINT
        || format == Format::R32G32B32A32_SINT
        || format == Format::R32G32B32A32_SFLOAT
    {
        16
    } else {
        return None;
    };
    Some((1, 1, bytes))
}

pub fn format_aspect(format: vk::Format) -> vk::ImageAspectFlags {
    if format == vk::Format::D16_UNORM || format == vk::Format::D32_SFLOAT {
        vk::ImageAspectFlags::DEPTH
    } else if format == vk::Format::S8_UINT {
        vk::ImageAspectFlags::STENCIL
    } else if format == vk::Format::D24_UNORM_S8_UINT
        || format == vk::Format::D32_SFLOAT_S8_UINT
    {
        vk::ImageAspectFlags::DEPTH | vk::ImageAspectFlags::STENCIL
    } else {
        vk::ImageAspectFlags::COLOR
    }
}

pub fn format_is_depth_stencil(format: vk::Format) -> bool {
    format_aspect(format) != vk::ImageAspectFlags::COLOR
}

pub fn compare_op(f: u32) -> Result<vk::CompareOp, String> {
    Ok(match f {
        0 => vk::CompareOp::NEVER,
        1 => vk::CompareOp::LESS,
        2 => vk::CompareOp::EQUAL,
        3 => vk::CompareOp::LESS_OR_EQUAL,
        4 => vk::CompareOp::GREATER,
        5 => vk::CompareOp::NOT_EQUAL,
        6 => vk::CompareOp::GREATER_OR_EQUAL,
        7 => vk::CompareOp::ALWAYS,
        other => return Err(format!("unsupported MTLCompareFunction {other}")),
    })
}

pub fn stencil_op(o: u32) -> Result<vk::StencilOp, String> {
    Ok(match o {
        0 => vk::StencilOp::KEEP,
        1 => vk::StencilOp::ZERO,
        2 => vk::StencilOp::REPLACE,
        3 => vk::StencilOp::INCREMENT_AND_CLAMP,
        4 => vk::StencilOp::DECREMENT_AND_CLAMP,
        5 => vk::StencilOp::INVERT,
        6 => vk::StencilOp::INCREMENT_AND_WRAP,
        7 => vk::StencilOp::DECREMENT_AND_WRAP,
        other => return Err(format!("unsupported MTLStencilOperation {other}")),
    })
}

pub fn blend_factor(f: u32) -> Result<vk::BlendFactor, String> {
    Ok(match f {
        0 => vk::BlendFactor::ZERO,
        1 => vk::BlendFactor::ONE,
        2 => vk::BlendFactor::SRC_COLOR,
        3 => vk::BlendFactor::ONE_MINUS_SRC_COLOR,
        4 => vk::BlendFactor::SRC_ALPHA,
        5 => vk::BlendFactor::ONE_MINUS_SRC_ALPHA,
        6 => vk::BlendFactor::DST_COLOR,
        7 => vk::BlendFactor::ONE_MINUS_DST_COLOR,
        8 => vk::BlendFactor::DST_ALPHA,
        9 => vk::BlendFactor::ONE_MINUS_DST_ALPHA,
        10 => vk::BlendFactor::SRC_ALPHA_SATURATE,
        11 => vk::BlendFactor::CONSTANT_COLOR,
        12 => vk::BlendFactor::ONE_MINUS_CONSTANT_COLOR,
        13 => vk::BlendFactor::CONSTANT_ALPHA,
        14 => vk::BlendFactor::ONE_MINUS_CONSTANT_ALPHA,
        15 => vk::BlendFactor::SRC1_COLOR,
        16 => vk::BlendFactor::ONE_MINUS_SRC1_COLOR,
        17 => vk::BlendFactor::SRC1_ALPHA,
        18 => vk::BlendFactor::ONE_MINUS_SRC1_ALPHA,
        other => return Err(format!("unsupported MTLBlendFactor {other}")),
    })
}

pub fn blend_op(o: u32) -> Result<vk::BlendOp, String> {
    Ok(match o {
        0 => vk::BlendOp::ADD,
        1 => vk::BlendOp::SUBTRACT,
        2 => vk::BlendOp::REVERSE_SUBTRACT,
        3 => vk::BlendOp::MIN,
        4 => vk::BlendOp::MAX,
        other => return Err(format!("unsupported MTLBlendOperation {other}")),
    })
}

pub fn color_write_mask(mask: u32) -> vk::ColorComponentFlags {
    let mut out = vk::ColorComponentFlags::empty();
    if mask & 0x8 != 0 {
        out |= vk::ColorComponentFlags::R;
    }
    if mask & 0x4 != 0 {
        out |= vk::ColorComponentFlags::G;
    }
    if mask & 0x2 != 0 {
        out |= vk::ColorComponentFlags::B;
    }
    if mask & 0x1 != 0 {
        out |= vk::ColorComponentFlags::A;
    }
    out
}

pub fn mtl_primitive_topology(p: u32) -> Result<vk::PrimitiveTopology, String> {
    Ok(match p {
        0 => vk::PrimitiveTopology::POINT_LIST,
        1 => vk::PrimitiveTopology::LINE_LIST,
        2 => vk::PrimitiveTopology::LINE_STRIP,
        3 => vk::PrimitiveTopology::TRIANGLE_LIST,
        4 => vk::PrimitiveTopology::TRIANGLE_STRIP,
        other => return Err(format!("unsupported MTLPrimitiveType {other}")),
    })
}

pub fn cull_mode(mode: u32) -> Result<vk::CullModeFlags, String> {
    Ok(match mode {
        0 => vk::CullModeFlags::NONE,
        1 => vk::CullModeFlags::FRONT,
        2 => vk::CullModeFlags::BACK,
        other => return Err(format!("unsupported MTLCullMode {other}")),
    })
}

pub fn front_face(winding: u32) -> Result<vk::FrontFace, String> {
    Ok(match winding {
        0 => vk::FrontFace::CLOCKWISE,
        1 => vk::FrontFace::COUNTER_CLOCKWISE,
        other => return Err(format!("unsupported MTLWinding {other}")),
    })
}

pub fn index_type(t: u32) -> Result<vk::IndexType, String> {
    Ok(match t {
        0 => vk::IndexType::UINT16,
        1 => vk::IndexType::UINT32,
        other => return Err(format!("unsupported MTLIndexType {other}")),
    })
}

// ---------------------------------------------------------------------------
// VkDevice helpers
// ---------------------------------------------------------------------------

pub fn find_memory_type(
    device: &VulkanDevice,
    type_bits: u32,
    requirements: &[vk::MemoryPropertyFlags],
) -> Option<u32> {
    let props = device.memory_properties();
    for req in requirements {
        for i in 0..props.memory_type_count {
            if type_bits & (1 << i) != 0
                && props.memory_types[i as usize].property_flags.contains(*req)
            {
                return Some(i);
            }
        }
    }
    None
}

pub fn run_one_shot<F>(
    device_ptr: *mut VulkanDevice,
    f: F,
) -> Result<(), String>
where
    F: FnOnce(&VulkanDevice, vk::CommandBuffer),
{
    let device = unsafe { dev(device_ptr) };
    let d = device.device();
    unsafe {
        let pool_info = vk::CommandPoolCreateInfo::default()
            .queue_family_index(device.queue_family_index())
            .flags(vk::CommandPoolCreateFlags::TRANSIENT | vk::CommandPoolCreateFlags::RESET_COMMAND_BUFFER);
        let pool = d
            .create_command_pool(&pool_info, None)
            .map_err(|e| format!("vkCreateCommandPool: {e:?}"))?;
        let buffers = match device.allocate_primary(pool, 1) {
            Ok(b) => b,
            Err(e) => {
                d.destroy_command_pool(pool, None);
                return Err(format!("vkAllocateCommandBuffers: {e:?}"));
            }
        };
        let cb = buffers[0];
        let fence_info = vk::FenceCreateInfo::default();
        let fence = match d.create_fence(&fence_info, None) {
            Ok(f) => f,
            Err(e) => {
                d.free_command_buffers(pool, &buffers);
                d.destroy_command_pool(pool, None);
                return Err(format!("vkCreateFence: {e:?}"));
            }
        };
        let result = (|| -> Result<(), String> {
            let begin = vk::CommandBufferBeginInfo::default()
                .flags(vk::CommandBufferUsageFlags::ONE_TIME_SUBMIT);
            d.begin_command_buffer(cb, &begin)
                .map_err(|e| format!("vkBeginCommandBuffer: {e:?}"))?;
            f(device, cb);
            d.end_command_buffer(cb)
                .map_err(|e| format!("vkEndCommandBuffer: {e:?}"))?;
            let _guard = SUBMIT_LOCK
                .lock()
                .map_err(|_| "submission lock poisoned".to_string())?;
            device
                .submit(&[cb], fence)
                .map_err(|e| format!("vkQueueSubmit: {e}"))?;
            d.wait_for_fences(&[fence], true, u64::MAX)
                .map_err(|e| format!("vkWaitForFences: {e:?}"))?;
            Ok(())
        })();
        d.destroy_fence(fence, None);
        d.free_command_buffers(pool, &buffers);
        d.destroy_command_pool(pool, None);
        result
    }
}

// ---------------------------------------------------------------------------
// Buffer
// ---------------------------------------------------------------------------

include!("buffer.rs");
include!("texture.rs");
include!("sampler.rs");
include!("depth_stencil.rs");
include!("shader.rs");
include!("render_pass.rs");
include!("pipeline.rs");
include!("rt_pipeline.rs");
include!("mesh_pipeline.rs");
include!("queue.rs");
