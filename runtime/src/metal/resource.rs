//! Vulkan resource wrappers, format translation and pipeline objects used by
//! the Metal-to-Vulkan bridge.

use ash::vk;
use ash::vk::Handle;
use std::collections::HashMap;
use std::ffi::{c_void, CString};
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

pub struct Buffer {
    pub device: *mut VulkanDevice,
    pub handle: vk::Buffer,
    pub memory: vk::DeviceMemory,
    pub size: u64,
    pub mapped: *mut c_void,
    pub host_visible: bool,
    pub id: u64,
}

impl Buffer {
    pub fn create(
        device_ptr: *mut VulkanDevice,
        length: u64,
        options: u32,
    ) -> Result<Box<Self>, String> {
        if device_ptr.is_null() {
            return Err("null Vulkan device".into());
        }
        if length == 0 {
            return Err("buffer length must be non-zero".into());
        }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        let storage = (options >> 4) & 0xf;
        let host_visible = storage != 2 && storage != 3; // private/memoryless
        let usage = vk::BufferUsageFlags::TRANSFER_SRC
            | vk::BufferUsageFlags::TRANSFER_DST
            | vk::BufferUsageFlags::VERTEX_BUFFER
            | vk::BufferUsageFlags::INDEX_BUFFER
            | vk::BufferUsageFlags::UNIFORM_BUFFER
            | vk::BufferUsageFlags::STORAGE_BUFFER
            | vk::BufferUsageFlags::INDIRECT_BUFFER;
        unsafe {
            let info = vk::BufferCreateInfo::default()
                .size(length)
                .usage(usage)
                .sharing_mode(vk::SharingMode::EXCLUSIVE);
            let handle = d
                .create_buffer(&info, None)
                .map_err(|e| format!("vkCreateBuffer: {e:?}"))?;
            let req = d.get_buffer_memory_requirements(handle);
            let type_index = if host_visible {
                find_memory_type(
                    device,
                    req.memory_type_bits,
                    &[
                        vk::MemoryPropertyFlags::HOST_VISIBLE
                            | vk::MemoryPropertyFlags::HOST_COHERENT
                            | vk::MemoryPropertyFlags::DEVICE_LOCAL,
                        vk::MemoryPropertyFlags::HOST_VISIBLE
                            | vk::MemoryPropertyFlags::HOST_COHERENT,
                        vk::MemoryPropertyFlags::HOST_VISIBLE,
                    ],
                )
            } else {
                find_memory_type(
                    device,
                    req.memory_type_bits,
                    &[
                        vk::MemoryPropertyFlags::DEVICE_LOCAL,
                        vk::MemoryPropertyFlags::empty(),
                    ],
                )
            };
            let type_index = match type_index {
                Some(t) => t,
                None => {
                    d.destroy_buffer(handle, None);
                    return Err("no suitable Vulkan memory type for buffer".into());
                }
            };
            let alloc = vk::MemoryAllocateInfo::default()
                .allocation_size(req.size)
                .memory_type_index(type_index);
            let memory = match d.allocate_memory(&alloc, None) {
                Ok(m) => m,
                Err(e) => {
                    d.destroy_buffer(handle, None);
                    return Err(format!("vkAllocateMemory(buffer): {e:?}"));
                }
            };
            if let Err(e) = d.bind_buffer_memory(handle, memory, 0) {
                d.free_memory(memory, None);
                d.destroy_buffer(handle, None);
                return Err(format!("vkBindBufferMemory: {e:?}"));
            }
            let mut mapped = std::ptr::null_mut();
            if host_visible {
                match d.map_memory(memory, 0, req.size, vk::MemoryMapFlags::empty()) {
                    Ok(p) => mapped = p,
                    Err(e) => {
                        d.free_memory(memory, None);
                        d.destroy_buffer(handle, None);
                        return Err(format!("vkMapMemory(buffer): {e:?}"));
                    }
                }
            }
            Ok(Box::new(Self {
                device: device_ptr,
                handle,
                memory,
                size: length,
                mapped,
                host_visible,
                id: next_id(),
            }))
        }
    }
}

impl Drop for Buffer {
    fn drop(&mut self) {
        unsafe {
            let device = dev(self.device);
            let d = device.device();
            let _ = d.device_wait_idle();
            if !self.mapped.is_null() {
                d.unmap_memory(self.memory);
            }
            d.destroy_buffer(self.handle, None);
            d.free_memory(self.memory, None);
        }
    }
}

// ---------------------------------------------------------------------------
// Texture
// ---------------------------------------------------------------------------

pub struct Texture {
    pub device: *mut VulkanDevice,
    pub image: vk::Image,
    pub memory: vk::DeviceMemory,
    pub view: vk::ImageView,
    pub view_type: vk::ImageViewType,
    pub format: vk::Format,
    pub mtl_format: u32,
    pub extent: vk::Extent3D,
    pub mip_levels: u32,
    pub array_layers: u32,
    pub samples: vk::SampleCountFlags,
    pub image_type: vk::ImageType,
    pub aspect: vk::ImageAspectFlags,
    pub layout: Arc<Mutex<vk::ImageLayout>>,
    pub owns_image: bool,
    pub parent: *mut Texture,
    pub base_mip: u32,
    pub mip_count: u32,
    pub base_layer: u32,
    pub layer_count: u32,
    pub mtl_type: u32,
    pub iosurface_backed: bool,
    pub id: u64,
}

pub fn swizzle_component(s: u32) -> vk::ComponentSwizzle {
    match s {
        0 => vk::ComponentSwizzle::ZERO,
        1 => vk::ComponentSwizzle::ONE,
        2 => vk::ComponentSwizzle::R,
        3 => vk::ComponentSwizzle::G,
        4 => vk::ComponentSwizzle::B,
        5 => vk::ComponentSwizzle::A,
        _ => vk::ComponentSwizzle::IDENTITY,
    }
}

