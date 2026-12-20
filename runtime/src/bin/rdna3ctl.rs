//! Smoke-test tool:  rdna3ctl [info | ip | smu | gmc | psp | dcn | ih | scanout <pipe> <mc> | fw <file.bin> [vram-offset] | fw-gc <type> <file.bin> | reg <hex-offset> | submit <ring> [count]]

#[cfg(target_os = "macos")]
fn main() {
    use rdna3::{cmdbuf::CommandBuffer, Device};

    let args: Vec<String> = std::env::args().collect();
    let dev = match Device::open() {
        Ok(d) => d,
        Err(e) => { eprintln!("error: {e}"); std::process::exit(1); }
    };

    if args.get(1).map(String::as_str) == Some("reg") {
        let off = args.get(2).and_then(|s| u32::from_str_radix(s.trim_start_matches("0x"), 16).ok());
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
            Err(e) => { eprintln!("error: {e}"); std::process::exit(1); }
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
            eprintln!("usage: rdna3ctl fw <card-specific psp_*_sos.bin> [vram-offset]");
            eprintln!("  with vram-offset (hex like 0x400000 or decimal) the payload is staged in");
            eprintln!("  VRAM through BAR0; without it the dext uses a system DMA slot.");
            std::process::exit(1);
        };
        let blob = match std::fs::read(path) {
            Ok(b) => b,
            Err(e) => { eprintln!("error: cannot read {path}: {e}"); std::process::exit(1); }
        };
        let vram = match args.get(3) {
            Some(s) => match parse_num(s) {
                Some(v) => Some(v),
                None => { eprintln!("error: bad VRAM offset '{s}'"); std::process::exit(1); }
            },
            None => None,
        };
        let result = match vram {
            Some(off) => dev.load_sos_vram(&blob, off).map(|_| format!("VRAM offset 0x{off:x}")),
            None => dev.load_sos(&blob).map(|_| "system DMA slot".to_string()),
        };
        match result {
            Ok(where_) => println!("loaded {} bytes from {path} ({where_})", blob.len()),
            Err(e) => { eprintln!("error: {e}"); std::process::exit(1); }
        }
        if let Ok(p) = dev.psp_info() { print_psp(&p); }
        return;
    }

    if args.get(1).map(String::as_str) == Some("fw-gc") {
        let (Some(kind_arg), Some(path)) = (args.get(2), args.get(3)) else {
            eprintln!("usage: rdna3ctl fw-gc <type> <file.bin>");
            eprintln!("  type: rlc | pfp | me | mec | mes  (GC/MES firmware kind for selector 16)");
            eprintln!("  Loads firmware through kRDNA3LoadGCFirmware (no userspace register writes).");
            std::process::exit(1);
        };
        let kind = match rdna3::proto::FwKind::parse(kind_arg) {
            Some(k) => k,
            None => {
                eprintln!("error: unknown GC/MES firmware type '{kind_arg}'");
                eprintln!("  expected one of: rlc, pfp, me, mec, mes");
                std::process::exit(1);
            }
        };
        if !kind.is_gc_or_mes() {
            eprintln!("error: firmware type '{}' is not a GC/MES type for fw-gc", kind.name());
            eprintln!("  expected one of: rlc, pfp, me, mec, mes");
            eprintln!("  (use `fw` for PSP SOS blobs)");
            std::process::exit(1);
        }
        let blob = match std::fs::read(path) {
            Ok(b) => b,
            Err(e) => { eprintln!("error: cannot read {path}: {e}"); std::process::exit(1); }
        };
        match dev.load_gc_firmware_blob(kind, &blob) {
            Ok(_buf) => {
                println!(
                    "loaded {} bytes of {} firmware from {path} (selector kRDNA3LoadGCFirmware/16)",
                    blob.len(),
                    kind.name()
                );
            }
            Err(e) => { eprintln!("error: {e}"); std::process::exit(1); }
        }
        return;
    }

    if args.get(1).map(String::as_str) == Some("dcn") {
        match dev.dcn_info() {
            Ok(d) => print_dcn(&d),
            Err(e) => {
                eprintln!("error: {e} (needs DCN 3.2.x and IP discovery)");
                std::process::exit(1);
            }
        }
        return;
    }

    if args.get(1).map(String::as_str) == Some("scanout") {
        let pipe = args.get(2).and_then(|s| s.parse::<u32>().ok());
        let addr = args.get(3).and_then(|s| parse_num(s));
        let (Some(pipe), Some(addr)) = (pipe, addr) else {
            eprintln!("usage: rdna3ctl scanout <pipe> <mc-address>");
            std::process::exit(1);
        };
        match dev.dcn_set_scanout(pipe, addr) {
            Ok(()) => println!("pipe {pipe} now scans out from 0x{addr:x}"),
            Err(e) => { eprintln!("error: {e}"); std::process::exit(1); }
        }
        return;
    }

    if args.get(1).map(String::as_str) == Some("ih") {
        match dev.ih_stats() {
            Ok(s) => print_ih_stats(&s),
            Err(e) => {
                eprintln!("error: {e} (IH is only set up in bring-up mode)");
                std::process::exit(1);
            }
        }
        return;
    }

    if args.get(1).map(String::as_str) == Some("gfx-smoke") {
        let bringup = args.iter().any(|a| a == "--bringup");
        if !bringup {
            eprintln!("usage: rdna3ctl gfx-smoke --bringup [timeout_ms]");
            eprintln!("  Runs a minimal PM4 smoke on the real GFX ring (NOP + WRITE_DATA + RELEASE_MEM/EOP).");
            eprintln!("  Requires explicit --bringup flag; bring-up mode must be enabled in the driver.");
            std::process::exit(2);
        }
        let timeout_ms: u32 = args.get(3).and_then(|s| s.parse().ok())
            .or_else(|| args.get(2).and_then(|s| if s != "--bringup" { s.parse().ok() } else { None }))
            .unwrap_or(2000);
        match dev.gfx_smoke(timeout_ms) {
            Ok(fence) => println!("GFX smoke OK (fence={fence}, timeout_ms={timeout_ms})"),
            Err(e) => { eprintln!("error: gfx smoke failed: {e}"); std::process::exit(1); }
        }
        return;
    }

    if args.get(1).map(String::as_str) == Some("submit") {
        let Some(ring_s) = args.get(2) else {
            eprintln!("usage: rdna3ctl submit <ring_index>");
            std::process::exit(1);
        };
        let ring: u32 = match ring_s.parse() {
            Ok(v) => v,
            Err(_) => { eprintln!("error: bad ring index '{ring_s}'"); std::process::exit(1); }
        };

        // Minimal PM4: WRITE_DATA(0xDEADBEEF) + ACQUIRE_MEM, padded to 8 dwords.
        let mut cb = CommandBuffer::new();
        cb.write_data(0x1000, &[0xDEAD_BEEF]).pad_to(8).acquire_mem(0);
        let dwords = cb.as_dwords();

        let mut buf = match dev.alloc_dma(dwords.len() * 4) {
            Ok(b) => b,
            Err(e) => { eprintln!("error: alloc_dma: {e}"); std::process::exit(1); }
        };
        buf.upload(dwords);
        let slot = buf.slot();

        match dev.submit_pm4(ring, slot, dwords.len() as u32) {
            Ok(()) => println!("submitted {} dwords to ring {ring} (slot {slot})", dwords.len()),
            Err(e) => { eprintln!("error: submit_pm4: {e}"); std::process::exit(1); }
        }
        return;
    }

    let info = dev.info().expect("GetInfo");
    println!("GPU {:04x}:{:04x} rev {:02x}, MMIO BAR {}", info.vendor_id, info.device_id, info.revision, info.mmio_bar_index);
    for i in 0..rdna3::proto::MAX_BARS {
        if info.bar_size[i] != 0 { println!("  BAR{i}: 0x{:x} bytes", info.bar_size[i]); }
    }

    let mut buf = dev.alloc_dma(64 * 1024).expect("alloc_dma");
    println!("DMA: IOVA=0x{:x}, {} bytes", buf.iova(), buf.len());

    let mut cb = CommandBuffer::new();
    cb.write_data(buf.iova() + 0x1000, &[0xDEAD_BEEF]).acquire_mem(0).pad_to(8);
    let n = buf.upload(cb.as_dwords());
    println!("uploaded {n} dwords of PM4");
}

