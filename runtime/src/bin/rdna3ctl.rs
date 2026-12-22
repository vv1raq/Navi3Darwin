//! Smoke-test / bring-up tool for the RDNA3 dext.
//!
//! Safe defaults: destructive or hardware-triggering commands require explicit flags
//! (`--bringup`, `--yes`). Read-only diagnostics are safe to run by default.

#[cfg(target_os = "macos")]
fn main() {
    use rdna3::{cmdbuf::CommandBuffer, proto, trace, Device};

    let args: Vec<String> = std::env::args().collect();
    let cmd = args.get(1).map(String::as_str).unwrap_or("info");

    if matches!(cmd, "-h" | "--help" | "help") {
        print_usage();
        return;
    }

    // Commands that don't need the device.
    if cmd == "dump-pm4" {
        cmd_dump_pm4(&args);
        return;
    }

    let dev = match Device::open() {
        Ok(d) => d,
        Err(e) => { eprintln!("error: {e}"); std::process::exit(1); }
    };

    match cmd {
        "info" => {
            let info = dev.info().unwrap_or_else(die("GetInfo"));
            println!("GPU {:04x}:{:04x} rev {:02x}, MMIO BAR {}", info.vendor_id, info.device_id, info.revision, info.mmio_bar_index);
            for i in 0..rdna3::proto::MAX_BARS {
                if info.bar_size[i] != 0 { println!("  BAR{i}: 0x{:x} bytes", info.bar_size[i]); }
            }
            let mut buf = dev.alloc_dma(64 * 1024).unwrap_or_else(die("alloc_dma"));
            println!("DMA: IOVA=0x{:x}, {} bytes", buf.iova(), buf.len());
            let mut cb = CommandBuffer::new();
            cb.write_data(buf.iova() + 0x1000, &[0xDEAD_BEEF]).acquire_mem(0).pad_to(8);
            let n = buf.upload(cb.as_dwords());
            println!("uploaded {n} dwords of PM4");
        }
        "reg" => {
            let off = args.get(2).and_then(|s| parse_u32(s));
            match off {
                Some(o) => match dev.read_reg(o) {
                    Ok(v) => println!("[0x{o:x}] = 0x{v:08x}"),
                    Err(e) => { eprintln!("error: {e}"); std::process::exit(1); }
                },
                None => { eprintln!("usage: rdna3ctl reg <hex-offset>"); std::process::exit(2); }
            }
        }
        "ip" => {
            let (s, entries) = dev.ip_entries().unwrap_or_else(die("GetIpSummary/GetIpEntry"));
            print_ip_table(&s, &entries);
        }
        "smu" => print_smu(&dev.smu_info().unwrap_or_else(die("GetSmuInfo"))),
        "gmc" => print_gmc(&dev.gmc_info().unwrap_or_else(die("GetGmcInfo"))),
        "psp" => print_psp(&dev.psp_info().unwrap_or_else(die("GetPspInfo"))),
        "dcn" => print_dcn(&dev.dcn_info().unwrap_or_else(die("GetDcnInfo"))),
        "ih" => print_ih_stats(&dev.ih_stats().unwrap_or_else(die("GetIHStats"))),
        "rings" | "queue-stats" => {
            let sum = dev.ring_summary().unwrap_or_else(die("GetRingInfo"));
            print_rings(&sum);
        }
        "gfx-status" => print_gfx_status(&dev.gfx_status().unwrap_or_else(die("GetGfxStatus"))),
        "mes-status" => print_mes_status(&dev.mes_status().unwrap_or_else(die("GetMesStatus"))),
        "sdma-status" => print_sdma_status(&dev.sdma_status().unwrap_or_else(die("GetSdmaStatus"))),
        "reset" | "gfx-reset" => {
            if !has_flag(&args, "--yes") {
                eprintln!("refusing to reset GFX without --yes (safe default).");
                eprintln!("usage: rdna3ctl reset --yes");
                std::process::exit(2);
            }
            dev.gfx_reset().unwrap_or_else(die("GfxReset"));
            println!("GFX/CP soft reset requested.");
        }
        "wait-ring" => {
            let ring = args.get(2).and_then(|s| parse_u32(s));
            let expected = args.get(3).and_then(|s| parse_u32(s));
            let timeout_ms = args.get(4).and_then(|s| parse_u32(s)).unwrap_or(2000);
            let (Some(ring), Some(expected)) = (ring, expected) else {
                eprintln!("usage: rdna3ctl wait-ring <ring_index> <expected_head_dwords> [timeout_ms]");
                std::process::exit(2);
            };
            match dev.wait_ring_head(ring, expected, timeout_ms) {
                Ok(head) => println!("ring {ring} head={head} (expected >= {expected})"),
                Err(e) => { eprintln!("error: {e}"); std::process::exit(1); }
            }
        }
        "gfx-smoke" => {
            if !has_flag(&args, "--bringup") {
                eprintln!("usage: rdna3ctl gfx-smoke --bringup [timeout_ms]");
                eprintln!("  Runs a minimal PM4 smoke on the real GFX ring (NOP + WRITE_DATA + RELEASE_MEM/EOP).");
                eprintln!("  Requires explicit --bringup flag; bring-up mode must be enabled in the driver.");
                std::process::exit(2);
            }
            let timeout_ms = arg_after_flag_u32(&args, "--timeout").unwrap_or_else(|| {
                // compat: positional after --bringup
                args.iter().skip(2).find(|a| *a != "--bringup").and_then(|s| s.parse().ok()).unwrap_or(2000)
            });
            match dev.gfx_smoke(timeout_ms) {
                Ok(fence) => println!("GFX smoke OK (fence={fence}, timeout_ms={timeout_ms})"),
                Err(e) => { eprintln!("error: gfx smoke failed: {e}"); std::process::exit(1); }
            }
        }
        "sdma-smoke" => {
            if !has_flag(&args, "--bringup") {
                eprintln!("usage: rdna3ctl sdma-smoke <instance> --bringup [timeout_ms]");
                eprintln!("  Runs SDMA smoke on the selected instance. Requires --bringup.");
                std::process::exit(2);
            }
            let instance = args.get(2).and_then(|s| parse_u32(s)).unwrap_or(0);
            let timeout_ms = args.get(3).and_then(|s| if *s == "--bringup" { None } else { s.parse().ok() })
                .or_else(|| args.get(4).and_then(|s| s.parse().ok()))
                .unwrap_or(2000);
            match dev.sdma_smoke(instance, timeout_ms) {
                Ok(fence) => println!("SDMA smoke OK (instance={instance}, fence={fence}, timeout_ms={timeout_ms})"),
                Err(e) => { eprintln!("error: sdma smoke failed: {e}"); std::process::exit(1); }
            }
        }
        "fw" => {
            let Some(path) = args.get(2) else {
                eprintln!("usage: rdna3ctl fw <card-specific psp_*_sos.bin> [vram-offset]");
                eprintln!("  with vram-offset (hex like 0x400000 or decimal) the payload is staged in");
                eprintln!("  VRAM through BAR0; without it the dext uses a system DMA slot.");
                std::process::exit(2);
            };
            let blob = std::fs::read(path).unwrap_or_else(|e| { eprintln!("error: cannot read {path}: {e}"); std::process::exit(1); });
            let vram = args.get(3).map(|s| parse_u64(s).unwrap_or_else(|| { eprintln!("error: bad VRAM offset '{s}'"); std::process::exit(2); }));
            let result = match vram {
                Some(off) => dev.load_sos_vram(&blob, off).map(|_| format!("VRAM offset 0x{off:x}")),
                None => dev.load_sos(&blob).map(|_| "system DMA slot".to_string()),
            };
            match result {
                Ok(where_) => println!("loaded {} bytes from {path} ({where_})", blob.len()),
                Err(e) => { eprintln!("error: {e}"); std::process::exit(1); }
            }
            if let Ok(p) = dev.psp_info() { print_psp(&p); }
        }
        "fw-gc" => {
            let (Some(kind_arg), Some(path)) = (args.get(2), args.get(3)) else {
                eprintln!("usage: rdna3ctl fw-gc <type> <file.bin>");
                eprintln!("  type: rlc | pfp | me | mec | mes  (GC/MES firmware kind for selector 16)");
                eprintln!("  Loads firmware through kRDNA3LoadGCFirmware (no userspace register writes).");
                std::process::exit(2);
            };
            let kind = proto::FwKind::parse(kind_arg).unwrap_or_else(|| {
                eprintln!("error: unknown GC/MES firmware type '{kind_arg}'");
                eprintln!("  expected one of: rlc, pfp, me, mec, mes");
                std::process::exit(2);
            });
            if !kind.is_gc_or_mes() {
                eprintln!("error: firmware type '{}' is not a GC/MES type for fw-gc", kind.name());
                eprintln!("  expected one of: rlc, pfp, me, mec, mes (use `fw` for PSP SOS blobs)");
                std::process::exit(2);
            }
            let blob = std::fs::read(path).unwrap_or_else(|e| { eprintln!("error: cannot read {path}: {e}"); std::process::exit(1); });
            dev.load_gc_firmware_blob(kind, &blob).unwrap_or_else(die("LoadGcFirmware"));
            println!("loaded {} bytes of {} firmware from {path} (selector kRDNA3LoadGCFirmware/16)", blob.len(), kind.name());
        }
        "scanout" => {
            let pipe = args.get(2).and_then(|s| parse_u32(s));
            let addr = args.get(3).and_then(|s| parse_u64(s));
            let (Some(pipe), Some(addr)) = (pipe, addr) else {
                eprintln!("usage: rdna3ctl scanout <pipe> <mc-address>");
                std::process::exit(2);
            };
            dev.dcn_set_scanout(pipe, addr).unwrap_or_else(die("DcnSetScanout"));
            println!("pipe {pipe} now scans out from 0x{addr:x}");
        }
        "submit" => {
            let ring: u32 = args.get(2).and_then(|s| parse_u32(s)).unwrap_or_else(|| {
                eprintln!("usage: rdna3ctl submit <ring_index> [--wait <expected_head> --timeout <ms>]");
                std::process::exit(2);
            });
            let mut cb = CommandBuffer::new();
            cb.write_data(0x1000, &[0xDEAD_BEEF]).pad_to(8).acquire_mem(0);
            let dwords = cb.as_dwords();
            let mut buf = dev.alloc_dma(dwords.len() * 4).unwrap_or_else(die("alloc_dma"));
            buf.upload(dwords);
            let slot = buf.slot();
            dev.submit_pm4(ring, slot, dwords.len() as u32).unwrap_or_else(die("submit_pm4"));
            println!("submitted {} dwords to ring {ring} (slot {slot})", dwords.len());
            if let Some(expected) = arg_after_flag_u32(&args, "--wait") {
                let timeout_ms = arg_after_flag_u32(&args, "--timeout").unwrap_or(2000);
                match dev.wait_ring_head(ring, expected, timeout_ms) {
                    Ok(head) => println!("ring {ring} head reached {head}"),
                    Err(e) => { eprintln!("error: wait: {e}"); std::process::exit(1); }
                }
            }
        }
        "dump" => {
            // Diagnostic dump: collect safe read-only state.
            let out_path = args.get(2).map(String::as_str);
            let mut report = String::new();
            report.push_str("# RDNA3 diagnostic dump\n");
            report.push_str(&format!("abi: {}.{}\n", proto::ABI_MAJOR, proto::ABI_MINOR));
            match dev.info() { Ok(v) => report.push_str(&format!("info: vendor={:04x} device={:04x} rev={:02x} mmio_bar={}\n", v.vendor_id, v.device_id, v.revision, v.mmio_bar_index)), Err(e) => report.push_str(&format!("info: error: {e}\n")) }
            match dev.ip_summary() { Ok(s) => report.push_str(&format!("ip: total={} shown={} table_v={} vram_mb={} flags=0x{:x}\n", s.total_ips, s.num_ips, s.table_version, s.vram_size_mb, s.flags)), Err(e) => report.push_str(&format!("ip: error: {e}\n")) }
            match dev.ring_summary() { Ok(r) => { report.push_str(&format!("rings: count={}\n", r.count)); for ring in r.rings.iter().take(r.count as usize) { report.push_str(&format!("  ring[{}]: used={} base=0x{:x} slots={} wptr={} rptr={} size={} flags=0x{:x} vmid={} iova=0x{:x}\n", ring.index, ring.used, ring.base, ring.nslots, ring.wptr, ring.rptr, ring.size, ring.flags, ring.vmid, ring.iova)); } }, Err(e) => report.push_str(&format!("rings: error: {e}\n")) }
            match dev.gfx_status() { Ok(g) => report.push_str(&format!("gfx: stage={} fail={} err={} cp_stat=0x{:x} gfx_en={} rlc_loaded={} pfp={} me={} mec={} ring=0x{:x} wb=0x{:x}\n", g.stage, g.fail_stage, g.error, g.cp_stat, g.gfx_enabled, g.rlc_loaded, g.pfp_loaded, g.me_loaded, g.mec_loaded, g.ring_gpu, g.wb_gpu)), Err(e) => report.push_str(&format!("gfx: error: {e}\n")) }
            match dev.sdma_status() { Ok(s) => report.push_str(&format!("sdma: instances={} err={} wptr={:?} status={:?}\n", s.num_instances, s.error, s.wptr, s.status_reg)), Err(e) => report.push_str(&format!("sdma: error: {e}\n")) }
            match dev.mes_status() { Ok(m) => report.push_str(&format!("mes: ready={} booted={} running={} queue_count={} ucode={} data={} next_fence={}\n", m.ready, m.booted, m.running, m.queue_count, m.ucode_version, m.data_version, m.next_fence)), Err(e) => report.push_str(&format!("mes: error: {e}\n")) }
            match dev.ih_stats() { Ok(s) => report.push_str(&format!("ih: batches={} entries={} unhandled={} overflow={} cp_eop={} cp_faults={} vm_faults={} storms={} dropped={}\n", s.batches, s.entries, s.unhandled, s.overflows, s.cp_eop, s.cp_faults, s.vm_faults, s.storms, s.notify_dropped)), Err(e) => report.push_str(&format!("ih: error: {e}\n")) }
            if let Some(path) = out_path {
                std::fs::write(path, &report).unwrap_or_else(|e| { eprintln!("error: cannot write {path}: {e}"); std::process::exit(1); });
                println!("wrote dump to {path}");
            } else {
                print!("{report}");
            }
        }
        _ => {
            eprintln!("unknown command: {cmd}");
            print_usage();
            std::process::exit(2);
        }
    }
}

