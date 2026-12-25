#!/usr/bin/env python3
"""Deterministic GFX11/RDNA3 register+PM4 generator (Layer 1).

Generates:
  - generated/gfx11_regs.h   (unified C register/field/PM4 source of truth)
  - generated/gfx11_regs.rs  (unified Rust constants inventory)
  - include/rdna3_regs/*.h   (compat shims / PM4 header)
  - driver/gmc/rdna3_gmc_regs.h shim
  - driver/dcn/rdna3_dcn_regs.h shim

Sources (existing in-repo definitions):
  - include/rdna3_regs/{gc,ih,mmhub,nbio,psp,sdma}.h
  - driver/gmc/rdna3_gmc_regs.h
  - driver/dcn/rdna3_dcn_regs.h
  - runtime/src/pm4.rs (encoding anchor for PM4 helpers; opcodes embedded)

Usage:
  python3 tools/gen_regs.py                # write outputs
  python3 tools/gen_regs.py --check         # fail if outputs differ
  python3 tools/gen_regs.py --verify-mesa /path/to/gfx11.json  # optional cross-check
"""
from __future__ import annotations
import argparse, json, os, pathlib, re, sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
GEN_H = ROOT / "generated/gfx11_regs.h"
GEN_RS = ROOT / "generated/gfx11_regs.rs"

BLOCKS = [
    ("gc",    ROOT / "tools/regdefs/gc_regs.h",    "GC (GFX11)"),
    ("ih",    ROOT / "tools/regdefs/ih_regs.h",    "IH v6 (OSSSYS)"),
    ("mmhub", ROOT / "tools/regdefs/mmhub_regs.h", "MMHUB"),
    ("nbio",  ROOT / "tools/regdefs/nbio_regs.h",  "NBIO"),
    ("psp",   ROOT / "tools/regdefs/psp_regs.h",   "PSP/MP0"),
    ("sdma",  ROOT / "tools/regdefs/sdma_regs.h",  "SDMA 6.x"),
    ("gmc",   ROOT / "tools/regdefs/gmc_regs.h",    "GMC/VM (MMHUB+GC VM)"),
    ("dcn",   ROOT / "tools/regdefs/dcn_regs.h",    "DCN 3.2"),
]

SHIM_HEADERS = [
    ROOT / "include/rdna3_regs/gc_regs.h",
    ROOT / "include/rdna3_regs/ih_regs.h",
    ROOT / "include/rdna3_regs/mmhub_regs.h",
    ROOT / "include/rdna3_regs/nbio_regs.h",
    ROOT / "include/rdna3_regs/psp_regs.h",
    ROOT / "include/rdna3_regs/sdma_regs.h",
    ROOT / "driver/gmc/rdna3_gmc_regs.h",
    ROOT / "driver/dcn/rdna3_dcn_regs.h",
]

