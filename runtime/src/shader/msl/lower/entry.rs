fn compile_module(module: Module, idx: usize) -> Result<CompiledMsl, String> {
    let f = module
        .funcs
        .get(idx)
        .ok_or_else(|| "internal: bad function index".to_string())?;
    if f.stage.is_none() {
        return Err(format!("`{}` is not a stage entry point", f.name));
    }
    if f.body.is_none() {
        return Err(format!("entry point `{}` has no function body", f.name));
    }
    if f.ret != Ty::Void && matches!(f.stage, Some(Stage::Kernel | Stage::Tile | Stage::Object | Stage::Mesh | Stage::RayGeneration | Stage::Intersection | Stage::AnyHit | Stage::ClosestHit | Stage::Miss | Stage::Callable)) {
        return Err(format!("{} entry `{}` must return void", f.stage.unwrap().as_str(), f.name));
    }
    let name = f.name.clone();
    let mut c = Compiler::new(module)?;
    c.compile_function(idx)?;
    let stage = c.stage;
    let fid = c.func_ids[idx];
    match stage {
        Stage::Object | Stage::Mesh => {
            c.capability(5265); // MeshShadingEXT
        }
        Stage::RayGeneration
        | Stage::Intersection
        | Stage::AnyHit
        | Stage::ClosestHit
        | Stage::Miss
        | Stage::Callable => {
            c.capability(5353); // RayTracingKHR
        }
        Stage::Vertex | Stage::Fragment | Stage::Kernel | Stage::Tile => {}
    }

    let enc = encode_str(&name);
    let mut entry = Vec::new();
    entry.push(hdr(
        15,
        3 + enc.len() as u32 + c.interface.len() as u32,
    ));
    entry.push(stage.execution_model());
    entry.push(fid);
    entry.extend(enc);
    entry.extend_from_slice(&c.interface);

    let mut modes = Vec::new();
    match stage {
        Stage::Fragment => {
            modes.extend_from_slice(&[hdr(16, 3), fid, 7]); // OriginUpperLeft
            if c.writes_depth {
                modes.extend_from_slice(&[hdr(16, 3), fid, 12]); // DepthReplacing
            }
        }
        Stage::Kernel | Stage::Tile => {
            modes.extend_from_slice(&[
                hdr(16, 6),
                fid,
                17, // LocalSize
                c.workgroup_size[0],
                c.workgroup_size[1],
                c.workgroup_size[2],
            ]);
        }
        Stage::Mesh => {
            // MeshEXT requires OutputVertices/OutputPrimitives/OutputTrianglesEXT modes
            // when fully specified; we emit LocalSize as a safe default for compute-like
            // setup and leave mesh-specific outputs to explicit mesh support.
            modes.extend_from_slice(&[
                hdr(16, 6),
                fid,
                17, // LocalSize
                c.workgroup_size[0],
                c.workgroup_size[1],
                c.workgroup_size[2],
            ]);
        }
        Stage::Object => {
            modes.extend_from_slice(&[
                hdr(16, 6),
                fid,
                17, // LocalSize
                c.workgroup_size[0],
                c.workgroup_size[1],
                c.workgroup_size[2],
            ]);
        }
        Stage::Vertex
        | Stage::RayGeneration
        | Stage::Intersection
        | Stage::AnyHit
        | Stage::ClosestHit
        | Stage::Miss
        | Stage::Callable => {}
    }

    let mut words = Vec::with_capacity(
        5 + c.caps.len()
            + c.ext_imports.len()
            + 3
            + entry.len()
            + modes.len()
            + c.annotations.len()
            + c.decls.len()
            + c.globals_code.len()
            + c.funcs_code.len(),
    );
    words.push(0x0723_0203);
    words.push(0x0001_0300);
    words.push(0);
    words.push(c.next_id);
    words.push(0);
    words.extend_from_slice(&c.caps);
    words.extend_from_slice(&c.ext_imports);
    words.extend_from_slice(&[hdr(14, 3), 0, 1]); // Logical, GLSL450
    words.extend_from_slice(&entry);
    words.extend_from_slice(&modes);
    words.extend_from_slice(&c.annotations);
    words.extend_from_slice(&c.decls);
    words.extend_from_slice(&c.globals_code);
    words.extend_from_slice(&c.funcs_code);
    validate_words(&words, c.next_id)?;
    let mut bytes = Vec::with_capacity(words.len() * 4);
    for w in &words {
        bytes.extend_from_slice(&w.to_le_bytes());
    }
    Ok(CompiledMsl {
        spirv: bytes,
        stage,
        entry_point: name,
        workgroup_size: c.workgroup_size,
        bindings: c.bindings,
        vertex_inputs: c.vertex_inputs,
    })
}