#[cfg(target_os = "macos")]
fn cmd_dump_pm4(args: &[String]) {
    let Some(path) = args.get(2) else {
        eprintln!("usage: rdna3ctl dump-pm4 <file.pm4|file.bin> [--text out.txt]");
        std::process::exit(2);
    };
    let bytes = std::fs::read(path).unwrap_or_else(|e| { eprintln!("error: cannot read {path}: {e}"); std::process::exit(1); });
    if bytes.len() % 4 != 0 {
        eprintln!("warning: PM4 file size {} is not a multiple of 4 bytes", bytes.len());
    }
    let mut dwords = Vec::with_capacity(bytes.len() / 4);
    for chunk in bytes.chunks_exact(4) {
        dwords.push(u32::from_le_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]));
    }
    println!("PM4: {} bytes, {} dwords", bytes.len(), dwords.len());
    match rdna3::pm4::validate_pm4(&dwords) {
        Ok(()) => println!("validation: OK"),
        Err(e) => { println!("validation: ERROR: {e}"); }
    }
    // Print a small disassembly-like header summary.
    let mut i = 0usize;
    while i < dwords.len() {
        let hdr = dwords[i];
        let ty = hdr >> 30;
        let count = ((hdr >> 16) & 0x3FFF) as usize + 1;
        let op = ((hdr >> 8) & 0xFF) as u8;
        println!("  [{i:04}] type={ty} op=0x{op:02x} body={count} hdr=0x{hdr:08x}");
        i += 1 + count;
        if i > dwords.len() { break; }
    }
    if let Some(out) = arg_after_flag(args, "--text") {
        rdna3::trace::write_pm4_text_dump(out, &dwords).unwrap_or_else(|e| { eprintln!("error: cannot write {out}: {e}"); std::process::exit(1); });
        println!("wrote text dump to {out}");
    }
}

