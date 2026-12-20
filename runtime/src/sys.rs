//! Raw IOKit / CoreFoundation FFI (only what we need).
use std::os::raw::{c_char, c_void};

pub type KernReturn = i32;
pub type MachPort = u32;
pub type IoObject = MachPort;
pub type IoService = MachPort;
pub type IoConnect = MachPort;
pub type IONotificationPortRef = *mut c_void;

pub const KERN_SUCCESS: KernReturn = 0;
// Common IOKit return codes (subset; values are IOKit/ Mach kernel convention).
pub const KERN_NOT_SUPPORTED: KernReturn = -536870201;      // 0xE00002C7 kIOReturnUnsupported
pub const KERN_NOT_READY: KernReturn = -536870184;          // 0xE00002D8 kIOReturnNotReady
pub const KERN_TIMEOUT: KernReturn = -536870186;            // 0xE00002D6 kIOReturnTimeout
pub const KERN_BAD_ARGUMENT: KernReturn = -536870206;       // 0xE00002C2 kIOReturnBadArgument
pub const KERN_NO_MEMORY: KernReturn = -536870210;          // 0xE00002BE kIOReturnNoMemory
pub const KERN_NOT_PRIVILEGED: KernReturn = -536870207;     // 0xE00002C1 kIOReturnNotPrivileged
pub const KERN_EXCLUSIVE_ACCESS: KernReturn = -536870203;   // 0xE00002C5 kIOReturnExclusiveAccess
pub const KERN_NOT_FOUND: KernReturn = -536870212;          // 0xE00002BC kIOReturnNotFound

pub const K_IO_MAP_ANYWHERE: u32 = 1;
pub const K_IO_MAP_READONLY: u32 = 2; // best-effort; honored by some memory types
pub const K_CF_STRING_ENCODING_UTF8: u32 = 0x0800_0100;

pub const K_IO_NOTIFICATION_TYPE: u32 = 0x100; // kIOGeneralInterest (IOMessage.h)

pub type IOServiceInterestCallback = Option<
    unsafe extern "C" fn(
        refcon: *mut c_void,
        service: IoService,
        message_type: u32,
        message_argument: *mut c_void,
    ),
>;

#[link(name = "IOKit", kind = "framework")]
extern "C" {
    pub fn IOServiceMatching(name: *const c_char) -> *mut c_void;
    pub fn IOServiceGetMatchingService(main_port: MachPort, matching: *mut c_void) -> MachPort;
    pub fn IOServiceOpen(service: MachPort, owning_task: MachPort, ty: u32, conn: *mut MachPort) -> KernReturn;
    pub fn IOServiceClose(conn: MachPort) -> KernReturn;
    pub fn IOObjectRelease(obj: MachPort) -> KernReturn;
    pub fn IOConnectCallScalarMethod(
        conn: MachPort, selector: u32,
        input: *const u64, input_cnt: u32,
        output: *mut u64, output_cnt: *mut u32,
    ) -> KernReturn;
    pub fn IOConnectCallMethod(
        conn: MachPort, selector: u32,
        input: *const u64, input_cnt: u32,
        input_struct: *const c_void, input_struct_cnt: usize,
        output: *mut u64, output_cnt: *mut u32,
        output_struct: *mut c_void, output_struct_cnt: *mut usize,
    ) -> KernReturn;
    pub fn IOConnectCallStructMethod(
        conn: MachPort, selector: u32,
        input: *const c_void, input_cnt: usize,
        output: *mut c_void, output_cnt: *mut usize,
    ) -> KernReturn;
    pub fn IOConnectCallAsyncScalarMethod(
        conn: MachPort, selector: u32,
        wake_port: MachPort, reference: *mut u64, reference_cnt: u32,
        input: *const u64, input_cnt: u32,
        output: *mut u64, output_cnt: *mut u32,
    ) -> KernReturn;
    pub fn IOConnectMapMemory64(
        conn: MachPort, mem_type: u32, task: MachPort,
        addr: *mut u64, size: *mut u64, options: u32,
    ) -> KernReturn;
    pub fn IOConnectUnmapMemory64(conn: MachPort, mem_type: u32, task: MachPort, addr: u64) -> KernReturn;

    pub fn IONotificationPortCreate(main_port: MachPort) -> IONotificationPortRef;
    pub fn IONotificationPortDestroy(port: IONotificationPortRef);
    pub fn IONotificationPortGetRunLoopSource(port: IONotificationPortRef) -> *mut c_void;
    pub fn IONotificationPortGetMachPort(port: IONotificationPortRef) -> MachPort;
    pub fn IOServiceAddInterestNotification(
        notify_port: IONotificationPortRef,
        service: IoService,
        interest_type: *const c_char,
        callback: IOServiceInterestCallback,
        refcon: *mut c_void,
        notification: *mut IoObject,
    ) -> KernReturn;
}

#[link(name = "CoreFoundation", kind = "framework")]
extern "C" {
    pub fn CFStringCreateWithCString(alloc: *const c_void, s: *const c_char, enc: u32) -> *const c_void;
    pub fn CFDictionarySetValue(dict: *mut c_void, key: *const c_void, value: *const c_void);
    pub fn CFRelease(obj: *const c_void);
    pub fn CFRunLoopGetCurrent() -> *mut c_void;
    pub fn CFRunLoopRunInMode(mode: *const c_void, seconds: f64, return_after_source_handled: bool) -> i32;
    pub fn CFRunLoopAddSource(rl: *mut c_void, source: *mut c_void, mode: *const c_void);
    pub fn CFRunLoopRemoveSource(rl: *mut c_void, source: *mut c_void, mode: *const c_void);
    pub static kCFRunLoopDefaultMode: *const c_void;
}

extern "C" {
    pub static mach_task_self_: MachPort;
}

pub fn kern_name(kr: KernReturn) -> &'static str {
    match kr {
        KERN_SUCCESS => "kIOReturnSuccess",
        KERN_NOT_SUPPORTED => "kIOReturnUnsupported",
        KERN_NOT_READY => "kIOReturnNotReady",
        KERN_TIMEOUT => "kIOReturnTimeout",
        KERN_BAD_ARGUMENT => "kIOReturnBadArgument",
        KERN_NO_MEMORY => "kIOReturnNoMemory",
        KERN_NOT_PRIVILEGED => "kIOReturnNotPrivileged",
        KERN_EXCLUSIVE_ACCESS => "kIOReturnExclusiveAccess",
        KERN_NOT_FOUND => "kIOReturnNotFound",
        _ => "kern_error",
    }
}
