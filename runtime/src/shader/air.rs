//! Parse Metal AIR metadata from LLVM IR text.
//! AIR embeds entry point and buffer bindings in !air.* metadata nodes.

pub struct ParsedAir {
    pub llvm_ir: String,
    pub entry_point: String,
    pub stage: Stage,
    pub buffers: Vec<BufferBinding>,
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Stage { Vertex, Fragment, Kernel }

#[derive(Debug, Clone)]
pub struct BufferBinding {
    pub index: u32,
    pub arg_name: String,
}

pub fn parse(air_ir: &str, stage_hint: &str) -> Result<ParsedAir, String> {
    let stage = match stage_hint {
        "vertex"   => Stage::Vertex,
        "fragment" => Stage::Fragment,
        "kernel"   => Stage::Kernel,
        _ => detect_stage(air_ir)?,
    };
    let entry_point = extract_entry_point(air_ir, stage)?;
    let buffers = extract_buffers(air_ir);
    let llvm_ir = sanitize(air_ir);
    Ok(ParsedAir { llvm_ir, entry_point, stage, buffers })
}

fn detect_stage(ir: &str) -> Result<Stage, String> {
    if ir.contains("!air.vertex") { Ok(Stage::Vertex) }
    else if ir.contains("!air.fragment") { Ok(Stage::Fragment) }
    else if ir.contains("!air.kernel") { Ok(Stage::Kernel) }
    else { Err("unknown AIR stage".into()) }
}

fn extract_entry_point(ir: &str, stage: Stage) -> Result<String, String> {
    let tag = match stage {
        Stage::Vertex   => "!air.vertex",
        Stage::Fragment => "!air.fragment",
        Stage::Kernel   => "!air.kernel",
    };
    for line in ir.lines() {
        if line.contains(tag) {
            if let Some(s) = line.find('"') {
                if let Some(e) = line[s + 1..].find('"') {
                    return Ok(line[s + 1..s + 1 + e].to_string());
                }
            }
        }
    }
    Err("entry point not found".into())
}

fn extract_buffers(_ir: &str) -> Vec<BufferBinding> {
    // Real parser should walk LLVM metadata nodes:
    //   !air.buffer = !{!{i32 0, !"vertexBuffer"}}
    Vec::new()
}

fn sanitize(ir: &str) -> String {
    ir.lines()
        .filter(|l| !l.contains("!air.") && !l.contains("!llvm.dbg"))
        .collect::<Vec<_>>()
        .join("\n")
}
