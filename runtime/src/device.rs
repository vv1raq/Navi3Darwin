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
    Kern(i32),
    FirmwareTooLarge,
    EmptyFirmware,
    InvalidFirmwareKind(u32),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::DriverNotFound => write!(f, "RDNA3Driver not found (is the dext loaded?)"),
            Error::Kern(k) => write!(f, "IOKit error 0x{:x}", *k as u32),
            Error::FirmwareTooLarge => write!(f, "firmware image is larger than 2 MB"),
            Error::EmptyFirmware => write!(f, "firmware image is empty"),
            Error::InvalidFirmwareKind(k) => write!(f, "invalid firmware kind {k} (expected 0..{})", FwKind::COUNT - 1),
        }
    }
}
impl std::error::Error for Error {}

fn check(kr: KernReturn) -> Result<(), Error> {
    if kr == KERN_SUCCESS { Ok(()) } else { Err(Error::Kern(kr)) }
}

pub struct Device {
    conn: MachPort,
}

impl Device {
    pub fn open() -> Result<Self, Error> {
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
            let kr = IOServiceOpen(svc, mach_task_self_, 0, &mut conn);
            IOObjectRelease(svc);
            check(kr)?;
            Ok(Device { conn })
        }
    }

    pub fn info(&self) -> Result<Info, Error> {
        let mut info = Info::default();
        let mut sz = std::mem::size_of::<Info>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetInfo as u32, ptr::null(), 0,
                                      &mut info as *mut Info as *mut c_void, &mut sz)
        })?;
        Ok(info)
    }

    pub fn ip_summary(&self) -> Result<IpSummary, Error> {
        let mut sum = IpSummary::default();
        let mut sz = std::mem::size_of::<IpSummary>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetIpSummary as u32, ptr::null(), 0,
                                      &mut sum as *mut IpSummary as *mut c_void, &mut sz)
        })?;
        Ok(sum)
    }

    pub fn ip_entry(&self, index: u32) -> Result<IpEntry, Error> {
        let inp = [index as u64];
        let mut e = IpEntry::default();
        let mut sz = std::mem::size_of::<IpEntry>();
        check(unsafe {
            IOConnectCallMethod(self.conn, Selector::GetIpEntry as u32, inp.as_ptr(), 1,
                                ptr::null(), 0, ptr::null_mut(), ptr::null_mut(),
                                &mut e as *mut IpEntry as *mut c_void, &mut sz)
        })?;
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
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetSmuInfo as u32, ptr::null(), 0,
                                      &mut info as *mut SmuInfo as *mut c_void, &mut sz)
        })?;
        Ok(info)
    }

    pub fn gmc_info(&self) -> Result<GmcInfo, Error> {
        let mut info = GmcInfo::default();
        let mut sz = std::mem::size_of::<GmcInfo>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetGmcInfo as u32, ptr::null(), 0,
                                      &mut info as *mut GmcInfo as *mut c_void, &mut sz)
        })?;
        Ok(info)
    }

    pub fn psp_info(&self) -> Result<PspInfo, Error> {
        let mut info = PspInfo::default();
        let mut sz = std::mem::size_of::<PspInfo>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetPspInfo as u32, ptr::null(), 0,
                                      &mut info as *mut PspInfo as *mut c_void, &mut sz)
        })?;
        Ok(info)
    }

    pub fn ring_summary(&self) -> Result<RingSummary, Error> {
        let mut sum = RingSummary::default();
        let mut sz = std::mem::size_of::<RingSummary>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetRingInfo as u32, ptr::null(), 0,
                                      &mut sum as *mut RingSummary as *mut c_void, &mut sz)
        })?;
        Ok(sum)
    }

    pub fn alloc_ring(&self, nslots: u32) -> Result<u32, Error> {
        let inp = [nslots as u64];
        let mut out = [0u64; 1];
        let mut cnt = 1u32;
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::AllocRing as u32,
                                      inp.as_ptr(), 1, out.as_mut_ptr(), &mut cnt)
        })?;
        Ok(out[0] as u32)
    }

    pub fn free_ring(&self, index: u32) -> Result<(), Error> {
        let inp = [index as u64];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::FreeRing as u32,
                                      inp.as_ptr(), 1, ptr::null_mut(), ptr::null_mut())
        })
    }

    pub fn bind_ring_vmid(&self, index: u32, vmid: u32) -> Result<(), Error> {
        let inp = [index as u64, vmid as u64];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::BindRingVmid as u32,
                                      inp.as_ptr(), 2, ptr::null_mut(), ptr::null_mut())
        })
    }

    /// Load a GC/MES firmware image already placed in a DMA slot via
    /// kRDNA3LoadGCFirmware (selector 16). `kind` must match `rdna3_fw_kind_t`.
    pub fn load_gc_firmware(&self, slot: u32, size: u32, kind: FwKind) -> Result<(), Error> {
        let inp = [slot as u64, size as u64, kind as u32 as u64];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::LoadGcFirmware as u32,
                                      inp.as_ptr(), 3, ptr::null_mut(), ptr::null_mut())
        })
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
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::MesMapQueue as u32,
                                      inp.as_ptr(), 8, ptr::null_mut(), ptr::null_mut())
        })
    }

    pub fn mes_remove_queue(&self, type_: u32, pipe: u32, queue: u32) -> Result<(), Error> {
        let inp = [type_ as u64, pipe as u64, queue as u64];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::MesRemoveQueue as u32,
                                      inp.as_ptr(), 3, ptr::null_mut(), ptr::null_mut())
        })
    }

    /// Submit `dword_count` PM4 dwords held in `slot` to `ring_index`.
    /// The dext rings the doorbell and advances the write pointer.
    /// Returns `kIOReturnNotReady` if the ring is not bound to a VMID yet.
    pub fn submit_pm4(&self, ring_index: u32, slot: u32, dword_count: u32) -> Result<(), Error> {
        let inp = [ring_index as u64, slot as u64, dword_count as u64];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::Submit as u32,
                                      inp.as_ptr(), 3, ptr::null_mut(), ptr::null_mut())
        })
    }

    /// Consumer position (wptr as the dext sees it) of `ring_index`.
    pub fn ring_head(&self, ring_index: u32) -> Result<u32, Error> {
        let inp = [ring_index as u64];
        let mut out = [0u64; 1];
        let mut cnt = 1u32;
        check(unsafe {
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
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::GfxSmoke as u32,
                                      inp.as_ptr(), 1, out.as_mut_ptr(), &mut cnt)
        })?;
        Ok(out[0])
    }

    pub fn dcn_info(&self) -> Result<DcnInfo, Error> {
        let mut info = DcnInfo::default();
        let mut sz = std::mem::size_of::<DcnInfo>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetDcnInfo as u32, ptr::null(), 0,
                                      &mut info as *mut DcnInfo as *mut c_void, &mut sz)
        })?;
        Ok(info)
    }

    /// Re-point a running display pipe at `mc_addr` (bring-up mode only).
    pub fn dcn_set_scanout(&self, pipe: u32, mc_addr: u64) -> Result<(), Error> {
        let inp = [pipe as u64, mc_addr];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::DcnSetScanout as u32,
                                      inp.as_ptr(), 2, ptr::null_mut(), ptr::null_mut())
        })
    }

    pub fn dcn_page_flip(&self, pipe: u32, mc_addr: u64, wait_vblank: bool) -> Result<DcnFlipStatus, Error> {
        let inp = [pipe as u64, mc_addr, if wait_vblank { 1 } else { 0 }];
        let mut out = DcnFlipStatus::default();
        let mut sz = std::mem::size_of::<DcnFlipStatus>();
        check(unsafe {
            IOConnectCallMethod(self.conn, Selector::DcnPageFlip as u32,
                                inp.as_ptr(), 3, ptr::null(), 0,
                                ptr::null_mut(), ptr::null_mut(),
                                &mut out as *mut DcnFlipStatus as *mut c_void, &mut sz)
        })?;
        Ok(out)
    }

    pub fn dcn_flip_status(&self, pipe: u32) -> Result<DcnFlipStatus, Error> {
        let inp = [pipe as u64];
        let mut out = DcnFlipStatus::default();
        let mut sz = std::mem::size_of::<DcnFlipStatus>();
        check(unsafe {
            IOConnectCallMethod(self.conn, Selector::DcnGetFlipStatus as u32,
                                inp.as_ptr(), 1, ptr::null(), 0,
                                ptr::null_mut(), ptr::null_mut(),
                                &mut out as *mut DcnFlipStatus as *mut c_void, &mut sz)
        })?;
        Ok(out)
    }

    pub fn dcn_vblank(&self, pipe: u32) -> Result<DcnVblank, Error> {
        let inp = [pipe as u64];
        let mut out = DcnVblank::default();
        let mut sz = std::mem::size_of::<DcnVblank>();
        check(unsafe {
            IOConnectCallMethod(self.conn, Selector::DcnGetVblank as u32,
                                inp.as_ptr(), 1, ptr::null(), 0,
                                ptr::null_mut(), ptr::null_mut(),
                                &mut out as *mut DcnVblank as *mut c_void, &mut sz)
        })?;
        Ok(out)
    }

    pub fn dcn_wait_vblank(&self, pipe: u32, timeout_ms: u32) -> Result<DcnVblank, Error> {
        let inp = [pipe as u64, timeout_ms as u64];
        let mut out = DcnVblank::default();
        let mut sz = std::mem::size_of::<DcnVblank>();
        check(unsafe {
            IOConnectCallMethod(self.conn, Selector::DcnWaitVblank as u32,
                                inp.as_ptr(), 2, ptr::null(), 0,
                                ptr::null_mut(), ptr::null_mut(),
                                &mut out as *mut DcnVblank as *mut c_void, &mut sz)
        })?;
        Ok(out)
    }

    pub fn dcn_set_mode(&self, req: &DcnModeSet) -> Result<DcnInfo, Error> {
        let mut out = DcnInfo::default();
        let mut out_sz = std::mem::size_of::<DcnInfo>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::DcnSetMode as u32,
                                      req as *const DcnModeSet as *const c_void, std::mem::size_of::<DcnModeSet>(),
                                      &mut out as *mut DcnInfo as *mut c_void, &mut out_sz)
        })?;
        Ok(out)
    }

    pub fn dcn_disable_pipe(&self, pipe: u32, flags: u32) -> Result<(), Error> {
        let inp = [pipe as u64, flags as u64];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::DcnDisablePipe as u32,
                                      inp.as_ptr(), 2, ptr::null_mut(), ptr::null_mut())
        })
    }

    pub fn dcn_hpd_read(&self, hpd: u32) -> Result<DcnHpd, Error> {
        let inp = [hpd as u64];
        let mut out = DcnHpd::default();
        let mut sz = std::mem::size_of::<DcnHpd>();
        check(unsafe {
            IOConnectCallMethod(self.conn, Selector::DcnHpdRead as u32,
                                inp.as_ptr(), 1, ptr::null(), 0,
                                ptr::null_mut(), ptr::null_mut(),
                                &mut out as *mut DcnHpd as *mut c_void, &mut sz)
        })?;
        Ok(out)
    }

    pub fn dcn_list_outputs(&self) -> Result<DcnOutputs, Error> {
        let mut out = DcnOutputs::default();
        let mut sz = std::mem::size_of::<DcnOutputs>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::DcnListOutputs as u32, ptr::null(), 0,
                                      &mut out as *mut DcnOutputs as *mut c_void, &mut sz)
        })?;
        Ok(out)
    }

    pub fn dcn_read_edid(&self, aux_inst: u32) -> Result<[u8; 128], Error> {
        let inp = [aux_inst as u64];
        let mut out = [0u8; 128];
        let mut sz: usize = 128;
        check(unsafe {
            IOConnectCallMethod(self.conn, Selector::DcnReadEdid as u32,
                                inp.as_ptr(), 1, ptr::null(), 0,
                                ptr::null_mut(), ptr::null_mut(),
                                out.as_mut_ptr() as *mut c_void, &mut sz)
        })?;
        Ok(out)
    }

    pub fn ih_stats(&self) -> Result<IhStats, Error> {
        let mut stats = IhStats::default();
        let mut sz = std::mem::size_of::<IhStats>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetIhStats as u32, ptr::null(), 0,
                                      &mut stats as *mut IhStats as *mut c_void, &mut sz)
        })?;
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
    /// Returns the observed head. A timeout returns the last observed head as an error
    /// (`KERN_OPERATION_TIMED_OUT` style via `Error::Kern(-536870186)`).
    pub fn wait_ring_head(&self, ring_index: u32, expected_head: u32, timeout_ms: u32) -> Result<u32, Error> {
        let start = std::time::Instant::now();
        let timeout = std::time::Duration::from_millis(timeout_ms as u64);
        loop {
            let head = self.ring_head(ring_index)?;
            if head >= expected_head {
                return Ok(head);
            }
            if start.elapsed() >= timeout {
                return Err(Error::Kern(-536870186)); // kIOReturnTimeout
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
        // Best-effort wait: expected head is dword_count (slot-local) is not meaningful
        // for all drivers; poll for any progress or timeout.
        let start = std::time::Instant::now();
        let timeout = std::time::Duration::from_millis(timeout_ms as u64);
        let mut last = self.ring_head(ring_index).unwrap_or(0);
        loop {
            let head = self.ring_head(ring_index).unwrap_or(last);
            if head != last {
                return Ok(head);
            }
            if start.elapsed() >= timeout {
                return Ok(head);
            }
            std::thread::sleep(std::time::Duration::from_millis(1));
        }
    }

    pub fn load_firmware(&self, slot: u32, size: u32) -> Result<(), Error> {
        let inp = [slot as u64, size as u64];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::LoadFirmware as u32,
                                      inp.as_ptr(), 2, ptr::null_mut(), ptr::null_mut())
        })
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
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::LoadFirmwareVram as u32,
                                      inp.as_ptr(), 3, ptr::null_mut(), ptr::null_mut())
        })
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
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::ReadReg as u32, inp.as_ptr(), 1, out.as_mut_ptr(), &mut cnt)
        })?;
        Ok(out[0] as u32)
    }

    pub fn alloc_dma(&self, size: usize) -> Result<DmaBuffer<'_>, Error> {
        let inp = [size as u64];
        let mut out = [0u64; 2];
        let mut cnt = 2u32;
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::AllocDma as u32, inp.as_ptr(), 1, out.as_mut_ptr(), &mut cnt)
        })?;
        let slot = out[0] as u32;
        let iova = out[1];

        let (mut addr, mut len) = (0u64, 0u64);
        let kr = unsafe { IOConnectMapMemory64(self.conn, slot, mach_task_self_, &mut addr, &mut len, K_IO_MAP_ANYWHERE) };
        if kr != KERN_SUCCESS {
            self.free_slot(slot);
            return Err(Error::Kern(kr));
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

impl Drop for Device {
    fn drop(&mut self) { unsafe { IOServiceClose(self.conn); } }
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
        loop {
            let v = self.read_u64(offset);
            if v == expected { return Ok(v); }
            if start.elapsed() >= timeout {
                return Err(Error::Kern(-536870186)); // kIOReturnTimeout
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
