# Navi3MetalPlugin (bring-up skeleton)

This bundle is an `MTLDevice` / `MTLCommandQueue` skeleton that the dext can
advertise through `MetalPluginName` / `MetalPluginClassName`. It is **not a
working Metal driver**, has no build target in this repository, and is not
exercised by the host tests.

## What works

- `Navi3MetalDevice` implements the basic `MTLDevice` properties and creates
  host-memory `Navi3MetalBuffer` objects (`malloc`, not dext DMA or VRAM).
- `Navi3MetalCommandQueue` owns the opaque queue handle returned by
  `navi3_create_queue()`.
- `Navi3MetalRenderEncoder` records pipeline, viewport, scissor, cull/winding,
  depth-stencil, buffer/texture/bytes bindings and draw calls in order.
- `Navi3MetalCommandBuffer` records encoder command lists, supports empty
  submissions, invokes scheduled/completed handlers synchronously, and reports
  `MTLCommandBufferStatusError` when a command buffer contains recorded work.

## What is not implemented

- No Vulkan device or `vkQueueSubmit` bridge. `navi3_submit()` accepts an empty
  submit and returns `-2` (`NAVI3_SUBMIT_UNSUPPORTED`) for non-empty input.
- No translation of recorded commands to Vulkan or PM4, no pipeline/shader
  compilation (`newLibraryWithSource:` returns an error), no compute or blit
  encoders, no texture objects, no samplers, and no depth-stencil/sampler
  state objects.
- No presentation/scanout/WSI: `presentDrawable:` is a no-op.
- Buffers are host memory, not dext DMA or VRAM; `registryID` and
  `recommendedMaxWorkingSetSize` are placeholders.
- The bundle is not wired to the dext's `dextHandle`: no code in this repository
  instantiates `Navi3MetalDevice` yet.
- Nothing here has been compiled with the macOS SDK or run on a GPU.

The `accel` Rust tests cover only the `navi3_*` FFI lifecycle and the
argument/refusal paths; they do not exercise Objective-C or Metal.
