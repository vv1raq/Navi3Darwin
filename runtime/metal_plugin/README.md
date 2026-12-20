# Navi3MetalPlugin

Objective-C Metal plugin wired to the Rust Vulkan/Metal bridge.

## Implemented

- `Navi3MetalDevice` creates a Vulkan context through `navi3_vk_device_create`
  (system Vulkan loader + RADV ICD, AMD `0x1002` adapter). If no Vulkan AMD device
  is available, device creation fails closed.
- Metal objects backed by Rust/Vulkan handles:
  - `Navi3MetalBuffer` (`MTLBuffer`) backed by a Vulkan buffer.
  - `Navi3MetalTexture` (`MTLTexture`) backed by a Vulkan image/view.
  - `Navi3MetalSampler` / `Navi3MetalDepthStencil`.
  - `Navi3MetalLibrary` / `Navi3MetalFunction` compiled from MSL source by the
    built-in Rust MSL->SPIR-V compiler (`runtime/src/shader/msl.rs`).
  - `Navi3MetalRenderPipeline` / `Navi3MetalComputePipeline` built from SPIR-V.
- Command recording and submission:
  - `Navi3MetalCommandQueue` / `Navi3MetalCommandBuffer`.
  - `Navi3MetalRenderEncoder` records render pass state/bindings/draws.
  - `Navi3MetalComputeEncoder` records bindings/dispatch.
  - `Navi3MetalBlitEncoder` records copy/fill/mipmap commands.
  - `commit` translates recorded commands to Vulkan and submits them.
- **Binary archives / metallib loading**:
  - `MTLBinaryArchive` (`Navi3MetalBinaryArchive`) can collect pipeline/function
    descriptors and serialize an archive manifest to URL/data.
  - `newLibraryWithData:` / `newLibraryWithURL:` / `newLibraryWithFile:` go through
    the Rust binary loader (`navi3_library_load_binary`) with explicit diagnostics.
  - Supported formats: UTF-8 MSL source, `N3MSL` source container
    (`"N3MSL" + uint32_le source length + UTF-8 MSL source`), `N3SPV1` single-function
    SPIR-V container, and raw LLVM bitcode/wrapper containing AIR (disassembled via
    `llvm-dis` and compiled by the Navi3 AIR->SPIR-V translator when tools are available).
  - Apple `.metallib` / Mach-O containers are handled by best-effort embedded LLVM AIR
    bitcode extraction. If no compilable embedded AIR bitcode is present, the loader
    returns a clear unsupported-format diagnostic (native Apple archives without
    extractable AIR bitcode are not loadable in this backend).
- **Argument buffers**:
  - `Navi3MetalArgumentEncoder` uses a deterministic Tier 2 32-byte slot layout
    (kind/value/offset/length) for buffer/texture/sampler/constant records.
  - Runtime can decode/materialize Tier 2 argument-buffer bindings from a host-visible
    argument buffer via `navi3_cmd_bind_argument_buffer` (real binding-application path).
  - Device reports `MTLArgumentBuffersTier2`.
- **Indirect command buffers**:
  - `Navi3MetalIndirectCommandBuffer` stores CPU-encoded Metal ICB commands (Metal API model).
  - Execution uses real Vulkan indirect commands (`vkCmdDrawIndirect`,
    `vkCmdDrawIndexedIndirect`, `vkCmdDispatchIndirect`) with indirect parameters read
    from Vulkan buffers.
  - `executeCommandsInBuffer:indirectBuffer:...` reads execution ranges from the indirect
    range buffer (GPU-provided range buffer path) and executes those ranges through the
    Vulkan indirect command path.
- **Residency / heaps**:
  - `Navi3MetalHeap` is backed by a real Rust/Vulkan heap object (`navi3_heap_*`) that
    allocates `VkDeviceMemory` and performs linear suballocation tracking tied to Vulkan memory.
  - `Navi3MetalResidencySet` is wired to Rust residency FFI (`navi3_residency_set_*`);
    commit/request/end pin tracked allocations and synchronize residency with Vulkan device
    memory lifetime/visibility (real residency management, not a no-op).
- **Ray tracing / mesh / tile**:
  - Capability queries are explicit (`supportsRaytracing*` / mesh/tile unsupported where not wired).
  - Acceleration-structure build/refit/copy/compaction paths report explicit unsupported
    errors when `VK_KHR_acceleration_structure` is not enabled in the Vulkan backend (not silent no-ops).
  - Mesh/tile pipeline creation returns clear unsupported errors (no mesh/tile shader backend path).
- **Synchronization**:
  - Fence/event/shared-event objects are provided for API compatibility.
- **Custom CAMetalLayer / IOSurface scanout / standalone WSI / WindowServer integration**:
  - `Navi3MetalLayer` is a CAMetalLayer-compatible `CALayer` subclass that vends
    `Navi3MetalDrawable` objects (`CAMetalDrawable`/`MTLDrawable`) backed by
    `Navi3MetalTexture` + `IOSurface`.
  - `nextDrawable` allocates/reuses a drawable pool (IOSurface + GPU texture).
    The device tries to import the IOSurface as a Vulkan image via
    `VK_EXT_metal_objects` (`navi3_texture_create_from_iosurface`), so rendering
    can write directly into IOSurface memory (zero-copy). If import is unavailable,
    present falls back to CPU readback (`getBytes:`/`navi3_texture_get_bytes`) into
    the IOSurface.
  - `presentDrawable` publishes IOSurface contents through CALayer (`contents = IOSurface`)
    for WindowServer/CoreAnimation composition; scanout sink/callback remains available.
  - `Navi3StandalonePresenter` provides a standalone WSI path: it can host a
    `Navi3MetalLayer` in an AppKit `NSWindow` (no system CAMetalLayer) or run
    headless with a scanout callback/sink for external scanout consumers.
  - `Navi3MetalTexture` can be associated with an `IOSurface` (`iosurface` property
    / `newTextureWithDescriptor:iosurface:plane:`) for scanout/display interop and
    reports zero-copy status via `isIOSurfaceBacked`.

