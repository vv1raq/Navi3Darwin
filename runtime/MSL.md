# MSL to SPIR-V

Run these commands from the runtime directory. The optional validation step
requires Khronos SPIRV-Tools on PATH.

```sh
cargo build --features accel --bin msl2spirv
target/debug/msl2spirv shader.metal --list
target/debug/msl2spirv shader.metal --entry twice -o twice.spv --validate
RDNA3_VALIDATE_MSL=1 cargo test --features accel --test msl_smoke --test msl_templates_overloads
```

For example, save this as shader.metal.

```metal
#include <metal_stdlib>
using namespace metal;
kernel void twice(device float *a [[buffer(0)]], uint i [[thread_position_in_grid]]) {
    a[i] = a[i] * 2.0;
}
```

The compiler processes the translation unit before selecting entries.
Use --list to inspect stages and descriptor bindings. Output requires one
selected entry. Validation checks the selected modules for Vulkan 1.1
before writing. It does not execute the shader or check device features.

This frontend implements a subset of MSL. The tests cover compute, vertex
and fragment shaders, including selected templates and overloads. Full C++
compatibility, mesh and ray tracing execution are unverified. Scalar logical
and conditional expressions use structured branches. Vector conditions use
component selection. Storage images require storage usage and cannot select
a mip level in a read. Sequentially consistent atomics are lowered to
acquire, release or acquire-release according to operation. This does not
preserve a global sequentially consistent order.
