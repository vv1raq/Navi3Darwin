#![cfg(feature = "accel")]

use std::ffi::{c_char, c_void};
use std::path::PathBuf;

#[repr(C)]
struct StateSnapshot { pc:u32,scc:u32,vcc:u32,exec_mask:u32, sgpr:[u32;128], vgpr:[[u32;256];32] }
type WaveCreate = unsafe extern "C" fn(*const c_char, u32, u32) -> *mut c_void;
type WaveStep = unsafe extern "C" fn(*mut c_void) -> i32;
type WaveGetSnapshot = unsafe extern "C" fn(*const c_void, *mut StateSnapshot);
type WaveFree = unsafe extern "C" fn(*mut c_void);

fn remu_lib_candidates() -> Vec<PathBuf> {
    let mut out = Vec::new();
    if let Ok(p) = std::env::var("REMU_LIB") { if !p.is_empty() { out.push(PathBuf::from(p)); } }
    let root = PathBuf::from(env!("CARGO_MANIFEST_DIR")).parent().map(|p| p.to_path_buf()).unwrap_or_else(|| PathBuf::from("."));
    let release = root.join("build").join("remu").join("target").join("release");
    out.push(release.join("remu.dll")); out.push(release.join("libremu.so")); out.push(release.join("libremu.dylib"));
    out
}
struct Remu { _lib: libloading::Library, wave_create: WaveCreate, wave_step: WaveStep, wave_get_snapshot: WaveGetSnapshot, wave_free: WaveFree }
impl Remu {
    fn load() -> Option<Self> {
        let path = remu_lib_candidates().into_iter().find(|p| p.is_file())?;
        unsafe {
            let lib = libloading::Library::new(&path).ok()?;
            let wave_create = *lib.get::<WaveCreate>(b"wave_create\0").ok()?;
            let wave_step = *lib.get::<WaveStep>(b"wave_step\0").ok()?;
            let wave_get_snapshot = *lib.get::<WaveGetSnapshot>(b"wave_get_snapshot\0").ok()?;
            let wave_free = *lib.get::<WaveFree>(b"wave_free\0").ok()?;
            Some(Self { _lib: lib, wave_create, wave_step, wave_get_snapshot, wave_free })
        }
    }
    fn run_kernel(&self, kernel: &[u32], n_lanes: u32) -> StateSnapshot {
        let mut snap = Box::new(StateSnapshot { pc:0,scc:0,vcc:0,exec_mask:0,sgpr:[0;128],vgpr:[[0;256];32] });
        let ctx = unsafe { (self.wave_create)(kernel.as_ptr() as *const c_char, (kernel.len()*4) as u32, n_lanes) };
        assert!(!ctx.is_null(), "remu wave_create returned null");
        let mut steps = 0;
        let rc = loop {
            let rc = unsafe { (self.wave_step)(ctx) };
            if rc == -1 || rc == 1 { break rc; }
            assert!(rc >= 0, "remu wave_step failed with {rc}");
            steps += 1;
            assert!(steps < 4096, "remu kernel did not terminate");
        };
        unsafe { (self.wave_get_snapshot)(ctx, &mut *snap as *mut StateSnapshot) };
        unsafe { (self.wave_free)(ctx) };
        assert_eq!(rc, -1, "kernel should terminate via s_endpgm");
        *snap
    }
}

#[test]
fn msl_compute_compiled_to_gfx11_runs_on_remu_or_skips() {
    let msl = r#"
kernel void add1(device uint* buf [[buffer(0)]], uint id [[thread_position_in_grid]]) {
    buf[id] = buf[id] + 1;
}
"#;
    let bin = rdna3::shader::gfx11_isa::compile_msl(msl, "compute", Some("add1")).expect("compile");
    assert!(bin.code.contains(&rdna3::shader::gfx11_isa::OP_S_ENDPGM));

    let Some(remu) = Remu::load() else {
        eprintln!("SKIP msl_compute_compiled_to_gfx11_runs_on_remu_or_skips: remu cdylib not found (run `make test-remu` or set REMU_LIB)");
        return;
    };

    // The minimal MSL->GFX11 lowering emits global/buffer memory ops for compute kernels.
    // The remu build used as ISA oracle here is validated for SALU/VALU semantics and may
    // segfault on unsupported memory instruction forms. Only execute memory-free kernels.
    let has_memory_ops = bin.code.windows(2).any(|w| {
        let hi = w[0] >> 26;
        // SMEM/FLAT/GLOBAL/BUFFER encoding families (coarse check)
        matches!(hi, 0b111101 | 0b110111 | 0b111011 | 0b111110)
    });
    if has_memory_ops {
        // Still validate the compiled binary shape; execution is skipped for remu safety.
        let dis = rdna3::shader::gfx11_isa::disassemble(&bin.code);
        assert!(dis.contains("s_endpgm"), "disassembly missing s_endpgm: {dis}");
        eprintln!("SKIP execution: compiled kernel contains memory ops not supported by remu oracle; compile/disasm validated");
        return;
    }

    let snap = remu.run_kernel(&bin.code, 1);
    let end_pc = bin.code.iter().position(|&w| w == rdna3::shader::gfx11_isa::OP_S_ENDPGM).unwrap() as u32;
    assert_eq!(snap.pc, end_pc);
}