fn image_view_type(mtl_type: u32, array_layers: u32) -> Result<vk::ImageViewType, String> {
    Ok(match mtl_type {
        0 => vk::ImageViewType::TYPE_1D,
        1 => vk::ImageViewType::TYPE_1D_ARRAY,
        2 => vk::ImageViewType::TYPE_2D,
        3 => vk::ImageViewType::TYPE_2D_ARRAY,
        4 => vk::ImageViewType::TYPE_2D,
        5 => vk::ImageViewType::CUBE,
        6 => vk::ImageViewType::CUBE_ARRAY,
        7 => vk::ImageViewType::TYPE_3D,
        8 => vk::ImageViewType::TYPE_2D_ARRAY,
        other => return Err(format!("unsupported MTLTextureType {other}")),
    })
    .map(|t| match (t, array_layers) {
        // A 2D texture descriptor with arrayLength > 1 is an array view.
        (vk::ImageViewType::TYPE_2D, n) if n > 1 => vk::ImageViewType::TYPE_2D_ARRAY,
        _ => t,
    })
}

impl Texture {
    pub fn create(device_ptr: *mut VulkanDevice, desc: &crate::metal::Navi3TextureDesc) -> Result<Box<Self>, String> {
        if device_ptr.is_null() {
            return Err("null Vulkan device".into());
        }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        let format = mtl_pixel_format(desc.pixel_format)?;
        let aspect = format_aspect(format);
        let depth_stencil = format_is_depth_stencil(format);
        let width = desc.width.max(1);
        let height = desc.height.max(1);
        let depth = desc.depth.max(1);
        let mip_levels = desc.mipmap_level_count.max(1);
        let array_length = desc.array_length.max(1);
        let samples = sample_count_flags(desc.sample_count)?;
        let mtl_type = desc.texture_type;

        let (image_type, extent, array_layers, view_type, flags) = match mtl_type {
            0 => (
                vk::ImageType::TYPE_1D,
                vk::Extent3D { width, height: 1, depth: 1 },
                1,
                vk::ImageViewType::TYPE_1D,
                vk::ImageCreateFlags::empty(),
            ),
            1 => (
                vk::ImageType::TYPE_1D,
                vk::Extent3D { width, height: 1, depth: 1 },
                array_length,
                vk::ImageViewType::TYPE_1D_ARRAY,
                vk::ImageCreateFlags::empty(),
            ),
            2 => (
                vk::ImageType::TYPE_2D,
                vk::Extent3D { width, height, depth: 1 },
                array_length,
                image_view_type(2, array_length)?,
                vk::ImageCreateFlags::empty(),
            ),
            3 => (
                vk::ImageType::TYPE_2D,
                vk::Extent3D { width, height, depth: 1 },
                array_length,
                vk::ImageViewType::TYPE_2D_ARRAY,
                vk::ImageCreateFlags::empty(),
            ),
            4 => (
                vk::ImageType::TYPE_2D,
                vk::Extent3D { width, height, depth: 1 },
                1,
                vk::ImageViewType::TYPE_2D,
                vk::ImageCreateFlags::empty(),
            ),
            5 => (
                vk::ImageType::TYPE_2D,
                vk::Extent3D { width, height, depth: 1 },
                6,
                vk::ImageViewType::CUBE,
                vk::ImageCreateFlags::CUBE_COMPATIBLE,
            ),
            6 => (
                vk::ImageType::TYPE_2D,
                vk::Extent3D { width, height, depth: 1 },
                6 * array_length,
                vk::ImageViewType::CUBE_ARRAY,
                vk::ImageCreateFlags::CUBE_COMPATIBLE,
            ),
            7 => (
                vk::ImageType::TYPE_3D,
                vk::Extent3D { width, height, depth },
                1,
                vk::ImageViewType::TYPE_3D,
                vk::ImageCreateFlags::empty(),
            ),
            8 => (
                vk::ImageType::TYPE_2D,
                vk::Extent3D { width, height, depth: 1 },
                array_length,
                vk::ImageViewType::TYPE_2D_ARRAY,
                vk::ImageCreateFlags::empty(),
            ),
            other => return Err(format!("unsupported MTLTextureType {other}")),
        };

        let mut usage = vk::ImageUsageFlags::TRANSFER_SRC | vk::ImageUsageFlags::TRANSFER_DST;
        let u = desc.usage;
        if u == 0 {
            usage |= vk::ImageUsageFlags::SAMPLED;
            if depth_stencil {
                usage |= vk::ImageUsageFlags::DEPTH_STENCIL_ATTACHMENT;
            } else {
                usage |= vk::ImageUsageFlags::COLOR_ATTACHMENT;
            }
        } else {
            if u & 0x1 != 0 {
                usage |= vk::ImageUsageFlags::SAMPLED;
            }
            if u & 0x2 != 0 {
                usage |= vk::ImageUsageFlags::STORAGE;
            }
            if u & 0x4 != 0 {
                if depth_stencil {
                    usage |= vk::ImageUsageFlags::DEPTH_STENCIL_ATTACHMENT;
                } else {
                    usage |= vk::ImageUsageFlags::COLOR_ATTACHMENT;
                }
            }
        }
        if depth_stencil {
            usage |= vk::ImageUsageFlags::DEPTH_STENCIL_ATTACHMENT;
        }

        unsafe {
            let info = vk::ImageCreateInfo::default()
                .flags(flags | vk::ImageCreateFlags::MUTABLE_FORMAT)
                .image_type(image_type)
                .format(format)
                .extent(extent)
                .mip_levels(mip_levels)
                .array_layers(array_layers)
                .samples(samples)
                .tiling(vk::ImageTiling::OPTIMAL)
                .usage(usage)
                .sharing_mode(vk::SharingMode::EXCLUSIVE)
                .initial_layout(vk::ImageLayout::UNDEFINED);
            let image = d
                .create_image(&info, None)
                .map_err(|e| format!("vkCreateImage: {e:?}"))?;
            let req = d.get_image_memory_requirements(image);
            let type_index = match find_memory_type(
                device,
                req.memory_type_bits,
                &[
                    vk::MemoryPropertyFlags::DEVICE_LOCAL,
                    vk::MemoryPropertyFlags::empty(),
                ],
            ) {
                Some(t) => t,
                None => {
                    d.destroy_image(image, None);
                    return Err("no suitable Vulkan memory type for image".into());
                }
            };
            let alloc = vk::MemoryAllocateInfo::default()
                .allocation_size(req.size)
                .memory_type_index(type_index);
            let memory = match d.allocate_memory(&alloc, None) {
                Ok(m) => m,
                Err(e) => {
                    d.destroy_image(image, None);
                    return Err(format!("vkAllocateMemory(image): {e:?}"));
                }
            };
            if let Err(e) = d.bind_image_memory(image, memory, 0) {
                d.free_memory(memory, None);
                d.destroy_image(image, None);
                return Err(format!("vkBindImageMemory: {e:?}"));
            }
            let swizzle = vk::ComponentMapping {
                r: swizzle_component(desc.swizzle_r),
                g: swizzle_component(desc.swizzle_g),
                b: swizzle_component(desc.swizzle_b),
                a: swizzle_component(desc.swizzle_a),
            };
            let view_info = vk::ImageViewCreateInfo::default()
                .image(image)
                .view_type(view_type)
                .format(format)
                .components(swizzle)
                .subresource_range(vk::ImageSubresourceRange {
                    aspect_mask: aspect,
                    base_mip_level: 0,
                    level_count: mip_levels,
                    base_array_layer: 0,
                    layer_count: array_layers,
                });
            let view = match d.create_image_view(&view_info, None) {
                Ok(v) => v,
                Err(e) => {
                    d.free_memory(memory, None);
                    d.destroy_image(image, None);
                    return Err(format!("vkCreateImageView: {e:?}"));
                }
            };
            Ok(Box::new(Self {
                device: device_ptr,
                image,
                memory,
                view,
                view_type,
                format,
                mtl_format: desc.pixel_format,
                extent,
                mip_levels,
                array_layers,
                samples,
                image_type,
                aspect,
                layout: Arc::new(Mutex::new(vk::ImageLayout::UNDEFINED)),
                owns_image: true,
                parent: std::ptr::null_mut(),
                base_mip: 0,
                mip_count: mip_levels,
                base_layer: 0,
                layer_count: array_layers,
                mtl_type,
                iosurface_backed: false,
                id: next_id(),
            }))
        }
    }

