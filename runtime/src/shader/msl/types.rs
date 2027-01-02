#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stage {
    Vertex,
    Fragment,
    Kernel,
    /// Metal object stage / Vulkan task stage (mesh pipeline).
    Object,
    /// Metal/Vulkan mesh stage.
    Mesh,
    /// Metal tile shader (imageblock/tile kernel) stage.
    Tile,
    /// Ray tracing ray generation stage.
    RayGeneration,
    /// Ray tracing intersection stage.
    Intersection,
    /// Ray tracing any-hit stage.
    AnyHit,
    /// Ray tracing closest-hit stage.
    ClosestHit,
    /// Ray tracing miss stage.
    Miss,
    /// Ray tracing callable stage.
    Callable,
}

impl Stage {
    pub fn as_str(self) -> &'static str {
        match self {
            Stage::Vertex => "vertex",
            Stage::Fragment => "fragment",
            Stage::Kernel => "kernel",
            Stage::Object => "object",
            Stage::Mesh => "mesh",
            Stage::Tile => "tile",
            Stage::RayGeneration => "raygeneration",
            Stage::Intersection => "intersection",
            Stage::AnyHit => "anyhit",
            Stage::ClosestHit => "closesthit",
            Stage::Miss => "miss",
            Stage::Callable => "callable",
        }
    }

    pub(crate) fn extension(self) -> Option<(u32, &'static str)> {
        match self {
            Stage::Object | Stage::Mesh => Some((5283, "SPV_EXT_mesh_shader")),
            Stage::RayGeneration | Stage::Intersection | Stage::AnyHit | Stage::ClosestHit
            | Stage::Miss | Stage::Callable => Some((4479, "SPV_KHR_ray_tracing")),
            Stage::Vertex | Stage::Fragment | Stage::Kernel | Stage::Tile => None,
        }
    }

    pub(crate) fn execution_model(self) -> u32 {
        match self {
            Stage::Vertex => 0,         // Vertex
            Stage::Fragment => 4,       // Fragment
            Stage::Kernel => 5,         // GLCompute
            Stage::Object => 5364,      // TaskEXT
            Stage::Mesh => 5365,        // MeshEXT
            Stage::Tile => 5,           // GLCompute (tile kernels use compute-like execution)
            Stage::RayGeneration => 5313,
            Stage::Intersection => 5314,
            Stage::AnyHit => 5315,
            Stage::ClosestHit => 5316,
            Stage::Miss => 5317,
            Stage::Callable => 5318,
        }
    }

    fn is_ray_tracing(self) -> bool {
        matches!(
            self,
            Stage::RayGeneration
                | Stage::Intersection
                | Stage::AnyHit
                | Stage::ClosestHit
                | Stage::Miss
                | Stage::Callable
        )
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BindingKind {
    UniformBuffer,
    StorageBuffer,
    SampledImage,
    Sampler,
    StorageImage,
}

#[derive(Clone, Debug)]
pub struct BindingInfo {
    /// Outer Metal buffer index for a resource addressed by [[id]].
    pub argument_buffer: Option<u32>,
    pub set: u32,
    pub binding: u32,
    pub msl_index: u32,
    pub kind: BindingKind,
    pub stage: Stage,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ScalarKind {
    Float,
    Int,
    Uint,
}

#[derive(Clone, Debug)]
pub struct VertexInputInfo {
    pub location: u32,
    pub components: u32,
    pub scalar: ScalarKind,
}

#[derive(Clone, Copy, Debug)]
pub struct ThreadgroupSlot {
    pub index: u32,
    pub stride: u32,
    pub spec_id: u32,
}

impl ThreadgroupSlot {
    pub fn elements(&self, bytes: u32) -> Result<u32, String> {
        if self.stride == 0 || bytes == 0 || bytes % self.stride != 0 {
            return Err(format!("threadgroup({}) needs a positive multiple of {} bytes, got {bytes}", self.index, self.stride));
        }
        Ok(bytes / self.stride)
    }
}

#[derive(Clone, Debug)]
pub struct CompiledMsl {
    pub threadgroup_slots: Vec<ThreadgroupSlot>,
    pub spirv: Vec<u8>,
    pub stage: Stage,
    pub entry_point: String,
    pub workgroup_size: [u32; 3],
    pub bindings: Vec<BindingInfo>,
    pub vertex_inputs: Vec<VertexInputInfo>,
}

/// Compile one entry point by name from `source`.
pub fn compile_entry(source: &str, entry_point: &str) -> Result<CompiledMsl, String> {
    let module = parse_module(source).map_err(|e| format!("MSL parse error: {e}"))?;
    let idx = module
        .funcs
        .iter()
        .rposition(|f| f.name == entry_point)
        .ok_or_else(|| {
            let mut names: Vec<String> = module
                .funcs
                .iter()
                .filter(|f| f.stage.is_some() && f.body.is_some())
                .map(|f| f.name.clone())
                .collect();
            names.sort();
            names.dedup();
            if names.is_empty() {
                format!("MSL error: entry point `{entry_point}` not found (source contains no stage entry points)")
            } else {
                format!("MSL error: entry point `{entry_point}` not found; available entry points: {}", names.join(", "))
            }
        })?;
    compile_module(module, idx, &HashMap::new()).map_err(|e| format!("MSL compile error for `{entry_point}`: {e}"))
}

/// Compile every vertex/fragment/kernel/mesh/object/tile/ray-tracing entry function in source order.
pub fn compile_source(source: &str) -> Result<Vec<CompiledMsl>, String> {
    compile_with_constants(source, None, &HashMap::new())
}

/// Set typed specialization defaults without removing SpecId decorations.
pub fn compile_with_constants(
    source: &str,
    entry: Option<&str>,
    constants: &HashMap<u32, String>,
) -> Result<Vec<CompiledMsl>, String> {
    let module = parse_module(source).map_err(|e| format!("MSL parse error: {e}"))?;
    let mut out = Vec::new();
    for idx in 0..module.funcs.len() {
        if module.funcs[idx].stage.is_some() && module.funcs[idx].body.is_some() {
            let name = module.funcs[idx].name.clone();
            if entry.is_some_and(|e|e!=name) { continue; }
            out.push(compile_module(module.clone(), idx, constants).map_err(|e| format!("MSL compile error for `{name}`: {e}"))?);
        }
    }
    if out.is_empty() {
        if let Some(name) = entry { return Err(format!("no entry named {name}")); }
        return Err("MSL parse error: source contains no stage entry point".into());
    }
    Ok(out)
}

