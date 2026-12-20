//! Safe wrapper around the dext's IOUserClient.

use crate::proto::{
    DcnFlipStatus, DcnHpd, DcnInfo, DcnModeSet, DcnOutputs, DcnVblank, FwKind, GmcInfo, IhStats,
    Info, IpEntry, IpSummary, PspInfo, RingSummary, Selector, SmuInfo,
};
use crate::sys::*;
use std::ffi::CString;
use std::fmt;
use std::os::raw::c_void;
use std::ptr;

#[derive(Debug)]
pub enum Error {
    DriverNotFound,
    Kern { code: i32, op: &'static str },
    Timeout { op: &'static str, elapsed_ms: u64, detail: String },
    NotReady { op: &'static str },
    Unsupported { op: &'static str },
    BadArgument { op: &'static str, detail: String },
    SizeMismatch { name: &'static str, expected: usize, got: usize },
    FirmwareTooLarge,
    EmptyFirmware,
    InvalidFirmwareKind(u32),
}

impl Error {
    pub fn kern(code: i32) -> Self {
        Self::Kern { code, op: "iokit" }
    }
    pub fn is_timeout(&self) -> bool { matches!(self, Self::Timeout { .. } | Self::Kern { code: KERN_TIMEOUT, .. }) }
    pub fn is_not_ready(&self) -> bool { matches!(self, Self::NotReady { .. } | Self::Kern { code: KERN_NOT_READY, .. }) }
    pub fn is_unsupported(&self) -> bool { matches!(self, Self::Unsupported { .. } | Self::Kern { code: KERN_NOT_SUPPORTED, .. }) }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::DriverNotFound => write!(f, "RDNA3Driver not found (is the dext loaded?)"),
            Error::Kern { code, op } => write!(f, "{op}: IOKit error 0x{:x} ({})", *code as u32, kern_name(*code)),
            Error::Timeout { op, elapsed_ms, detail } => {
                if detail.is_empty() { write!(f, "{op}: timed out after {elapsed_ms} ms") }
                else { write!(f, "{op}: timed out after {elapsed_ms} ms ({detail})") }
            }
            Error::NotReady { op } => write!(f, "{op}: not ready (driver reported kIOReturnNotReady)"),
            Error::Unsupported { op } => write!(f, "{op}: unsupported (driver reported kIOReturnUnsupported)"),
            Error::BadArgument { op, detail } => write!(f, "{op}: bad argument ({detail})"),
            Error::SizeMismatch { name, expected, got } => {
                write!(f, "{name}: ABI size mismatch (driver returned {got} bytes, expected >= {expected})")
            }
            Error::FirmwareTooLarge => write!(f, "firmware image is larger than 2 MB"),
            Error::EmptyFirmware => write!(f, "firmware image is empty"),
            Error::InvalidFirmwareKind(k) => write!(f, "invalid firmware kind {k} (expected 0..{})", FwKind::COUNT - 1),
        }
    }
}
impl std::error::Error for Error {}

fn check(op: &'static str, kr: KernReturn) -> Result<(), Error> {
    match kr {
        KERN_SUCCESS => Ok(()),
        KERN_TIMEOUT => Err(Error::Timeout { op, elapsed_ms: 0, detail: String::new() }),
        KERN_NOT_READY => Err(Error::NotReady { op }),
        KERN_NOT_SUPPORTED => Err(Error::Unsupported { op }),
        KERN_BAD_ARGUMENT => Err(Error::BadArgument { op, detail: "rejected by driver".into() }),
        _ => Err(Error::Kern { code: kr, op }),
    }
}

fn check_struct(name: &'static str, expected: usize, got: usize) -> Result<(), Error> {
    if got < expected {
        return Err(Error::SizeMismatch { name, expected, got });
    }
    Ok(())
}

pub struct Device {
    conn: MachPort,
    service: MachPort,
}

/// Options for opening the RDNA3 IOUserClient.
#[derive(Clone, Copy, Debug, Default)]
pub struct OpenOptions {
    /// IOServiceOpen type. Default 0.
    pub connect_type: u32,
}

impl Device {
    pub fn open() -> Result<Self, Error> {
        Self::open_with(OpenOptions::default())
    }

    pub fn open_with(opts: OpenOptions) -> Result<Self, Error> {
        unsafe {
            let cls = CString::new("IOUserService").unwrap();
            let matching = IOServiceMatching(cls.as_ptr());
            let k = CString::new("IOUserClass").unwrap();
            let v = CString::new("RDNA3Driver").unwrap();
            let kk = CFStringCreateWithCString(ptr::null(), k.as_ptr(), K_CF_STRING_ENCODING_UTF8);
            let vv = CFStringCreateWithCString(ptr::null(), v.as_ptr(), K_CF_STRING_ENCODING_UTF8);
            CFDictionarySetValue(matching, kk, vv);
            CFRelease(kk);
            CFRelease(vv);

            let svc = IOServiceGetMatchingService(0, matching);
            if svc == 0 { return Err(Error::DriverNotFound); }
            let mut conn: MachPort = 0;
            let kr = IOServiceOpen(svc, mach_task_self_, opts.connect_type, &mut conn);
            if kr != KERN_SUCCESS {
                IOObjectRelease(svc);
                return Err(check("IOServiceOpen", kr).unwrap_err());
            }
            Ok(Device { conn, service: svc })
        }
    }

    /// Raw IOKit connection port (for advanced integrations / async calls).
    pub fn connection(&self) -> MachPort { self.conn }
    /// Raw matched IOService (kept alive for interest notifications).
    pub fn service(&self) -> MachPort { self.service }

    pub fn info(&self) -> Result<Info, Error> {
        let mut info = Info::default();
        let mut sz = std::mem::size_of::<Info>();
        check("IOKitCall", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetInfo as u32, ptr::null(), 0,
                                      &mut info as *mut Info as *mut c_void, &mut sz)
        })?;
        check_struct("Info", std::mem::size_of::<Info>(), sz)?;
        Ok(info)
    }

    pub fn ip_summary(&self) -> Result<IpSummary, Error> {
        let mut sum = IpSummary::default();
        let mut sz = std::mem::size_of::<IpSummary>();
        check("IOKitCall", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetIpSummary as u32, ptr::null(), 0,
                                      &mut sum as *mut IpSummary as *mut c_void, &mut sz)
        })?;
        check_struct("IpSummary", std::mem::size_of::<IpSummary>(), sz)?;
        Ok(sum)
    }