    /// Import an IOSurface as a Vulkan image for zero-copy scanout/present.
    ///
    /// This requires a Vulkan device that exposes VK_EXT_metal_objects and a
    /// driver (e.g. MoltenVK) that can import IOSurfaces. When unavailable the
    /// caller should fall back to CPU readback.
    pub fn create_from_iosurface(
        device_ptr: *mut VulkanDevice,
        desc: &crate::metal::Navi3TextureDesc,
        iosurface: *mut std::ffi::c_void,
        _plane: u32,
    ) -> Result<Box<Self>, String> {
        if device_ptr.is_null() { return Err("null Vulkan device".into()); }
        if iosurface.is_null() { return Err("null IOSurface".into()); }
        #[cfg(target_os = "macos")]
        unsafe { return Self::create_from_iosurface_macos(device_ptr, desc, iosurface, _plane); }
        #[cfg(not(target_os = "macos"))]
        { let _ = (device_ptr, desc, iosurface, _plane); Err("IOSurface import is only supported on macOS".into()) }
    }

    #[cfg(target_os = "macos")]
    unsafe fn create_from_iosurface_macos(
        device_ptr: *mut VulkanDevice,
        desc: &crate::metal::Navi3TextureDesc,
        iosurface: *mut std::ffi::c_void,
        _plane: u32,
    ) -> Result<Box<Self>, String> {
        use std::ffi::CStr;
        let device = dev(device_ptr);
        let d = device.device();
        let physical = device.physical_device();
        let inst = device.instance();
        let ext_name = CStr::from_bytes_with_nul_unchecked(b"VK_EXT_metal_objects\0");
        let supported = inst
            .enumerate_device_extension_properties(physical)
            .map_err(|e| format!("vkEnumerateDeviceExtensionProperties: {e:?}"))?
            .iter()
            .any(|p| CStr::from_ptr(p.extension_name.as_ptr()) == ext_name);
        if !supported {
            return Err("VK_EXT_metal_objects is not supported by the selected Vulkan physical device; zero-copy IOSurface import unavailable (use CPU readback fallback)".into());
        }
        if !device.has_extension("VK_EXT_metal_objects") {
            return Err("VK_EXT_metal_objects was not enabled on the Vulkan logical device; zero-copy IOSurface import unavailable (use CPU readback fallback)".into());
        }
        // We attempt image creation directly; if driver rejects IOSurface import the caller can fall back to CPU readback.
        let format = mtl_pixel_format(desc.pixel_format)?;
        let aspect = format_aspect(format);
        let mtl_type = desc.texture_type;
        let image_type = match mtl_type { 0 | 1 => vk::ImageType::TYPE_1D, _ => vk::ImageType::TYPE_2D };
        let extent = vk::Extent3D { width: desc.width.max(1), height: desc.height.max(1), depth: if image_type == vk::ImageType::TYPE_3D { desc.depth.max(1) } else { 1 } };
        let array_layers = match mtl_type { 1 | 3 => desc.array_length.max(1), 5 => 6, _ => 1 };
        let mip_levels = desc.mipmap_level_count.max(1);
        let samples = match desc.sample_count { 4 => vk::SampleCountFlags::TYPE_4, 2 => vk::SampleCountFlags::TYPE_2, _ => vk::SampleCountFlags::TYPE_1 };
        let view_type = image_view_type(mtl_type, array_layers)?;

        #[repr(C)]
        struct VkImportMetalIOSurfaceInfoEXT { s_type: vk::StructureType, p_next: *const std::ffi::c_void, io_surface: *mut std::ffi::c_void }
        let mut import_info = VkImportMetalIOSurfaceInfoEXT { s_type: vk::StructureType::from_raw(1000218005), p_next: std::ptr::null(), io_surface: iosurface };

        let mut usage = vk::ImageUsageFlags::SAMPLED | vk::ImageUsageFlags::TRANSFER_SRC | vk::ImageUsageFlags::TRANSFER_DST | vk::ImageUsageFlags::COLOR_ATTACHMENT;
        if aspect.contains(vk::ImageAspectFlags::DEPTH) || aspect.contains(vk::ImageAspectFlags::STENCIL) {
            usage = vk::ImageUsageFlags::SAMPLED | vk::ImageUsageFlags::TRANSFER_SRC | vk::ImageUsageFlags::TRANSFER_DST | vk::ImageUsageFlags::DEPTH_STENCIL_ATTACHMENT;
        }

        let mut info = vk::ImageCreateInfo::default()
            .image_type(image_type).format(format).extent(extent)
            .mip_levels(mip_levels).array_layers(array_layers).samples(samples)
            .tiling(vk::ImageTiling::OPTIMAL).usage(usage)
            .sharing_mode(vk::SharingMode::EXCLUSIVE).initial_layout(vk::ImageLayout::UNDEFINED);
        info.p_next = &import_info as *const VkImportMetalIOSurfaceInfoEXT as *const std::ffi::c_void;

        let image = d.create_image(&info, None).map_err(|e| format!("vkCreateImage(import IOSurface): {e:?}"))?;
        let memory = vk::DeviceMemory::null();
        let swizzle = vk::ComponentMapping { r: swizzle_component(desc.swizzle_r), g: swizzle_component(desc.swizzle_g), b: swizzle_component(desc.swizzle_b), a: swizzle_component(desc.swizzle_a) };
        let view_info = vk::ImageViewCreateInfo::default().image(image).view_type(view_type).format(format).components(swizzle)
            .subresource_range(vk::ImageSubresourceRange { aspect_mask: aspect, base_mip_level: 0, level_count: mip_levels, base_array_layer: 0, layer_count: array_layers });
        let view = match d.create_image_view(&view_info, None) { Ok(v) => v, Err(e) => { d.destroy_image(image, None); return Err(format!("vkCreateImageView(imported IOSurface): {e:?}")); } };

        Ok(Box::new(Self {
            device: device_ptr, image, memory, view, view_type, format,
            mtl_format: desc.pixel_format, extent, mip_levels, array_layers, samples, image_type, aspect,
            layout: Arc::new(Mutex::new(vk::ImageLayout::UNDEFINED)), owns_image: true, parent: std::ptr::null_mut(),
            base_mip: 0, mip_count: mip_levels, base_layer: 0, layer_count: array_layers, mtl_type,
            iosurface_backed: true, id: next_id(),
        }))
    }

