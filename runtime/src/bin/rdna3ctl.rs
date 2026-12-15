//! Smoke-test tool:  rdna3ctl [info | ip | smu | gmc | psp | fw <file.bin> [vram-offset] | reg <hex-offset> | shader <file.air> [stage] [out.spv]]

#[cfg(target_os = "macos")]
fn main() {
    use rdna3::{cmdbuf::CommandBuffer, Device};

    let args: Vec<String> = std::env::args().collect();

    // `shader` is host-only: no dext, no GPU. Handle it before Device::open().
    if args.get(1).map(String::as_str) == Some("shader") {
        let Some(path) = args.get(2) else {
            eprintln!("usage: rdna3ctl shader <file.air> [vertex|fragment|kernel] [out.spv]");
            eprintln!("  translates Metal AIR/LLVM IR to Vulkan SPIR-V (needs --features accel)");
            std::process::exit(1);
        };
        let stage = args.get(3).map(String::as_str).unwrap_or("vertex");
        let out = args.get(4).cloned().unwrap_or_else(|| format!("{path}.spv"));
        run_shader(path, stage, &out);
        return;
    }

    let dev = match Device::open() {
        Ok(d) => d,
        Err(e) => {
            eprintln!("error: {e}");
            std::process::exit(1);
        }
    };

    if args.get(1).map(String::as_str) == Some("reg") {
        let off = args
            .get(2)
            .and_then(|s| u32::from_str_radix(s.trim_start_matches("0x"), 16).ok());
        match off {
            Some(o) => match dev.read_reg(o) {
                Ok(v) => println!("[0x{o:x}] = 0x{v:08x}"),
                Err(e) => eprintln!("error: {e}"),
            },
            None => eprintln!("usage: rdna3ctl reg <hex-offset>"),
        }
        return;
    }

    if args.get(1).map(String::as_str) == Some("ip") {
        match dev.ip_entries() {
            Ok((s, entries)) => print_ip_table(&s, &entries),
            Err(e) => {
                eprintln!("error: {e}");
                std::process::exit(1);
            }
        }
        return;
    }

    if args.get(1).map(String::as_str) == Some("smu") {
        match dev.smu_info() {
            Ok(s) => print_smu(&s),
            Err(e) => {
                eprintln!("error: {e} (the SMU probe only runs in bring-up mode and needs IP discovery)");
                std::process::exit(1);
            }
        }
        return;
    }

    if args.get(1).map(String::as_str) == Some("gmc") {
        match dev.gmc_info() {
            Ok(g) => print_gmc(&g),
            Err(e) => {
                eprintln!("error: {e} (the GMC is only set up in bring-up mode and needs IP discovery)");
                std::process::exit(1);
            }
        }
        return;
    }

    if args.get(1).map(String::as_str) == Some("psp") {
        match dev.psp_info() {
            Ok(p) => print_psp(&p),
            Err(e) => {
                eprintln!("error: {e} (the PSP probe needs IP discovery)");
                std::process::exit(1);
            }
        }
        return;
    }

    if args.get(1).map(String::as_str) == Some("fw") {
        let Some(path) = args.get(2) else {
            eprintln!("usage: rdna3ctl fw <psp_13_0_0_sos.bin> [vram-offset]");
            eprintln!("  with vram-offset (hex like 0x400000 or decimal) the payload is staged in");
            eprintln!("  VRAM through BAR0; without it the dext uses a system DMA slot.");
            std::process::exit(1);
        };
        let blob = match std::fs::read(path) {
            Ok(b) => b,
            Err(e) => {
                eprintln!("error: cannot read {path}: {e}");
                std::process::exit(1);
            }
        };
        let vram = match args.get(3) {
            Some(s) => match parse_num(s) {
                Some(v) => Some(v),
                None => {
                    eprintln!("error: bad VRAM offset '{s}'");
                    std::process::exit(1);
                }
            },
            None => None,
        };
        let result = match vram {
            Some(off) => dev
                .load_sos_vram(&blob, off)
                .map(|_| format!("VRAM offset 0x{off:x}")),
            None => dev.load_sos(&blob).map(|_| "system DMA slot".to_string()),
        };
        match result {
            Ok(where_) => println!("loaded {} bytes from {path} ({where_})", blob.len()),
            Err(e) => {
                eprintln!("error: {e}");
                std::process::exit(1);
            }
        }
        if let Ok(p) = dev.psp_info() {
            print_psp(&p);
        }
        return;
    }

    let info = dev.info().expect("GetInfo");
    println!(
        "GPU {:04x}:{:04x} rev {:02x}, MMIO BAR {}",
        info.vendor_id, info.device_id, info.revision, info.mmio_bar_index
    );
    for i in 0..rdna3::proto::MAX_BARS {
        if info.bar_size[i] != 0 {
            println!("  BAR{i}: 0x{:x} bytes", info.bar_size[i]);
        }
    }

    // DMA + PM4 round trip (nothing is submitted to the GPU yet; submit arrives in stage 2).
    let mut buf = dev.alloc_dma(64 * 1024).expect("alloc_dma");
    println!("DMA: IOVA=0x{:x}, {} bytes", buf.iova(), buf.len());

    let mut cb = CommandBuffer::new();
    cb.write_data(buf.iova() + 0x1000, &[0xDEAD_BEEF])
        .acquire_mem(0)
        .pad_to(8);
    let n = buf.upload(cb.as_dwords());
    println!("uploaded {n} dwords of PM4");
}

