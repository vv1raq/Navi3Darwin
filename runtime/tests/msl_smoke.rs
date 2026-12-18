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