    pub fn ip_entry(&self, index: u32) -> Result<IpEntry, Error> {
        let inp = [index as u64];
        let mut e = IpEntry::default();
        let mut sz = std::mem::size_of::<IpEntry>();
        check("IOKitCall", unsafe {
            IOConnectCallMethod(self.conn, Selector::GetIpEntry as u32, inp.as_ptr(), 1,
                                ptr::null(), 0, ptr::null_mut(), ptr::null_mut(),
                                &mut e as *mut IpEntry as *mut c_void, &mut sz)
        })?;
        check_struct("IpEntry", std::mem::size_of::<IpEntry>(), sz)?;
        Ok(e)
    }

    pub fn ip_entries(&self) -> Result<(IpSummary, Vec<IpEntry>), Error> {
        let sum = self.ip_summary()?;
        let entries = (0..sum.num_ips as u32).map(|i| self.ip_entry(i)).collect::<Result<Vec<_>, _>>()?;
        Ok((sum, entries))
    }

    pub fn smu_info(&self) -> Result<SmuInfo, Error> {
        let mut info = SmuInfo::default();
        let mut sz = std::mem::size_of::<SmuInfo>();
        check("IOKitCall", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetSmuInfo as u32, ptr::null(), 0,
                                      &mut info as *mut SmuInfo as *mut c_void, &mut sz)
        })?;
        check_struct("SmuInfo", std::mem::size_of::<SmuInfo>(), sz)?;
        Ok(info)
    }

    pub fn gmc_info(&self) -> Result<GmcInfo, Error> {
        let mut info = GmcInfo::default();
        let mut sz = std::mem::size_of::<GmcInfo>();
        check("IOKitCall", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetGmcInfo as u32, ptr::null(), 0,
                                      &mut info as *mut GmcInfo as *mut c_void, &mut sz)
        })?;
        check_struct("GmcInfo", std::mem::size_of::<GmcInfo>(), sz)?;
        Ok(info)
    }

    pub fn psp_info(&self) -> Result<PspInfo, Error> {
        let mut info = PspInfo::default();
        let mut sz = std::mem::size_of::<PspInfo>();
        check("IOKitCall", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetPspInfo as u32, ptr::null(), 0,
                                      &mut info as *mut PspInfo as *mut c_void, &mut sz)
        })?;
        check_struct("PspInfo", std::mem::size_of::<PspInfo>(), sz)?;
        Ok(info)
    }

    pub fn ring_summary(&self) -> Result<RingSummary, Error> {
        let mut sum = RingSummary::default();
        let mut sz = std::mem::size_of::<RingSummary>();
        check("IOKitCall", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetRingInfo as u32, ptr::null(), 0,
                                      &mut sum as *mut RingSummary as *mut c_void, &mut sz)
        })?;
        check_struct("RingSummary", std::mem::size_of::<RingSummary>(), sz)?;
        Ok(sum)
    }

    pub fn alloc_ring(&self, nslots: u32) -> Result<u32, Error> {
        let inp = [nslots as u64];
        let mut out = [0u64; 1];
        let mut cnt = 1u32;
        check("IOKitCall", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::AllocRing as u32,
                                      inp.as_ptr(), 1, out.as_mut_ptr(), &mut cnt)
        })?;
        Ok(out[0] as u32)
    }

    pub fn free_ring(&self, index: u32) -> Result<(), Error> {
        let inp = [index as u64];
        check("IOKitCall", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::FreeRing as u32,
                                      inp.as_ptr(), 1, ptr::null_mut(), ptr::null_mut())
        })
    }

    pub fn bind_ring_vmid(&self, index: u32, vmid: u32) -> Result<(), Error> {
        let inp = [index as u64, vmid as u64];
        check("IOKitCall", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::BindRingVmid as u32,
                                      inp.as_ptr(), 2, ptr::null_mut(), ptr::null_mut())
        })
    }

    /// Load a GC/MES firmware image already placed in a DMA slot via
    /// kRDNA3LoadGCFirmware (selector 16). `kind` must match `rdna3_fw_kind_t`.
    pub fn load_gc_firmware(&self, slot: u32, size: u32, kind: FwKind) -> Result<(), Error> {
        let inp = [slot as u64, size as u64, kind as u32 as u64];
        check("LoadGcFirmware", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::LoadGcFirmware as u32,
                                      inp.as_ptr(), 3, ptr::null_mut(), ptr::null_mut())
        })?;
        crate::trace::record(crate::trace::TraceRecord::new(crate::trace::TraceKind::Firmware, "load_gc_firmware")
            .field("kind", kind.name()).field("slot", slot).field("size", size));
        Ok(())
    }

    /// Upload a GC/MES firmware blob to a DMA slot and load it through
    /// kRDNA3LoadGCFirmware (selector 16). The driver validates and consumes the
    /// image; the returned DMA buffer may be dropped after this call returns.
    pub fn load_gc_firmware_blob(&self, kind: FwKind, blob: &[u8]) -> Result<DmaBuffer<'_>, Error> {
        const SLOT_SIZE: usize = 2 * 1024 * 1024;
        if blob.is_empty() {
            return Err(Error::EmptyFirmware);
        }
        if blob.len() > SLOT_SIZE {
            return Err(Error::FirmwareTooLarge);
        }
        let mut buf = self.alloc_dma(SLOT_SIZE)?;
        buf.as_bytes_mut()[..blob.len()].copy_from_slice(blob);
        self.load_gc_firmware(buf.slot(), blob.len() as u32, kind)?;
        Ok(buf)
    }

    pub fn mes_map_queue(&self, type_: u32, pipe: u32, queue: u32,
                         doorbell: u32, mqd: u64, wptr: u64,
                         pt: u64, vmid: u32) -> Result<(), Error> {
        let inp = [type_ as u64, pipe as u64, queue as u64, doorbell as u64,
                   mqd, wptr, pt, vmid as u64];
        check("IOKitCall", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::MesMapQueue as u32,
                                      inp.as_ptr(), 8, ptr::null_mut(), ptr::null_mut())
        })
    }

    pub fn mes_remove_queue(&self, type_: u32, pipe: u32, queue: u32) -> Result<(), Error> {
        let inp = [type_ as u64, pipe as u64, queue as u64];
        check("IOKitCall", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::MesRemoveQueue as u32,
                                      inp.as_ptr(), 3, ptr::null_mut(), ptr::null_mut())
        })
    }

    /// Submit `dword_count` PM4 dwords held in `slot` to `ring_index`.
    /// The dext rings the doorbell and advances the write pointer.
    /// Returns `kIOReturnNotReady` if the ring is not bound to a VMID yet.
    pub fn submit_pm4(&self, ring_index: u32, slot: u32, dword_count: u32) -> Result<(), Error> {
        let inp = [ring_index as u64, slot as u64, dword_count as u64];
        check("Submit", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::Submit as u32,
                                      inp.as_ptr(), 3, ptr::null_mut(), ptr::null_mut())
        })?;
        crate::trace::record(crate::trace::TraceRecord::new(crate::trace::TraceKind::Submit, "submit_pm4")
            .field("ring", ring_index).field("slot", slot).field("dwords", dword_count));
        Ok(())
    }

    /// Consumer position (wptr as the dext sees it) of `ring_index`.
    pub fn ring_head(&self, ring_index: u32) -> Result<u32, Error> {
        let inp = [ring_index as u64];
        let mut out = [0u64; 1];
        let mut cnt = 1u32;
        check("IOKitCall", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::GetRingHead as u32,
                                      inp.as_ptr(), 1, out.as_mut_ptr(), &mut cnt)
        })?;
        Ok(out[0] as u32)
    }

    /// Hardware bring-up smoke: NOP + WRITE_DATA + RELEASE_MEM/EOP on the real GFX ring.
    /// Only valid in bring-up mode; no userspace register writes.
    pub fn gfx_smoke(&self, timeout_ms: u32) -> Result<u64, Error> {
        let inp = [timeout_ms as u64];
        let mut out = [0u64; 1];
        let mut cnt = 1u32;
        check("IOKitCall", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::GfxSmoke as u32,
                                      inp.as_ptr(), 1, out.as_mut_ptr(), &mut cnt)
        })?;
        Ok(out[0])
    }

    pub fn dcn_info(&self) -> Result<DcnInfo, Error> {
        let mut info = DcnInfo::default();
        let mut sz = std::mem::size_of::<DcnInfo>();
        check("IOKitCall", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetDcnInfo as u32, ptr::null(), 0,
                                      &mut info as *mut DcnInfo as *mut c_void, &mut sz)
        })?;
        check_struct("DcnInfo", std::mem::size_of::<DcnInfo>(), sz)?;
        Ok(info)
    }

    /// Re-point a running display pipe at `mc_addr` (bring-up mode only).
    pub fn dcn_set_scanout(&self, pipe: u32, mc_addr: u64) -> Result<(), Error> {
        let inp = [pipe as u64, mc_addr];
        check("IOKitCall", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::DcnSetScanout as u32,
                                      inp.as_ptr(), 2, ptr::null_mut(), ptr::null_mut())
        })
    }

    pub fn dcn_page_flip(&self, pipe: u32, mc_addr: u64, wait_vblank: bool) -> Result<DcnFlipStatus, Error> {
        let inp = [pipe as u64, mc_addr, if wait_vblank { 1 } else { 0 }];
        let mut out = DcnFlipStatus::default();
        let mut sz = std::mem::size_of::<DcnFlipStatus>();
        check("IOKitCall", unsafe {
            IOConnectCallMethod(self.conn, Selector::DcnPageFlip as u32,
                                inp.as_ptr(), 3, ptr::null(), 0,
                                ptr::null_mut(), ptr::null_mut(),
                                &mut out as *mut DcnFlipStatus as *mut c_void, &mut sz)
        })?;
        check_struct("DcnFlipStatus", std::mem::size_of::<DcnFlipStatus>(), sz)?;
        Ok(out)
    }

    pub fn dcn_flip_status(&self, pipe: u32) -> Result<DcnFlipStatus, Error> {
        let inp = [pipe as u64];
        let mut out = DcnFlipStatus::default();
        let mut sz = std::mem::size_of::<DcnFlipStatus>();
        check("IOKitCall", unsafe {
            IOConnectCallMethod(self.conn, Selector::DcnGetFlipStatus as u32,
                                inp.as_ptr(), 1, ptr::null(), 0,
                                ptr::null_mut(), ptr::null_mut(),
                                &mut out as *mut DcnFlipStatus as *mut c_void, &mut sz)
        })?;
        check_struct("DcnFlipStatus", std::mem::size_of::<DcnFlipStatus>(), sz)?;
        Ok(out)
    }

    pub fn dcn_vblank(&self, pipe: u32) -> Result<DcnVblank, Error> {
        let inp = [pipe as u64];
        let mut out = DcnVblank::default();
        let mut sz = std::mem::size_of::<DcnVblank>();
        check("IOKitCall", unsafe {
            IOConnectCallMethod(self.conn, Selector::DcnGetVblank as u32,
                                inp.as_ptr(), 1, ptr::null(), 0,
                                ptr::null_mut(), ptr::null_mut(),
                                &mut out as *mut DcnVblank as *mut c_void, &mut sz)
        })?;
        check_struct("DcnVblank", std::mem::size_of::<DcnVblank>(), sz)?;
        Ok(out)
    }

    pub fn dcn_wait_vblank(&self, pipe: u32, timeout_ms: u32) -> Result<DcnVblank, Error> {
        let inp = [pipe as u64, timeout_ms as u64];
        let mut out = DcnVblank::default();
        let mut sz = std::mem::size_of::<DcnVblank>();
        check("IOKitCall", unsafe {
            IOConnectCallMethod(self.conn, Selector::DcnWaitVblank as u32,
                                inp.as_ptr(), 2, ptr::null(), 0,
                                ptr::null_mut(), ptr::null_mut(),
                                &mut out as *mut DcnVblank as *mut c_void, &mut sz)
        })?;
        check_struct("DcnVblank", std::mem::size_of::<DcnVblank>(), sz)?;
        Ok(out)
    }

    pub fn dcn_set_mode(&self, req: &DcnModeSet) -> Result<DcnInfo, Error> {
        let mut out = DcnInfo::default();
        let mut out_sz = std::mem::size_of::<DcnInfo>();
        check("IOKitCall", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::DcnSetMode as u32,
                                      req as *const DcnModeSet as *const c_void, std::mem::size_of::<DcnModeSet>(),
                                      &mut out as *mut DcnInfo as *mut c_void, &mut out_sz)
        })?;
        Ok(out)
    }

    pub fn dcn_disable_pipe(&self, pipe: u32, flags: u32) -> Result<(), Error> {
        let inp = [pipe as u64, flags as u64];
        check("IOKitCall", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::DcnDisablePipe as u32,
                                      inp.as_ptr(), 2, ptr::null_mut(), ptr::null_mut())
        })
    }

    pub fn dcn_hpd_read(&self, hpd: u32) -> Result<DcnHpd, Error> {
        let inp = [hpd as u64];
        let mut out = DcnHpd::default();
        let mut sz = std::mem::size_of::<DcnHpd>();
        check("IOKitCall", unsafe {
            IOConnectCallMethod(self.conn, Selector::DcnHpdRead as u32,
                                inp.as_ptr(), 1, ptr::null(), 0,
                                ptr::null_mut(), ptr::null_mut(),
                                &mut out as *mut DcnHpd as *mut c_void, &mut sz)
        })?;
        check_struct("DcnHpd", std::mem::size_of::<DcnHpd>(), sz)?;
        Ok(out)
    }

    pub fn dcn_list_outputs(&self) -> Result<DcnOutputs, Error> {
        let mut out = DcnOutputs::default();
        let mut sz = std::mem::size_of::<DcnOutputs>();
        check("IOKitCall", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::DcnListOutputs as u32, ptr::null(), 0,
                                      &mut out as *mut DcnOutputs as *mut c_void, &mut sz)
        })?;
        check_struct("DcnOutputs", std::mem::size_of::<DcnOutputs>(), sz)?;
        Ok(out)
    }

    pub fn dcn_read_edid(&self, aux_inst: u32) -> Result<[u8; 128], Error> {
        let inp = [aux_inst as u64];
        let mut out = [0u8; 128];
        let mut sz: usize = 128;
        check("IOKitCall", unsafe {
            IOConnectCallMethod(self.conn, Selector::DcnReadEdid as u32,
                                inp.as_ptr(), 1, ptr::null(), 0,
                                ptr::null_mut(), ptr::null_mut(),
                                out.as_mut_ptr() as *mut c_void, &mut sz)
        })?;
        if sz < 128 { return Err(Error::SizeMismatch { name: "EDID", expected: 128, got: sz }); }
        Ok(out)
    }

    pub fn ih_stats(&self) -> Result<IhStats, Error> {
        let mut stats = IhStats::default();
        let mut sz = std::mem::size_of::<IhStats>();
        check("IOKitCall", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetIhStats as u32, ptr::null(), 0,
                                      &mut stats as *mut IhStats as *mut c_void, &mut sz)
        })?;
        check_struct("IhStats", std::mem::size_of::<IhStats>(), sz)?;
        Ok(stats)
    }

    /// Submit a PM4 command buffer from a DMA slot and optionally wait until the
    /// ring head reaches `expected_head` (dword index) or timeout expires.
    /// This provides real CPU-side synchronization for the HW path.
    pub fn submit_pm4_and_wait(
        &self,
        ring_index: u32,
        slot: u32,
        dword_count: u32,
        expected_head: u32,
        timeout_ms: u32,
    ) -> Result<u32, Error> {
        self.submit_pm4(ring_index, slot, dword_count)?;
        self.wait_ring_head(ring_index, expected_head, timeout_ms)
    }

    /// Poll the consumer head for `ring_index` until `>= expected_head` or timeout.
    /// Returns the observed head on success. On timeout returns `Error::Timeout`
    /// with the last observed head in the detail.
    pub fn wait_ring_head(&self, ring_index: u32, expected_head: u32, timeout_ms: u32) -> Result<u32, Error> {
        let start = std::time::Instant::now();
        let timeout = std::time::Duration::from_millis(timeout_ms as u64);
        let mut last = 0u32;
        loop {
            last = self.ring_head(ring_index)?;
            if last >= expected_head {
                return Ok(last);
            }
            if start.elapsed() >= timeout {
                return Err(Error::Timeout {
                    op: "wait_ring_head",
                    elapsed_ms: start.elapsed().as_millis() as u64,
                    detail: format!("ring={ring_index} last_head={last} expected>={expected_head}"),
                });
            }
            std::thread::sleep(std::time::Duration::from_millis(1));
        }
    }

    /// Convenience: build + upload + submit a `CommandBuffer` using a temporary DMA slot.
    /// The command buffer is padded to 8 dwords as required by the PM4 IB/ring path.
    /// Returns (slot_iova, dword_count, observed_head_after_submit_wait_if_requested).
    pub fn submit_command_buffer(
        &self,
        ring_index: u32,
        cb: &crate::cmdbuf::CommandBuffer,
        timeout_ms: u32,
    ) -> Result<u32, Error> {
        let mut local = cb.clone();
        local.pad_to(8);
        let dwords = local.as_dwords();
        let bytes = dwords.len() * 4;
        let mut dma = self.alloc_dma(bytes.max(256))?;
        dma.upload(dwords);
        // Submit; then wait for head to advance to the number of submitted dwords.
        // The driver advances head as it consumes; for a single-shot submission on an
        // otherwise-idle ring this is a practical synchronization point.
        self.submit_pm4(ring_index, dma.slot(), dwords.len() as u32)?;
        // Wait for observable ring-head progress. For a single-shot submission on an
        // otherwise-idle ring this is a practical synchronization point; callers that need
        // exact fence semantics should use write_fence()+wait_u64() on a DMA buffer.
        let start = std::time::Instant::now();
        let timeout = std::time::Duration::from_millis(timeout_ms as u64);
        let mut last = self.ring_head(ring_index).unwrap_or(0);
        loop {
            let head = self.ring_head(ring_index).unwrap_or(last);
            if head != last {
                crate::trace::record(crate::trace::TraceRecord::new(crate::trace::TraceKind::RingWait, "ring_progress")
                    .field("ring", ring_index).field("head", head).field("prev", last));
                return Ok(head);
            }
            if start.elapsed() >= timeout {
                return Err(Error::Timeout {
                    op: "submit_command_buffer",
                    elapsed_ms: start.elapsed().as_millis() as u64,
                    detail: format!("ring={ring_index} no head progress (last={last}) after submit of {} dwords", dwords.len()),
                });
            }
            std::thread::sleep(std::time::Duration::from_millis(1));
        }
    }

    pub fn gfx_status(&self) -> Result<crate::proto::GfxStatus, Error> {
        let mut out = crate::proto::GfxStatus::default();
        let mut sz = std::mem::size_of::<crate::proto::GfxStatus>();
        check("GetGfxStatus", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetGfxStatus as u32, ptr::null(), 0,
                                      &mut out as *mut _ as *mut c_void, &mut sz)
        })?;
        check_struct("GfxStatus", std::mem::size_of::<crate::proto::GfxStatus>(), sz)?;
        Ok(out)
    }

    pub fn gfx_reset(&self) -> Result<(), Error> {
        check("GfxReset", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::GfxReset as u32,
                                      ptr::null(), 0, ptr::null_mut(), ptr::null_mut())
        })
    }

    pub fn sdma_smoke(&self, instance: u32, timeout_ms: u32) -> Result<u64, Error> {
        let inp = [instance as u64, timeout_ms as u64];
        let mut out = [0u64; 1];
        let mut cnt = 1u32;
        check("SdmaSmoke", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::SdmaSmoke as u32,
                                      inp.as_ptr(), 2, out.as_mut_ptr(), &mut cnt)
        })?;
        Ok(out[0])
    }

    pub fn mes_status(&self) -> Result<crate::proto::MesStatus, Error> {
        let mut out = crate::proto::MesStatus::default();
        let mut sz = std::mem::size_of::<crate::proto::MesStatus>();
        check("GetMesStatus", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetMesStatus as u32, ptr::null(), 0,
                                      &mut out as *mut _ as *mut c_void, &mut sz)
        })?;
        check_struct("MesStatus", std::mem::size_of::<crate::proto::MesStatus>(), sz)?;
        Ok(out)
    }

    pub fn sdma_status(&self) -> Result<crate::proto::SdmaStatus, Error> {
        let mut out = crate::proto::SdmaStatus::default();
        let mut sz = std::mem::size_of::<crate::proto::SdmaStatus>();
        check("GetSdmaStatus", unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetSdmaStatus as u32, ptr::null(), 0,
                                      &mut out as *mut _ as *mut c_void, &mut sz)
        })?;
        check_struct("SdmaStatus", std::mem::size_of::<crate::proto::SdmaStatus>(), sz)?;
        Ok(out)
    }

    pub fn load_firmware(&self, slot: u32, size: u32) -> Result<(), Error> {
        let inp = [slot as u64, size as u64];
        check("LoadFirmware", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::LoadFirmware as u32,
                                      inp.as_ptr(), 2, ptr::null_mut(), ptr::null_mut())
        })?;
        crate::trace::record(crate::trace::TraceRecord::new(crate::trace::TraceKind::Firmware, "load_firmware")
            .field("slot", slot).field("size", size));
        Ok(())
    }

    pub fn load_sos(&self, blob: &[u8]) -> Result<DmaBuffer<'_>, Error> {
        const SLOT_SIZE: usize = 2 * 1024 * 1024;
        if blob.len() > SLOT_SIZE { return Err(Error::FirmwareTooLarge); }

        let mut buf = self.alloc_dma(SLOT_SIZE)?;
        buf.as_bytes_mut()[..blob.len()].copy_from_slice(blob);
        buf.load_firmware(blob.len())?;
        Ok(buf)
    }

    pub fn load_firmware_vram(&self, slot: u32, size: u32, vram_offset: u64) -> Result<(), Error> {
        let inp = [slot as u64, size as u64, vram_offset];
        check("LoadFirmwareVram", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::LoadFirmwareVram as u32,
                                      inp.as_ptr(), 3, ptr::null_mut(), ptr::null_mut())
        })?;
        crate::trace::record(crate::trace::TraceRecord::new(crate::trace::TraceKind::Firmware, "load_firmware_vram")
            .field("slot", slot).field("size", size).field("vram_offset", format!("0x{vram_offset:x}")));
        Ok(())
    }

    pub fn load_sos_vram(&self, blob: &[u8], vram_offset: u64) -> Result<DmaBuffer<'_>, Error> {
        const SLOT_SIZE: usize = 2 * 1024 * 1024;
        if blob.len() > SLOT_SIZE { return Err(Error::FirmwareTooLarge); }

        let mut buf = self.alloc_dma(SLOT_SIZE)?;
        buf.as_bytes_mut()[..blob.len()].copy_from_slice(blob);
        buf.load_firmware_vram(blob.len(), vram_offset)?;
        Ok(buf)
    }

    pub fn read_reg(&self, offset: u32) -> Result<u32, Error> {
        let inp = [offset as u64];
        let mut out = [0u64; 1];
        let mut cnt = 1u32;
        check("IOKitCall", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::ReadReg as u32, inp.as_ptr(), 1, out.as_mut_ptr(), &mut cnt)
        })?;
        Ok(out[0] as u32)
    }

    pub fn alloc_dma(&self, size: usize) -> Result<DmaBuffer<'_>, Error> {
        let inp = [size as u64];
        let mut out = [0u64; 2];
        let mut cnt = 2u32;
        check("IOKitCall", unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::AllocDma as u32, inp.as_ptr(), 1, out.as_mut_ptr(), &mut cnt)
        })?;
        let slot = out[0] as u32;
        let iova = out[1];

        let (mut addr, mut len) = (0u64, 0u64);
        let kr = unsafe { IOConnectMapMemory64(self.conn, slot, mach_task_self_, &mut addr, &mut len, K_IO_MAP_ANYWHERE) };
        if kr != KERN_SUCCESS {
            self.free_slot(slot);
            return Err(check("IOConnectMapMemory64", kr).unwrap_err());
        }
        if addr == 0 || len == 0 {
            self.free_slot(slot);
            return Err(Error::BadArgument { op: "IOConnectMapMemory64", detail: "mapped null/empty range".into() });
        }
        Ok(DmaBuffer { dev: self, slot, iova, ptr: addr as *mut u8, len: len as usize })
    }

    fn free_slot(&self, slot: u32) {
        let inp = [slot as u64];
        unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::FreeDma as u32, inp.as_ptr(), 1, ptr::null_mut(), ptr::null_mut());
        }
    }
}

