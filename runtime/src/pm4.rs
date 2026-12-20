//! PM4 type-3 packets for the GFX / compute queues.
//!
//! Header: `[31:30]=3 | [29:16]=count | [15:8]=opcode | [1]=shader_type | [0]=predicate`
//! where `count` = number of body dwords − 1.
//! Opcode values follow the Linux amdgpu / Mesa headers.

pub const PKT3_NOP: u8 = 0x10;
pub const PKT3_DISPATCH_DIRECT: u8 = 0x15;
pub const PKT3_WRITE_DATA: u8 = 0x37;
pub const PKT3_INDIRECT_BUFFER: u8 = 0x3F;
pub const PKT3_ACQUIRE_MEM: u8 = 0x58;
pub const PKT3_SET_SH_REG: u8 = 0x76;

/// Base of the SH register space (byte offset).
pub const SH_REG_BASE: u32 = 0x2C00;
pub const SH_REG_END: u32 = 0x3000;

pub const WRITE_DATA_DST_MEM: u32 = 5;

/// Header of a type-3 packet with `body_dwords` (≥ 1) payload dwords.
pub const fn type3(opcode: u8, body_dwords: u32) -> u32 {
    assert!(body_dwords >= 1 && body_dwords <= 0x4000);
    (3u32 << 30) | (((body_dwords - 1) & 0x3FFF) << 16) | ((opcode as u32) << 8)
}

pub fn nop(out: &mut Vec<u32>, body_dwords: u32) {
    out.push(type3(PKT3_NOP, body_dwords));
    out.extend(std::iter::repeat(0).take(body_dwords as usize));
}

/// Write `data` to GPU virtual address `addr` (confirmed write).
pub fn write_data(out: &mut Vec<u32>, addr: u64, data: &[u32]) {
    assert!(!data.is_empty());
    out.push(type3(PKT3_WRITE_DATA, 3 + data.len() as u32));
    out.push((WRITE_DATA_DST_MEM << 8) | (1 << 20)); // dst_sel | wr_confirm
    out.push(addr as u32);
    out.push((addr >> 32) as u32);
    out.extend_from_slice(data);
}

/// SET_SH_REG: `reg` is the byte offset of the first register in SH space.
pub fn set_sh_reg(out: &mut Vec<u32>, reg: u32, values: &[u32]) {
    assert!(!values.is_empty());
    assert!(reg >= SH_REG_BASE && reg < SH_REG_END && reg % 4 == 0, "reg outside SH space");
    out.push(type3(PKT3_SET_SH_REG, 1 + values.len() as u32));
    out.push((reg - SH_REG_BASE) >> 2);
    out.extend_from_slice(values);
}

pub fn dispatch_direct(out: &mut Vec<u32>, x: u32, y: u32, z: u32, initiator: u32) {
    out.push(type3(PKT3_DISPATCH_DIRECT, 4));
    out.extend_from_slice(&[x, y, z, initiator]);
}

/// Cache flush / invalidate before reading GPU results (gfx10+ layout, 7 body dwords).
/// `gcr_cntl` selects which caches are acted on — verify bits against RADV.
pub fn acquire_mem(out: &mut Vec<u32>, gcr_cntl: u32) {
    out.push(type3(PKT3_ACQUIRE_MEM, 7));
    out.extend_from_slice(&[0, 0xFFFF_FFFF, 0x00FF_FFFF, 0, 0, 0x0A, gcr_cntl]);
}

/// INDIRECT_BUFFER: execute `size_dw` dwords at GPU address `addr` (4-byte aligned).
pub fn indirect_buffer(out: &mut Vec<u32>, addr: u64, size_dw: u32, vmid: u32) {
    assert!(addr % 4 == 0 && size_dw < (1 << 20));
    out.push(type3(PKT3_INDIRECT_BUFFER, 3));
    out.push(addr as u32);
    out.push((addr >> 32) as u32);
    out.push(size_dw | (vmid << 24));
}