    pub fn create_view(
        parent: &mut Texture,
        pixel_format: u32,
        texture_type: u32,
        base_mip: u32,
        mip_count: u32,
        base_layer: u32,
        layer_count: u32,
        swizzle: [u32; 4],
    ) -> Result<Box<Self>, String> {
        let format = mtl_pixel_format(pixel_format)?;
        let aspect = format_aspect(format);
        let device = unsafe { dev(parent.device) };
        let d = device.device();
        let mip_count = mip_count.max(1);
        let layer_count = layer_count.max(1);
        if base_mip + mip_count > parent.mip_levels || base_layer + layer_count > parent.array_layers {
            return Err("texture view range exceeds parent texture".into());
        }
        let view_type = match texture_type {
            0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 => {
                let effective_layers = if texture_type == 3 || texture_type == 6 || texture_type == 8 {
                    layer_count
                } else {
                    1
                };
                match texture_type {
                    0 => vk::ImageViewType::TYPE_1D,
                    1 => vk::ImageViewType::TYPE_1D_ARRAY,
                    2 => if effective_layers > 1 { vk::ImageViewType::TYPE_2D_ARRAY } else { vk::ImageViewType::TYPE_2D },
                    3 => vk::ImageViewType::TYPE_2D_ARRAY,
                    4 => vk::ImageViewType::TYPE_2D,
                    5 => vk::ImageViewType::CUBE,
                    6 => vk::ImageViewType::CUBE_ARRAY,
                    7 => vk::ImageViewType::TYPE_3D,
                    8 => vk::ImageViewType::TYPE_2D_ARRAY,
                    _ => unreachable!(),
                }
            }
            other => return Err(format!("unsupported texture view type {other}")),
        };
        let components = vk::ComponentMapping {
            r: swizzle_component(swizzle[0]),
            g: swizzle_component(swizzle[1]),
            b: swizzle_component(swizzle[2]),
            a: swizzle_component(swizzle[3]),
        };
        unsafe {
            let info = vk::ImageViewCreateInfo::default()
                .image(parent.image)
                .view_type(view_type)
                .format(format)
                .components(components)
                .subresource_range(vk::ImageSubresourceRange {
                    aspect_mask: aspect,
                    base_mip_level: base_mip,
                    level_count: mip_count,
                    base_array_layer: base_layer,
                    layer_count,
                });
            let view = d
                .create_image_view(&info, None)
                .map_err(|e| format!("vkCreateImageView(view): {e:?}"))?;
            let parent_ptr: *mut Texture = parent;
            Ok(Box::new(Self {
                device: parent.device,
                image: parent.image,
                memory: parent.memory,
                view,
                view_type,
                format,
                mtl_format: pixel_format,
                extent: parent.extent,
                mip_levels: mip_count,
                array_layers: layer_count,
                samples: parent.samples,
                image_type: parent.image_type,
                aspect,
                layout: Arc::clone(&parent.layout),
                owns_image: false,
                parent: parent_ptr,
                base_mip,
                mip_count,
                base_layer,
                layer_count,
                mtl_type: texture_type,
                iosurface_backed: false,
                id: next_id(),
            }))
        }
    }

    pub fn level_extent(&self, mip: u32) -> vk::Extent3D {
        vk::Extent3D {
            width: (self.extent.width >> mip).max(1),
            height: (self.extent.height >> mip).max(1),
            depth: (self.extent.depth >> mip).max(1),
        }
    }

