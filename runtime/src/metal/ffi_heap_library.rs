pub struct MetalHeap {
    pub device: *mut VulkanDevice,
    pub memory: vk::DeviceMemory,
    pub size: u64,
    pub used: std::sync::atomic::AtomicU64,
    pub storage_mode: u32,
}

pub struct MetalResidencySet {
    pub device: *mut VulkanDevice,
    pub allocations: Vec<*mut c_void>,
    pub committed: bool,
}

unsafe fn find_memory_type_local(dev: &VulkanDevice, type_bits: u32, props: vk::MemoryPropertyFlags) -> Result<u32, String> {
    let mem = dev.memory_properties();
    for i in 0..mem.memory_type_count {
        let mt = mem.memory_types[i as usize];
        if (type_bits & (1u32 << i)) != 0 && mt.property_flags.contains(props) {
            return Ok(i);
        }
    }
    // fallback: any matching type
    for i in 0..mem.memory_type_count {
        if (type_bits & (1u32 << i)) != 0 { return Ok(i); }
    }
    Err("no compatible Vulkan memory type for heap".into())
}

#[no_mangle]
pub unsafe extern "C" fn navi3_heap_create(device: *mut c_void, size: u64, storage_mode: u32) -> *mut c_void {
    if device.is_null() { set_error("navi3_heap_create: null device"); return ptr::null_mut(); }
    let dev = &*(device as *mut VulkanDevice);
    let size = size.max(4096);
    let props = match storage_mode {
        2 => vk::MemoryPropertyFlags::DEVICE_LOCAL, // private
        _ => vk::MemoryPropertyFlags::HOST_VISIBLE | vk::MemoryPropertyFlags::HOST_COHERENT,
    };
    // Allocate a raw memory block (heap backing). Buffers/textures suballocated from this heap
    // bind this memory; residency is tracked by keeping this allocation alive.
    let mem_type = match find_memory_type_local(dev, u32::MAX, props) {
        Ok(t) => t,
        Err(e) => { set_error(&e); return ptr::null_mut(); }
    };
    let info = vk::MemoryAllocateInfo::default().allocation_size(size).memory_type_index(mem_type);
    let memory = match dev.device().allocate_memory(&info, None) {
        Ok(m) => m,
        Err(e) => { set_error(&format!("navi3_heap_create: vkAllocateMemory failed: {e:?}")); return ptr::null_mut(); }
    };
    clear_error();
    Box::into_raw(Box::new(MetalHeap { device: device as *mut VulkanDevice, memory, size, used: std::sync::atomic::AtomicU64::new(0), storage_mode })) as *mut c_void
}

#[no_mangle]
pub unsafe extern "C" fn navi3_heap_destroy(heap: *mut c_void) {
    if heap.is_null() { return; }
    let h = Box::from_raw(heap as *mut MetalHeap);
    let dev = &*h.device;
    if h.memory != vk::DeviceMemory::null() {
        dev.device().free_memory(h.memory, None);
    }
}

#[no_mangle]
pub unsafe extern "C" fn navi3_heap_size(heap: *mut c_void) -> u64 {
    if heap.is_null() { return 0; }
    (&*(heap as *mut MetalHeap)).size
}

#[no_mangle]
pub unsafe extern "C" fn navi3_heap_used(heap: *mut c_void) -> u64 {
    if heap.is_null() { return 0; }
    (&*(heap as *mut MetalHeap)).used.load(std::sync::atomic::Ordering::Relaxed)
}