pub const PKT3_RELEASE_MEM: u8 = 0x49;
pub const PKT3_SET_UCONFIG_REG: u8 = 0x79;
pub const PKT3_CONTEXT_CONTROL: u8 = 0x28;
pub const PKT3_PFP_SYNC_ME: u8 = 0x42;
pub const PKT3_DISPATCH_INDIRECT: u8 = 0x16;
pub const PKT3_EVENT_WRITE: u8 = 0x46;
pub const PKT3_EVENT_WRITE_EOP: u8 = 0x47;
pub const PKT3_WAIT_REG_MEM: u8 = 0x3C;
pub const PKT3_COPY_DATA: u8 = 0x40;

/// Base of the UCONFIG register space (byte offset).
pub const UCONFIG_REG_BASE: u32 = 0xC000;
pub const UCONFIG_REG_END: u32 = 0xD000;

/// RELEASE_MEM: write a fence value to memory (gfx10+/gfx11 layout, 7 body dwords).
/// `event_type` selects the event (e.g. 0x16=CACHE_FLUSH_AND_INV_TS_EVENT).
/// `data_sel`: 0=none, 1=32-bit, 2=64-bit, 3=GPU clock.
/// `int_sel`: 0=none, 1=interrupt only, 2=interrupt on write confirm.
/// `dst_sel`: 0=mem-mapped reg, 1=TC/L2, 2=memory.
pub fn release_mem(out: &mut Vec<u32>, addr: u64, value: u64, event_type: u32, data_sel: u32, int_sel: u32, dst_sel: u32) {
    let header = (event_type & 0x3f)
        | ((0u32 & 0xf) << 8)   // event_index
        | ((data_sel & 0x3) << 29)
        | ((int_sel & 0x3) << 24)
        | ((dst_sel & 0x3) << 16);
    out.push(type3(PKT3_RELEASE_MEM, 7));
    out.push(header);
    // DW1: selector bits; keep conservative zero.
    out.push(0);
    out.push(addr as u32);
    out.push((addr >> 32) as u32);
    out.push(value as u32);
    out.push((value >> 32) as u32);
    out.push(0); // int_ctxid
}

/// SET_UCONFIG_REG: `reg` is a byte offset in UCONFIG space.
pub fn set_uconfig_reg(out: &mut Vec<u32>, reg: u32, values: &[u32]) {
    assert!(!values.is_empty());
    assert!(reg >= UCONFIG_REG_BASE && reg < UCONFIG_REG_END && reg % 4 == 0, "reg outside UCONFIG space");
    out.push(type3(PKT3_SET_UCONFIG_REG, 1 + values.len() as u32));
    out.push((reg - UCONFIG_REG_BASE) >> 2);
    out.extend_from_slice(values);
}

/// CONTEXT_CONTROL: load/enable control (gfx10+/gfx11). Conservative default: load all, enable all.
pub fn context_control(out: &mut Vec<u32>, load_en: u32, shadow_en: u32) {
    out.push(type3(PKT3_CONTEXT_CONTROL, 2));
    out.push(load_en);
    out.push(shadow_en);
}

/// PFP_SYNC_ME: stall ME until PFP catches up.
pub fn pfp_sync_me(out: &mut Vec<u32>) {
    out.push(type3(PKT3_PFP_SYNC_ME, 1));
    out.push(0);
}

/// DISPATCH_INDIRECT: dispatch using workgroup counts from `addr` (3x u32: x,y,z).
pub fn dispatch_indirect(out: &mut Vec<u32>, addr: u64, initiator: u32) {
    assert!(addr % 4 == 0);
    out.push(type3(PKT3_DISPATCH_INDIRECT, 4));
    out.push(addr as u32);
    out.push((addr >> 32) as u32);
    out.push(initiator);
    out.push(0); // padding/reserved in common encoding
}

/// EVENT_WRITE_EOP: end-of-pipe fence / timestamp write (gfx10+/gfx11 style).
/// `event_index`: 5 for CS_DONE/TS in common usage; `data_sel`: 0 none,1 32,2 64,3 gpu clock.
pub fn event_write_eop(out: &mut Vec<u32>, event_index: u32, data_sel: u32, addr: u64, value: u64, int_sel: u32) {
    out.push(type3(PKT3_EVENT_WRITE_EOP, 7));
    let dw1 = (event_index & 0xF) | ((int_sel & 0x3) << 24) | ((data_sel & 0x3) << 29);
    out.push(dw1);
    out.push((addr as u32) & !0x3); // address lo (dword aligned)
    // DW3: high 16 bits used as addr hi[15:0] in gfx10+; keep full split.
    out.push(((addr >> 32) as u32) & 0xFFFF);
    out.push(value as u32);
    out.push((value >> 32) as u32);
    out.push(0);
    out.push(0);
}

