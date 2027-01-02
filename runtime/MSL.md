# MSL, metallib, AIR and LLVM IR to SPIR-V

Run these commands from the runtime directory. The optional validation step
requires Khronos SPIRV-Tools on PATH.

```sh
cargo build --features accel --bin msl2spirv
target/debug/msl2spirv shader.metal --list
target/debug/msl2spirv shader.metal --entry twice -o twice.spv --validate
RDNA3_VALIDATE_MSL=1 cargo test --features accel --test msl_smoke --test msl_templates_overloads
```

## Binary and LLVM inputs

```sh
target/debug/msl2spirv library.metallib --list
target/debug/msl2spirv library.metallib --entry add_one --validate -o add.spv
target/debug/msl2spirv compute.air --validate -o compute.spv
target/debug/msl2spirv compute.ll --stage kernel --entry main --validate -o main.spv
```

Listing an MTLB function directory reads names and stages without compiling.
Translation requires embedded AIR bitcode and a compatible llvm-dis on PATH.
When llvm-dis is missing, the compiler tries Clang. Raw LLVM bitcode (.bc)
and LLVM wrappers are recognized by signature. Textual .ll needs no disassembler.
For plain LLVM IR without AIR metadata, the default stage is kernel and the
entry must be a void function without parameters. Select it with --entry
when the module contains several functions.

