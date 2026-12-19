#![cfg(feature = "accel")]

use rdna3::shader::msl::{compile_source, Stage};

#[test]
fn smoke_global_threadgroup_and_array_texture() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;

threadgroup float shared_data[64];

kernel void main0(device float* out [[buffer(0)]],
                  texture2d_array<float> tex [[texture(0)]],
                  sampler samp [[sampler(0)]],
                  uint tid [[thread_index_in_threadgroup]],
                  uint gid [[thread_position_in_grid]]) {
    shared_data[tid] = float(tid);
    float4 c = tex.sample(samp, float3(0.0, 0.0, float(tid)));
    out[gid] = shared_data[tid] + c.x;
}
"#;
    let r = compile_source(src).expect("compile");
    assert_eq!(r.len(), 1);
    assert_eq!(r[0].stage, Stage::Kernel);
}

#[test]
fn smoke_non_literal_case() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
constant int A = 2;
kernel void main0(device uint* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    uint v = 0;
    int k = int(gid);
    switch (k) {
        case A: v = 1; break;
        case A+1: v = 2; break;
        default: v = 3; break;
    }
    out[gid] = v;
}
"#;
    let r = compile_source(src).expect("compile");
    assert_eq!(r.len(), 1);
}

#[test]
fn smoke_depth_and_ms_texture_forms() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
fragment float fs_main(depth2d<float> d [[texture(0)]],
                       texture2d_ms<float> ms [[texture(1)]],
                       sampler s [[sampler(0)]]) {
    float z = d.sample(s, float2(0.5, 0.5));
    uint w = ms.get_width();
    return z + float(w);
}
"#;
    let r = compile_source(src).expect("compile");
    assert_eq!(r.len(), 1);
    assert_eq!(r[0].stage, Stage::Fragment);
}

#[test]
fn smoke_typedef_using() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
typedef float4 MyVec;
using MyFloat = float;
kernel void main0(device MyVec* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    MyFloat x = 1.0;
    out[gid] = MyVec(x, 0.0, 0.0, 1.0);
}
"#;
    let r = compile_source(src).expect("compile");
    assert_eq!(r.len(), 1);
}

#[test]
fn smoke_threadgroup_barrier_and_mem_flags() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device float* out [[buffer(0)]],
                  uint tid [[thread_index_in_threadgroup]],
                  uint gid [[thread_position_in_grid]]) {
    threadgroup float tmp[64];
    tmp[tid] = out[gid];
    threadgroup_barrier(mem_flags::mem_threadgroup);
    out[gid] = tmp[tid];
}
"#;
    let r = compile_source(src).expect("compile");
    assert_eq!(r.len(), 1);
}

#[test]
fn smoke_builtin_aliases_and_bit_ops() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device float* out [[buffer(0)]], device uint* out2 [[buffer(1)]],
                  uint gid [[thread_position_in_grid]]) {
    float a = fmin(1.0, 2.0);
    float b = fmax(a, 0.5);
    float c = mad(a, b, 1.0);
    float d = rint(c);
    bool n = isnan(d);
    bool inf = isinf(d);
    bool fin = isfinite(d);
    uint p = popcount(uint(gid));
    uint r = reverse_bits(p);
    out[gid] = (n || inf || !fin) ? 0.0 : d;
    out2[gid] = r;
}
"#;
    let r = compile_source(src).expect("compile");
    assert_eq!(r.len(), 1);
}

#[test]
fn smoke_texture_array_size_and_num_samples() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(texture2d_array<float> t [[texture(0)]],
                  texture2d_ms<float> ms [[texture(1)]],
                  device uint* out [[buffer(0)]],
                  uint gid [[thread_position_in_grid]]) {
    uint a = t.get_array_size();
    uint s = ms.get_num_samples();
    out[gid] = a + s;
}
"#;
    let r = compile_source(src).expect("compile");
    assert_eq!(r.len(), 1);
}

#[test]
fn smoke_static_assert_and_attr_tolerance() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device float* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    static_assert(sizeof(float) == 4, "ok");
    int x = 1;
    [[clang::fallthrough]];
    out[gid] = float(x);
}
"#;
    // static_assert args are skipped (balanced parens), so unsupported sizeof inside is not evaluated.
    let r = compile_source(src).expect("compile");
    assert_eq!(r.len(), 1);
}

#[test]
fn smoke_fast_namespace() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device float* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    float v = fast::sin(float(gid));
    out[gid] = v;
}
"#;
    let r = compile_source(src).expect("compile");
    assert_eq!(r.len(), 1);
}

#[test]
fn diagnostic_has_location_and_message() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device float* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    out[gid] = unknown_symbol_name;
}
"#;
    let err = compile_source(src).expect_err("should fail");
    assert!(err.contains("MSL"), "{err}");
    // Should include line:col style location from parser diagnostics.
    assert!(err.contains(":" ) && err.to_lowercase().contains("unknown"), "{err}");
}