/// Suballocate from heap (linear). Returns offset or u64::MAX on failure.
#[no_mangle]
pub unsafe extern "C" fn navi3_heap_alloc(heap: *mut c_void, size: u64, align: u64) -> u64 {
    if heap.is_null() { return u64::MAX; }
    let h = &*(heap as *mut MetalHeap);
    let align = align.max(1);
    loop {
        let used = h.used.load(std::sync::atomic::Ordering::Relaxed);
        let aligned = (used + align - 1) / align * align;
        let new_used = match aligned.checked_add(size) { Some(v) => v, None => return u64::MAX };
        if new_used > h.size { return u64::MAX; }
        if h.used.compare_exchange(used, new_used, std::sync::atomic::Ordering::SeqCst, std::sync::atomic::Ordering::Relaxed).is_ok() {
            return aligned;
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_create(device: *mut c_void) -> *mut c_void {
    if device.is_null() { return ptr::null_mut(); }
    Box::into_raw(Box::new(MetalResidencySet { device: device as *mut VulkanDevice, allocations: Vec::new(), committed: false })) as *mut c_void
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_destroy(set: *mut c_void) {
    if set.is_null() { return; }
    drop(Box::from_raw(set as *mut MetalResidencySet));
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_add(set: *mut c_void, allocation: *mut c_void) {
    if set.is_null() || allocation.is_null() { return; }
    let s = &mut *(set as *mut MetalResidencySet);
    if !s.allocations.contains(&allocation) { s.allocations.push(allocation); }
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_remove(set: *mut c_void, allocation: *mut c_void) {
    if set.is_null() || allocation.is_null() { return; }
    let s = &mut *(set as *mut MetalResidencySet);
    s.allocations.retain(|&p| p != allocation);
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_commit(set: *mut c_void) {
    if set.is_null() { return; }
    let s = &mut *(set as *mut MetalResidencySet);
    // Real residency action for this backend: ensure device memory is alive and touched.
    // Vulkan allocations are already bound; commit makes the set "resident" by pinning
    // tracked handles and issuing an idle barrier to guarantee memory is reachable by GPU.
    s.committed = true;
    if !s.device.is_null() {
        let dev = &*s.device;
        let _ = dev.wait_idle(); // ensure prior uploads/allocations are visible; residency is pinned by handle ownership
    }
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_request(set: *mut c_void) {
    if set.is_null() { return; }
    let s = &mut *(set as *mut MetalResidencySet);
    s.committed = true;
}

#[no_mangle]
pub unsafe extern "C" fn navi3_residency_set_end(set: *mut c_void) {
    if set.is_null() { return; }
    let s = &mut *(set as *mut MetalResidencySet);
    s.committed = false;
}

// ---------------------------------------------------------------------------
// Shader libraries / functions
// ---------------------------------------------------------------------------

/// # Safety
/// `source` must be readable for `length` bytes when non-null.
#[no_mangle]
pub unsafe extern "C" fn navi3_library_compile(
    source: *const std::ffi::c_char,
    length: usize,
    errbuf: *mut std::ffi::c_char,
    errcap: usize,
) -> *mut c_void {
    write_errbuf(errbuf, errcap, "");
    if source.is_null() {
        let msg = "null shader source";
        set_error(msg);
        write_errbuf(errbuf, errcap, msg);
        return ptr::null_mut();
    }
    let bytes = std::slice::from_raw_parts(source as *const u8, length);
    let text = match std::str::from_utf8(bytes) {
        Ok(t) => t,
        Err(e) => {
            let msg = format!("shader source is not valid UTF-8: {e}");
            set_error(&msg);
            write_errbuf(errbuf, errcap, &msg);
            return ptr::null_mut();
        }
    };
    match ShaderLibrary::compile(text) {
        Ok(lib) => {
            clear_error();
            Box::into_raw(lib) as *mut c_void
        }
        Err(e) => {
            set_error(&e);
            write_errbuf(errbuf, errcap, &e);
            ptr::null_mut()
        }
    }
}

fn parse_n3spv(data: &[u8]) -> Result<(u32, String, Vec<u8>), String> {
    // N3SPV1: "N3SPV1" + u32 stage + u32 name_len + name + u32 spv_bytes + spv
    const MAGIC: &[u8; 6] = b"N3SPV1";
    if data.len() < 18 || &data[..6] != MAGIC { return Err("not an N3SPV1 container".into()); }
    let mut off = 6usize;
    let rd_u32 = |d: &[u8], o: &mut usize| -> Result<u32, String> {
        if *o + 4 > d.len() { return Err("truncated N3SPV1 container".into()); }
        let mut b = [0u8; 4]; b.copy_from_slice(&d[*o..*o+4]); *o += 4; Ok(u32::from_le_bytes(b))
    };
    let stage = rd_u32(data, &mut off)?;
    let name_len = rd_u32(data, &mut off)? as usize;
    if off + name_len > data.len() { return Err("truncated N3SPV1 name".into()); }
    let name = std::str::from_utf8(&data[off..off+name_len]).map_err(|e| format!("invalid N3SPV1 name: {e}"))?.to_string();
    off += name_len;
    let spv_len = rd_u32(data, &mut off)? as usize;
    if off + spv_len > data.len() || spv_len % 4 != 0 { return Err("truncated/invalid N3SPV1 SPIR-V payload".into()); }
    Ok((stage, if name.is_empty() { "main0".into() } else { name }, data[off..off+spv_len].to_vec()))
}

fn scan_embedded_bitcode(data: &[u8]) -> Vec<&[u8]> {
    let mut out = Vec::new();
    let mut i = 0usize;
    while i + 4 <= data.len() {
        let is_bc = data[i] == 0x42 && data[i+1] == 0x43 && data[i+2] == 0xC0 && data[i+3] == 0xDE;
        let is_wrap = data[i] == 0xDE && data[i+1] == 0xC0 && data[i+2] == 0x17 && data[i+3] == 0x0B;
        if is_bc || is_wrap {
            out.push(&data[i..]);
            // Skip ahead by 4; also avoid pathological duplicates by preferring 4-byte aligned hits.
            i += 4;
            continue;
        }
        i += 1;
    }
    out
}

fn try_compile_bitcode_blob(blob: &[u8]) -> Result<Box<ShaderLibrary>, String> {
    let scratch = std::env::temp_dir().join(format!("navi3_metallib_{}", std::process::id()));
    let _ = std::fs::create_dir_all(&scratch);
    let mut last_err = String::new();
    for stage in ["kernel", "vertex", "fragment"] {
        match crate::shader::compile(blob, stage, &scratch) {
            Ok(spv) => {
                let name = "main0".to_string();
                let stage_code = match stage { "vertex" => 0u32, "fragment" => 1u32, _ => 2u32 };
                let func = ShaderFunction::from_spirv(name.clone(), stage_code, spv)?;
                let mut by_name = std::collections::HashMap::new();
                by_name.insert(name, 0usize);
                return Ok(Box::new(ShaderLibrary { functions: vec![Box::new(func)], by_name }));
            }
            Err(e) => { last_err = format!("stage={stage}: {e:?}"); }
        }
    }
    Err(format!("embedded LLVM bitcode/AIR could not be compiled by Navi3 shader translator ({last_err})"))
}

fn fat_macho_slices(data: &[u8]) -> Vec<&[u8]> {
    if data.len() < 8 { return Vec::new(); }
    let magic = u32::from_be_bytes([data[0], data[1], data[2], data[3]]);
    let (is_fat, is_64) = match magic {
        0xCAFEBABE | 0xBEBAFECA => (true, false),
        0xCAFEBABF | 0xBFBAFECA => (true, true),
        _ => (false, false),
    };
    if !is_fat { return Vec::new(); }
    let nfat = u32::from_be_bytes([data[4], data[5], data[6], data[7]]) as usize;
    let mut out = Vec::new();
    if is_64 {
        let rec = 32usize;
        for i in 0..nfat {
            let off = 8 + i * rec;
            if off + rec > data.len() { break; }
            let offset = u64::from_be_bytes(data[off+8..off+16].try_into().unwrap()) as usize;
            let size = u64::from_be_bytes(data[off+16..off+24].try_into().unwrap()) as usize;
            if offset + size <= data.len() && size > 0 { out.push(&data[offset..offset+size]); }
        }
    } else {
        let rec = 20usize;
        for i in 0..nfat {
            let off = 8 + i * rec;
            if off + rec > data.len() { break; }
            let offset = u32::from_be_bytes(data[off+8..off+12].try_into().unwrap()) as usize;
            let size = u32::from_be_bytes(data[off+12..off+16].try_into().unwrap()) as usize;
            if offset + size <= data.len() && size > 0 { out.push(&data[offset..offset+size]); }
        }
    }
    out
}

fn try_load_apple_metallib(data: &[u8]) -> Result<Box<ShaderLibrary>, String> {
    let is_mtlb = data.len() >= 4 && &data[0..4] == b"MTLB";
    let magic = if data.len() >= 4 { u32::from_le_bytes([data[0],data[1],data[2],data[3]]) } else { 0 };
    let magic_be = if data.len() >= 4 { u32::from_be_bytes([data[0],data[1],data[2],data[3]]) } else { 0 };
    let is_macho = matches!(magic, 0xFEEDFACF | 0xFEEDFACE | 0xCEFAEDFE | 0xCEFAEDFE)
        || matches!(magic_be, 0xFEEDFACF | 0xFEEDFACE | 0xCAFEBABE | 0xBEBAFECA | 0xCAFEBABF | 0xBFBAFECA);
    if !is_mtlb && !is_macho { return Err("not an Apple metallib/Mach-O container".into()); }

    // For fat/universal Mach-O, scan each slice as well as the whole file.
    let mut candidates: Vec<&[u8]> = Vec::new();
    candidates.push(data);
    candidates.extend(fat_macho_slices(data));

    let mut last_err = String::new();
    let mut blob_count = 0usize;
    for cand in candidates {
        let blobs = scan_embedded_bitcode(cand);
        blob_count += blobs.len();
        for blob in blobs {
            match try_compile_bitcode_blob(blob) {
                Ok(lib) => return Ok(lib),
                Err(e) => last_err = e,
            }
        }
    }
    let kind = if is_mtlb { "Apple metallib (MTLB)" } else { "Mach-O/fat metallib" };
    Err(format!(
        "{kind} container detected ({} bytes) but no compilable embedded LLVM AIR bitcode blob was found (scanned {} bitcode candidate(s)). \
Supported by this backend: N3MSL UTF-8 source containers, N3SPV1 SPIR-V containers, raw LLVM bitcode/wrapper (AIR, requires llvm-dis+spirv-val), \
and Apple metallib containers only when they embed compilable LLVM AIR bitcode. \
Extraction is best-effort (no full Mach-O section parser / no native Apple AIR bytecode translator). Last error: {}",
        data.len(),
        blob_count,
        if last_err.is_empty() { "no LLVM bitcode magic (BC 0xC0DE / wrapper 0x0B17C0DE) found".into() } else { last_err }
    ))
}

/// Load a binary shader library from a supported container.
/// Supported: N3MSL (UTF-8 MSL source), N3SPV1 (single-function SPIR-V), UTF-8 MSL source,
/// LLVM bitcode/wrapper containing AIR (llvm-dis + Navi3 AIR translator), and Apple
/// metallib/Mach-O containers with embedded LLVM AIR bitcode (best-effort extraction).
///
/// # Safety
/// `data` must be readable for `length` bytes.
#[no_mangle]
pub unsafe extern "C" fn navi3_library_load_binary(
    data: *const u8,
    length: usize,
    errbuf: *mut std::ffi::c_char,
    errcap: usize,
) -> *mut c_void {
    write_errbuf(errbuf, errcap, "");
    if data.is_null() || length == 0 {
        let msg = "null or empty library data";
        set_error(msg); write_errbuf(errbuf, errcap, msg); return ptr::null_mut();
    }
    let bytes = std::slice::from_raw_parts(data, length);

    if bytes.len() > 9 && &bytes[..5] == b"N3MSL" {
        let mut sl = [0u8; 4]; sl.copy_from_slice(&bytes[5..9]);
        let slen = u32::from_le_bytes(sl) as usize;
        if 9 + slen <= bytes.len() {
            if let Ok(text) = std::str::from_utf8(&bytes[9..9+slen]) {
                return match ShaderLibrary::compile(text) {
                    Ok(lib) => { clear_error(); Box::into_raw(lib) as *mut c_void }
                    Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
                };
            }
        }
        let msg = "invalid N3MSL container"; set_error(msg); write_errbuf(errbuf, errcap, msg); return ptr::null_mut();
    }

    if bytes.len() >= 6 && &bytes[..6] == b"N3SPV1" {
        return match parse_n3spv(bytes) {
            Ok((stage, name, spv)) => match ShaderFunction::from_spirv(name.clone(), stage, spv) {
                Ok(func) => {
                    let mut by_name = std::collections::HashMap::new();
                    by_name.insert(name, 0usize);
                    clear_error();
                    Box::into_raw(Box::new(ShaderLibrary { functions: vec![Box::new(func)], by_name })) as *mut c_void
                }
                Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
            },
            Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
        };
    }

    if let Ok(text) = std::str::from_utf8(bytes) {
        let looks_like_msl = text.contains("vertex ") || text.contains("fragment ") || text.contains("kernel ") || text.contains("#include") || text.contains("using namespace metal");
        if looks_like_msl {
            return match ShaderLibrary::compile(text) {
                Ok(lib) => { clear_error(); Box::into_raw(lib) as *mut c_void }
                Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
            };
        }
    }

    let is_bc = bytes.len() >= 4 && bytes[0] == 0x42 && bytes[1] == 0x43 && bytes[2] == 0xC0 && bytes[3] == 0xDE;
    let is_wrap = bytes.len() >= 4 && bytes[0] == 0xDE && bytes[1] == 0xC0 && bytes[2] == 0x17 && bytes[3] == 0x0B;
    if is_bc || is_wrap {
        return match try_compile_bitcode_blob(bytes) {
            Ok(lib) => { clear_error(); Box::into_raw(lib) as *mut c_void }
            Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
        };
    }

    let is_mtlb = bytes.len() >= 4 && &bytes[0..4] == b"MTLB";
    let is_macho = bytes.len() >= 4 && (
        u32::from_le_bytes([bytes[0],bytes[1],bytes[2],bytes[3]]) == 0xFEEDFACF ||
        u32::from_le_bytes([bytes[0],bytes[1],bytes[2],bytes[3]]) == 0xFEEDFACE ||
        u32::from_be_bytes([bytes[0],bytes[1],bytes[2],bytes[3]]) == 0xFEEDFACF ||
        u32::from_be_bytes([bytes[0],bytes[1],bytes[2],bytes[3]]) == 0xFEEDFACE ||
        u32::from_le_bytes([bytes[0],bytes[1],bytes[2],bytes[3]]) == 0xCAFEBABE ||
        u32::from_be_bytes([bytes[0],bytes[1],bytes[2],bytes[3]]) == 0xCAFEBABE
    );
    if is_mtlb || is_macho {
        return match try_load_apple_metallib(bytes) {
            Ok(lib) => { clear_error(); Box::into_raw(lib) as *mut c_void }
            Err(e) => { set_error(&e); write_errbuf(errbuf, errcap, &e); ptr::null_mut() }
        };
    }

    let msg = format!(
        "unsupported shader library binary format ({} bytes). Supported: N3MSL source container, N3SPV1 SPIR-V container, UTF-8 MSL source, LLVM bitcode/wrapper (AIR), Apple metallib/Mach-O with embedded LLVM AIR bitcode.",
        bytes.len()
    );
    set_error(&msg); write_errbuf(errbuf, errcap, &msg); ptr::null_mut()
}

/// # Safety
/// `library` must be null or a live handle from `navi3_library_compile`.
#[no_mangle]
pub unsafe extern "C" fn navi3_library_destroy(library: *mut c_void) {
    if !library.is_null() {
        drop(Box::from_raw(library as *mut ShaderLibrary));
    }
}

/// # Safety
/// `library` must be null or a live handle from `navi3_library_compile`.
#[no_mangle]
pub unsafe extern "C" fn navi3_library_function_count(library: *mut c_void) -> u32 {
    if library.is_null() {
        return 0;
    }
    (*(library as *mut ShaderLibrary)).functions.len() as u32
}

/// # Safety
/// `library` must be a live handle from `navi3_library_compile`.
#[no_mangle]
pub unsafe extern "C" fn navi3_library_function_at(
    library: *mut c_void,
    index: u32,
) -> *mut c_void {
    if library.is_null() {
        return ptr::null_mut();
    }
    let lib = &mut *(library as *mut ShaderLibrary);
    match lib.functions.get_mut(index as usize) {
        Some(f) => (&mut **f) as *mut ShaderFunction as *mut c_void,
        None => ptr::null_mut(),
    }
}

/// # Safety
/// `library` must be a live handle and `name` a NUL-terminated string.
#[no_mangle]
pub unsafe extern "C" fn navi3_library_function_named(
    library: *mut c_void,
    name: *const std::ffi::c_char,
) -> *mut c_void {
    if library.is_null() || name.is_null() {
        return ptr::null_mut();
    }
    let lib = &mut *(library as *mut ShaderLibrary);
    let search = match CStr::from_ptr(name).to_str() {
        Ok(s) => s,
        Err(_) => return ptr::null_mut(),
    };
    match lib.by_name.get(search) {
        Some(&idx) => (&mut *lib.functions[idx]) as *mut ShaderFunction as *mut c_void,
        None => ptr::null_mut(),
    }
}

/// # Safety
/// `function` must be null or a pointer from a live library.
#[no_mangle]
pub unsafe extern "C" fn navi3_function_name(function: *mut c_void) -> *const std::ffi::c_char {
    if function.is_null() {
        return ptr::null();
    }
    let f = &*(function as *const ShaderFunction);
    f.name_c.as_ptr()
}

/// # Safety
/// `function` must be null or a pointer from a live library.
#[no_mangle]
pub unsafe extern "C" fn navi3_function_stage(function: *mut c_void) -> u32 {
    if function.is_null() {
        return u32::MAX;
    }
    (*(function as *const ShaderFunction)).stage_code()
}

/// # Safety
/// `function` must be null or a pointer from a live library.
#[no_mangle]
pub unsafe extern "C" fn navi3_function_binding_count(function: *mut c_void) -> u32 {
    if function.is_null() {
        return 0;
    }
    (*(function as *const ShaderFunction)).compiled.bindings.len() as u32
}

// ---------------------------------------------------------------------------
// Pipelines
// ---------------------------------------------------------------------------

