# Navi3MetalPlugin

Objective-C Metal plugin skeleton wired to the Rust Vulkan/Metal bridge.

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

## Not implemented / limitations

- No hardware validation in this environment. Requires macOS + Vulkan loader +
  RADV ICD + supported AMD RDNA 3 GPU.
- No CAMetalLayer/drawable presentation, IOSurface import, WindowServer
  compositing integration.
- MSL compiler supports a practical subset, not full Metal shading language.
- No precompiled metallib/archive loading, argument buffers, indirect command
  buffers, ray tracing, mesh/tile shaders, heaps/residency.
- The plugin is syntax-checked by `make test-metal-plugin`; it is not packaged
  as a loadable `.metalplugin` by the Xcode project.