## Packaging

- Xcode bundle target: `runtime/metal_plugin/Navi3MetalPlugin.xcodeproj`
  (product: `Navi3MetalPlugin.metalplugin`).
- Makefile target: `make metal-plugin-bundle` (builds
  `build/Navi3MetalPlugin.metalplugin` and links `runtime/target/release/librdn3_runtime.a`).
- Syntax check: `make test-metal-plugin`.

## Limitations

- No hardware validation in this environment. Requires macOS + Vulkan loader +
  RADV ICD + supported AMD RDNA 3 GPU.
- Zero-copy IOSurface presentation depends on `VK_EXT_metal_objects` and a
  MoltenVK/driver stack that accepts IOSurface import for the selected format.
  When unavailable, the layer falls back to CPU readback (`getBytes`).
- The standalone WSI displays IOSurface contents via a CALayer/AppKit window or a
  headless scanout sink; it is not a WindowServer-private CAMetalLayer replacement
  and does not program DCN scanout registers directly.
- MSL compiler (`runtime/src/shader/msl.rs`) supports a practical subset for real shaders:
  - Stages: `vertex`, `fragment`, `kernel`.
  - Types: scalar/bool, vectors/matrices, arrays, structs, pointers/references, textures/samplers, atomics (`atomic_uint`/`atomic_int`/`atomic<T>` for 32-bit ints).
  - Control flow: `if/else`, `for`, `while`, `do-while`, `switch`, `break`/`continue`/`return`, `discard`/`discard_fragment()`.
  - Operators: arithmetic/logical/bitwise, assignments, vector/matrix ops, indexing/member/swizzles.
  - Intrinsics: common math (`sin/cos/tan/abs/min/max/clamp/mix/pow/sqrt/...`), `dot/cross/normalize/length`, derivatives (`dfdx/dfdy/fwidth` + coarse/fine variants), `clz/ctz`, matrix helpers (`transpose`, `determinant`, `inverse`/`matrix_inverse`), `faceforward`.
  - Atomics/barriers: `atomic_load/store/exchange/compare_exchange_weak/strong` (+`_explicit`), `atomic_fetch_add/sub/and/or/xor/min/max` (+`_explicit`), `atomic_init`, `atomic_thread_fence`, `threadgroup_barrier(...)`/`simdgroup_barrier(...)` with compile-time `mem_flags`.
  - SIMD-group (32-bit scalar/vector): `simd_sum/product/min/max/and/or/xor`, prefix inclusive/exclusive variants, `simd_all/any`, `simd_is_first`, `simd_ballot`, `simd_broadcast/broadcast_first`, `simd_shuffle/shuffle_xor/shuffle_up/shuffle_down`.
  - Resources: buffer/texture/sampler bindings, stage-in/stage-out, `texture.sample/sample_compare/read/write/gather/gather_compare`, gradient/bias/level sample options, integer texture offsets, query methods (`get_width/height/depth/array_size/num_mip_levels/num_samples`).
  - Extras: C++-style comments, `struct`/`enum` definitions, helper functions, `constant` globals, `auto` locals, `sizeof`/`alignof` in constant expressions, `static_assert(...)` (top-level and in functions), known attribute tolerance, simple `typedef`/`using` aliases (including `using X = Y;`), vector/array `.length()`/`.size()` constants, non-literal `switch` case values (lowered), and `fast::`/`precise::` math namespace tolerance.
  - Preprocessor: `#define` (object/function-like), `#undef`, `#if/#ifdef/#ifndef/#elif/#else/#endif` with `defined()`, `#error`, and line continuations.
  - Not supported (explicit): full Metal standard library/templates/overload resolution, function overloads/mangling, 64-bit atomics, packed types, full image format coverage, ray tracing/mesh/tile stages, and many advanced Metal attributes/semantics. Full preprocessor/macro semantics are not guaranteed for every edge case (macro state is applied after preprocessing).
- Apple metallib binaries are only loadable when they contain embedded LLVM AIR bitcode
  that the Navi3 translator can compile; fully proprietary metallib archives without
  extractable AIR bitcode are rejected with diagnostics.
- Argument buffers are Tier 2 encoded/materialized in the bridge; full GPU descriptor
  indexing/Metal argument-buffer ABI parity is not implemented.
- Indirect command execution uses real Vulkan indirect draw/dispatch commands; Metal ICB
  encoding remains CPU-side and some advanced ICB features (tessellation/resource inheritance) are unsupported.
- Ray tracing/mesh/tile require Vulkan extensions/features not enabled by this backend;
  unsupported RT operations return explicit errors and mesh/tile pipelines are reported unsupported.
