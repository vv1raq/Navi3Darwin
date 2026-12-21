use rdna3::pm4;
use rdna3::proto;

#[test]
fn proto_sizes_and_alignment_are_stable() {
    assert_eq!(core::mem::size_of::<proto::Info>(), 72);
    assert_eq!(core::mem::align_of::<proto::Info>(), 8);
    assert_eq!(core::mem::size_of::<proto::IpSummary>(), 32);
    assert_eq!(core::mem::size_of::<proto::IpEntry>(), 8 + 4 * proto::IP_MAX_BASES);
    assert_eq!(core::mem::size_of::<proto::SmuInfo>(), 32);
    assert_eq!(core::mem::size_of::<proto::GmcInfo>(), 88);
    assert_eq!(core::mem::size_of::<proto::PspInfo>(), 32);
    assert_eq!(core::mem::size_of::<proto::Ring>(), 64);
    assert_eq!(core::mem::size_of::<proto::IhStats>(), 112);
    assert_eq!(core::mem::size_of::<proto::DcnPipe>(), 80);
    assert_eq!(core::mem::size_of::<proto::DcnModeSet>(), 56);
}

#[test]
fn selector_ids_are_stable() {
    // ABI selectors are a userspace<->kext contract; must match common/RDNA3Shared.h.
    assert_eq!(proto::Selector::GetInfo as u32, 0);
    assert_eq!(proto::Selector::ReadReg as u32, 1);
    assert_eq!(proto::Selector::AllocDma as u32, 3);
    assert_eq!(proto::Selector::FreeDma as u32, 4);
    assert_eq!(proto::Selector::LoadFirmware as u32, 10);
    assert_eq!(proto::Selector::LoadFirmwareVram as u32, 11);
    assert_eq!(proto::Selector::MesCreateQueue as u32, 19);
    assert_eq!(proto::Selector::MesDestroyQueue as u32, 20);
    assert_eq!(proto::Selector::MesSuspendQueue as u32, 21);
    assert_eq!(proto::Selector::MesResumeQueue as u32, 22);
    assert_eq!(proto::Selector::Submit as u32, 23);
    assert_eq!(proto::Selector::GetRingHead as u32, 24);
    assert_eq!(proto::Selector::GetDcnInfo as u32, 25);
    assert_eq!(proto::Selector::GetIhStats as u32, 27);
    assert_eq!(proto::Selector::GetGfxStatus as u32, 29);
    assert_eq!(proto::Selector::GfxReset as u32, 30);
    assert_eq!(proto::Selector::GetMesStatus as u32, 32);
    assert_eq!(proto::Selector::GetSdmaStatus as u32, 33);
    assert_eq!(proto::Selector::GpuReset as u32, 43);
    assert_eq!(proto::Selector::GpuRecovery as u32, 44);
    assert_eq!(proto::Selector::RecoverSource as u32, 45);
}

#[test]
fn pm4_rejects_truncated_and_bad_packets() {
    // Truncated header-only packet.
    let bad = vec![pm4::type3(pm4::PKT3_DISPATCH_DIRECT, 4)];
    assert!(pm4::validate_pm4(&bad).is_err());

    // Bad type (type-2 is not supported here).
    let bad = vec![0u32];
    assert!(pm4::validate_pm4(&bad).is_err());

    // INDIRECT_BUFFER unaligned address.
    let mut v = Vec::new();
    v.push(pm4::type3(pm4::PKT3_INDIRECT_BUFFER, 3));
    v.push(2); // misaligned
    v.push(0);
    v.push(8);
    assert!(pm4::validate_pm4(&v).is_err());

    // INDIRECT_BUFFER zero size.
    let mut v = Vec::new();
    pm4::indirect_buffer(&mut v, 0x1000, 1, 0);
    v[3] = v[3] & !0xFFFFF; // size_dw = 0
    assert!(pm4::validate_pm4(&v).is_err());

    // SET_SH_REG out of range.
    let mut v = Vec::new();
    v.push(pm4::type3(pm4::PKT3_SET_SH_REG, 2));
    v.push(0xFFFF); // reg offset way out of range
    v.push(0);
    assert!(pm4::validate_pm4(&v).is_err());

    // DISPATCH_DIRECT wrong body count.
    let mut v = Vec::new();
    v.push(pm4::type3(pm4::PKT3_DISPATCH_DIRECT, 3));
    v.extend_from_slice(&[1, 1, 1]);
    assert!(pm4::validate_pm4(&v).is_err());
}

#[test]
fn pm4_accepts_valid_indirect_and_dispatch() {
    let mut v = Vec::new();
    pm4::indirect_buffer(&mut v, 0x1000, 16, 1);
    pm4::dispatch_direct(&mut v, 64, 1, 1, 0);
    pm4::acquire_mem(&mut v, 0);
    pm4::validate_pm4(&v).unwrap();
}

#[test]
fn pm4_encode_write_data_and_release_mem() {
    let mut v = Vec::new();
    pm4::write_data(&mut v, 0x0000_0001_0000_1000, &[0xDEAD_BEEF, 1]);
    pm4::release_mem(&mut v, 0x0000_0001_0000_2000, 0xBEEF, 0x16, 2, 0, 2);
    pm4::validate_pm4(&v).unwrap();
    // write_data address split
    assert_eq!(v[2], 0x0000_1000);
    assert_eq!(v[3], 0x0000_0001);
}