/// A decoded driver event notification.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DriverEvent {
    pub message_type: u32,
    /// Raw argument from IOService interest callback (packed for RDNA3_EVENT).
    pub argument: u64,
    /// Decoded packed event when `message_type == proto::MSG_EVENT`.
    pub event: Option<crate::proto::PackedEvent>,
}

impl DriverEvent {
    pub fn decode(message_type: u32, argument: u64) -> Self {
        let event = if message_type == crate::proto::MSG_EVENT {
            Some(crate::proto::PackedEvent::unpack(argument))
        } else if message_type == crate::proto::MSG_EOP {
            Some(crate::proto::PackedEvent {
                ty: crate::proto::EventType::Eop,
                source: 0,
                counter: argument,
            })
        } else {
            None
        };
        Self { message_type, argument, event }
    }
}

struct EventQueue {
    events: std::sync::Mutex<Vec<DriverEvent>>,
}

unsafe extern "C" fn interest_callback(
    refcon: *mut c_void,
    _service: IoService,
    message_type: u32,
    message_argument: *mut c_void,
) {
    if refcon.is_null() { return; }
    let q = &*(refcon as *const EventQueue);
    let arg = message_argument as usize as u64;
    if let Ok(mut v) = q.events.lock() {
        v.push(DriverEvent::decode(message_type, arg));
    }
}