#[cfg(target_os = "macos")]
fn parse_num(s: &str) -> Option<u64> {
    match s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
        Some(h) => u64::from_str_radix(h, 16).ok(),
        None => s.parse().ok(),
    }
}

#[cfg(target_os = "macos")]
fn print_ip_table(s: &rdna3::proto::IpSummary, entries: &[rdna3::proto::IpEntry]) {
    use rdna3::proto::{ip_name, IP_FLAG_64BIT_BASE, IP_FLAG_TRUNCATED};
    println!("VRAM {} MB, discovery binary at 0x{:x} ({} bytes, v{}.{}), IP table v{}, {} die(s)",
             s.vram_size_mb, s.tmr_offset, s.binary_size, s.bin_ver_major, s.bin_ver_minor, s.table_version, s.num_dies);
    println!("{} IP blocks{}{}", s.total_ips,
             if s.flags & IP_FLAG_64BIT_BASE != 0 { ", 64-bit bases" } else { "" },
             if s.flags & IP_FLAG_TRUNCATED != 0 { ", TRUNCATED (some IPs/bases not shown)" } else { "" });
    for e in entries {
        let bases: Vec<String> = e.bases().iter().map(|b| format!("0x{b:x}")).collect();
        println!("  {:<10} #{} v{}.{}.{}  bases(dwords): [{}]",
                 ip_name(e.hw_id), e.instance, e.major, e.minor, e.revision, bases.join(", "));
    }
}