    pub fn subresource_range(&self) -> vk::ImageSubresourceRange {
        if self.owns_image {
            vk::ImageSubresourceRange {
                aspect_mask: self.aspect,
                base_mip_level: 0,
                level_count: self.mip_levels,
                base_array_layer: 0,
                layer_count: self.array_layers,
            }
        } else {
            vk::ImageSubresourceRange {
                aspect_mask: self.aspect,
                base_mip_level: self.base_mip,
                level_count: self.mip_count,
                base_array_layer: self.base_layer,
                layer_count: self.layer_count,
            }
        }
    }

    pub fn replace_region(
        &mut self,
        x: u32,
        y: u32,
        z: u32,
        width: u32,
        height: u32,
        depth: u32,
        mip: u32,
        slice: u32,
        bytes: &[u8],
        bytes_per_row: u64,
        bytes_per_image: u64,
    ) -> Result<(), String> {
        if self.samples != vk::SampleCountFlags::TYPE_1 {
            return Err("replaceRegion is not supported on multisampled textures".into());
        }
        if mip >= self.mip_levels || slice >= self.array_layers {
            return Err("texture region mip/slice out of range".into());
        }
        let extent = self.level_extent(mip);
        let (_, _, block_bytes) =
            texel_block(self.format).ok_or_else(|| "unsupported format for replaceRegion".to_string())?;
        let width = width.max(1);
        let height = height.max(1);
        let depth = depth.max(1);
        if width == 0 || height == 0 || depth == 0 {
            return Ok(());
        }
        if x + width > extent.width || y + height > extent.height || z + depth > extent.depth {
            return Err("texture region out of bounds".into());
        }
        let min_row = width as u64 * block_bytes;
        if bytes_per_row < min_row {
            return Err("bytesPerRow is smaller than the region row".into());
        }
        if bytes_per_row % block_bytes != 0 {
            return Err("bytesPerRow must be a multiple of the texel size".into());
        }
        let total = if depth > 1 {
            if bytes_per_image < bytes_per_row * height as u64 {
                return Err("bytesPerImage is smaller than the region image".into());
            }
            bytes_per_image * depth as u64
        } else {
            bytes_per_row * height as u64
        };
        if (bytes.len() as u64) < total {
            return Err("source buffer is smaller than the region".into());
        }
        let staging = Buffer::create(self.device, total, 0)?;
        if staging.mapped.is_null() {
            return Err("staging buffer is not host visible".into());
        }
        unsafe {
            std::ptr::copy_nonoverlapping(bytes.as_ptr(), staging.mapped as *mut u8, total as usize);
        }
        let prev = *self.layout.lock().unwrap();
        let dst_layout = if prev == vk::ImageLayout::UNDEFINED {
            vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL
        } else {
            prev
        };
        let range = self.subresource_range();
        let row_len = (bytes_per_row / block_bytes) as u32;
        let img_height = if depth > 1 || bytes_per_image != 0 {
            if bytes_per_row > 0 {
                (bytes_per_image / bytes_per_row) as u32
            } else {
                0
            }
        } else {
            0
        };
        let result = run_one_shot(self.device, |device, cb| {
            let d = device.device();
            let barrier = vk::ImageMemoryBarrier::default()
                .old_layout(vk::ImageLayout::UNDEFINED)
                .new_layout(vk::ImageLayout::TRANSFER_DST_OPTIMAL)
                .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .image(self.image)
                .subresource_range(range)
                .src_access_mask(vk::AccessFlags::empty())
                .dst_access_mask(vk::AccessFlags::TRANSFER_WRITE);
            // Always transition from the tracked previous layout.
            let barrier = barrier.old_layout(prev);
            let barriers = [barrier];
            unsafe {
                d.cmd_pipeline_barrier(
                    cb,
                    vk::PipelineStageFlags::ALL_COMMANDS,
                    vk::PipelineStageFlags::TRANSFER,
                    vk::DependencyFlags::empty(),
                    &[],
                    &[],
                    &barriers,
                );
            }
            let region = vk::BufferImageCopy::default()
                .buffer_offset(0)
                .buffer_row_length(row_len)
                .buffer_image_height(img_height)
                .image_subresource(vk::ImageSubresourceLayers {
                    aspect_mask: self.aspect,
                    mip_level: mip,
                    base_array_layer: slice,
                    layer_count: 1,
                })
                .image_offset(vk::Offset3D {
                    x: x as i32,
                    y: y as i32,
                    z: z as i32,
                })
                .image_extent(vk::Extent3D { width, height, depth });
            unsafe {
                d.cmd_copy_buffer_to_image(
                    cb,
                    staging.handle,
                    self.image,
                    vk::ImageLayout::TRANSFER_DST_OPTIMAL,
                    &[region],
                );
            }
            let restore = vk::ImageMemoryBarrier::default()
                .old_layout(vk::ImageLayout::TRANSFER_DST_OPTIMAL)
                .new_layout(dst_layout)
                .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .image(self.image)
                .subresource_range(range)
                .src_access_mask(vk::AccessFlags::TRANSFER_WRITE)
                .dst_access_mask(vk::AccessFlags::SHADER_READ | vk::AccessFlags::COLOR_ATTACHMENT_WRITE | vk::AccessFlags::DEPTH_STENCIL_ATTACHMENT_WRITE);
            let restore_barriers = [restore];
            unsafe {
                d.cmd_pipeline_barrier(
                    cb,
                    vk::PipelineStageFlags::TRANSFER,
                    vk::PipelineStageFlags::ALL_COMMANDS,
                    vk::DependencyFlags::empty(),
                    &[],
                    &[],
                    &restore_barriers,
                );
            }
        });
        if result.is_ok() {
            *self.layout.lock().unwrap() = dst_layout;
        }
        result
    }