/// Subscribes to IOService interest notifications from the RDNA3 service.
/// Uses a CFRunLoop source; call `drain()`/`wait()` to receive queued events.
pub struct EventSubscription {
    port: IONotificationPortRef,
    notification: IoObject,
    source: *mut c_void,
    queue: Box<EventQueue>,
}

impl EventSubscription {
    pub fn drain(&self) -> Vec<DriverEvent> {
        let mut v = self.queue.events.lock().unwrap_or_else(|e| e.into_inner());
        std::mem::take(&mut *v)
    }

    /// Pump the current thread's default CFRunLoop for up to `timeout_ms` to
    /// receive pending notifications. Returns events drained after the pump.
    pub fn wait(&self, timeout_ms: u32) -> Vec<DriverEvent> {
        unsafe {
            let _ = CFRunLoopRunInMode(kCFRunLoopDefaultMode, (timeout_ms as f64) / 1000.0, true);
        }
        self.drain()
    }
}

impl Drop for EventSubscription {
    fn drop(&mut self) {
        unsafe {
            if !self.source.is_null() {
                let rl = CFRunLoopGetCurrent();
                if !rl.is_null() {
                    CFRunLoopRemoveSource(rl, self.source, kCFRunLoopDefaultMode);
                }
            }
            if self.notification != 0 {
                IOObjectRelease(self.notification);
            }
            if !self.port.is_null() {
                IONotificationPortDestroy(self.port);
            }
        }
    }
}