# PM4 opcodes (must match runtime/src/pm4.rs)
OPCODES = [
    ("PKT3_NOP", 0x10), ("PKT3_SET_BASE", 0x11), ("PKT3_CLEAR_STATE", 0x12),
    ("PKT3_INDEX_BUFFER_SIZE", 0x13), ("PKT3_DISPATCH_DIRECT", 0x15),
    ("PKT3_DISPATCH_INDIRECT", 0x16), ("PKT3_INDIRECT_BUFFER_END", 0x17),
    ("PKT3_ATOMIC_GDS", 0x1D), ("PKT3_OCCLUSION_QUERY", 0x1F),
    ("PKT3_SET_PREDICATION", 0x20), ("PKT3_REG_RMW", 0x21), ("PKT3_COND_EXEC", 0x22),
    ("PKT3_PRED_EXEC", 0x23), ("PKT3_DRAW_INDIRECT", 0x24),
    ("PKT3_DRAW_INDEX_INDIRECT", 0x25), ("PKT3_INDEX_BASE", 0x26),
    ("PKT3_DRAW_INDEX_2", 0x27), ("PKT3_CONTEXT_CONTROL", 0x28),
    ("PKT3_DRAW_INDEX_OFFSET_2", 0x29), ("PKT3_INDEX_TYPE", 0x2A),
    ("PKT3_DRAW_INDEX_INDIRECT_MULTI", 0x2C), ("PKT3_DRAW_INDEX_AUTO", 0x2D),
    ("PKT3_NUM_INSTANCES", 0x2F), ("PKT3_DRAW_INDEX_MULTI_AUTO", 0x30),
    ("PKT3_INDIRECT_BUFFER_PRIV", 0x32), ("PKT3_INDIRECT_BUFFER_CIK", 0x33),
    ("PKT3_STRMOUT_BUFFER_UPDATE", 0x34), ("PKT3_DRAW_INDEX_OFFSET", 0x35),
    ("PKT3_DRAW_INDEX", 0x36), ("PKT3_WRITE_DATA", 0x37),
    ("PKT3_DRAW_INDEX_INDIRECT_COUNT_MULTI", 0x38), ("PKT3_COND_WRITE", 0x45),
    ("PKT3_EVENT_WRITE", 0x46), ("PKT3_EVENT_WRITE_EOP", 0x47),
    ("PKT3_RELEASE_MEM", 0x49), ("PKT3_DMA_DATA", 0x50), ("PKT3_ACQUIRE_MEM", 0x58),
    ("PKT3_SET_UCONFIG_REG", 0x79), ("PKT3_WAIT_REG_MEM", 0x3C),
    ("PKT3_INDIRECT_BUFFER", 0x3F), ("PKT3_COPY_DATA", 0x40),
    ("PKT3_PFP_SYNC_ME", 0x42), ("PKT3_SURFACE_SYNC", 0x43),
    ("PKT3_SET_SH_REG", 0x76), ("PKT3_SET_CONTEXT_REG", 0x69),
]

DEFINE_RE = re.compile(r'^\s*#define\s+([A-Za-z_][A-Za-z0-9_]*(?:\([^)]*\))?)\s*(.*)$')


def parse_defines(path: pathlib.Path):
    defs = []
    for line in path.read_text().splitlines():
        m = DEFINE_RE.match(line)
        if not m:
            continue
        name, val = m.group(1), m.group(2)
        # skip include guards and function-like macros
        if name.endswith('_H') and val == '' :
            continue
        defs.append((name, val, line))
    return defs


def extract_numeric(name: str, val: str):
    # capture simple integer literals (hex/dec) with optional u/U/l/L suffix
    v = val.strip()
    # strip trailing C comment
    if '/*' in v:
        v = v.split('/*', 1)[0].strip()
    if '//' in v:
        v = v.split('//', 1)[0].strip()
    # strip outer parens
    while v.startswith('(') and v.endswith(')'):
        v = v[1:-1].strip()
    m = re.fullmatch(r'(0x[0-9A-Fa-f]+|[-]?\d+)[uUlL]*', v)
    if m:
        try:
            return int(m.group(1), 0)
        except ValueError:
            return None
    # simple shift: (1u << N) or (N << M)
    m = re.fullmatch(r'(0x[0-9A-Fa-f]+|\d+)[uUlL]*\s*<<\s*(0x[0-9A-Fa-f]+|\d+)[uUlL]*', v)
    if m:
        return int(m.group(1), 0) << int(m.group(2), 0)
    return None


