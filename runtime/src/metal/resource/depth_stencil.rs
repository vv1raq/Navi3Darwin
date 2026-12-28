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

