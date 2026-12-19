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
- MSL compiler (
untime/src/shader/msl.rs) supports a practical subset for real shaders:
  - Stages: ertex / ragment / kernel entry points, stage-in/out, buffer/texture/sampler bindings.
  - Types/qualifiers: structs, arrays, typedef/using aliases (including local using), constant/device/	hread/	hreadgroup address spaces, const/constexpr globals (including program-scope constant T x = ... constants), function-scope locals.
  - Control flow: if/else, or, while, do-while, switch/case/default (including non-literal/const-expression case values), reak/continue/
eturn, ternary.
  - Textures/samplers: sample (bias/lod/gradient), 
ead/write, get_width/height/depth, get_array_size(), get_num_samples(), get_num_mip_levels(), depth/MS/array/cube-array forms.
  - Builtins: common math (bs/fabs/min/max/fmin/fmax/clamp/saturate/mix/step/smoothstep, trig/exp/log/pow/sqrt/rsqrt/fma/mad, dot/cross/normalize/length/distance/reflect/refract, select/all/any, sign/floor/ceil/fract/round/trunc/rint, isnan/isinf/isfinite, popcount/reverse_bits), 	hreadgroup_barrier (mem_flags scope constants), discard_fragment().
  - Parser/diagnostics: line/column source locations and clearer parse/compile error messages; tolerant [[attribute]] parsing (including namespaced attrs); static_assert(...) accepted as no-op; string/char literals skipped; ast::/precise:: scoped names normalized.
  - Not supported (explicit): full Metal standard library/templates/overload resolution, enums, atomics, SIMD-group reductions/shuffles (except barrier placeholder), ray tracing/mesh/tile stages, clz/ctz (no portable SPIR-V 1.3 mapping in this backend), sizeof as expression, full preprocessor, and many advanced Metal attributes/semantics.
- Apple metallib binaries are only loadable when they contain embedded LLVM AIR bitcode
  that the Navi3 translator can compile; fully proprietary metallib archives without
  extractable AIR bitcode are rejected with diagnostics.
- Argument buffers are Tier 2 encoded/materialized in the bridge; full GPU descriptor
  indexing/Metal argument-buffer ABI parity is not implemented.
- Indirect command execution uses real Vulkan indirect draw/dispatch commands; Metal ICB
  encoding remains CPU-side and some advanced ICB features (tessellation/resource inheritance) are unsupported.
- Ray tracing/mesh/tile require Vulkan extensions/features not enabled by this backend;
  unsupported RT operations return explicit errors and mesh/tile pipelines are reported unsupported.