    pub fn get_bytes(
        &mut self,
        x: u32,
        y: u32,
        z: u32,
        width: u32,
        height: u32,
        depth: u32,
        mip: u32,
        slice: u32,
        out: &mut [u8],
        bytes_per_row: u64,
        bytes_per_image: u64,
    ) -> Result<(), String> {
        if self.samples != vk::SampleCountFlags::TYPE_1 {
            return Err("getBytes is not supported on multisampled textures".into());
        }
        if mip >= self.mip_levels || slice >= self.array_layers {
            return Err("texture region mip/slice out of range".into());
        }
        let extent = self.level_extent(mip);
        let (_, _, block_bytes) =
            texel_block(self.format).ok_or_else(|| "unsupported format for getBytes".to_string())?;
        let width = width.max(1);
        let height = height.max(1);
        let depth = depth.max(1);
        if x + width > extent.width || y + height > extent.height || z + depth > extent.depth {
            return Err("texture region out of bounds".into());
        }
        if bytes_per_row < width as u64 * block_bytes {
            return Err("bytesPerRow is smaller than the region row".into());
        }
        if bytes_per_row % block_bytes != 0 {
            return Err("bytesPerRow must be a multiple of the texel size".into());
        }
        let total = if depth > 1 {
            if bytes_per_image < bytes_per_row * height as u64 {
                return Err("bytesPerImage is smaller than the region image".into());
            }
            bytes_per_image * depth as u64
        } else {
            bytes_per_row * height as u64
        };
        if (out.len() as u64) < total {
            return Err("destination buffer is smaller than the region".into());
        }
        let staging = Buffer::create(self.device, total, 0)?;
        let prev = *self.layout.lock().unwrap();
        let restore = if prev == vk::ImageLayout::UNDEFINED {
            vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL
        } else {
            prev
        };
        let range = self.subresource_range();
        let row_len = (bytes_per_row / block_bytes) as u32;
        let img_height = if depth > 1 || bytes_per_image != 0 {
            if bytes_per_row > 0 {
                (bytes_per_image / bytes_per_row) as u32
            } else {
                0
            }
        } else {
            0
        };
        let result = run_one_shot(self.device, |device, cb| {
            let d = device.device();
            let barrier = vk::ImageMemoryBarrier::default()
                .old_layout(prev)
                .new_layout(vk::ImageLayout::TRANSFER_SRC_OPTIMAL)
                .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .image(self.image)
                .subresource_range(range)
                .src_access_mask(vk::AccessFlags::empty())
                .dst_access_mask(vk::AccessFlags::TRANSFER_READ);
            unsafe {
                d.cmd_pipeline_barrier(
                    cb,
                    vk::PipelineStageFlags::ALL_COMMANDS,
                    vk::PipelineStageFlags::TRANSFER,
                    vk::DependencyFlags::empty(),
                    &[],
                    &[],
                    &[barrier],
                );
            }
            let region = vk::BufferImageCopy::default()
                .buffer_offset(0)
                .buffer_row_length(row_len)
                .buffer_image_height(img_height)
                .image_subresource(vk::ImageSubresourceLayers {
                    aspect_mask: self.aspect,
                    mip_level: mip,
                    base_array_layer: slice,
                    layer_count: 1,
                })
                .image_offset(vk::Offset3D {
                    x: x as i32,
                    y: y as i32,
                    z: z as i32,
                })
                .image_extent(vk::Extent3D { width, height, depth });
            unsafe {
                d.cmd_copy_image_to_buffer(
                    cb,
                    self.image,
                    vk::ImageLayout::TRANSFER_SRC_OPTIMAL,
                    staging.handle,
                    &[region],
                );
            }
            let restore_barrier = vk::ImageMemoryBarrier::default()
                .old_layout(vk::ImageLayout::TRANSFER_SRC_OPTIMAL)
                .new_layout(restore)
                .src_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .dst_queue_family_index(vk::QUEUE_FAMILY_IGNORED)
                .image(self.image)
                .subresource_range(range)
                .src_access_mask(vk::AccessFlags::TRANSFER_READ)
                .dst_access_mask(vk::AccessFlags::empty());
            unsafe {
                d.cmd_pipeline_barrier(
                    cb,
                    vk::PipelineStageFlags::TRANSFER,
                    vk::PipelineStageFlags::ALL_COMMANDS,
                    vk::DependencyFlags::empty(),
                    &[],
                    &[],
                    &[restore_barrier],
                );
            }
        });
        if result.is_ok() {
            unsafe {
                std::ptr::copy_nonoverlapping(staging.mapped as *const u8, out.as_mut_ptr(), total as usize);
            }
            *self.layout.lock().unwrap() = restore;
        }
        result
    }
}

