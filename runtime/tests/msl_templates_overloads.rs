#![cfg(feature = "accel")]

mod common;
use common::compile_source;
use rdna3::shader::msl::Stage;

#[test]
fn overload_resolution_by_type() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;

float pick(float x) { return x + 1.0; }
int pick(int x) { return x + 2; }

kernel void main0(device float* out [[buffer(0)]],
                  device int* outi [[buffer(1)]],
                  uint gid [[thread_position_in_grid]]) {
    out[gid] = pick(3.0);
    outi[gid] = pick(3);
}
"#;
    let r = compile_source(src).expect("compile");
    assert!(r.iter().any(|p| p.stage == Stage::Kernel));
}

#[test]
fn template_function_instantiation() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;

template<typename T>
T add1(T x) { return x + (T)1; }

kernel void main0(device float* out [[buffer(0)]],
                  device int* outi [[buffer(1)]],
                  uint gid [[thread_position_in_grid]]) {
    out[gid] = add1(2.5f);
    outi[gid] = add1(7);
}
"#;
    let r = compile_source(src).expect("compile");
    assert!(r.iter().any(|p| p.stage == Stage::Kernel));
}

#[test]
fn template_struct_instantiation() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;

template<typename T>
struct Boxed {
    T v;
    T w;
};

kernel void main0(device float* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    Boxed<float> b;
    b.v = 1.5;
    b.w = 2.0;
    out[gid] = b.v + b.w;
}
"#;
    let r = compile_source(src).expect("compile");
    assert!(r.iter().any(|p| p.stage == Stage::Kernel));
}

#[test]
fn stdlib_math_overloads() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;

kernel void main0(device float4* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    float4 a = float4(-1.0, 0.5, 2.0, 3.0);
    float4 b = float4(1.0, 2.0, 3.0, 4.0);
    float4 r = clamp(a, 0.0, 1.0);
    r = mix(r, b, 0.25);
    r = smoothstep(float4(0.0), float4(1.0), r);
    r = saturate(r);
    r = abs(r);
    r = sign(r);
    r = radians(r);
    r = degrees(r);
    r = sin(r) + cos(r) + tan(float4(0.1));
    r = sinh(float4(0.1)) + cosh(float4(0.1)) + tanh(r);
    out[gid] = r;
}
"#;
    let r = compile_source(src).expect("compile");
    assert!(r.iter().any(|p| p.stage == Stage::Kernel));
}

#[test]
fn overload_with_vector_scalar() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;

float sum(float a, float b) { return a + b; }
float sum(float a, float b, float c) { return a + b + c; }

kernel void main0(device float* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    out[gid] = sum(1.0, 2.0) + sum(1.0, 2.0, 3.0);
}
"#;
    let r = compile_source(src).expect("compile");
    assert!(r.iter().any(|p| p.stage == Stage::Kernel));
}