def render_c() -> str:
    out = []
    w = out.append
    w("/* GFX11/RDNA3 unified register + PM4 definitions (deterministic).")
    w(" * Generated/maintained by tools/gen_regs.py -- single source of truth inventory.")
    w(" * Sources: in-repo C register headers + PM4 encoding from runtime/src/pm4.rs.")
    w(" * Compatibility: per-block headers in include/rdna3_regs/ and driver dirs are shims.")
    w(" */")
    w("#ifndef GFX11_REGS_H")
    w("#define GFX11_REGS_H")
    w("")
    w("#include <stdint.h>")
    w("")
    w("#ifdef __cplusplus")
    w("extern \"C\" {")
    w("#endif")
    w("")
    w("/* Generic bitfield helpers (mask/shift style: FIELD_MASK / FIELD_SHIFT). */")
    w("#ifndef GFX11_GET_FIELD")
    w("#define GFX11_GET_FIELD(val, field_mask, field_shift) (((uint32_t)(val) & (uint32_t)(field_mask)) >> (uint32_t)(field_shift))")
    w("#endif")
    w("#ifndef GFX11_SET_FIELD")
    w("#define GFX11_SET_FIELD(val, field_mask, field_shift, field_val) (((uint32_t)(val) & ~(uint32_t)(field_mask)) | (((uint32_t)(field_val) << (uint32_t)(field_shift)) & (uint32_t)(field_mask)))")
    w("#endif")
    w("/* Backward-compatible alias used by some existing headers. */")
    w("#ifndef REG_GET_FIELD")
    w("#define REG_GET_FIELD(reg, field) (((reg) & (field ## _MASK)) >> (field ## _SHIFT))")
    w("#endif")
    w("#ifndef REG_SET_FIELD")
    w("#define REG_SET_FIELD(reg, field, val) ((reg) = (((reg) & ~(field ## _MASK)) | (((val) << (field ## _SHIFT)) & (field ## _MASK))))")
    w("#endif")
    w("")
    w("/* ------------------------------------------------------------------ */")
    w("/* PM4 (GFX11 type-3)                                                  */")
    w("/* ------------------------------------------------------------------ */")
    w("#define PKT3_TYPE_SHIFT        30u")
    w("#define PKT3_COUNT_SHIFT       16u")
    w("#define PKT3_OPCODE_SHIFT      8u")
    w("#define PKT3_SHADER_TYPE_SHIFT 1u")
    w("#define PKT3_PREDICATE_SHIFT   0u")
    w("#define PKT3_TYPE_MASK         (3u << PKT3_TYPE_SHIFT)")
    w("#define PKT3_COUNT_MASK        (0x3FFFu << PKT3_COUNT_SHIFT)")
    w("#define PKT3_OPCODE_MASK       (0xFFu << PKT3_OPCODE_SHIFT)")
    w("#define PM4_SH_REG_BASE        0x2C00u")
    w("#define PM4_SH_REG_END         0x3000u")
    w("#define PM4_UCONFIG_REG_BASE   0xC000u")
    w("#define PM4_UCONFIG_REG_END    0xD000u")
    w("#define PM4_WRITE_DATA_DST_MEM 5u")
    for name, val in OPCODES:
        w(f"#define {name:<32} 0x{val:02X}u")
    w("")
    w("static inline uint32_t pkt3_type3(uint8_t opcode, uint32_t body_dwords)")
    w("{")
    w("    return (3u << PKT3_TYPE_SHIFT) | (((body_dwords - 1u) & 0x3FFFu) << PKT3_COUNT_SHIFT) | ((uint32_t)opcode << PKT3_OPCODE_SHIFT);")
    w("}")
    w("static inline uint32_t pkt3_type(uint32_t header) { return (header >> PKT3_TYPE_SHIFT) & 0x3u; }")
    w("static inline uint32_t pkt3_count(uint32_t header) { return ((header >> PKT3_COUNT_SHIFT) & 0x3FFFu) + 1u; }")
    w("static inline uint32_t pkt3_opcode(uint32_t header) { return (header >> PKT3_OPCODE_SHIFT) & 0xFFu; }")
    w("static inline uint32_t pkt3_shader_type(uint32_t header) { return (header >> PKT3_SHADER_TYPE_SHIFT) & 0x1u; }")
    w("static inline uint32_t pkt3_predicate(uint32_t header) { return (header >> PKT3_PREDICATE_SHIFT) & 0x1u; }")
    w("static inline uint32_t pkt3_nop_header(uint32_t body_dwords) { return pkt3_type3(PKT3_NOP, body_dwords); }")
    w("static inline uint32_t pkt3_set_sh_reg_header(uint32_t body_dwords) { return pkt3_type3(PKT3_SET_SH_REG, body_dwords); }")
    w("static inline uint32_t pkt3_set_uconfig_reg_header(uint32_t body_dwords) { return pkt3_type3(PKT3_SET_UCONFIG_REG, body_dwords); }")
    w("static inline uint32_t pkt3_dispatch_direct_header(void) { return pkt3_type3(PKT3_DISPATCH_DIRECT, 4u); }")
    w("static inline uint32_t pkt3_dispatch_indirect_header(void) { return pkt3_type3(PKT3_DISPATCH_INDIRECT, 4u); }")
    w("static inline uint32_t pkt3_write_data_header(uint32_t data_dwords) { return pkt3_type3(PKT3_WRITE_DATA, 3u + data_dwords); }")
    w("static inline uint32_t pkt3_acquire_mem_header(void) { return pkt3_type3(PKT3_ACQUIRE_MEM, 7u); }")
    w("static inline uint32_t pkt3_release_mem_header(void) { return pkt3_type3(PKT3_RELEASE_MEM, 7u); }")
    w("static inline uint32_t pkt3_indirect_buffer_header(void) { return pkt3_type3(PKT3_INDIRECT_BUFFER, 3u); }")
    w("static inline uint32_t pkt3_context_control_header(void) { return pkt3_type3(PKT3_CONTEXT_CONTROL, 2u); }")
    w("static inline uint32_t pkt3_pfp_sync_me_header(void) { return pkt3_type3(PKT3_PFP_SYNC_ME, 1u); }")
    w("static inline uint32_t pkt3_event_write_eop_header(void) { return pkt3_type3(PKT3_EVENT_WRITE_EOP, 7u); }")
    w("static inline uint32_t pkt3_wait_reg_mem_header(void) { return pkt3_type3(PKT3_WAIT_REG_MEM, 6u); }")
    w("static inline uint32_t pkt3_copy_data_header(void) { return pkt3_type3(PKT3_COPY_DATA, 5u); }")
    w("static inline uint32_t pm4_sh_reg_offset(uint32_t reg_byte_offset) { return (reg_byte_offset - PM4_SH_REG_BASE) >> 2; }")
    w("static inline uint32_t pm4_uconfig_reg_offset(uint32_t reg_byte_offset) { return (reg_byte_offset - PM4_UCONFIG_REG_BASE) >> 2; }")
    w("static inline uint32_t pm4_write_data_dw1(void) { return (PM4_WRITE_DATA_DST_MEM << 8) | (1u << 20); }")
    w("static inline uint32_t pm4_release_mem_dw1(uint32_t event_type, uint32_t data_sel, uint32_t int_sel, uint32_t dst_sel) { return (event_type & 0x3Fu) | ((0u & 0xFu) << 8) | ((data_sel & 0x3u) << 29) | ((int_sel & 0x3u) << 24) | ((dst_sel & 0x3u) << 16); }")
    w("static inline uint32_t pm4_event_write_eop_dw1(uint32_t event_index, uint32_t data_sel, uint32_t int_sel) { return (event_index & 0xFu) | ((int_sel & 0x3u) << 24) | ((data_sel & 0x3u) << 29); }")
    w("static inline uint32_t pm4_wait_reg_mem_dw1(uint32_t engine, uint32_t func, uint32_t poll_interval) { return (func & 0x7u) | ((engine & 0x3u) << 8) | ((poll_interval & 0xFFFFu) << 16); }")
    w("static inline uint32_t pm4_copy_data_dw1(uint32_t src_sel, uint32_t dst_sel) { return (src_sel & 0xFu) | ((dst_sel & 0xFu) << 8) | (2u << 20); }")
    w("static inline uint32_t pm4_indirect_buffer_dw3(uint32_t size_dw, uint32_t vmid) { return (size_dw & ((1u << 20) - 1u)) | (vmid << 24); }")
    w("")
    seen_defines = set()
    for key, path, label in BLOCKS:
        w(f"/* ------------------------------------------------------------------ */")
        w(f"/* {label} */")
        w(f"/* Source: {path.relative_to(ROOT).as_posix()} */")
        w(f"/* ------------------------------------------------------------------ */")
        skip_static_data = False
        for raw in path.read_text().splitlines():
            stripped = raw.strip()
            # skip static data definitions (not inline functions) to avoid symbol collisions
            # but keep GMC regdef tables which are part of the public C API.
            if key != 'gmc' and not skip_static_data and stripped.startswith('static ') and 'static inline' not in stripped:
                skip_static_data = True
            if skip_static_data:
                if stripped.endswith(';') or stripped == '};':
                    skip_static_data = False
                continue
            m = DEFINE_RE.match(raw)
            if m:
                name = m.group(1)
                bname = name.split('(')[0]
                # skip duplicate generic helpers (canonical defined above)
                if bname in ('REG_GET_FIELD', 'REG_SET_FIELD'):
                    continue
                # skip PM4 opcodes/constants already emitted in canonical PM4 section
                if bname in {n for n,_ in OPCODES} or bname in ('PKT3_TYPE_SHIFT','PKT3_COUNT_SHIFT','PKT3_OPCODE_SHIFT','PKT3_SHADER_TYPE_SHIFT','PKT3_PREDICATE_SHIFT','PKT3_TYPE_MASK','PKT3_COUNT_MASK','PKT3_OPCODE_MASK','PM4_SH_REG_BASE','PM4_SH_REG_END','PM4_UCONFIG_REG_BASE','PM4_UCONFIG_REG_END','PM4_WRITE_DATA_DST_MEM'):
                    continue
                # PSP protocol command/FW-type IDs conflict with enums in rdna3_psp.h
                if bname.startswith('RDNA3_GFX_CMD_ID_') or bname.startswith('RDNA3_GFX_CTRL_CMD_ID_') or bname.startswith('RDNA3_GFX_FW_TYPE_'):
                    continue
                # dedupe identical macro names globally (keep first)
                if bname in seen_defines:
                    continue
                seen_defines.add(bname)
            w(raw.rstrip())
        w("")
    w("#ifdef __cplusplus")
    w("}")
    w("#endif")
    w("")
    w("#endif /* GFX11_REGS_H */")
    w("")
    return "\n".join(out)


