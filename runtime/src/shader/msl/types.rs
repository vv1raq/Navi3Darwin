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

    fn execution_model(self) -> u32 {
        match self {
            Stage::Vertex => 0,         // Vertex
            Stage::Fragment => 4,       // Fragment
            Stage::Kernel => 5,         // GLCompute
            Stage::Object => 5267,      // TaskEXT
            Stage::Mesh => 5266,        // MeshEXT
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

#[derive(Clone, Debug)]
pub struct CompiledMsl {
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
    compile_module(module, idx).map_err(|e| format!("MSL compile error for `{entry_point}`: {e}"))
}

/// Compile every vertex/fragment/kernel/mesh/object/tile/ray-tracing entry function in source order.
pub fn compile_source(source: &str) -> Result<Vec<CompiledMsl>, String> {
    let module = parse_module(source).map_err(|e| format!("MSL parse error: {e}"))?;
    let mut out = Vec::new();
    for idx in 0..module.funcs.len() {
        if module.funcs[idx].stage.is_some() && module.funcs[idx].body.is_some() {
            let name = module.funcs[idx].name.clone();
            out.push(compile_module(module.clone(), idx).map_err(|e| format!("MSL compile error for `{name}`: {e}"))?);
        }
    }
    if out.is_empty() {
        return Err("MSL parse error: source contains no stage entry point".into());
    }
    Ok(out)
}