/// WAIT_REG_MEM: poll memory or register until condition is met.
/// `engine`: 0=mem,1=pfp reg space,2=mem-mem (varies by gen) - use 0 for memory.
/// `func`: 0=always,1<,2<=,3==,4!=,5>=,6>.
pub fn wait_reg_mem(out: &mut Vec<u32>, engine: u32, func: u32, addr: u64, ref_value: u32, mask: u32, poll_interval: u32) {
    assert!(func <= 7);
    out.push(type3(PKT3_WAIT_REG_MEM, 6));
    let dw1 = (func & 0x7) | ((0u32 & 0x1) << 4) /*mem_space*/ | ((engine & 0x3) << 8) | ((poll_interval & 0xFFFF) << 16);
    out.push(dw1);
    out.push((addr as u32) & !0x3);
    out.push((addr >> 32) as u32);
    out.push(ref_value);
    out.push(mask);
    out.push(0x00000004); // poll interval / retry (conservative)
}

/// COPY_DATA: copy between src/dst (memory/register). Minimal memory-to-memory 64-bit form.
/// `src_sel`: 0=reg,1=src mem,2=tc/l2,5=imm; `dst_sel`: same domain.
pub fn copy_data(out: &mut Vec<u32>, src_sel: u32, dst_sel: u32, src_addr: u64, dst_addr: u64) {
    out.push(type3(PKT3_COPY_DATA, 5));
    let dw1 = (src_sel & 0xF) | ((dst_sel & 0xF) << 8) | (2u32 << 20) /*count_sel 64-bit*/;
    out.push(dw1);
    out.push(src_addr as u32);
    out.push((src_addr >> 32) as u32);
    out.push(dst_addr as u32);
    out.push((dst_addr >> 32) as u32);
}