#[cfg(target_os = "macos")]
fn print_usage() {
    eprintln!("rdna3ctl - RDNA3 dext diagnostics/bring-up tool");
    eprintln!();
    eprintln!("Usage:");
    eprintln!("  rdna3ctl info                         Basic GPU + DMA smoke");
    eprintln!("  rdna3ctl reg <hex-offset>             Read MMIO register (read-only)");
    eprintln!("  rdna3ctl ip|smu|gmc|psp|dcn|ih        Read-only status blocks");
    eprintln!("  rdna3ctl rings                        Queue/ring stats");
    eprintln!("  rdna3ctl gfx-status|mes-status|sdma-status");
    eprintln!("  rdna3ctl dump [out.txt]               Collect diagnostic snapshot");
    eprintln!("  rdna3ctl dump-pm4 <file.bin> [--text out.txt]  Validate/dump PM4 blob");
    eprintln!("  rdna3ctl wait-ring <ring> <head> [timeout_ms]");
    eprintln!("  rdna3ctl submit <ring> [--wait <head> --timeout <ms>]");
    eprintln!("  rdna3ctl fw <psp_sos.bin> [vram-offset]");
    eprintln!("  rdna3ctl fw-gc <rlc|pfp|me|mec|mes|mes_kiq> <file.bin>");
    eprintln!("  rdna3ctl gfx-smoke --bringup [timeout_ms]       (destructive/hw)");
    eprintln!("  rdna3ctl sdma-smoke <inst> --bringup [timeout_ms] (destructive/hw)");
    eprintln!("  rdna3ctl reset --yes                  GFX/CP soft reset (destructive)");
    eprintln!();
    eprintln!("Safe defaults: destructive commands require --bringup or --yes.");
    eprintln!("Tracing: set RDNA3_TRACE=/path/to/trace.jsonl to record submit/fw metadata.");
}