impl Device {
    /// Subscribe to driver interest notifications (EOP / RDNA3_EVENT messages).
    /// The subscription is bound to the current thread's CFRunLoop default mode.
    pub fn subscribe_events(&self) -> Result<EventSubscription, Error> {
        unsafe {
            let port = IONotificationPortCreate(0);
            if port.is_null() {
                return Err(Error::BadArgument { op: "IONotificationPortCreate", detail: "returned null".into() });
            }
            let source = IONotificationPortGetRunLoopSource(port);
            if source.is_null() {
                IONotificationPortDestroy(port);
                return Err(Error::BadArgument { op: "IONotificationPortGetRunLoopSource", detail: "returned null".into() });
            }
            let rl = CFRunLoopGetCurrent();
            if rl.is_null() {
                IONotificationPortDestroy(port);
                return Err(Error::BadArgument { op: "CFRunLoopGetCurrent", detail: "no current runloop".into() });
            }
            CFRunLoopAddSource(rl, source, kCFRunLoopDefaultMode);

            let queue = Box::new(EventQueue { events: std::sync::Mutex::new(Vec::new()) });
            let refcon = (&*queue as *const EventQueue) as *mut c_void;
            let mut notification: IoObject = 0;
            let interest = CString::new("IOGeneralInterest").unwrap();
            let kr = IOServiceAddInterestNotification(
                port,
                self.service,
                interest.as_ptr(),
                Some(interest_callback),
                refcon,
                &mut notification,
            );
            if kr != KERN_SUCCESS {
                CFRunLoopRemoveSource(rl, source, kCFRunLoopDefaultMode);
                IONotificationPortDestroy(port);
                return Err(check("IOServiceAddInterestNotification", kr).unwrap_err());
            }
            Ok(EventSubscription { port, notification, source, queue })
        }
    }
}