/// Translates a Metal AIR/LLVM IR file to SPIR-V and validates it.
/// Host-testable: no GPU or dext access needed, only `llvm-dis`/`spirv-val`.
#[cfg(target_os = "macos")]
fn run_shader(air_path: &str, stage: &str, out_path: &str) {
    #[cfg(not(feature = "accel"))]
    {
        let _ = (air_path, stage, out_path);
        eprintln!("error: built without `accel`; rebuild with --features accel");
        std::process::exit(1);
    }

    #[cfg(feature = "accel")]
    {
        let ir = match std::fs::read_to_string(air_path) {
            Ok(s) => s,
            Err(e) => {
                eprintln!("error: cannot read {air_path}: {e}");
                std::process::exit(1);
            }
        };
        let scratch = std::env::temp_dir();
        match rdna3::shader::compile(&ir, stage, &scratch) {
            Ok(spirv) => {
                if let Err(e) = std::fs::write(out_path, &spirv) {
                    eprintln!("error: write {out_path}: {e}");
                    std::process::exit(1);
                }
                println!("wrote {out_path} ({} bytes, stage {stage})", spirv.len());
            }
            Err(e) => {
                eprintln!("error: shader compile failed: {e:?}");
                std::process::exit(1);
            }
        }
    }
}

/// Parses a VRAM offset written as `0x...` (hex) or plain decimal.
#[cfg(target_os = "macos")]
fn parse_num(s: &str) -> Option<u64> {
    match s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
        Some(h) => u64::from_str_radix(h, 16).ok(),
        None => s.parse().ok(),
    }
}

/// Prints the IP discovery table the way a tester would paste it into an issue.
#[cfg(target_os = "macos")]
fn print_ip_table(s: &rdna3::proto::IpSummary, entries: &[rdna3::proto::IpEntry]) {
    use rdna3::proto::{ip_name, IP_FLAG_64BIT_BASE, IP_FLAG_TRUNCATED};
    println!(
        "VRAM {} MB, discovery binary at 0x{:x} ({} bytes, v{}.{}), IP table v{}, {} die(s)",
        s.vram_size_mb,
        s.tmr_offset,
        s.binary_size,
        s.bin_ver_major,
        s.bin_ver_minor,
        s.table_version,
        s.num_dies
    );
    println!(
        "{} IP blocks{}{}",
        s.total_ips,
        if s.flags & IP_FLAG_64BIT_BASE != 0 {
            ", 64-bit bases"
        } else {
            ""
        },
        if s.flags & IP_FLAG_TRUNCATED != 0 {
            ", TRUNCATED (some IPs/bases not shown)"
        } else {
            ""
        }
    );
    for e in entries {
        let bases: Vec<String> = e.bases().iter().map(|b| format!("0x{b:x}")).collect();
        println!(
            "  {:<10} #{} v{}.{}.{}  bases(dwords): [{}]",
            ip_name(e.hw_id),
            e.instance,
            e.major,
            e.minor,
            e.revision,
            bases.join(", ")
        );
    }
}

/// Prints the SMU v13 probe results in a form that can be pasted into an issue.
#[cfg(target_os = "macos")]
fn print_smu(s: &rdna3::proto::SmuInfo) {
    let (program, major, minor, debug) = s.version();
    println!(
        "SMU v13: MP1 v{}.{}.{} at 0x{:x} (dwords)",
        s.mp1_major, s.mp1_minor, s.mp1_revision, s.mp1_base
    );
    println!(
        "  firmware {major}.{minor}.{debug} (program {program}, raw 0x{:08x})",
        s.smu_version
    );
    println!("  driver interface version 0x{:x}", s.driver_if_version);
    println!("  test message: {}", if s.test_ok() { "ok" } else { "no echo" });
    match s.features() {
        Some(f) => println!("  running features: 0x{f:016x}"),
        None => println!("  running features: unavailable"),
    }
}

#[cfg(target_os = "macos")]
fn print_gmc(g: &rdna3::proto::GmcInfo) {
    let ver = |v: u32| format!("{}.{}.{}", v >> 16, (v >> 8) & 0xff, v & 0xff);
    let large = g.flags & rdna3::proto::GMC_FLAG_LARGE_BAR != 0;
    println!("GMC: GC {}, MMHUB {}", ver(g.gc_version), ver(g.mmhub_version));
    println!(
        "  VRAM {} MB, {} MB CPU visible{}",
        g.vram_size >> 20,
        g.visible_vram_size >> 20,
        if large { " (large BAR)" } else { "" }
    );
    println!(
        "  VRAM aperture   0x{:012x} - 0x{:012x} (physical base 0x{:x})",
        g.fb_start, g.fb_end, g.fb_offset
    );
    println!(
        "  system aperture 0x{:012x} - 0x{:012x}",
        g.sys_aperture_low, g.sys_aperture_high
    );
    println!("  GART            0x{:012x} - 0x{:012x}", g.gart_start, g.gart_end);
    println!("  VMIDs available: {}", g.num_vmids);
}

#[cfg(target_os = "macos")]
fn print_psp(p: &rdna3::proto::PspInfo) {
    println!(
        "PSP: MP0 at 0x{:x} (dwords), C2PMSG_35=0x{:08x}, C2PMSG_81=0x{:08x}",
        p.mp0_base, p.bootloader, p.status
    );
    println!(
        "  secure OS: {}",
        if p.sos_alive() { "running" } else { "not loaded" }
    );
    if p.sos_alive() {
        println!("  SOS version 0x{:08x}", p.sos_version);
    }
    if p.fw_loaded() {
        println!(
            "  booted by this driver from 0x{:x} ({} bytes)",
            p.fw_mc_addr, p.fw_size
        );
    }
}

#[cfg(not(target_os = "macos"))]
fn main() {
    eprintln!("rdna3ctl works only on macOS (IOKit).");
}