The AIR translator supports a subset of LLVM IR, including kernel buffers
and scalar thread_position_in_grid. Listing a function does not guarantee
translation. Graphics stage inputs and outputs, unsupported intrinsics and
libraries without AIR payloads can prevent compilation. The Metal binary
loader validates all translated entries with spirv-val before returning them.
See [MetalLibraryArchive](https://github.com/YuAo/MetalLibraryArchive)
for the MTLB section and tag layout.

### SDL graphics regression

The graphics path lowers forward-only numeric SSA through the MSL backend.
It handles packed vertex results, a single float4 fragment target, constant
buffer loads, 2D sampling, gradients and the color math in the tested SDL
macOS library. It assumes matching varying order across stages. Loops,
arbitrary pointer arithmetic and general graphics ABI support remain outside
this subset.

Run the integration test from this directory with the extracted macOS SDL
metallib. The tested file has SHA-256
`d3b97331d7421ac8d7a9ee6aaa925bb7f1d3428853d514c2a5bf32c2b1fd702b`.

```sh
SDL_METALLIB=/path/to/sdl.metallib cargo test --features accel --test sdl_metallib -- --ignored
```

The test verifies seven entry names, their stages, descriptor bindings,
texture sample counts and Vulkan 1.1 validation. It does not compare rendered pixels.

## MSL source

Use repeated `--constant INDEX=VALUE` options to set SPIR-V specialization
defaults for MSL `[[function_constant(INDEX)]]` declarations. The compiler
checks each value against the declared type (bool, int, uint or float)
and preserves SpecId decorations. For a shader with a boolean at index 0
and a float at index 1, run the following command.

```sh
target/debug/msl2spirv adjust.metal --entry adjust --constant 0=true --constant 1=2.5 --validate -o adjust.spv
```

The CLI accepts these options for MSL source only. The Rust API exposes
the same functionality through `msl::compile_with_constants`.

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
selected entry. Validation checks SPIR-V 1.3 modules for Vulkan 1.1
and SPIR-V 1.4 modules for Vulkan 1.2
before writing. It does not execute the shader or check device features.

Texture arrays accept a separate integer slice after the spatial coordinate
for sample, read, write, gather and depth comparison operations. Supply
gradients for spatial dimensions only.

Quad reductions include `quad_sum`, `quad_product`, `quad_min`, `quad_max`,
`quad_and`, `quad_or`, `quad_xor`, `quad_all` and `quad_any`. They require
clustered subgroup arithmetic with groups of four lanes.
Other quad operations include `quad_broadcast`, `quad_shuffle` and
`quad_shuffle_xor`. Constant indices use subgroup quad instructions.
Dynamic indices require subgroup shuffle support. Device support for the
requested stage and subgroup operations must be checked at runtime.

For textual AIR, stage outputs follow the input parameters in entry
metadata and correspond to the operands of `air.write_vertex_output` or
`air.write_fragment_output`. Texture and sampler handles are explicit
parameters. For `air.threadgroup_pointer`, a positive `air.buffer_size`
in bytes fixes the array length. Omitting it selects dynamic allocation,
as with an MSL `threadgroup float *scratch [[threadgroup(2)]]` parameter.

Set each dynamic slot with `setThreadgroupMemoryLength:atIndex:` before
dispatch. The length must be a positive multiple of the element stride.
The compute runtime caches variants by local size and array lengths.
Standalone SPIR-V consumers must specialize SpecId `65536 + index` to
the element count (bytes divided by the stride reported by `--list`).
The unspecialized default reserves only one element.

For argument buffers, declare a `constant Args&` parameter with
`[[buffer(n)]]`. Assign each device pointer, texture or sampler field a
unique `[[id(i)]]` in the range 0–255. Each field maps to Vulkan binding
`256 * (n + 1) + i`. Use the plugin argument encoder to populate the
buffer. Nested groups, resource arrays, inline values and binary
interoperability with Apple's argument buffer layout are unsupported.

The MSL extension stage tests validate minimal entry declarations for
SPV_EXT_mesh_shader and SPV_KHR_ray_tracing. Mesh entries without an output
object use point topology with bounds of one vertex and one primitive.
These tests do not exercise mesh payloads, geometry output or ray traversal.

This frontend implements a subset of MSL. The tests cover compute, vertex
and fragment shaders, including selected templates and overloads. Full C++
compatibility, mesh and ray tracing execution are unverified. Scalar logical
and conditional expressions use structured branches. Vector conditions use
component selection. Storage images require storage usage and cannot select
a mip level in a read. Sequentially consistent atomics are lowered to
acquire, release or acquire-release according to operation. This does not
preserve a global sequentially consistent order.

## Additional language features and builtins

Range-for over local arrays (by value or `const auto&`), comma-separated `for`
steps, `T{...}` construction, explicit template type arguments, `!` on boolean
vectors, `signbit`, `ldexp`, `modf`, `frexp`, `sincos`, 4x8 and 2x16 norm
pack/unpack, `rotate`, `extract_bits`, `insert_bits`, `absdiff`, `hadd`,
`rhadd`, `mul24` and `mad24`. Integer helpers
listed here accept 32-bit types.

`mulhi`, `madhi`, `addsat` and `subsat` accept signed and unsigned 8-, 16-,
32- and 64-bit scalars and vectors. Floating-point helpers include
`isnormal`, `copysign`, ordered and unordered comparisons, `asinpi`,
`acospi`, `atanpi` and `atan2pi`. Run
`RDNA3_VALIDATE_MSL=1 cargo test --features accel --test metal_intrinsics`
from the runtime directory with spirv-val on PATH. This checks module
validity. Numerical results still need GPU execution tests.

### Operators, layout and pointers

Structs support free and member operator overloads, including arithmetic,
comparisons, unary negation and member `operator[]` and `operator()`.
Template overloads are a fallback when ordinary candidates are absent.
Overload selection does not implement all C++ ranking rules.

`sizeof` and `alignof` inspect parameters, explicit and inferred locals,
array elements, swizzles and dereferences without emitting side effects.
For example, `sizeof(i++)` leaves `i` unchanged. Pointer size is 8 bytes.

Buffer pointers support local aliases, indexing, reassignment and offset
updates. Casts such as `(device atomic_uint*)p` require compatible storage
and cannot change address space. Thread pointers to locals can be
dereferenced but cannot be rebound. Escape checks conservatively retain
possible local targets across assignments, so a later unconditional
overwrite may still lead to a diagnostic.

Run `RDNA3_VALIDATE_MSL=1 cargo test --features accel --test msl_cpp`
with spirv-val on PATH for positive and negative examples.