impl Drop for Device {
    fn drop(&mut self) {
        unsafe {
            if self.conn != 0 {
                IOServiceClose(self.conn);
            }
            if self.service != 0 {
                IOObjectRelease(self.service);
            }
        }
    }
}

/// DMA buffer mapped into user space; unmapped and freed on drop.
pub struct DmaBuffer<'a> {
    dev: &'a Device,
    slot: u32,
    iova: u64,
    ptr: *mut u8,
    len: usize,
}

impl DmaBuffer<'_> {
    pub fn iova(&self) -> u64 { self.iova }
    pub fn len(&self) -> usize { self.len }
    pub fn slot(&self) -> u32 { self.slot }
    pub fn as_ptr(&self) -> *const u8 { self.ptr as *const u8 }
    pub fn as_mut_ptr(&mut self) -> *mut u8 { self.ptr }
    pub fn as_bytes_mut(&mut self) -> &mut [u8] { unsafe { std::slice::from_raw_parts_mut(self.ptr, self.len) } }
    pub fn as_dwords_mut(&mut self) -> &mut [u32] {
        unsafe { std::slice::from_raw_parts_mut(self.ptr as *mut u32, self.len / 4) }
    }
    pub fn upload(&mut self, dwords: &[u32]) -> usize {
        let dst = self.as_dwords_mut();
        assert!(dwords.len() <= dst.len(), "command buffer larger than DMA buffer");
        dst[..dwords.len()].copy_from_slice(dwords);
        dwords.len()
    }

    /// Read a 64-bit fence value at `offset` bytes (must be 8-byte aligned).
    /// Uses volatile read for CPU/GPU shared memory.
    pub fn read_u64(&self, offset: usize) -> u64 {
        assert!(offset + 8 <= self.len && offset % 8 == 0);
        unsafe { std::ptr::read_volatile(self.ptr.add(offset) as *const u64) }
    }

    /// Write a 64-bit value at `offset` bytes (must be 8-byte aligned).
    pub fn write_u64(&mut self, offset: usize, value: u64) {
        assert!(offset + 8 <= self.len && offset % 8 == 0);
        unsafe { std::ptr::write_volatile(self.ptr.add(offset) as *mut u64, value) }
    }

    /// Poll a 64-bit fence at `offset` until it equals `expected` or timeout.
    pub fn wait_u64(&self, offset: usize, expected: u64, timeout_ms: u32) -> Result<u64, Error> {
        let start = std::time::Instant::now();
        let timeout = std::time::Duration::from_millis(timeout_ms as u64);
        let mut last = 0u64;
        loop {
            last = self.read_u64(offset);
            if last == expected { return Ok(last); }
            if start.elapsed() >= timeout {
                return Err(Error::Timeout {
                    op: "wait_u64",
                    elapsed_ms: start.elapsed().as_millis() as u64,
                    detail: format!("offset=0x{offset:x} last=0x{last:x} expected=0x{expected:x}"),
                });
            }
            std::thread::sleep(std::time::Duration::from_millis(1));
        }
    }

    pub fn load_firmware(&self, size: usize) -> Result<(), Error> {
        self.dev.load_firmware(self.slot, size as u32)
    }

    pub fn load_firmware_vram(&self, size: usize, vram_offset: u64) -> Result<(), Error> {
        self.dev.load_firmware_vram(self.slot, size as u32, vram_offset)
    }
}

impl Drop for DmaBuffer<'_> {
    fn drop(&mut self) {
        unsafe { IOConnectUnmapMemory64(self.dev.conn, self.slot, mach_task_self_, self.ptr as u64); }
        self.dev.free_slot(self.slot);
    }
}
