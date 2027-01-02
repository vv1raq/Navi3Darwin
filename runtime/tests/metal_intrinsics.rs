#![cfg(feature = "accel")]
mod common;

fn kernel(body: &str) {
    let src = format!("kernel void check(device float* out [[buffer(0)]]) {{ {body} }}");
    common::compile_source(&src).unwrap_or_else(|e| panic!("{body}: {e}"));
}

#[test]
fn float_classification() {
    for ty in ["float", "float2", "float3", "float4", "half", "half4"] {
        for op in ["signbit", "isnormal", "isequal", "isnotequal", "isless", "islessequal",
                   "isgreater", "isgreaterequal", "islessgreater", "isordered", "isunordered"] {
            let args = if matches!(op, "signbit" | "isnormal") { "x" } else { "x, x" };
            kernel(&format!("{ty} x = {ty}(out[0]); auto p = {op}({args});"));
        }
        kernel(&format!("{ty} x = {ty}(out[0]); auto y = copysign(x, -x); auto z = rint(y);"));
    }
}

#[test]
fn quad_reductions() {
    kernel("float4 x = float4(out[0]); auto a = quad_sum(x) + quad_product(x);
        auto b = quad_max(a) - quad_min(a); auto c = quad_any(x.x > 0.0f);
        auto d = quad_all(c); uint i = uint(x.x); auto e = quad_and(i) | quad_xor(i) | quad_or(i);");
}

#[test]
fn signed_conversions() {
    kernel("int x = int(out[0]); ushort y = ushort(x); int z = int(y);
        short2 a = short2(int2(x)); uint2 b = uint2(a); out[0] = float(z) + float(b.x);");
}

#[test]
fn integer_math() {
    for ty in ["char", "uchar2", "short4", "ushort", "uint", "int", "int2", "uint3", "int4", "long", "ulong2"] {
        kernel(&format!("{ty} x = {ty}(out[0]); auto a = mulhi(x,x); auto b = madhi(x,x,a);
            auto c = addsat(a,b); auto d = subsat(c,b);"));
    }
}

#[test]
fn inverse_pi() {
    kernel("float4 x = float4(out[0]); float4 y = asinpi(x) + acospi(x) + atanpi(x) + atan2pi(x,x); out[0] = y.x;");
}