/// Basic PM4 validation: checks packet headers, sizes and SH register range.
/// Returns Ok(()) or Err(message).
pub fn validate_pm4(dw: &[u32]) -> Result<(), String> {
    let mut i = 0usize;
    while i < dw.len() {
        let hdr = dw[i];
        let ty = hdr >> 30;
        if ty != 3 {
            return Err(format!("pm4: unsupported packet type {} at dword {}", ty, i));
        }
        let count = ((hdr >> 16) & 0x3FFF) as usize + 1;
        let op = ((hdr >> 8) & 0xFF) as u8;
        if i + 1 + count > dw.len() {
            return Err(format!("pm4: truncated packet op=0x{op:02x} at dword {i}"));
        }
        match op {
            PKT3_SET_SH_REG => {
                if count < 2 { return Err("pm4: SET_SH_REG too small".into()); }
                let reg = SH_REG_BASE + (dw[i + 1] << 2);
                let n = count - 1;
                let end = reg + ((n as u32 - 1) * 4);
                if reg < SH_REG_BASE || end >= SH_REG_END {
                    return Err(format!("pm4: SET_SH_REG out of range 0x{reg:x}"));
                }
            }
            PKT3_SET_UCONFIG_REG => {
                if count < 2 { return Err("pm4: SET_UCONFIG_REG too small".into()); }
                let reg = UCONFIG_REG_BASE + (dw[i + 1] << 2);
                let n = count - 1;
                let end = reg + ((n as u32 - 1) * 4);
                if reg < UCONFIG_REG_BASE || end >= UCONFIG_REG_END {
                    return Err(format!("pm4: SET_UCONFIG_REG out of range 0x{reg:x}"));
                }
            }
            PKT3_INDIRECT_BUFFER => {
                if count != 3 { return Err("pm4: INDIRECT_BUFFER expects 3 body dwords".into()); }
                let addr = (dw[i + 1] as u64) | ((dw[i + 2] as u64) << 32);
                let size_dw = dw[i + 3] & 0xFFFFF;
                if (addr & 3) != 0 { return Err("pm4: INDIRECT_BUFFER addr not 4-byte aligned".into()); }
                if size_dw == 0 { return Err("pm4: INDIRECT_BUFFER size_dw is 0".into()); }
            }
            PKT3_DISPATCH_DIRECT => {
                if count != 4 { return Err("pm4: DISPATCH_DIRECT expects 4 body dwords".into()); }
            }
            PKT3_DISPATCH_INDIRECT => {
                if count < 2 { return Err("pm4: DISPATCH_INDIRECT too small".into()); }
                let addr = (dw[i + 1] as u64) | ((dw[i + 2] as u64) << 32);
                if (addr & 3) != 0 { return Err("pm4: DISPATCH_INDIRECT addr not 4-byte aligned".into()); }
            }
            PKT3_WRITE_DATA => {
                if count < 4 { return Err("pm4: WRITE_DATA too small".into()); }
            }
            PKT3_RELEASE_MEM | PKT3_ACQUIRE_MEM => {
                if count != 7 { return Err(format!("pm4: op 0x{op:02x} expects 7 body dwords")); }
            }
            PKT3_NOP | PKT3_CONTEXT_CONTROL | PKT3_PFP_SYNC_ME | PKT3_EVENT_WRITE |
            PKT3_EVENT_WRITE_EOP | PKT3_WAIT_REG_MEM | PKT3_COPY_DATA => {
                /* known opcodes; size is packet-specific but header count is authoritative */
            }
            _ => {
                /* Unknown opcodes are allowed to pass (forward-compat), but header is well-formed. */
            }
        }
        i += 1 + count;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn known_headers() {
        // PACKET3(NOP, 0) / PACKET3(DISPATCH_DIRECT, 3) from amdgpu
        assert_eq!(type3(PKT3_NOP, 1), 0xC000_1000);
        assert_eq!(type3(PKT3_DISPATCH_DIRECT, 4), 0xC003_1500);
    }

    #[test]
    fn set_sh_reg_encoding() {
        let mut v = Vec::new();
        set_sh_reg(&mut v, 0x2E0C, &[1, 2]);
        assert_eq!(v, vec![type3(PKT3_SET_SH_REG, 3), (0x2E0C - 0x2C00) >> 2, 1, 2]);
    }

    #[test]
    fn write_data_splits_address() {
        let mut v = Vec::new();
        write_data(&mut v, 0x0000_0012_3456_7890, &[0xAA]);
        assert_eq!(v[2], 0x3456_7890);
        assert_eq!(v[3], 0x12);
        assert_eq!(v.len(), 5);
    }

    #[test]
    #[should_panic]
    fn sh_reg_range_checked() {
        set_sh_reg(&mut Vec::new(), 0x1000, &[0]);
    }

    #[test]
    fn validate_accepts_basic_stream() {
        let mut v = Vec::new();
        nop(&mut v, 1);
        write_data(&mut v, 0x1000, &[0x11, 0x22]);
        dispatch_direct(&mut v, 4, 1, 1, 1);
        indirect_buffer(&mut v, 0x2000, 8, 0);
        release_mem(&mut v, 0x3000, 1, 0x16, 2, 0, 2);
        validate_pm4(&v).unwrap();
    }

    #[test]
    fn validate_rejects_bad_indirect() {
        let mut v = Vec::new();
        // manually craft bad aligned addr
        v.push(type3(PKT3_INDIRECT_BUFFER, 3));
        v.push(0x2002);
        v.push(0);
        v.push(8);
        assert!(validate_pm4(&v).is_err());
    }

    #[test]
    fn new_packets_encode_headers() {
        let mut v = Vec::new();
        context_control(&mut v, 0x3, 0x3);
        pfp_sync_me(&mut v);
        set_uconfig_reg(&mut v, UCONFIG_REG_BASE, &[0xAA]);
        dispatch_indirect(&mut v, 0x100, 1);
        wait_reg_mem(&mut v, 0, 3, 0x2000, 1, 0xFFFFFFFF, 10);
        copy_data(&mut v, 5, 1, 0x1000, 0x2000);
        event_write_eop(&mut v, 5, 2, 0x3000, 0xBEEF, 0);
        validate_pm4(&v).unwrap();
    }
}