def render_rs() -> str:
    out = []
    w = out.append
    w("// GFX11/RDNA3 unified register + PM4 constants (deterministic).")
    w("// Generated/maintained by tools/gen_regs.py -- single source of truth inventory.")
    w("// This module provides canonical constants; runtime MMIO wrappers remain in runtime/src/regs/mod.rs.")
    w("")
    w("pub mod pm4 {")
    for name, val in OPCODES:
        w(f"    pub const {name}: u8 = 0x{val:02X};")
    w("    pub const PKT3_TYPE_SHIFT: u32 = 30;")
    w("    pub const PKT3_COUNT_SHIFT: u32 = 16;")
    w("    pub const PKT3_OPCODE_SHIFT: u32 = 8;")
    w("    pub const PM4_SH_REG_BASE: u32 = 0x2C00;")
    w("    pub const PM4_SH_REG_END: u32 = 0x3000;")
    w("    pub const PM4_UCONFIG_REG_BASE: u32 = 0xC000;")
    w("    pub const PM4_UCONFIG_REG_END: u32 = 0xD000;")
    w("    pub const fn type3(opcode: u8, body_dwords: u32) -> u32 {")
    w("        (3u32 << PKT3_TYPE_SHIFT) | (((body_dwords - 1) & 0x3FFF) << PKT3_COUNT_SHIFT) | ((opcode as u32) << PKT3_OPCODE_SHIFT)")
    w("    }")
    w("}")
    w("")
    for key, path, label in BLOCKS:
        w(f"pub mod {key} {{")
        w(f"    //! {label} ({path.relative_to(ROOT).as_posix()})")
        seen = set()
        for name, val, raw in parse_defines(path):
            if name in {
                'RDNA3_GC_REGS_H','RDNA3_IH_REGS_H','RDNA3_MMHUB_REGS_H','RDNA3_NBIO_REGS_H',
                'RDNA3_PSP_REGS_H','RDNA3_SDMA_REGS_H','RDNA3_GMC_REGS_H','RDNA3_DCN_REGS_H',
                'REG_GET_FIELD','REG_SET_FIELD'
            }:
                continue
            if name.startswith('RDNA3_GFX_CMD_ID_') or name.startswith('RDNA3_GFX_CTRL_CMD_ID_') or name.startswith('RDNA3_GFX_FW_TYPE_'):
                continue
            n = extract_numeric(name, val)
            if n is None:
                continue
            bname = name.split('(')[0]
            if bname in seen:
                continue
            seen.add(bname)
            # emit as u32 when it fits, else u64
            if 0 <= n <= 0xFFFFFFFF:
                w(f"    pub const {name}: u32 = 0x{n:08X};")
            else:
                w(f"    pub const {name}: u64 = 0x{n:X};")
        w("}")
        w("")
    return "\n".join(out)


