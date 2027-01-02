use rdna3::shader::{input as shader_input, msl, validate};
use std::{env, fs, process::ExitCode};

const USAGE: &str = "msl2spirv INPUT.{metal,msl,metallib,air,bc,ll} [-o OUTPUT.spv] [--entry NAME] [--stage STAGE] [--constant INDEX=VALUE]... [--list] [--validate]";

fn run() -> Result<(), String> {
    let mut args = env::args().skip(1);
    let input = args.next().ok_or(USAGE)?;
    if input == "--help" || input == "-h" {
        println!("{USAGE}");
        return Ok(());
    }
    let (mut output, mut name) = (None, None);
    let mut stage = None;
    let mut constants = std::collections::HashMap::new();
    let (mut list, mut check) = (false, false);
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "-o" => output = Some(args.next().ok_or(USAGE)?),
            "--entry" => name = Some(args.next().ok_or(USAGE)?),
            "--stage" => stage = Some(args.next().ok_or(USAGE)?),
            "--constant" => {
                let arg = args.next().ok_or(USAGE)?;
                let (key, value) = arg
                    .split_once('=')
                    .ok_or("expected --constant INDEX=VALUE")?;
                let index = key
                    .parse::<u32>()
                    .map_err(|_| "invalid function constant index")?;
                if constants.insert(index, value.to_owned()).is_some() {
                    return Err(format!("duplicate --constant {index}"));
                }
            }
            "--list" => list = true,
            "--validate" => check = true,
            _ => return Err(format!("unknown argument {arg}\n{USAGE}")),
        }
    }
    let bytes = fs::read(&input).map_err(|e| format!("{input}: {e}"))?;
    let ext = std::path::Path::new(&input)
        .extension()
        .and_then(|s| s.to_str())
        .unwrap_or("")
        .to_ascii_lowercase();
    let mut entries = if shader_input::recognizes(&bytes)
        || matches!(ext.as_str(), "ll" | "air" | "bc" | "metallib")
    {
        if !constants.is_empty() {
            return Err("--constant requires MSL source".into());
        }
        if ext == "metallib" && !bytes.starts_with(b"MTLB") {
            return Err("expected an MTLB metallib container".into());
        }
        if list && !check && output.is_none() && stage.is_none() && bytes.starts_with(b"MTLB") {
            let records = shader_input::directory(&bytes)?;
            if !records.is_empty() {
                let mut found = false;
                for (symbol, kind, _) in records {
                    if name.as_deref().is_some_and(|n| n != symbol) {
                        continue;
                    }
                    let label = match kind {
                        0 => "Vertex",
                        1 => "Fragment",
                        2 => "Kernel",
                        _ => "Other",
                    };
                    println!("{label} {symbol}");
                    found = true;
                }
                return if found {
                    Ok(())
                } else {
                    Err("no matching metallib entry".into())
                };
            }
        }
        shader_input::compile(&bytes, stage.as_deref(), name.as_deref())?
    } else {
        if stage.is_some() {
            return Err("--stage is for AIR and LLVM IR inputs".into());
        }
        msl::compile_with_constants(
            std::str::from_utf8(&bytes).map_err(|e| e.to_string())?,
            name.as_deref(),
            &constants,
        )?
    };
    if let Some(name) = name {
        entries.retain(|entry| entry.entry_point == name);
        if entries.is_empty() {
            return Err(format!("no entry named {name}"));
        }
    }
    for entry in &entries {
        if check {
            validate::run_vulkan(&entry.spirv)
                .map_err(|e| format!("{}: {e}", entry.entry_point))?;
        }
        if list {
            println!("{:?} {}", entry.stage, entry.entry_point);
            for slot in &entry.threadgroup_slots {
                println!("  threadgroup({}) SpecId {} stride {} bytes", slot.index, slot.spec_id, slot.stride);
            }
            for b in &entry.bindings {
                if let Some(parent) = b.argument_buffer {
                    println!("  set {} binding {} {:?} (buffer({parent}) id({}))",b.set,b.binding,b.kind,b.msl_index);
                    continue;
                }
                println!(
                    "  set {} binding {} {:?} (MSL {})",
                    b.set, b.binding, b.kind, b.msl_index
                );
            }
        }
    }
    if let Some(path) = output {
        let [entry] = entries.as_slice() else {
            return Err("select one entry with --entry".into());
        };
        if fs::canonicalize(&path).ok() == fs::canonicalize(&input).ok() {
            return Err("output would overwrite input".into());
        }
        fs::write(&path, &entry.spirv).map_err(|e| format!("{path}: {e}"))?;
    } else if !list && !check {
        return Err(USAGE.into());
    }
    Ok(())
}

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("{e}");
            ExitCode::FAILURE
        }
    }
}
