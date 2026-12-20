//! Mocked runtime<->kext contract tests.
//!
//! These run on any host (no macOS kext, no GPU). They model the kext-side
//! validation contract and ensure runtime-produced payloads are acceptable.

use rdna3::pm4;
use rdna3::proto;

#[derive(Debug)]
struct MockKext {
    rings: [u32; proto::MAX_RINGS],
    bound_vmid: [u32; proto::MAX_RINGS],
}

impl MockKext {
    fn new() -> Self {
        Self { rings: [0; proto::MAX_RINGS], bound_vmid: [0; proto::MAX_RINGS] }
    }

    // Mirrors the kext contract: submit requires bound VMID, non-empty dword count,
    // and a PM4 stream that passes basic validation.
    fn submit(&mut self, ring: usize, pm4_dw: &[u32]) -> Result<u32, &'static str> {
        if ring >= proto::MAX_RINGS { return Err("bad ring"); }
        if self.bound_vmid[ring] == 0 { return Err("notready"); }
        if pm4_dw.is_empty() { return Err("empty"); }
        pm4::validate_pm4(pm4_dw).map_err(|_| "bad pm4")?;
        self.rings[ring] = self.rings[ring].wrapping_add(1);
        Ok(self.rings[ring])
    }

    fn bind_vmid(&mut self, ring: usize, vmid: u32) -> Result<(), &'static str> {
        if ring >= proto::MAX_RINGS || vmid > 15 { return Err("bad arg"); }
        self.bound_vmid[ring] = vmid;
        Ok(())
    }
}

#[test]
fn mock_kext_submit_contract() {
    let mut kext = MockKext::new();
    let mut ib = Vec::new();
    pm4::nop(&mut ib, 1);
    pm4::write_data(&mut ib, 0x1000, &[1]);
    pm4::validate_pm4(&ib).unwrap();

    // No VMID bound => not ready (matches driver behavior).
    assert_eq!(kext.submit(0, &ib).unwrap_err(), "notready");

    kext.bind_vmid(0, 3).unwrap();
    let seq = kext.submit(0, &ib).unwrap();
    assert_eq!(seq, 1);

    // Empty submission rejected.
    assert_eq!(kext.submit(0, &[]).unwrap_err(), "empty");

    // Bad PM4 rejected.
    assert_eq!(kext.submit(0, &[0xDEAD_BEEF]).unwrap_err(), "bad pm4");
}

#[test]
fn mock_kext_rejects_unbound_or_bad_ring() {
    let mut kext = MockKext::new();
    let mut ib = Vec::new();
    pm4::nop(&mut ib, 1);
    assert!(kext.bind_vmid(99, 1).is_err());
    assert!(kext.submit(99, &ib).is_err());
}

#[test]
fn proto_ring_info_defaults_are_zeroed() {
    let r = proto::Ring::default();
    assert_eq!(r.index, 0);
    assert_eq!(r.wptr, 0);
    assert_eq!(r.rptr, 0);
    assert_eq!(r.vmid, 0);
}

#[test]
fn pm4_dispatch_and_fence_stream_is_valid() {
    let mut stream = Vec::new();
    pm4::context_control(&mut stream, 0x3, 0x3);
    pm4::set_sh_reg(&mut stream, pm4::SH_REG_BASE, &[0x1234_5678]);
    pm4::dispatch_direct(&mut stream, 1, 1, 1, 1);
    pm4::acquire_mem(&mut stream, 0);
    pm4::release_mem(&mut stream, 0x8000, 1, 0x16, 2, 0, 2);
    pm4::validate_pm4(&stream).unwrap();

    // The mock kext accepts it once bound.
    let mut kext = MockKext::new();
    kext.bind_vmid(0, 1).unwrap();
    assert_eq!(kext.submit(0, &stream).unwrap(), 1);
}
