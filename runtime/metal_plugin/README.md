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
  - `newLibraryWithData:` / `newLibraryWithURL:` / `newLibraryWithFile:` load
    either a UTF-8 MSL source payload or an `N3MSL` source container
    (`"N3MSL" + uint32_le source length + UTF-8 MSL source`).
  - Native Apple `.metallib` binaries are not parsed (format is proprietary).
- **Argument buffers**:
  - `Navi3MetalArgumentEncoder` (Tier 1 layout) encodes buffer/texture/sampler
    arguments into a `MTLBuffer` as 32-byte slots (kind/value/offset/length).
  - Argument buffers can be bound through normal buffer binding points.
- **Indirect command buffers**:
  - `Navi3MetalIndirectCommandBuffer` stores CPU-recorded indirect commands.
  - Render/compute encoders execute indirect command buffers by replaying
    recorded draw/dispatch commands.
  - GPU-indirect range buffers fall back to executing the full command range.
- **Residency / heaps**:
  - `Navi3MetalHeap` tracks allocations and creates buffers/textures from heap
    descriptors.
  - `Navi3MetalResidencySet` tracks allocations; commit/request/end are explicit
    no-ops because Vulkan allocations in this backend are already resident.
- **Ray tracing / mesh / tile (API surface)**:
  - Acceleration structure objects and acceleration-structure command encoder are
    exposed as API stubs; build/refit/copy operations are no-ops because the
    Vulkan backend does not wire `VK_KHR_acceleration_structure`.
  - Mesh/tile pipeline creation selectors are implemented and return clear
    "not supported" errors (no mesh/tile shader backend path).
  - `supportsRaytracing*` / mesh/tile capability queries report unsupported.
- **Synchronization**:
  - Fence/event/shared-event objects are provided for API compatibility.
- **Custom CAMetalLayer / IOSurface scanout / standalone WSI**:
  - `Navi3MetalLayer` is a CAMetalLayer-compatible `CALayer` subclass that vends
    `Navi3MetalDrawable` objects (`CAMetalDrawable`/`MTLDrawable`) backed by
    `Navi3MetalTexture` + `IOSurface`.
  - `nextDrawable` allocates/reuses a drawable pool (IOSurface + GPU texture).
    On present, the rendered texture is read back into the drawable's IOSurface
    (`getBytes:`/`navi3_texture_get_bytes`), then published as layer contents and/or
    forwarded to a scanout sink.
  - `Navi3StandalonePresenter` provides a standalone WSI path: it can host a
    `Navi3MetalLayer` in an AppKit `NSWindow` (no system CAMetalLayer) or run
    headless with a scanout callback/sink for external scanout consumers.
  - `Navi3MetalTexture` can be associated with an `IOSurface` (`iosurface` property
    / `newTextureWithDescriptor:iosurface:plane:`) for scanout/display interop.

## Packaging

- Xcode bundle target: `runtime/metal_plugin/Navi3MetalPlugin.xcodeproj`
  (product: `Navi3MetalPlugin.metalplugin`).
- Makefile target: `make metal-plugin-bundle` (builds
  `build/Navi3MetalPlugin.metalplugin` and links `runtime/target/release/librdn3_runtime.a`).
- Syntax check: `make test-metal-plugin`.

## Limitations

- No hardware validation in this environment. Requires macOS + Vulkan loader +
  RADV ICD + supported AMD RDNA 3 GPU.
- IOSurface presentation uses CPU readback (`getBytes`) from the Vulkan-backed
  texture into the IOSurface; there is no zero-copy IOSurface/Vulkan external-memory
  import (`VK_EXT_metal_objects`) yet.
- The standalone WSI displays IOSurface contents via a CALayer/AppKit window or a
  headless scanout sink; it is not a WindowServer-private CAMetalLayer replacement
  and does not program DCN scanout registers directly.
- MSL compiler supports a broader practical subset (threadgroup/device globals, array/depth/MS texture forms, non-literal switch cases, typedef/using aliases), but still not full Metal shading language (no templates/full stdlib).
- Native Apple metallib binary parsing is not implemented.
- Argument buffers are Tier 1 CPU-encoded slots; no Tier 2 resource descriptors.
- Indirect command buffers are CPU-recorded/replayed; not GPU-written.
- Ray tracing/mesh/tile are API-surface stubs; no Vulkan RT/mesh/tile execution.
- Residency set is a tracking/no-op wrapper (no explicit Vulkan residency management).
