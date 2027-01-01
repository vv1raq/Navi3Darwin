use rdna3::shader::{msl, validate};
use std::{env, fs, process::ExitCode};

const USAGE: &str = "msl2spirv INPUT.metal [-o OUTPUT.spv] [--entry NAME] [--list] [--validate]";

fn run() -> Result<(), String> {
    let mut args = env::args().skip(1);
    let input = args.next().ok_or(USAGE)?;
    if input == "--help" || input == "-h" {
        println!("{USAGE}");
        return Ok(());
    }
    let (mut output, mut name) = (None, None);
    let (mut list, mut check) = (false, false);
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "-o" => output = Some(args.next().ok_or(USAGE)?),
            "--entry" => name = Some(args.next().ok_or(USAGE)?),
            "--list" => list = true,
            "--validate" => check = true,
            _ => return Err(format!("unknown argument {arg}\n{USAGE}")),
        }
    }
    let src = fs::read_to_string(&input).map_err(|e| format!("{input}: {e}"))?;
    let mut entries = msl::compile_source(&src)?;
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
            for b in &entry.bindings {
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