#[cfg(target_os = "macos")]
fn print_smu(s: &rdna3::proto::SmuInfo) {
    let (program, major, minor, debug) = s.version();
    println!("SMU v13: MP1 v{}.{}.{} at 0x{:x} (dwords)", s.mp1_major, s.mp1_minor, s.mp1_revision, s.mp1_base);
    println!("  firmware {major}.{minor}.{debug} (program {program}, raw 0x{:08x})", s.smu_version);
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
    println!("  VRAM {} MB, {} MB CPU visible{}", g.vram_size >> 20, g.visible_vram_size >> 20,
             if large { " (large BAR)" } else { "" });
    println!("  VRAM aperture   0x{:012x} - 0x{:012x} (physical base 0x{:x})", g.fb_start, g.fb_end, g.fb_offset);
    println!("  system aperture 0x{:012x} - 0x{:012x}", g.sys_aperture_low, g.sys_aperture_high);
    println!("  GART            0x{:012x} - 0x{:012x}", g.gart_start, g.gart_end);
    println!("  VMIDs available: {}", g.num_vmids);
}

#[cfg(target_os = "macos")]
fn print_psp(p: &rdna3::proto::PspInfo) {
    println!("PSP: MP0 at 0x{:x} (dwords), C2PMSG_35=0x{:08x}, C2PMSG_81=0x{:08x}",
             p.mp0_base, p.bootloader, p.status);
    println!("  secure OS: {}", if p.sos_alive() { "running" } else { "not loaded" });
    if p.sos_alive() {
        println!("  SOS version 0x{:08x}", p.sos_version);
    }
    if p.fw_loaded() {
        println!("  booted by this driver from 0x{:x} ({} bytes)", p.fw_mc_addr, p.fw_size);
    }
}

#[cfg(target_os = "macos")]
fn print_dcn(d: &rdna3::proto::DcnInfo) {
    println!("DCN v{}.{}.{} base 0x{:x} (dwords), {} pipe(s), {} active",
             d.major, d.minor, d.revision, d.base, d.npipes, d.active_pipes);
    for p in &d.pipe {
        if p.otg_enabled == 0 { continue; }
        println!("  pipe {}: {}x{} total, {}x{} active, fmt {} ({} bpp), pitch {} px, surface 0x{:x}{}{}",
                 p.pipe, p.h_total, p.v_total, p.h_active, p.v_active,
                 p.pixel_format, p.bpp, p.pitch_pixels, p.surface_mc,
                 if p.in_vram != 0 { format!(", VRAM+0x{:x}", p.vram_offset) } else { String::new() },
                 if p.cpu_visible != 0 { ", CPU visible" } else { "" });
    }
}

#[cfg(target_os = "macos")]
fn print_ih_stats(s: &rdna3::proto::IhStats) {
    println!("IH: batches {}, entries {}, unhandled {}, overflows {}",
             s.batches, s.entries, s.unhandled, s.overflows);
    println!("  CP EOP {}, CP faults {} (last source {}), VM faults {} (retries {})",
             s.cp_eop, s.cp_faults, s.last_cp_fault_source, s.vm_faults, s.vm_fault_retries);
    println!("  SDMA IRQs {}, MES IRQs {}, storms {}, notify dropped {}",
             s.sdma_irqs, s.mes_irqs, s.storms, s.notify_dropped);
    if s.vm_faults != 0 {
        println!("  last VM fault: addr 0x{:x}, vmid {}, pasid {}, hub {}, status 0x{:08x}",
                 s.last_vm_fault_addr, s.last_vm_fault_vmid, s.last_vm_fault_pasid,
                 if s.last_vm_fault_hub != 0 { "mmhub" } else { "gfxhub" },
                 s.last_vm_fault_status);
    }
}

#[cfg(not(target_os = "macos"))]
fn main() {
    eprintln!("rdna3ctl works only on macOS (IOKit).");
}

