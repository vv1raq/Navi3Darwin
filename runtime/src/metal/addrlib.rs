//! Pure-Rust mirror of driver/gmc/rdna3_addrlib layout rules (GFX11 surface tiling/DCC).
//! Deterministic and verified by unit tests (kept in sync with C implementation).

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SurfaceFormat {
    Bgra8Unorm,
    Rgba16Float,
    Depth32Float,
    Bc1,
    Bc3,
    Bc5,
    Bc7,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SwizzleMode {
    Linear,
    Sw64kbSX,
    Sw64kbRX,
}

#[derive(Clone, Copy, Debug)]
pub struct SurfaceDesc {
    pub width: u32,
    pub height: u32,
    pub depth: u32,
    pub levels: u32,
    pub format: SurfaceFormat,
    pub swizzle: SwizzleMode,
    pub dcc: bool,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct SurfaceLayout {
    pub size: u64,
    pub pitch_bytes: u64,
    pub slice_bytes: u64,
    pub dcc_offset: u64,
    pub dcc_size: u64,
    pub bpp: u32,
    pub block_w: u32,
    pub block_h: u32,
    pub block_bytes: u32,
}

fn align_up(v: u64, a: u64) -> u64 { if a == 0 { v } else { (v + (a - 1)) & !(a - 1) } }

pub fn format_info(fmt: SurfaceFormat) -> (u32,u32,u32,u32) { // bpp,bw,bh,bb
    match fmt {
        SurfaceFormat::Bgra8Unorm => (32,1,1,4),
        SurfaceFormat::Rgba16Float => (64,1,1,8),
        SurfaceFormat::Depth32Float => (32,1,1,4),
        SurfaceFormat::Bc1 => (4,4,4,8),
        SurfaceFormat::Bc3 => (8,4,4,16),
        SurfaceFormat::Bc5 => (8,4,4,16),
        SurfaceFormat::Bc7 => (8,4,4,16),
    }
}

fn level_size(w:u32,h:u32,bw:u32,bh:u32,bb:u32,pitch_align:u64,slice_align:u64) -> (u64,u64) {
    let cols = u64::from(w).div_ceil(bw.into());
    let mut rows = u64::from(h).div_ceil(bh.into());
    if slice_align == 65536 { rows = align_up(rows, 256); }
    let pitch = align_up(cols * u64::from(bb), pitch_align);
    (pitch.checked_mul(rows).unwrap_or(0), pitch)
}

pub fn compute(desc: &SurfaceDesc) -> SurfaceLayout {
    if desc.levels > 32 || desc.width == 0 || desc.height == 0 || desc.depth == 0 {
        return SurfaceLayout::default();
    }
    let (bpp,bw,bh,bb) = format_info(desc.format);
    let pitch_align = 256u64;
    let slice_align = if desc.swizzle == SwizzleMode::Linear { 256u64 } else { 65536u64 };
    let levels = desc.levels.max(1);
    let mut total = 0u64;
    let mut pitch0 = 0u64;
    let mut slice0 = 0u64;
    for mip in 0..levels {
        let w = (desc.width >> mip).max(1);
        let h = (desc.height >> mip).max(1);
        let (sz,pitch) = level_size(w,h,bw,bh,bb,pitch_align,slice_align);
        if mip == 0 { pitch0 = pitch; slice0 = sz; }
        if sz == 0 || sz > (u64::MAX - total) / u64::from(desc.depth) {
            return SurfaceLayout::default();
        }
        total += sz * u64::from(desc.depth);
    }
    let (dcc_offset, dcc_size, total2) = if desc.dcc {
        let dcc_align = 4096u64;
        if total > u64::MAX - (dcc_align - 1) { return SurfaceLayout::default(); }
        let surface_bytes = align_up(total, dcc_align);
        let tiles = total / 256;
        let dcc_size = align_up(tiles, dcc_align);
        let Some(size) = surface_bytes.checked_add(dcc_size) else { return SurfaceLayout::default() };
        (surface_bytes, dcc_size, size)
    } else {
        (0, 0, align_up(total, 256))
    };
    SurfaceLayout { size: total2, pitch_bytes: pitch0, slice_bytes: slice0, dcc_offset, dcc_size, bpp, block_w: bw, block_h: bh, block_bytes: bb }
}

pub fn addr(layout: &SurfaceLayout, desc: &SurfaceDesc, x:u32, y:u32, mip:u32) -> u64 {
    if mip >= desc.levels.max(1) || layout.size == 0 || *layout != compute(desc) {
        return u64::MAX;
    }
    let (.., bw,bh,bb) = (layout.bpp, layout.block_w, layout.block_h, layout.block_bytes);
    let w = (desc.width >> mip).max(1);
    let h = (desc.height >> mip).max(1);
    if x >= w || y >= h { return u64::MAX; }
    let levels = desc.levels.max(1);
    let pitch_align = 256u64;
    let slice_align = if desc.swizzle == SwizzleMode::Linear { 256u64 } else { 65536u64 };
    let mut base = 0u64;
    for m in 0..mip.min(levels) {
        let mw = (desc.width >> m).max(1);
        let mh = (desc.height >> m).max(1);
        base += level_size(mw,mh,bw,bh,bb,pitch_align,slice_align).0 * desc.depth.max(1) as u64;
    }
    let (slice,pitch) = level_size(w,h,bw,bh,bb,pitch_align,slice_align);
    let bx = (x / bw) as u64;
    let by = (y / bh) as u64;
    let linear = base + by * pitch + bx * bb as u64;
    if desc.swizzle == SwizzleMode::Linear { return linear; }
    let x_bytes = bx * bb as u64;
    let tile_x = x_bytes / 256;
    let tile_y = by / 256;
    let mut in_x = x_bytes % 256;
    let in_y = by % 256;
    let tiles_per_row = (pitch + 255) / 256;
    let tile_base = base + (tile_y * tiles_per_row + tile_x) * 65536u64;
    if desc.swizzle == SwizzleMode::Sw64kbRX {
        in_x = (in_x ^ ((in_y & 0x1F) * 8)) & 0xFF;
    }
    let a = tile_base + in_y * 256 + in_x;
    if a >= base + slice { linear } else { a }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn bgra8_linear_layout_and_addr() {
        let d = SurfaceDesc { width:1920, height:1080, depth:1, levels:1, format:SurfaceFormat::Bgra8Unorm, swizzle:SwizzleMode::Linear, dcc:false };
        let l = compute(&d);
        assert!(l.pitch_bytes >= 7680);
        assert_eq!(l.pitch_bytes % 256, 0);
        assert_eq!(addr(&l,&d,0,0,0), 0);
        assert_eq!(addr(&l,&d,1,0,0), 4);
        assert_eq!(addr(&l,&d,0,1,0), l.pitch_bytes);
    }

    #[test]
    fn bc7_swizzled_dcc_offsets() {
        let d = SurfaceDesc { width:1024, height:1024, depth:1, levels:1, format:SurfaceFormat::Bc7, swizzle:SwizzleMode::Sw64kbRX, dcc:true };
        let l = compute(&d);
        assert_eq!(l.block_w,4); assert_eq!(l.block_h,4); assert_eq!(l.block_bytes,16);
        assert!(l.dcc_offset > 0);
        assert_eq!(l.dcc_offset % 4096, 0);
        assert_eq!(l.dcc_size % 4096, 0);
        assert_eq!(l.size, l.dcc_offset + l.dcc_size);
        let a = addr(&l,&d,128,64,0);
        assert!(a < l.dcc_offset);
    }

    #[test]
    fn mip_offset_is_after_previous_slice() {
        let d = SurfaceDesc { width:512, height:512, depth:1, levels:4, format:SurfaceFormat::Rgba16Float, swizzle:SwizzleMode::Sw64kbSX, dcc:false };
        let l = compute(&d);
        assert_eq!(l.slice_bytes % 65536, 0);
        let m1 = addr(&l,&d,0,0,1);
        assert!(m1 >= l.slice_bytes);
    }
}