impl Drop for Texture {
    fn drop(&mut self) {
        unsafe {
            let device = dev(self.device);
            let d = device.device();
            let _ = d.device_wait_idle();
            d.destroy_image_view(self.view, None);
            if self.owns_image {
                d.destroy_image(self.image, None);
                d.free_memory(self.memory, None);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Sampler
// ---------------------------------------------------------------------------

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

// ---------------------------------------------------------------------------
// Depth/stencil state
// ---------------------------------------------------------------------------

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct StencilDesc {
    pub compare_function: u32,
    pub stencil_failure_operation: u32,
    pub depth_failure_operation: u32,
    pub depth_stencil_pass_operation: u32,
    pub read_mask: u32,
    pub write_mask: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct DepthStencilDesc {
    pub depth_compare_function: u32,
    pub depth_write_enabled: u32,
    pub stencil_enabled: u32,
    pub pad: u32,
    pub front: StencilDesc,
    pub back: StencilDesc,
}

impl Default for DepthStencilDesc {
    fn default() -> Self {
        Self {
            depth_compare_function: 7,
            depth_write_enabled: 0,
            stencil_enabled: 0,
            pad: 0,
            front: StencilDesc {
                compare_function: 7,
                stencil_failure_operation: 0,
                depth_failure_operation: 0,
                depth_stencil_pass_operation: 0,
                read_mask: 0xffff_ffff,
                write_mask: 0xffff_ffff,
            },
            back: StencilDesc {
                compare_function: 7,
                stencil_failure_operation: 0,
                depth_failure_operation: 0,
                depth_stencil_pass_operation: 0,
                read_mask: 0xffff_ffff,
                write_mask: 0xffff_ffff,
            },
        }
    }
}

pub struct DepthStencilState {
    pub device: *mut VulkanDevice,
    pub desc: DepthStencilDesc,
    pub id: u64,
}

impl DepthStencilState {
    pub fn create(
        device_ptr: *mut VulkanDevice,
        desc: &crate::metal::Navi3DepthStencilDesc,
    ) -> Result<Box<Self>, String> {
        if device_ptr.is_null() {
            return Err("null Vulkan device".into());
        }
        // Validate enum values early.
        let _ = compare_op(desc.depth_compare_function)?;
        let _ = compare_op(desc.front.compare_function)?;
        let _ = compare_op(desc.back.compare_function)?;
        let _ = stencil_op(desc.front.stencil_failure_operation)?;
        let _ = stencil_op(desc.front.depth_failure_operation)?;
        let _ = stencil_op(desc.front.depth_stencil_pass_operation)?;
        let _ = stencil_op(desc.back.stencil_failure_operation)?;
        let _ = stencil_op(desc.back.depth_failure_operation)?;
        let _ = stencil_op(desc.back.depth_stencil_pass_operation)?;
        let copy = DepthStencilDesc {
            depth_compare_function: desc.depth_compare_function,
            depth_write_enabled: desc.depth_write_enabled,
            stencil_enabled: desc.stencil_enabled,
            pad: 0,
            front: StencilDesc {
                compare_function: desc.front.compare_function,
                stencil_failure_operation: desc.front.stencil_failure_operation,
                depth_failure_operation: desc.front.depth_failure_operation,
                depth_stencil_pass_operation: desc.front.depth_stencil_pass_operation,
                read_mask: desc.front.read_mask,
                write_mask: desc.front.write_mask,
            },
            back: StencilDesc {
                compare_function: desc.back.compare_function,
                stencil_failure_operation: desc.back.stencil_failure_operation,
                depth_failure_operation: desc.back.depth_failure_operation,
                depth_stencil_pass_operation: desc.back.depth_stencil_pass_operation,
                read_mask: desc.back.read_mask,
                write_mask: desc.back.write_mask,
            },
        };
        Ok(Box::new(Self {
            device: device_ptr,
            desc: copy,
            id: next_id(),
        }))
    }
}

// ---------------------------------------------------------------------------
// Shader library/function
// ---------------------------------------------------------------------------

pub struct ShaderFunction {
    pub compiled: CompiledMsl,
    pub name_c: CString,
}

impl ShaderFunction {
    pub fn stage_code(&self) -> u32 {
        match self.compiled.stage {
            msl::Stage::Vertex => 0,
            msl::Stage::Fragment => 1,
            msl::Stage::Kernel => 2,
            msl::Stage::Object => 3,
            msl::Stage::Mesh => 4,
            msl::Stage::Tile => 5,
            msl::Stage::RayGeneration => 6,
            msl::Stage::Intersection => 7,
            msl::Stage::AnyHit => 8,
            msl::Stage::ClosestHit => 9,
            msl::Stage::Miss => 10,
            msl::Stage::Callable => 11,
        }
    }

    /// Construct a shader function from precompiled SPIR-V bytes.
    /// Used for N3SPV1 containers and extracted AIR bitcode blobs.
    pub fn from_spirv(name: String, stage_code: u32, spirv: Vec<u8>) -> Result<Self, String> {
        let stage = match stage_code {
            0 => msl::Stage::Vertex,
            1 => msl::Stage::Fragment,
            2 => msl::Stage::Kernel,
            3 => msl::Stage::Object,
            4 => msl::Stage::Mesh,
            5 => msl::Stage::Tile,
            6 => msl::Stage::RayGeneration,
            7 => msl::Stage::Intersection,
            8 => msl::Stage::AnyHit,
            9 => msl::Stage::ClosestHit,
            10 => msl::Stage::Miss,
            11 => msl::Stage::Callable,
            _ => return Err(format!("invalid shader stage code {stage_code}")),
        };
        if spirv.len() % 4 != 0 {
            return Err("SPIR-V byte length is not a multiple of 4".into());
        }
        let name_c = CString::new(name.as_str())
            .map_err(|_| "entry point name contains NUL".to_string())?;
        let compiled = CompiledMsl {
            spirv,
            stage,
            entry_point: name,
            workgroup_size: [1, 1, 1],
            bindings: Vec::new(),
            vertex_inputs: Vec::new(),
        };
        Ok(Self { compiled, name_c })
    }
}

pub struct ShaderLibrary {
    pub functions: Vec<Box<ShaderFunction>>,
    pub by_name: HashMap<String, usize>,
}

impl ShaderLibrary {
    pub fn compile(source: &str) -> Result<Box<Self>, String> {
        let compiled = msl::compile_source(source)?;
        let mut functions = Vec::with_capacity(compiled.len());
        let mut by_name = HashMap::new();
        for c in compiled {
            let idx = functions.len();
            let name_c = CString::new(c.entry_point.as_str())
                .map_err(|_| "entry point name contains NUL".to_string())?;
            by_name.entry(c.entry_point.clone()).or_insert(idx);
            functions.push(Box::new(ShaderFunction { compiled: c, name_c }));
        }
        Ok(Box::new(Self { functions, by_name }))
    }
}

pub fn spirv_words(spirv: &[u8]) -> Result<Vec<u32>, String> {
    if spirv.len() % 4 != 0 {
        return Err("SPIR-V byte length is not a multiple of 4".into());
    }
    Ok(spirv
        .chunks_exact(4)
        .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect())
}

/// Overwrite the workgroup size of a SPIR-V kernel's `OpExecutionMode
/// LocalSize` instruction. Used when Metal dispatches with a threadgroup size
/// different from the compiler's default.
pub fn patch_local_size(words: &mut [u32], local: [u32; 3]) -> bool {
    // OpExecutionMode = 16, ExecutionMode LocalSize = 17.
    let mut i = 5;
    let mut found = false;
    while i < words.len() {
        let wc = (words[i] >> 16) as usize;
        let op = (words[i] & 0xffff) as usize;
        if wc == 0 || i + wc > words.len() {
            break;
        }
        if op == 16 && wc >= 6 && words[i + 2] == 17 {
            words[i + 3] = local[0].max(1);
            words[i + 4] = local[1].max(1);
            words[i + 5] = local[2].max(1);
            found = true;
        }
        i += wc;
    }
    found
}

pub fn shader_stage_flags(stage: u32) -> Result<vk::ShaderStageFlags, String> {
    match stage {
        0 => Ok(vk::ShaderStageFlags::VERTEX),
        1 => Ok(vk::ShaderStageFlags::FRAGMENT),
        2 => Ok(vk::ShaderStageFlags::COMPUTE),
        3 => Ok(vk::ShaderStageFlags::from_raw(0x00000040)), // TASK_BIT_EXT
        4 => Ok(vk::ShaderStageFlags::from_raw(0x00000080)), // MESH_BIT_EXT
        5 => Ok(vk::ShaderStageFlags::COMPUTE),              // tile (compute-like)
        6 => Ok(vk::ShaderStageFlags::from_raw(0x00000100)), // RAYGEN_BIT_KHR
        7 => Ok(vk::ShaderStageFlags::from_raw(0x00001000)), // INTERSECTION_BIT_KHR
        8 => Ok(vk::ShaderStageFlags::from_raw(0x00000200)), // ANY_HIT_BIT_KHR
        9 => Ok(vk::ShaderStageFlags::from_raw(0x00000400)), // CLOSEST_HIT_BIT_KHR
        10 => Ok(vk::ShaderStageFlags::from_raw(0x00000800)), // MISS_BIT_KHR
        11 => Ok(vk::ShaderStageFlags::from_raw(0x00002000)), // CALLABLE_BIT_KHR
        other => Err(format!("invalid shader stage {other}")),
    }
}

pub fn descriptor_type(kind: BindingKind) -> vk::DescriptorType {
    match kind {
        BindingKind::UniformBuffer => vk::DescriptorType::UNIFORM_BUFFER,
        BindingKind::StorageBuffer => vk::DescriptorType::STORAGE_BUFFER,
        BindingKind::SampledImage => vk::DescriptorType::SAMPLED_IMAGE,
        BindingKind::Sampler => vk::DescriptorType::SAMPLER,
    }
}

#[derive(Clone, Debug)]
pub struct BindingMeta {
    pub binding: u32,
    pub msl_index: u32,
    pub kind: BindingKind,
    pub descriptor_type: vk::DescriptorType,
}

pub fn collect_bindings(compiled: &CompiledMsl, set: u32) -> Vec<BindingMeta> {
    let mut out = Vec::new();
    for b in &compiled.bindings {
        if b.set != set {
            continue;
        }
        if out.iter().any(|m: &BindingMeta| m.binding == b.binding) {
            continue;
        }
        out.push(BindingMeta {
            binding: b.binding,
            msl_index: b.msl_index,
            kind: b.kind,
            descriptor_type: descriptor_type(b.kind),
        });
    }
    out.sort_by_key(|m| m.binding);
    out
}

pub fn create_set_layout(
    device: &VulkanDevice,
    bindings: &[BindingMeta],
    stage: vk::ShaderStageFlags,
) -> Result<vk::DescriptorSetLayout, String> {
    let d = device.device();
    let layout_bindings: Vec<vk::DescriptorSetLayoutBinding> = bindings
        .iter()
        .map(|b| {
            vk::DescriptorSetLayoutBinding::default()
                .binding(b.binding)
                .descriptor_type(b.descriptor_type)
                .descriptor_count(1)
                .stage_flags(stage)
        })
        .collect();
    let info = vk::DescriptorSetLayoutCreateInfo::default().bindings(&layout_bindings);
    unsafe {
        d.create_descriptor_set_layout(&info, None)
            .map_err(|e| format!("vkCreateDescriptorSetLayout: {e:?}"))
    }
}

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
    pub pipelines: Mutex<HashMap<[u32; 3], usize>>,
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
            pipelines: Mutex::new(HashMap::new()),
        }))
    }

