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
            threadgroup_slots: vec![],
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
        Self::from_entries(compiled)
    }

    pub fn from_entries(compiled: Vec<CompiledMsl>) -> Result<Box<Self>, String> {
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
        BindingKind::StorageImage => vk::DescriptorType::STORAGE_IMAGE,
        BindingKind::Sampler => vk::DescriptorType::SAMPLER,
    }
}

#[derive(Clone, Debug)]
pub struct BindingMeta {
    pub argument_buffer: Option<u32>,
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
            argument_buffer: b.argument_buffer,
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