#[cfg(target_os = "macos")]
fn has_flag(args: &[String], flag: &str) -> bool { args.iter().any(|a| a == flag) }

#[cfg(target_os = "macos")]
fn arg_after_flag<'a>(args: &'a [String], flag: &str) -> Option<&'a str> {
    args.windows(2).find(|w| w[0] == flag).map(|w| w[1].as_str())
}

#[cfg(target_os = "macos")]
fn arg_after_flag_u32(args: &[String], flag: &str) -> Option<u32> {
    arg_after_flag(args, flag).and_then(parse_u32)
}

#[cfg(target_os = "macos")]
fn parse_u32(s: &str) -> Option<u32> {
    let s = s.trim();
    if let Some(h) = s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
        u32::from_str_radix(h, 16).ok()
    } else {
        s.parse().ok()
    }
}

#[cfg(target_os = "macos")]
fn parse_u64(s: &str) -> Option<u64> {
    let s = s.trim();
    if let Some(h) = s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")) {
        u64::from_str_radix(h, 16).ok()
    } else {
        s.parse().ok()
    }
}

#[cfg(target_os = "macos")]
fn die<T>(ctx: &'static str) -> impl FnOnce(rdna3::Error) -> T {
    move |e| { eprintln!("error: {ctx}: {e}"); std::process::exit(1); }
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

#[cfg(target_os = "macos")]
fn print_rings(sum: &rdna3::proto::RingSummary) {
    println!("Rings: {} (reported)", sum.count);
    for r in sum.rings.iter().take(sum.count as usize) {
        println!("  ring[{}]: used={} base=0x{:x} slots={} wptr={} rptr={} size={} doorbell_bar={} flags=0x{:x} vmid={} irq={} iova=0x{:x}",
                 r.index, r.used, r.base, r.nslots, r.wptr, r.rptr, r.size, r.doorbell, r.flags, r.vmid, r.irq_index, r.iova);
    }
}

#[cfg(target_os = "macos")]
fn print_gfx_status(g: &rdna3::proto::GfxStatus) {
    println!("GFX: stage={} fail_stage={} error={}", g.stage, g.fail_stage, g.error);
    println!("  cp_stat=0x{:08x} rb_active=0x{:08x} grbm_soft_reset=0x{:08x}", g.cp_stat, g.rb_active, g.grbm_soft_reset);
    println!("  rlc_cntl=0x{:08x} me_cntl=0x{:08x} mec_cntl=0x{:08x} rb_cntl=0x{:08x}", g.rlc_cntl, g.me_cntl, g.mec_cntl, g.rb_cntl);
    println!("  enabled={} rlc_loaded={} pfp_loaded={} me_loaded={} mec_loaded={}", g.gfx_enabled, g.rlc_loaded, g.pfp_loaded, g.me_loaded, g.mec_loaded);
    println!("  ring_size={} ring_gpu=0x{:x} wb_gpu=0x{:x}", g.ring_size, g.ring_gpu, g.wb_gpu);
}

#[cfg(target_os = "macos")]
fn print_mes_status(m: &rdna3::proto::MesStatus) {
    println!("MES: ready={} booted={} running={} hw_resources_set={}", m.ready, m.booted, m.running, m.hw_resources_set);
    println!("  kiq: ready={} booted={} running={}", m.kiq_ready, m.kiq_booted, m.kiq_running);
    println!("  queue_count={} ucode_version=0x{:x} data_version=0x{:x}", m.queue_count, m.ucode_version, m.data_version);
    println!("  ring_size={} ring_iova=0x{:x} wptr={} next_fence={}", m.ring_size, m.ring_iova, m.wptr, m.next_fence);
}

#[cfg(target_os = "macos")]
fn print_sdma_status(s: &rdna3::proto::SdmaStatus) {
    println!("SDMA: instances={} error={}", s.num_instances, s.error);
    for i in 0..(s.num_instances.min(2) as usize) {
        println!("  sdma[{i}]: enabled={} ring_size={} ring_gpu=0x{:x} wb_gpu=0x{:x} wptr={} status=0x{:08x} rb_cntl=0x{:08x} f32_cntl=0x{:08x}",
                 s.enabled[i], s.ring_size[i], s.ring_gpu[i], s.wb_gpu[i], s.wptr[i], s.status_reg[i], s.rb_cntl[i], s.f32_cntl[i]);
    }
}

#[cfg(not(target_os = "macos"))]
fn main() {
    eprintln!("rdna3ctl works only on macOS (IOKit).");
}