    pub fn get_or_create_pipeline(&self, local_size: [u32; 3]) -> Result<vk::Pipeline, String> {
        let local = [local_size[0].max(1), local_size[1].max(1), local_size[2].max(1)];
        if let Ok(map) = self.pipelines.lock() {
            if let Some(raw) = map.get(&local) {
                return Ok(vk::Pipeline::from_raw(*raw as u64));
            }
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
        let stage = vk::PipelineShaderStageCreateInfo::default()
            .stage(vk::ShaderStageFlags::COMPUTE)
            .module(module)
            .name(&self.entry);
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
        if let Ok(mut map) = self.pipelines.lock() {
            map.insert(local, pipeline.as_raw() as usize);
        }
        Ok(pipeline)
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

pub struct MetalQueue {
    pub device: *mut VulkanDevice,
    pub command_pool: vk::CommandPool,
    pub fence: vk::Fence,
    pub lock: Mutex<()>,
}

impl MetalQueue {
    pub fn create(device_ptr: *mut VulkanDevice) -> Result<Box<Self>, String> {
        if device_ptr.is_null() {
            return Err("null Vulkan device".into());
        }
        let device = unsafe { dev(device_ptr) };
        let d = device.device();
        unsafe {
            let pool = device.create_command_pool().map_err(|e| format!("{e}"))?;
            let fence = match d.create_fence(&vk::FenceCreateInfo::default(), None) {
                Ok(f) => f,
                Err(e) => {
                    d.destroy_command_pool(pool, None);
                    return Err(format!("vkCreateFence: {e:?}"));
                }
            };
            Ok(Box::new(Self {
                device: device_ptr,
                command_pool: pool,
                fence,
                lock: Mutex::new(()),
            }))
        }
    }
}

impl Drop for MetalQueue {
    fn drop(&mut self) {
        unsafe {
            let device = dev(self.device);
            let d = device.device();
            let _ = d.device_wait_idle();
            d.destroy_fence(self.fence, None);
            d.destroy_command_pool(self.command_pool, None);
        }
    }
}
