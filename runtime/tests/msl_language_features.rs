#![cfg(feature = "accel")]
//! Language features and builtins. Set `RDNA3_VALIDATE_MSL=1` to also run spirv-val.

mod common;
use common::compile_source;

fn ok(body: &str) {
    let src = format!(
        "struct C {{ float a; float b; }};
        struct P {{ packed_float3 p; }};
        template<typename T> T sq(T x) {{ return x * x; }}
        kernel void f(device float *o [[buffer(0)]], device uint *u [[buffer(1)]],
                      uint i [[thread_position_in_grid]]) {{ {body} }}"
    );
    if let Err(e) = compile_source(&src) {
        panic!("{body}\n{e}");
    }
}

#[test]
fn declarations_and_construction() {
    ok("uint a, b = 1; a = 2; u[0] = a + b;");
    ok("for (uint x = 0, y = 1; x < 3; x++, y++) u[x] = y;");
    ok("C c = C{1, 2}; o[0] = c.a + c.b;");
    ok("float4 v = float4{1, 2, 3, 4}; o[0] = v.w;");
    ok("P s; s.p = float3(1); o[0] = s.p.x;");
}

#[test]
fn loops_and_templates() {
    ok("float a[3] = {1, 2, 3}; float s = 0; for (float v : a) for (auto w : a) s += v * w; o[0] = s;");
    ok("o[0] = sq<float>(2) + sq(3.0f);");
}

#[test]
fn float_builtins() {
    ok("o[0] = signbit(o[i]) || any(signbit(float3(o[i]))) ? 1.0f : 0.0f;");
    ok("bool3 b = float3(o[i]) > 0.5f; o[0] = all(!b) ? 1.0f : 0.0f;");
    ok("float w; float a = modf(o[i], w); int e; float m = frexp(o[i], e); o[0] = ldexp(m, e) + a + w;");
    ok("float c; float s = sincos(o[i], c); o[0] = s * c;");
    ok("float4 c = unpack_unorm4x8_to_float(u[i]); u[0] = pack_float_to_unorm4x8(c);");
    ok("float2 c = unpack_snorm2x16_to_float(u[i]); u[0] = pack_float_to_snorm2x16(c);");
}

#[test]
fn integer_builtins() {
    ok("uint x = u[i]; u[0] = rotate(x, 3u) + extract_bits(x, 1, 3) + insert_bits(x, 1u, 2, 3);");
    ok("uint x = u[i]; u[0] = absdiff(x, 2u) + hadd(x, x) + rhadd(x, x) + addsat(x, x) + subsat(x, x);");
    ok("int x = int(u[i]); u[0] = absdiff(x, -2) + mul24(x, x) + mad24(x, x, x);");
    ok("int3 x = int3(u[i]); u[0] = rotate(x, x).x + extract_bits(x, 1, 3).y;");
}

#[test]
fn rejected_forms() {
    let src = "kernel void f(device int *u [[buffer(0)]]) { u[0] = addsat(u[0], 1); }";
    compile_source(src).unwrap();
    assert!(compile_source(&src.replace("addsat(u[0], 1)", "addsat(1.0f, 2.0f)")).is_err());
    assert!(compile_source(&src.replace("addsat(u[0], 1)", "addsat(u[0])")).is_err());
}
