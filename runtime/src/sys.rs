//! Raw IOKit / CoreFoundation FFI (only what we need).
use std::os::raw::{c_char, c_void};

pub type KernReturn = i32;
pub type MachPort = u32;

pub const KERN_SUCCESS: KernReturn = 0;
pub const K_IO_MAP_ANYWHERE: u32 = 1;
pub const K_CF_STRING_ENCODING_UTF8: u32 = 0x0800_0100;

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
    pub fn IOConnectMapMemory64(
        conn: MachPort, mem_type: u32, task: MachPort,
        addr: *mut u64, size: *mut u64, options: u32,
    ) -> KernReturn;
    pub fn IOConnectUnmapMemory64(conn: MachPort, mem_type: u32, task: MachPort, addr: u64) -> KernReturn;
}

#[link(name = "CoreFoundation", kind = "framework")]
extern "C" {
    pub fn CFStringCreateWithCString(alloc: *const c_void, s: *const c_char, enc: u32) -> *const c_void;
    pub fn CFDictionarySetValue(dict: *mut c_void, key: *const c_void, value: *const c_void);
    pub fn CFRelease(obj: *const c_void);
}

extern "C" {
    pub static mach_task_self_: MachPort;
}
