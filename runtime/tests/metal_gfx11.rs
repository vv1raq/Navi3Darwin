#![cfg(feature = "accel")]

use rdna3::metal::addrlib::{self, SurfaceDesc, SurfaceFormat, SwizzleMode};
use rdna3::metal::gfx11;

#[test]
fn partial_tile_rows_and_invalid_texture_sizes() {
    let mut d = SurfaceDesc {
        width: 65, height: 2, depth: 1, levels: 1,
        format: SurfaceFormat::Bgra8Unorm, swizzle: SwizzleMode::Sw64kbRX, dcc: false,
    };
    let l = addrlib::compute(&d);
    assert_eq!(l.slice_bytes, 131072);
    assert_eq!(addrlib::addr(&l, &d, 64, 0, 0), 65536);
    assert_eq!(addrlib::addr(&l, &d, 65, 0, 0), u64::MAX);
    assert_eq!(addrlib::addr(&l, &d, 0, 0, 32), u64::MAX);
    d.levels = 33;
    assert_eq!(addrlib::compute(&d).size, 0);
    d.levels = 1;
    d.width = u32::MAX;
    d.height = u32::MAX;
    assert_eq!(addrlib::compute(&d).size, 0);
}

#[test]
fn mtltexture_descriptor_layout_and_dcc_alignment() {
    let d = SurfaceDesc { width:1024, height:1024, depth:1, levels:1, format:SurfaceFormat::Bc7, swizzle:SwizzleMode::Sw64kbRX, dcc:true };
    let l = addrlib::compute(&d);
    assert_eq!(l.block_w, 4);
    assert_eq!(l.block_h, 4);
    assert_eq!(l.block_bytes, 16);
    assert!(l.dcc_offset > 0);
    assert_eq!(l.dcc_offset % 4096, 0);
    assert_eq!(l.dcc_size % 4096, 0);
    assert_eq!(l.size, l.dcc_offset + l.dcc_size);
    let a = addrlib::addr(&l, &d, 128, 64, 0);
    assert!(a < l.dcc_offset);

    let linear = SurfaceDesc { width:1920, height:1080, depth:1, levels:1, format:SurfaceFormat::Bgra8Unorm, swizzle:SwizzleMode::Linear, dcc:false };
    let ll = addrlib::compute(&linear);
    assert_eq!(ll.pitch_bytes % 256, 0);
    assert_eq!(addrlib::addr(&ll, &linear, 0,0,0), 0);
    assert_eq!(addrlib::addr(&ll, &linear, 1,0,0), 4);
}

#[test]
fn end_to_end_compute_and_render_pm4_stream_with_fence() {
    let compute = gfx11::encode_compute_dispatch(
        0x0000_0000_1234_5000,
        0x0001_0040,
        0x0000_0004,
        [64,1,1],
        [8,1,1],
        Some(0x0000_0000_8000_1000),
        1,
    );
    let ops = collect_opcodes(&compute.dwords);
    assert!(ops.contains(&rdna3::pm4::PKT3_ACQUIRE_MEM));
    assert!(ops.contains(&rdna3::pm4::PKT3_SET_SH_REG));
    assert!(ops.contains(&rdna3::pm4::PKT3_DISPATCH_DIRECT));
    assert!(ops.contains(&rdna3::pm4::PKT3_RELEASE_MEM));

    let render = gfx11::encode_render_draw([0.0,0.0,1920.0,1080.0],[0,0,1920,1080], 36, Some(0x0000_0000_8000_2000), 2);
    let rops = collect_opcodes(&render.dwords);
    assert!(rops.contains(&rdna3::metal::gfx11::PKT3_SET_CONTEXT_REG));
    assert!(rops.contains(&rdna3::metal::gfx11::PKT3_DRAW_INDEX_AUTO));
    assert!(rops.contains(&rdna3::pm4::PKT3_RELEASE_MEM));
    assert!(render.dwords.iter().any(|&v| v == 36));
    assert!(render.dwords.iter().any(|&v| v == 0x8000_2000));
}

fn collect_opcodes(dw: &[u32]) -> Vec<u8> {
    let mut ops = Vec::new();
    let mut i = 0usize;
    while i < dw.len() {
        let h = dw[i];
        let ty = h >> 30;
        if ty == 3 {
            let count = ((h >> 16) & 0x3FFF) + 1;
            ops.push(((h >> 8) & 0xFF) as u8);
            i += 1 + count as usize;
        } else {
            i += 1;
        }
    }
    ops
}
