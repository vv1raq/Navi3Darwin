use std::env;
use std::fs;
use std::path::PathBuf;

fn usage() {
    eprintln!("usage: metallib2gfx11 <input.msl|input.ll|input.air> --stage compute|vertex|fragment [--entry NAME] [--emit-bin out.bin]");
}

fn main() {
    let args: Vec<String> = env::args().collect();
    if args.len() < 2 {
        usage();
        std::process::exit(2);
    }
    let mut input: Option<PathBuf> = None;
    let mut stage: Option<String> = None;
    let mut entry: Option<String> = None;
    let mut emit_bin: Option<PathBuf> = None;
    let mut i = 1usize;
    while i < args.len() {
        match args[i].as_str() {
            "--stage" => { i += 1; stage = args.get(i).cloned(); }
            "--entry" => { i += 1; entry = args.get(i).cloned(); }
            "--emit-bin" => { i += 1; emit_bin = args.get(i).map(PathBuf::from); }
            "-h" | "--help" => { usage(); return; }
            a if a.starts_with('-') => { eprintln!("unknown arg: {a}"); usage(); std::process::exit(2); }
            a => { input = Some(PathBuf::from(a)); }
        }
        i += 1;
    }
    let input = input.unwrap_or_else(|| { usage(); std::process::exit(2); });
    let stage = stage.unwrap_or_else(|| "compute".to_string());
    let src = fs::read_to_string(&input).unwrap_or_else(|e| { eprintln!("read {}: {e}", input.display()); std::process::exit(1); });
    match rdna3::shader::gfx11_isa::compile_auto(&src, &stage, entry.as_deref()) {
        Ok(bin) => {
            println!("entry: {}", bin.config.entry);
            println!("stage: {}", bin.config.stage);
            println!("sgprs: {} (user {})", bin.config.sgprs, bin.config.user_sgpr_count);
            println!("vgprs: {}", bin.config.vgprs);
            println!("lds_bytes: {}", bin.config.lds_bytes);
            println!("COMPUTE_PGM_RSRC1: 0x{:08x}", bin.config.compute_pgm_rsrc1);
            println!("COMPUTE_PGM_RSRC2: 0x{:08x}", bin.config.compute_pgm_rsrc2);
            println!("SPI_SHADER_PGM_RSRC1: 0x{:08x}", bin.config.spi_shader_pgm_rsrc1);
            println!("SPI_SHADER_PGM_RSRC2: 0x{:08x}", bin.config.spi_shader_pgm_rsrc2);
            println!("code_dwords: {}", bin.code.len());
            println!("disassembly:");
            print!("{}", bin.disasm);
            if let Some(out) = emit_bin {
                let mut bytes = Vec::with_capacity(bin.code.len() * 4);
                for dw in &bin.code { bytes.extend_from_slice(&dw.to_le_bytes()); }
                fs::write(&out, bytes).unwrap_or_else(|e| { eprintln!("write {}: {e}", out.display()); std::process::exit(1); });
                eprintln!("wrote binary: {}", out.display());
            }
        }
        Err(e) => {
            eprintln!("compile error: {e}");
            std::process::exit(1);
        }
    }
}
