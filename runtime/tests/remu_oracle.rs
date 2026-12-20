//! RDNA3 ISA oracle tests backed by remu (https://github.com/Qazalin/remu).
//!
//! remu is an external RDNA3 shader ISA emulator. It is optional: the tests
//! locate its cdylib via `REMU_LIB` or `build/remu/target/release/...`, and
//! print `SKIP` when it has not been built (see `make test-remu`).
//!
//! The kernels below are hand-encoded gfx1100 instruction words so the tests
//! do not depend on llvm-mc. They serve as an executable reference for the
//! SALU/VALU semantics the shader pipeline lowers to.

use std::ffi::{c_char, c_void};
use std::path::PathBuf;

/// C layout of remu's `StateSnapshot` (see remu `src/state.rs`).
#[repr(C)]
struct StateSnapshot {
    pc: u32,
    scc: u32,
    vcc: u32,
    exec_mask: u32,
    sgpr: [u32; 128],
    vgpr: [[u32; 256]; 32],
}

type WaveCreate = unsafe extern "C" fn(*const c_char, u32, u32) -> *mut c_void;
type WaveStep = unsafe extern "C" fn(*mut c_void) -> i32;
type WaveGetSnapshot = unsafe extern "C" fn(*const c_void, *mut StateSnapshot);
type WaveFree = unsafe extern "C" fn(*mut c_void);

const END_PRG: u32 = 0xbfb0_0000;

/// SOPK `s_mov_b32 sdst, simm16` (op 0, sign-extended immediate).
fn s_mov_b32(sdst: u8, simm16: i16) -> u32 {
    0xb000_0000 | ((sdst as u32) << 16) | (simm16 as u16 as u32)
}

/// SOP2 with the given 7-bit opcode (op 0 = s_add_u32, 1 = s_sub_u32, ...).
fn sop2(op: u8, sdst: u8, ssrc0: u8, ssrc1: u8) -> u32 {
    0x8000_0000
        | ((op as u32) << 23)
        | ((sdst as u32) << 16)
        | ((ssrc1 as u32) << 8)
        | ssrc0 as u32
}

/// VOP1 with the given 8-bit opcode (op 1 = v_mov_b32).
fn vop1(op: u8, vdst: u8, src: u16) -> u32 {
    (0x3f << 25) | ((vdst as u32) << 17) | ((op as u32) << 9) | (src as u32 & 0x1ff)
}

/// VOP2 with the given 6-bit opcode (op 11 = v_mul_lo_u32).
/// `src0` is the 9-bit first source (SGPR/literal/VGPR), `vsrc1` is the
/// 8-bit VGPR index of the second source.
fn vop2(op: u8, vdst: u8, vsrc1: u8, src0: u16) -> u32 {
    ((op as u32 & 0x3f) << 25)
        | ((vdst as u32) << 17)
        | ((vsrc1 as u32) << 9)
        | (src0 as u32 & 0x1ff)
}

fn remu_lib_candidates() -> Vec<PathBuf> {
    let mut out = Vec::new();
    if let Ok(p) = std::env::var("REMU_LIB") {
        if !p.is_empty() {
            out.push(PathBuf::from(p));
        }
    }
    let root = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .map(|p| p.to_path_buf())
        .unwrap_or_else(|| PathBuf::from("."));
    let release = root.join("build").join("remu").join("target").join("release");
    out.push(release.join("remu.dll"));
    out.push(release.join("libremu.so"));
    out.push(release.join("libremu.dylib"));
    out
}

struct Remu {
    _lib: libloading::Library,
    wave_create: WaveCreate,
    wave_step: WaveStep,
    wave_get_snapshot: WaveGetSnapshot,
    wave_free: WaveFree,
}

