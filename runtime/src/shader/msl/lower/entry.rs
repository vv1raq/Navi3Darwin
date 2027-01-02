fn compile_module(module: Module, idx: usize, constants: &HashMap<u32,String>) -> Result<CompiledMsl, String> {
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
    let mut declared = HashSet::new();
    for global in &c.globals {
        let Some(attr) = global.attrs.iter().find(|a| a.name == "function_constant") else { continue };
        let [AttrArg::Num(index)] = attr.args.as_slice() else {
            return Err(format!("expected numeric function constant index for {}",global.name));
        };
        if *index >= 65536 {
            return Err(format!("function constant index {index} exceeds the 16-bit range"));
        }
        if !declared.insert(*index) {
            return Err(format!("duplicate function constant index {index}"));
        }
        let Some(value) = constants.get(index) else { continue };
        let bits = match global.ty {
            Ty::Bool => match value.as_str() {
                "false" | "0" => Some(0),
                "true" | "1" => Some(1),
                _ => None,
            },
            Ty::Int(32,true) => value.parse::<i32>().ok().map(|n| n as u32),
            Ty::Int(32,false) => value.parse::<u32>().ok(),
            Ty::Float(32) => value.parse::<f32>().ok().filter(|n|n.is_finite()).map(f32::to_bits),
            _ => None,
        }.ok_or_else(||format!("invalid value '{value}' for function constant {index} ({:?})", global.ty))?;
        c.spec_defaults.insert(*index,bits);
    }
    if let Some(index) = constants.keys().find(|k|!declared.contains(*k)) {
        return Err(format!("unknown function constant index {index}"));
    }
    c.compile_function(idx)?;
    let stage = c.stage;
    let fid = c.func_ids[idx];
    let extension = stage.extension().map(|(cap, name)| {
        c.capability(cap);
        name
    });
    if extension.is_some() {
        // SPIR-V 1.4 includes descriptor and workgroup variables in the interface.
        c.interface.clear();
        let mut globals = c.globals_code.as_slice();
        while let Some(&head) = globals.first() {
            if head & 0xffff == 59 {
                c.interface.push(globals[2]);
            }
            globals = &globals[(head >> 16) as usize..];
        }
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
            // Minimal bounds for entries without a declared mesh output object.
            modes.extend_from_slice(&[hdr(16, 4), fid, 26, 1]); // OutputVertices
            modes.extend_from_slice(&[hdr(16, 4), fid, 5270, 1]); // OutputPrimitivesEXT
            modes.extend_from_slice(&[hdr(16, 3), fid, 27]); // OutputPoints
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
    words.push(if extension.is_some() { 0x0001_0400 } else { 0x0001_0300 });
    words.push(0);
    words.push(c.next_id);
    words.push(0);
    words.extend_from_slice(&c.caps);
    if let Some(name) = extension {
        let encoded = encode_str(name);
        words.push(hdr(10, 1 + encoded.len() as u32));
        words.extend(encoded);
    }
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
        threadgroup_slots: c.threadgroup_slots,
        spirv: bytes,
        stage,
        entry_point: name,
        workgroup_size: c.workgroup_size,
        bindings: c.bindings,
        vertex_inputs: c.vertex_inputs,
    })
}


