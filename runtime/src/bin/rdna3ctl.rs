//! Smoke-test tool:  rdna3ctl [info | reg <hex-offset>]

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

    let info = dev.info().expect("GetInfo");
    println!("GPU {:04x}:{:04x} rev {:02x}, MMIO BAR {}", info.vendor_id, info.device_id, info.revision, info.mmio_bar_index);
    for i in 0..rdna3::proto::MAX_BARS {
        if info.bar_size[i] != 0 { println!("  BAR{i}: 0x{:x} bytes", info.bar_size[i]); }
    }

    // DMA + PM4 round trip (nothing is submitted to the GPU yet; submit arrives in stage 2).
    let mut buf = dev.alloc_dma(64 * 1024).expect("alloc_dma");
    println!("DMA: IOVA=0x{:x}, {} bytes", buf.iova(), buf.len());

    let mut cb = CommandBuffer::new();
    cb.write_data(buf.iova() + 0x1000, &[0xDEAD_BEEF]).acquire_mem(0).pad_to(8);
    let n = buf.upload(cb.as_dwords());
    println!("uploaded {n} dwords of PM4");
}

#[cfg(not(target_os = "macos"))]
fn main() {
    eprintln!("rdna3ctl works only on macOS (IOKit).");
}