impl Remu {
    fn load() -> Option<Self> {
        let path = remu_lib_candidates().into_iter().find(|p| p.is_file())?;
        let lib = unsafe { libloading::Library::new(&path) }.ok()?;
        unsafe {
            let wave_create = *lib.get::<WaveCreate>(b"wave_create\0").ok()?;
            let wave_step = *lib.get::<WaveStep>(b"wave_step\0").ok()?;
            let wave_get_snapshot = *lib
                .get::<WaveGetSnapshot>(b"wave_get_snapshot\0")
                .ok()?;
            let wave_free = *lib.get::<WaveFree>(b"wave_free\0").ok()?;
            Some(Self {
                _lib: lib,
                wave_create,
                wave_step,
                wave_get_snapshot,
                wave_free,
            })
        }
    }

    fn run_kernel(&self, kernel: &[u32], n_lanes: u32) -> StateSnapshot {
        let mut snap = Box::new(StateSnapshot {
            pc: 0,
            scc: 0,
            vcc: 0,
            exec_mask: 0,
            sgpr: [0; 128],
            vgpr: [[0; 256]; 32],
        });
        let ctx = unsafe {
            (self.wave_create)(
                kernel.as_ptr() as *const c_char,
                (kernel.len() * 4) as u32,
                n_lanes,
            )
        };
        assert!(!ctx.is_null(), "remu wave_create returned null");
        let mut steps = 0;
        let rc = loop {
            let rc = unsafe { (self.wave_step)(ctx) };
            if rc == -1 || rc == 1 {
                break rc;
            }
            assert!(rc >= 0, "remu wave_step failed with {rc}");
            steps += 1;
            assert!(steps < 1024, "remu kernel did not terminate");
        };
        unsafe { (self.wave_get_snapshot)(ctx, &mut *snap as *mut StateSnapshot) };
        unsafe { (self.wave_free)(ctx) };
        assert_eq!(rc, -1, "kernel should terminate via s_endpgm");
        *snap
    }
}

#[test]
fn remu_rdna3_salu_semantics() {
    let Some(remu) = Remu::load() else {
        eprintln!(
            "SKIP remu_rdna3_salu_semantics: remu cdylib not found \
             (run `make test-remu` or set REMU_LIB)"
        );
        return;
    };
    // s2 = 10; s3 = 20; s4 = s2 + s3; s5 = s4 << 2; s6 = s5 - s2; endpgm
    let kernel = [
        s_mov_b32(2, 10),
        s_mov_b32(3, 20),
        sop2(0, 4, 2, 3),
        sop2(8, 5, 4, 130), // literal 2 encoded as 128 + 2
        sop2(1, 6, 5, 2),
        END_PRG,
    ];
    let snap = remu.run_kernel(&kernel, 1);
    assert_eq!(snap.pc, 5, "pc should stop at s_endpgm");
    assert_eq!(snap.sgpr[2], 10);
    assert_eq!(snap.sgpr[3], 20);
    assert_eq!(snap.sgpr[4], 30);
    assert_eq!(snap.sgpr[5], 120);
    assert_eq!(snap.sgpr[6], 110);
    assert_eq!(snap.scc, 0, "s_sub_u32 120-10 has no borrow");
}

#[test]
fn remu_rdna3_valu_semantics() {
    let Some(remu) = Remu::load() else {
        eprintln!(
            "SKIP remu_rdna3_valu_semantics: remu cdylib not found \
             (run `make test-remu` or set REMU_LIB)"
        );
        return;
    };
    // s2 = 20; v1 = s2; v2 = s2 * v1; v3 = v2; endpgm
    let kernel = [
        s_mov_b32(2, 20),
        vop1(1, 1, 2),       // v_mov_b32 v1, s2
        vop2(11, 2, 1, 2),   // v_mul_lo_u32 v2, s2, v1
        vop1(1, 3, 256 + 2), // v_mov_b32 v3, v2
        END_PRG,
    ];
    let snap = remu.run_kernel(&kernel, 1);
    assert_eq!(snap.pc, 4, "pc should stop at s_endpgm");
    assert_eq!(snap.vgpr[0][1], 20);
    assert_eq!(snap.vgpr[0][2], 400);
    assert_eq!(snap.vgpr[0][3], 400);
}