def render_c_shim(rel_to_generated: str, guard: str, label: str) -> str:
    return (
        f"/* Compatibility shim: {label}. Canonical source: generated/gfx11_regs.h */\n"
        f"#ifndef GFX11_REGS_H\n"
        f"#include \"{rel_to_generated}\"\n"
        f"#endif /* GFX11_REGS_H */\n"
    )


def render_pm4_shim() -> str:
    # PM4 header is also a generated/managed header; keep it as a shim to unified header
    # but preserve standalone include behavior by including generated unified header.
    return (
        "/* Compatibility shim: PM4 packet defs. Canonical source: generated/gfx11_regs.h */\n"
        "#ifndef RDNA3_PM4_PACKETS_H\n"
        "#define RDNA3_PM4_PACKETS_H\n"
        "#include \"../../generated/gfx11_regs.h\"\n"
        "#endif /* RDNA3_PM4_PACKETS_H */\n"
    )


def write_or_check(path: pathlib.Path, content: str, check: bool) -> bool:
    old = path.read_text() if path.exists() else None
    if check:
        if old != content:
            sys.stderr.write(f"OUT OF DATE: {path}\n")
            return False
        return True
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content)
    print(f"wrote {path.relative_to(ROOT)}")
    return True


def maybe_verify_mesa(path: pathlib.Path) -> None:
    data = json.loads(path.read_text())
    # Best-effort: accept Mesa reg json shapes that map name->offset.
    names = set()
    if isinstance(data, dict):
        for k, v in data.items():
            if isinstance(v, dict):
                names.update(v.keys())
            elif isinstance(k, str):
                names.add(k)
    # Only sanity check a few known GC regs if present.
    expected = {"mmGRBM_STATUS": None, "mmCP_RB0_BASE": None}
    for name in expected:
        if name in names:
            print(f"mesa verify: found {name}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--verify-mesa", help="Optional Mesa gfx11.json path for best-effort cross-check")
    args = ap.parse_args()
    if args.verify_mesa:
        maybe_verify_mesa(pathlib.Path(args.verify_mesa))

    ok = True
    ok &= write_or_check(GEN_H, render_c(), args.check)
    ok &= write_or_check(GEN_RS, render_rs(), args.check)

    # Compatibility shims (C headers) -> generated/gfx11_regs.h
    shim_targets = [
        (ROOT / "include/rdna3_regs/gc_regs.h", "RDNA3_GC_REGS_H", "GC regs"),
        (ROOT / "include/rdna3_regs/ih_regs.h", "RDNA3_IH_REGS_H", "IH regs"),
        (ROOT / "include/rdna3_regs/mmhub_regs.h", "RDNA3_MMHUB_REGS_H", "MMHUB regs"),
        (ROOT / "include/rdna3_regs/nbio_regs.h", "RDNA3_NBIO_REGS_H", "NBIO regs"),
        (ROOT / "include/rdna3_regs/psp_regs.h", "RDNA3_PSP_REGS_H", "PSP regs"),
        (ROOT / "include/rdna3_regs/sdma_regs.h", "RDNA3_SDMA_REGS_H", "SDMA regs"),
        (ROOT / "include/rdna3_regs/pm4_packets.h", "RDNA3_PM4_PACKETS_H", "PM4 packets"),
        (ROOT / "driver/gmc/rdna3_gmc_regs.h", "RDNA3_GMC_REGS_H", "GMC regs"),
        (ROOT / "driver/dcn/rdna3_dcn_regs.h", "RDNA3_DCN_REGS_H", "DCN regs"),
    ]
    for path, guard, label in shim_targets:
        # compute relative path from shim file to generated/gfx11_regs.h
        rel = os.path.relpath(GEN_H, path.parent).replace('\\', '/')
        ok &= write_or_check(path, render_c_shim(rel, guard, label), args.check)

    if args.check:
        if not ok:
            return 1
        print("gen_regs: OK")
        return 0
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
