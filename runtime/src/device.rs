//! Safe wrapper around the dext's IOUserClient.

use crate::proto::{GmcInfo, Info, IpEntry, IpSummary, PspInfo, RingSummary, Selector, SmuInfo};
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
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::DriverNotFound => write!(f, "RDNA3Driver not found (is the dext loaded?)"),
            Error::Kern(k) => write!(f, "IOKit error 0x{:x}", *k as u32),
            Error::FirmwareTooLarge => write!(f, "firmware image is larger than 2 MB"),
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

            // consumes `matching`; 0 == kIOMainPortDefault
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

    /// What IP discovery found. Fails with `kIOReturnNotReady` if discovery did not succeed in the dext.
    pub fn ip_summary(&self) -> Result<IpSummary, Error> {
        let mut sum = IpSummary::default();
        let mut sz = std::mem::size_of::<IpSummary>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetIpSummary as u32, ptr::null(), 0,
                                      &mut sum as *mut IpSummary as *mut c_void, &mut sz)
        })?;
        Ok(sum)
    }

    /// One IP block from the discovery table, `index` < `IpSummary::num_ips`.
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

    /// All IP blocks from the discovery table.
    pub fn ip_entries(&self) -> Result<(IpSummary, Vec<IpEntry>), Error> {
        let sum = self.ip_summary()?;
        let entries = (0..sum.num_ips as u32).map(|i| self.ip_entry(i)).collect::<Result<Vec<_>, _>>()?;
        Ok((sum, entries))
    }

    /// SMU v13 probe results (firmware version, driver interface version, running features).
    /// Fails with `kIOReturnNotReady` if the dext did not run the probe (it only runs in bring-up
    /// mode, `RDNA3Bringup` = true) or the probe failed.
    pub fn smu_info(&self) -> Result<SmuInfo, Error> {
        let mut info = SmuInfo::default();
        let mut sz = std::mem::size_of::<SmuInfo>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetSmuInfo as u32, ptr::null(), 0,
                                      &mut info as *mut SmuInfo as *mut c_void, &mut sz)
        })?;
        Ok(info)
    }

    /// Apertures and GART set up by the dext. Fails with `kIOReturnNotReady` outside bring-up
    /// mode or if GMC initialisation failed.
    pub fn gmc_info(&self) -> Result<GmcInfo, Error> {
        let mut info = GmcInfo::default();
        let mut sz = std::mem::size_of::<GmcInfo>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetGmcInfo as u32, ptr::null(), 0,
                                      &mut info as *mut GmcInfo as *mut c_void, &mut sz)
        })?;
        Ok(info)
    }

    /// MP0 / PSP secure-OS state. Fails with `kIOReturnNotReady` if IP discovery did not find MP0.
    pub fn psp_info(&self) -> Result<PspInfo, Error> {
        let mut info = PspInfo::default();
        let mut sz = std::mem::size_of::<PspInfo>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetPspInfo as u32, ptr::null(), 0,
                                      &mut info as *mut PspInfo as *mut c_void, &mut sz)
        })?;
        Ok(info)
    }

    /// Ring state: one ring per ring-capable IP block (GFX, SDMA, IH),
    /// mapped to the doorbell BAR (BAR2).
    pub fn ring_summary(&self) -> Result<RingSummary, Error> {
        let mut sum = RingSummary::default();
        let mut sz = std::mem::size_of::<RingSummary>();
        check(unsafe {
            IOConnectCallStructMethod(self.conn, Selector::GetRingInfo as u32, ptr::null(), 0,
                                      &mut sum as *mut RingSummary as *mut c_void, &mut sz)
        })?;
        Ok(sum)
    }

    /// Allocate a ring with `nslots` entries.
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

    /// Free a ring.
    pub fn free_ring(&self, index: u32) -> Result<(), Error> {
        let inp = [index as u64];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::FreeRing as u32,
                                      inp.as_ptr(), 1, ptr::null_mut(), ptr::null_mut())
        })
    }

    /// Bind a VMID to a ring (PM4 indirect buffers of that VM).
    pub fn bind_ring_vmid(&self, index: u32, vmid: u32) -> Result<(), Error> {
        let inp = [index as u64, vmid as u64];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::BindRingVmid as u32,
                                      inp.as_ptr(), 2, ptr::null_mut(), ptr::null_mut())
        })
    }

    /// Load RLC/PFP/ME/MEC/MES ucode from a DMA slot.
    /// Kind values follow `RDNA3_FW_*`: RLC=3, MEC=4, PFP=5, ME=6, MES=7.
    pub fn load_gc_firmware(&self, slot: u32, size: u32, kind: u32) -> Result<(), Error> {
        let inp = [slot as u64, size as u64, kind as u64];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::LoadGcFirmware as u32,
                                      inp.as_ptr(), 3, ptr::null_mut(), ptr::null_mut())
        })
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

    /// Boot the PSP SOS from the complete `.bin` already written into a DMA slot.
    /// The slot must be at least 2 MB (see `load_sos`). Only works in bring-up mode.
    pub fn load_firmware(&self, slot: u32, size: u32) -> Result<(), Error> {
        let inp = [slot as u64, size as u64];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::LoadFirmware as u32,
                                      inp.as_ptr(), 2, ptr::null_mut(), ptr::null_mut())
        })
    }

    /// Upload a `psp_13_0_0_sos.bin` image and boot it. A 2 MB DMA buffer is allocated, filled
    /// with the file, and passed to the dext, which validates it, compacts the SOS payload to a
    /// 1 MB aligned address, and starts the PSP. Keep the returned buffer alive until the call
    /// has completed (it is not needed afterwards).
    pub fn load_sos(&self, blob: &[u8]) -> Result<DmaBuffer<'_>, Error> {
        const SLOT_SIZE: usize = 2 * 1024 * 1024;
        if blob.len() > SLOT_SIZE { return Err(Error::FirmwareTooLarge); }

        let mut buf = self.alloc_dma(SLOT_SIZE)?;
        buf.as_bytes_mut()[..blob.len()].copy_from_slice(blob);
        buf.load_firmware(blob.len())?;
        Ok(buf)
    }

    /// Boot the PSP SOS from the `.bin` in a DMA slot, copying the payload into VRAM through
    /// BAR0 at `vram_offset` first. This is the hardware-safe path: the PSP reads real VRAM
    /// instead of a system DMA IOVA. The dext requires the read-only aperture probe to have
    /// succeeded and the resulting MC address (`fb_start + vram_offset`) to be 1 MB aligned.
    pub fn load_firmware_vram(&self, slot: u32, size: u32, vram_offset: u64) -> Result<(), Error> {
        let inp = [slot as u64, size as u64, vram_offset];
        check(unsafe {
            IOConnectCallScalarMethod(self.conn, Selector::LoadFirmwareVram as u32,
                                      inp.as_ptr(), 3, ptr::null_mut(), ptr::null_mut())
        })
    }

    /// Like `load_sos`, but stages the payload in VRAM at `vram_offset` through BAR0.
    /// `vram_offset` is a VRAM offset (the BAR0 window offset), not an MC address.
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

    /// Allocate a DMA buffer and map it into this process.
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
    pub fn as_bytes_mut(&mut self) -> &mut [u8] { unsafe { std::slice::from_raw_parts_mut(self.ptr, self.len) } }
    pub fn as_dwords_mut(&mut self) -> &mut [u32] {
        unsafe { std::slice::from_raw_parts_mut(self.ptr as *mut u32, self.len / 4) }
    }
    /// Copy a command buffer into the mapping; returns the size in dwords.
    pub fn upload(&mut self, dwords: &[u32]) -> usize {
        let dst = self.as_dwords_mut();
        assert!(dwords.len() <= dst.len(), "command buffer larger than DMA buffer");
        dst[..dwords.len()].copy_from_slice(dwords);
        dwords.len()
    }

    /// Boot the PSP SOS from the complete `.bin` held in this slot (at least 2 MB).
    pub fn load_firmware(&self, size: usize) -> Result<(), Error> {
        self.dev.load_firmware(self.slot, size as u32)
    }

    /// Boot the PSP SOS from this slot, staging the payload in VRAM at `vram_offset`.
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
