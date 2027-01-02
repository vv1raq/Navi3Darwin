#![cfg(feature = "accel")]

mod common;
use common::compile_source;
use rdna3::shader::msl::Stage;

#[test]
fn argument_resources_and_ids() {
    let src = r#"
struct Args { device float *data [[id(0)]]; texture2d<float> tex [[id(1)]]; sampler samp [[id(2)]]; };
kernel void test(constant Args& inputs [[buffer(3)]], uint i [[thread_position_in_grid]]) {
    inputs.data[i] = inputs.tex.sample(inputs.samp,float2(0.5)).x;
}"#;
    let entries = compile_source(src).unwrap();
    let words = spirv_words(&entries[0]);
    for binding in 1024..1027 {
        assert!(words.windows(4).any(|s| s[0] == (4 << 16 | 71) && s[2..] == [33, binding]));
    }
    assert!(compile_source(&src.replace("id(2)", "id(1)")).is_err());
}

#[test]
fn dynamic_shared_arrays() {
    let src = r#"
kernel void dyn(device float* o [[buffer(0)]], threadgroup float* a [[threadgroup(0)]],
                threadgroup float4* b [[threadgroup(2)]], uint i [[thread_index_in_threadgroup]]) {
    a[i] = o[i];
    b[i] = float4(a[i]);
    threadgroup_barrier(mem_flags::mem_threadgroup);
    o[i] = b[i].x;
}"#;
    let entries = compile_source(src).unwrap();
    let slots = &entries[0].threadgroup_slots;
    assert_eq!(slots.iter().map(|s| (s.index,s.stride,s.spec_id)).collect::<Vec<_>>(),
               [(0,4,65536), (2,16,65538)]);
    assert!(compile_source(&src.replace("threadgroup(2)", "threadgroup(0)")).is_err());
}

#[test]
fn typed_specialization_defaults() {
    use rdna3::shader::msl::compile_with_constants;
    let src = r#"
constant bool enabled [[function_constant(0)]];
constant float scale [[function_constant(1)]];
constant uint slot [[function_constant(2)]];
constant int delta [[function_constant(3)]];
kernel void adjust(device float *out [[buffer(0)]]) {
    out[slot] = enabled ? scale + float(delta) : 0.0;
}"#;
    let mut constants = std::collections::HashMap::from([
        (0,"true".to_owned()), (1,"2.5".to_owned()), (2,"3".to_owned()), (3,"-1".to_owned()),
    ]);
    let entries = compile_with_constants(src, Some("adjust"), &constants).unwrap();
    if std::env::var_os("RDNA3_VALIDATE_MSL").is_some() {
        rdna3::shader::validate::run_vulkan(&entries[0].spirv).unwrap();
    }
    let w = spirv_words(&entries[0]);
    assert!(has_opcode(&w,48));
    for bits in [2.5f32.to_bits(),3,u32::MAX] {
        assert!(w.windows(4).any(|s| s[0] == (4 << 16 | 50) && s[3] == bits));
    }
    constants.insert(2,"-1".into());
    assert!(compile_with_constants(src,None,&constants).is_err());
    constants.remove(&2);
    constants.insert(100,"1".into());
    assert!(compile_with_constants(src,None,&constants).is_err());
}

#[test]
fn quad_operations_constant_and_dynamic() {
    let src = r#"
kernel void quads(device float *out [[buffer(0)]], uint i [[thread_position_in_grid]]) {
    float v = out[i];
    out[i] = quad_shuffle(v, i & 3u) + quad_shuffle_xor(v, 1u)
           + quad_broadcast(v, 2u) + quad_shuffle_xor(v, i & 3u);
}"#;
    let entries = compile_source(src).unwrap();
    let w = spirv_words(&entries[0]);
    for op in [345, 346, 365, 366] {
        assert!(has_opcode(&w, op));
    }
    assert!(compile_source(&src.replace("v, 2u", "v, 4u")).is_err());
}

#[test]
fn depth_and_color_array_gathers() {
    let src = r#"
fragment float4 test(depth2d_array<float> d [[texture(0)]],
                     texture2d_array<float> c [[texture(1)]], sampler s [[sampler(0)]]) {
    float2 uv = float2(0.5);
    float z = d.sample_compare(s, uv, 1u, 0.3, level(0.0));
    return d.gather_compare(s, uv, 1u, z) + c.gather(s, uv, 2u, 1);
}"#;
    let entries = compile_source(src).unwrap();
    let words = spirv_words(&entries[0]);
    for op in [90, 96, 97] {
        assert!(has_opcode(&words, op));
    }
}

#[test]
fn separate_array_layers_and_gradients() {
    let src = r#"
kernel void layered(texture2d_array<float> a [[texture(0)]],
                    texture2d_array<float, access::write> b [[texture(1)]],
                    sampler s [[sampler(0)]], uint layer [[thread_position_in_grid]]) {
    float4 x = a.sample(s, float2(0.5), layer, gradient2d(float2(0.1), float2(0.2)));
    b.write(x + a.read(uint2(0), layer, 0u), uint2(0), layer);
}"#;
    let entries = compile_source(src).unwrap();
    let words = spirv_words(&entries[0]);
    for op in [88, 95, 99] {
        assert!(has_opcode(&words,op));
    }
    let invalid = src.replace("layer, gradient", "0.5, gradient");
    assert!(compile_source(&invalid).unwrap_err().contains("slice"));
}

#[test]
fn extension_execution_models() {
    for (stage, model, cap) in [
        ("mesh",5365,5283), ("object",5364,5283), ("task",5364,5283),
        ("raygeneration",5313,4479), ("intersection",5314,4479),
        ("anyhit",5315,4479), ("closesthit",5316,4479),
        ("miss",5317,4479), ("callable",5318,4479),
    ] {
        let source = format!("{stage} void example() {{}}");
        let entries = compile_source(&source).unwrap();
        let w = spirv_words(&entries[0]);
        assert_eq!(w[1],0x0001_0400);
        assert!(has_capability(&w,cap));
        assert!(has_opcode(&w,10));
        assert!(w.windows(2).any(|p| p[0] & 65535 == 15 && p[1] == model));
    }
}

#[test]
fn scalar_conditions_branch_before_side_effects() {
    let src = r#"
kernel void guarded(device uint *a [[buffer(0)]], uint i [[thread_position_in_grid]]) {
    bool ok = i < 10u && (i == 0u || a[i] > 0u);
    a[0] = ok ? a[i] : 0u;
}"#;
    let modules = compile_source(src).unwrap();
    let w = spirv_words(&modules[0]);
    assert!(has_opcode(&w, 245)); // OpPhi
    assert!(has_opcode(&w, 250)); // OpBranchConditional
    assert!(!has_opcode(&w, 169)); // eager OpSelect
}

#[test]
fn reject_duplicate_switch_cases() {
    let src = "kernel void f(uint i [[thread_position_in_grid]]) {
        switch (i) { case 2: break; case 1+1: break; }
    }";
    assert!(compile_source(src).unwrap_err().contains("duplicate switch case"));
}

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

fn spirv_words(r: &rdna3::shader::msl::CompiledMsl) -> Vec<u32> {
    r.spirv
        .chunks_exact(4)
        .map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]]))
        .collect()
}

fn has_opcode(w: &[u32], opcode: u32) -> bool {
    let mut i = 5usize;
    while i < w.len() {
        let wc = (w[i] >> 16) as usize;
        let op = w[i] & 0xffff;
        if op == opcode {
            return true;
        }
        if wc == 0 {
            break;
        }
        i += wc;
    }
    false
}

fn has_capability(w: &[u32], cap: u32) -> bool {
    let mut i = 5usize;
    while i < w.len() {
        let wc = (w[i] >> 16) as usize;
        let op = w[i] & 0xffff;
        if op == 17 && i + 1 < w.len() && w[i + 1] == cap {
            return true;
        }
        if op == 54 {
            break;
        }
        if wc == 0 {
            break;
        }
        i += wc;
    }
    false
}

fn has_decoration(w: &[u32], decoration: u32) -> bool {
    let mut i = 5usize;
    while i < w.len() {
        let wc = (w[i] >> 16) as usize;
        let op = w[i] & 0xffff;
        if (op == 71 || op == 72) && i + 2 < w.len() {
            let dec = if op == 71 { w[i + 2] } else { w[i + 3] };
            if dec == decoration {
                return true;
            }
        }
        if op == 54 {
            break;
        }
        if wc == 0 {
            break;
        }
        i += wc;
    }
    false
}

#[test]
fn smoke_preprocessor_conditionals_and_function_macros() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
#define ADD(a, b) ((a) + (b))
#define MULT 3.0
#if defined(MULT) && MULT > 1.0
#define SCALE(x) ((x) * MULT)
#else
#error bad branch
#endif
#ifdef NOT_DEFINED
#error should not happen
#elif 1
#define PICK 2.0
#endif
#define TEMP 9
#undef TEMP
#ifdef TEMP
#error TEMP should have been undefined
#endif
kernel void main0(device float* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    float v = ADD(1.0, SCALE(PICK));
    out[gid] = v;
}
"#;
    let r = compile_source(src).expect("compile preprocessor test");
    assert_eq!(r.len(), 1);
}

#[test]
fn smoke_enum_constexpr_sizeof_auto_and_discard() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
enum Color { RED = 1, GREEN, BLUE = 7 };
enum class Mode : uint { A = 2, B };
constant int ENUM_CHECK = int(BLUE);
static_assert(ENUM_CHECK == 7, "enum value");
static_assert(sizeof(float4) == 16, "sizeof");
static_assert(alignof(float4) == 16, "alignof");

fragment float4 main0(float4 pos [[position]], float v [[user(locn0)]]) {
    auto x = v * 2.0;
    float arr[3] = {1.0, 2.0, 3.0};
    uint n = uint(arr[2]);
    uint sz = arr.size();
    float4 vec = float4(x, v, 0.0, 1.0);
    uint len = vec.length();
    if (v < 0.0) {
        discard;
    }
    return vec + float(sz + len + n + uint(GREEN) + uint(Mode::B)) * 0.0;
}
"#;
    let r = compile_source(src).expect("compile enum/auto test");
    assert_eq!(r.len(), 1);
    assert_eq!(r[0].stage, Stage::Fragment);
}

#[test]
fn smoke_atomics_buffer_and_threadgroup() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
threadgroup atomic_uint shared_counter;
kernel void main0(device atomic_uint* counter [[buffer(0)]],
                  device atomic_int* scounter [[buffer(1)]],
                  device uint* out [[buffer(2)]],
                  uint gid [[thread_position_in_grid]]) {
    uint old = atomic_fetch_add_explicit(counter, 1u, memory_order_relaxed);
    uint old2 = atomic_fetch_sub_explicit(counter, 1u, memory_order_acq_rel);
    uint old3 = atomic_fetch_and_explicit(counter, 7u, memory_order_seq_cst);
    uint old4 = atomic_fetch_or_explicit(counter, 8u, memory_order_release);
    uint old5 = atomic_fetch_xor_explicit(counter, 1u, memory_order_acquire);
    uint old6 = atomic_fetch_min_explicit(counter, 4u, memory_order_relaxed);
    uint old7 = atomic_fetch_max_explicit(counter, 9u, memory_order_relaxed);
    int sold = atomic_fetch_min_explicit(scounter, -1, memory_order_relaxed);
    int sold2 = atomic_fetch_max_explicit(scounter, 9, memory_order_relaxed);
    uint expected = 5u;
    bool ok = atomic_compare_exchange_weak_explicit(counter, &expected, 7u, memory_order_acq_rel, memory_order_acquire);
    uint ex = atomic_exchange_explicit(counter, expected, memory_order_seq_cst);
    atomic_store_explicit(counter, ex, memory_order_release);
    uint loaded = atomic_load_explicit(counter, memory_order_acquire);
    atomic_init(counter, 0u);
    atomic_thread_fence(memory_order_seq_cst);
    uint shared = atomic_fetch_add_explicit(&shared_counter, 1u, memory_order_relaxed);
    threadgroup_barrier(mem_flags::mem_threadgroup | mem_flags::mem_device);
    simdgroup_barrier(mem_flags::mem_none);
    out[gid] = old + old2 + old3 + old4 + old5 + old6 + old7 + ex + loaded + shared + (ok ? 1u : 0u) + uint(sold) + uint(sold2);
}
"#;
    let r = compile_source(src).expect("compile atomics test");
    let w = spirv_words(&r[0]);
    for op in [227u32, 228, 229, 230, 234, 235, 236, 237, 238, 239, 240, 241, 242, 225, 224] {
        assert!(has_opcode(&w, op), "expected SPIR-V opcode {op}");
    }
}

#[test]
fn smoke_atomic_compare_exchange_error_path_and_64bit() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device atomic_int* counter [[buffer(0)]], device int* out [[buffer(1)]], uint gid [[thread_position_in_grid]]) {
    int expected = 2;
    bool ok = atomic_compare_exchange_strong(counter, &expected, 3);
    out[gid] = expected + (ok ? 1 : 0);
}
"#;
    let r = compile_source(src).expect("compile compare exchange");
    let w = spirv_words(&r[0]);
    assert!(has_opcode(&w, 230));
    assert!(has_opcode(&w, 171)); // failure branch compares old vs expected
    assert!(r[0].stage == Stage::Kernel);

    let src64 = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main64(device atomic_ulong* counter [[buffer(0)]],
                   device ulong* out [[buffer(1)]],
                   uint gid [[thread_position_in_grid]]) {
    ulong old = atomic_fetch_add_explicit(counter, ulong(1), memory_order_relaxed);
    ulong ex = atomic_exchange_explicit(counter, old + ulong(2), memory_order_acq_rel);
    ulong expected = ex;
    bool ok = atomic_compare_exchange_weak_explicit(counter, &expected, old, memory_order_seq_cst, memory_order_acquire);
    atomic_store_explicit(counter, expected, memory_order_release);
    ulong loaded = atomic_load_explicit(counter, memory_order_acquire);
    out[gid] = loaded + ulong(ok);
}
"#;
    let r = compile_source(src64).expect("compile 64-bit atomics");
    let w = spirv_words(&r[0]);
    for op in [227u32, 228, 229, 230, 234] {
        assert!(has_opcode(&w, op), "expected SPIR-V opcode {op}");
    }
    // Int64Atomics capability = 12
    assert!(has_opcode(&w, 17 /*OpCapability*/), "missing capability op");
    assert!(w.windows(2).any(|p| p[0] == ((2u32 << 16) | 17) && p[1] == 12), "missing Int64Atomics capability");
}

#[test]
fn smoke_clz_ctz_scalar_and_vector() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device uint* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    uint a = clz(gid);
    uint b = ctz(gid);
    int c = clz(int(gid) - 4);
    int d = ctz(int(gid) - 4);
    uint2 v = clz(uint2(gid, gid + 1u));
    uint2 w = ctz(uint2(gid, 0u));
    out[gid] = a + b + uint(c) + uint(d) + v.x + v.y + w.x + w.y;
}
"#;
    let r = compile_source(src).expect("compile clz/ctz");
    let w = spirv_words(&r[0]);
    assert!(has_opcode(&w, 12)); // OpExtInst
}

#[test]
fn smoke_simdgroup_intrinsics() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device float* out [[buffer(0)]],
                  device uint* uout [[buffer(1)]],
                  uint lane [[thread_index_in_simdgroup]],
                  uint gid [[thread_position_in_grid]]) {
    float v = float(lane) + 1.0;
    float s = simd_sum(v);
    float p = simd_product(v);
    float mn = simd_min(v);
    float mx = simd_max(v);
    float pi = simd_prefix_inclusive_sum(v);
    float pe = simd_prefix_exclusive_product(v);
    uint u = uint(lane) + 1u;
    uint iu = simd_sum(u);
    uint au = simd_and(u);
    uint xu = simd_xor(u);
    int si = int(lane) - 2;
    int smin = simd_min(si);
    uint umin = simd_min(u);
    uint umax = simd_max(u);
    uint bcast = simd_broadcast(iu, 0u);
    uint bfirst = simd_broadcast_first(iu);
    uint sh = simd_shuffle(iu, 1u);
    uint shx = simd_shuffle_xor(iu, 1u);
    uint shu = simd_shuffle_up(iu, 1u);
    uint shd = simd_shuffle_down(iu, 1u);
    bool aa = simd_all(lane < 4u);
    bool any = simd_any(lane == 0u);
    bool first = simd_is_first();
    uint4 bal = simd_ballot(lane == 0u);
    out[gid] = s + p + mn + mx + pi + pe;
    uout[gid] = iu + au + xu + uint(smin) + umin + umax + bcast + bfirst + sh + shx + shu + shd + bal.x
        + (aa ? 1u : 0u) + (any ? 2u : 0u) + (first ? 4u : 0u);
}
"#;
    let r = compile_source(src).expect("compile SIMD group intrinsics");
    let w = spirv_words(&r[0]);
    // 349 IAdd, 350 FAdd, 352 FMul, 353 SMin/354 UMin, 334 All, 335 Any,
    // 337 Broadcast, 338 BroadcastFirst, 339 Ballot, 345 Shuffle, 346 ShuffleXor,
    // 347 ShuffleUp, 348 ShuffleDown, 333 Elect, 361 BitwiseXor.
    for op in [333u32, 334, 335, 337, 338, 339, 345, 346, 347, 348, 349, 350, 352, 353, 354, 361] {
        assert!(has_opcode(&w, op), "expected SIMD SPIR-V opcode {op}");
    }
    assert!(has_capability(&w, 61));
    assert!(has_capability(&w, 62));
    assert!(has_capability(&w, 63));
    assert!(has_capability(&w, 64));
    assert!(has_capability(&w, 65));
    assert!(has_capability(&w, 66));
}

#[test]
fn smoke_texture_extended_operations() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
fragment float4 main0(depth2d<float> d [[texture(0)]],
                      texture2d<float> t [[texture(1)]],
                      texture2d<float, access::read_write> st [[texture(2)]],
                      texture2d_ms<float, access::read_write> sms [[texture(3)]],
                      texture2d_ms<float> ms [[texture(4)]],
                      texture2d_array<float> arr [[texture(5)]],
                      sampler s [[sampler(0)]]) {
    float2 uv = float2(0.5, 0.5);
    float z = d.sample(s, uv);
    float sc = d.sample_compare(s, uv, 0.25);
    float scl = d.sample_compare(s, uv, 0.25, level(1.0));
    float4 with_bias = t.sample(s, uv, bias(0.5));
    float4 g1 = t.gather(s, uv);
    float4 g2 = t.gather(s, uv, component::y, int2(1, 0));
    float4 g3 = t.gather(s, uv, int2(1, 0));
    float4 gc1 = d.gather_compare(s, uv, 0.3);
    float4 gc2 = d.gather_compare(s, uv, 0.3, int2(1, 0));
    float4 grad = t.sample(s, uv, gradient2d(float2(0.1, 0.0), float2(0.0, 0.1)));
    float4 stv = st.read(uint2(0, 0)) + t.read(uint2(0, 0), 1u);
    st.write(float4(1.0), uint2(0, 0));
    float4 msv = sms.read(uint2(0, 0), 0u);
    sms.write(float4(2.0), uint2(0, 0), 0u);
    uint w = t.get_width(1u);
    uint h = t.get_height();
    uint lv = t.get_num_mip_levels();
    uint mw = ms.get_width();
    uint ns = ms.get_num_samples();
    uint asz = arr.get_array_size(0u);
    return float4(z + sc + scl + with_bias.x + g1.x + g2.y + g3.z + gc1.x + gc2.y, grad.x, stv.x + msv.x, float(w + h + lv + mw + ns + asz));
}
"#;
    let r = compile_source(src).expect("compile extended texture test");
    use rdna3::shader::msl::BindingKind;
    assert!(r[0].bindings.iter().any(|b| b.msl_index == 2 && b.kind == BindingKind::StorageImage));
    let bad = src.replace("st.read(uint2(0, 0))", "st.read(uint2(0, 0), 1u)");
    assert!(compile_source(&bad).unwrap_err().contains("storage image reads"));
    let w = spirv_words(&r[0]);
    for op in [89u32, 90, 95, 96, 97, 98, 99, 103, 104, 106, 107] {
        assert!(has_opcode(&w, op), "expected texture SPIR-V opcode {op}");
    }
    assert!(has_capability(&w, 25)); // ImageGatherExtended
}

#[test]
fn smoke_interpolation_builtins_and_clip_outputs() {
    let vs = r#"
#include <metal_stdlib>
using namespace metal;
struct VOut {
    float4 pos [[position]];
    float flat_v [[flat]];
    float no_persp [[center_no_perspective]];
    float centroid_v [[centroid_perspective]];
    float sample_v [[sample_perspective]];
    float clip_v [[clip_distance]];
    float4 cull_v [[cull_distance]];
};
vertex VOut vs_main(uint vid [[vertex_id]], float3 p [[attribute(0)]]) {
    VOut o;
    o.pos = float4(p, 1.0);
    o.flat_v = 1.0;
    o.no_persp = 0.5;
    o.centroid_v = 0.25;
    o.sample_v = 0.125;
    o.clip_v = -p.z;
    o.cull_v = float4(0.0, 0.0, 0.0, 1.0);
    return o;
}
"#;
    let r = compile_source(vs).expect("compile vertex interpolation test");
    let w = spirv_words(&r[0]);
    assert!(has_decoration(&w, 14)); // Flat
    assert!(has_decoration(&w, 13)); // NoPerspective
    assert!(has_decoration(&w, 16)); // Centroid
    assert!(has_decoration(&w, 17)); // Sample
    assert!(has_capability(&w, 35)); // SampleRateShading
    assert!(has_capability(&w, 32)); // ClipDistance
    assert!(has_capability(&w, 33)); // CullDistance

    let fs = r#"
#include <metal_stdlib>
using namespace metal;
struct FIn {
    float4 pos [[position]];
    float clip_v [[clip_distance]];
    float4 cull_v [[cull_distance]];
    uint sid [[sample_id]];
    uint pid [[primitive_id]];
    bool front [[front_facing]];
    float2 pt [[point_coord]];
};
struct FOut {
    uint mask [[sample_mask]];
    float depth [[depth(any)]];
    float4 color [[color(0)]];
};
fragment FOut fs_main(FIn in [[stage_in]],
                      float interp [[user(locn3), no_perspective]],
                      float interp2 [[user(locn4), centroid_perspective]],
                      int flat_arg [[user(locn5), flat]]) {
    FOut o;
    o.mask = 0x1u;
    o.depth = in.pos.z;
    o.color = float4(interp, interp2, float(flat_arg), float(in.sid + in.pid)) + float4(in.clip_v) + in.cull_v + (in.front ? 1.0 : 0.0) + float4(in.pt, 0.0, 1.0);
    return o;
}
"#;
    let r2 = compile_source(fs).expect("compile fragment builtins test");
    let w2 = spirv_words(&r2[0]);
    assert!(has_capability(&w2, 35)); // SampleRateShading
    assert!(has_capability(&w2, 2)); // Geometry (PrimitiveId)
    assert!(has_capability(&w2, 32));
    assert!(has_capability(&w2, 33));
    assert!(has_decoration(&w2, 13));
    assert!(has_decoration(&w2, 14));
    assert!(has_decoration(&w2, 16));
    assert!(has_opcode(&w2, 248)); // OpLabel exists; sanity
}

#[test]
fn smoke_matrix_vector_size_and_builtins() {
    let vs = r#"
#include <metal_stdlib>
using namespace metal;
struct VOut {
    float4 pos [[position]];
    float2 uv [[user(locn0)]];
};
vertex VOut vs_main(uint vid [[vertex_id]]) {
    float2x2 m = float2x2(1.0, 0.0, 0.0, 1.0);
    float2x2 t = transpose(m);
    float2x2 inv = inverse(m);
    float d = determinant(m);
    float3 n = faceforward(float3(0.0, 1.0, 0.0), float3(1.0, 0.0, 0.0), float3(0.0, 0.0, 1.0));
    VOut o;
    o.pos = float4(t * inv * float2(0.0), d, 1.0) + float4(n, 0.0) + float4(float(vid));
    o.uv = float2(m[0].length(), d);
    return o;
}
"#;
    let r = compile_source(vs).expect("compile matrix test");
    let w = spirv_words(&r[0]);
    assert!(has_opcode(&w, 84)); // OpTranspose
    assert!(has_opcode(&w, 12)); // OpExtInst
}

#[test]
fn smoke_kernel_builtins_threads_per_grid_and_simd_ids() {
    let src = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device uint* out [[buffer(0)]],
                  device uint* out2 [[buffer(1)]],
                  uint3 gid [[thread_position_in_grid]],
                  uint3 tpg [[threads_per_grid]],
                  uint3 tpt [[threads_per_threadgroup]],
                  uint3 wg [[threadgroups_per_grid]],
                  uint3 tig [[thread_position_in_threadgroup]],
                  uint tsg [[threads_per_simdgroup]],
                  uint tidx [[thread_index_in_threadgroup]],
                  uint sgidx [[simdgroup_index_in_threadgroup]],
                  uint sgcount [[simdgroups_per_threadgroup]]) {
    out[gid.x] = tpg.x + tpt.x + wg.x + tig.x + tsg + tidx + sgidx + sgcount;
    out2[gid.x] = gid.y + gid.z;
}
"#;
    let r = compile_source(&src).expect("compile kernel builtins");
    let w = spirv_words(&r[0]);
    assert!(has_capability(&w, 61));
}

#[test]
fn smoke_errors_for_unsupported_constructs() {
    let clz_err = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device float* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    out[gid] = float(clz(out[gid]));
}
"#;
    let err = compile_source(clz_err).expect_err("clz float should fail");
    assert!(err.contains("clz"), "{err}");

    let gather_err = r#"
#include <metal_stdlib>
using namespace metal;
fragment float4 main0(texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) {
    return t.gather(s, float2(0.0), 9);
}
"#;
    let err = compile_source(gather_err).expect_err("bad gather component should fail");
    assert!(err.contains("gather"), "{err}");

    let atomic_err = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device float* f [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    atomic_store_explicit(f, 1.0, memory_order_relaxed);
}
"#;
    let err = compile_source(atomic_err).expect_err("float atomic should fail");
    assert!(err.to_lowercase().contains("atomic") || err.contains("pointer"), "{err}");

    let barrier_err = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device uint* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    threadgroup_barrier(mem_flags::mem_threadgroup + gid);
    out[gid] = 0u;
}
"#;
    let err = compile_source(barrier_err).expect_err("dynamic barrier flags should fail");
    assert!(err.contains("barrier") || err.contains("constant"), "{err}");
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

/// Language features used by real shaders. Run with spirv-val when it is installed.
#[test]
fn smoke_language_features() {
    let cases: &[(&str, &str)] = &[
        ("struct_fn", r#"#include <metal_stdlib>
using namespace metal;
struct S{float a; float3 b;}; static float f(S s){return s.a+s.b.x;} kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){S s; s.a=1; s.b=float3(2); o[i]=f(s);}
"#),
        ("class", r#"#include <metal_stdlib>
using namespace metal;
class C{public: float v; float get() const {return v;}}; kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){C c; c.v=2; o[i]=c.get();}
"#),
        ("ns", r#"#include <metal_stdlib>
using namespace metal;
namespace q{constant float k=2;} kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){o[i]=q::k;}
"#),
        ("reference", r#"#include <metal_stdlib>
using namespace metal;
void inc(thread float &x){x+=1;} kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){float v=o[i]; inc(v); o[i]=v;}
"#),
        ("pointer", r#"#include <metal_stdlib>
using namespace metal;
float rd(device const float* p, uint k){return p[k];} kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){o[i]=rd(o,i)+*(o+1);}
"#),
        ("fconst", r#"#include <metal_stdlib>
using namespace metal;
constant bool F [[function_constant(0)]]; kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){o[i]=F?1:0;}
"#),
        ("mathfn", r#"#include <metal_stdlib>
using namespace metal;
kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){float x=o[i]; o[i]=fract(x)+saturate(x)+mix(x,1.0,0.5)+smoothstep(0.,1.,x)+rsqrt(x)+atan2(x,1.)+fmod(x,2.)+step(0.5,x)+sign(x)+pow(x,2.)+exp2(x)+log10(x)+sinpi(x);}
"#),
        ("ternary_swz", r#"#include <metal_stdlib>
using namespace metal;
kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){float4 v=float4(1,2,3,4); v.xy=v.zw; o[i]= v.x>0? v.wzyx.x : 0;}
"#),
        ("whiledo", r#"#include <metal_stdlib>
using namespace metal;
kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){uint k=0; do{k++;}while(k<4); while(k){k--; if(k==2) continue;} o[i]=k;}
"#),
        ("array", r#"#include <metal_stdlib>
using namespace metal;
constant float T[3]={1,2,3}; kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){float a[4]={0}; for(uint k=0;k<3;k++) a[k]=T[k]; o[i]=a[i%4];}
"#),
        ("devref", r#"#include <metal_stdlib>
using namespace metal;
struct P{float x; float3 v; float a[3];}; void up(device P& p, device float& y){p.x+=p.a[1]; p.v.y=2; y=p.x;} kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){ }
"#),
        ("devref2", r#"#include <metal_stdlib>
using namespace metal;
struct P{float x; float3 v;}; void up(device P& p, device P* q){p.x+=1; p.v.y=2; q[1].x=p.x; (q+1)->v = float3(0);} kernel void m(device P* p [[buffer(0)]], uint i [[thread_position_in_grid]]){ up(p[i], p); up(*p, p+i); P t=p[i]; p[i+1]=t;}
"#),
        ("const", r#"#include <metal_stdlib>
using namespace metal;
struct U{float s; float4 c;}; float f(constant U& u){return u.s+u.c.x;} kernel void m(constant U& u [[buffer(1)]], device float* o [[buffer(0)]]){o[0]=f(u);}
"#),
        ("for", r#"#include <metal_stdlib>
using namespace metal;
bool lt(uint a){return a<4;} kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){ for(uint k=0; lt(k) && k<3; k++){ if(k) continue; o[k]=1;} uint n=3; while(n && o[0]>0){n--;} do{n++;}while(n<2 || n==0);}
"#),
        ("meth", r#"#include <metal_stdlib>
using namespace metal;
class C{ float v; float w; public: void set(float a){v=a; this->w=2;} float get() const {return v*w;} float twice() const {return get()*2;}}; kernel void m(device C* c [[buffer(0)]], device float* o [[buffer(1)]]){C l; l.set(3); o[0]=l.twice()+c[0].get(); c[1].set(1);}
"#),
        ("mth", r#"#include <metal_stdlib>
using namespace metal;
kernel void m(device float* o [[buffer(0)]], uint i [[thread_position_in_grid]]){float3 v=float3(o[i]); v=copysign(v,-v)+fdim(v,v*2)+max3(v,v,v)+median3(v,v,v)+sinpi(v)+log10(v); o[i]=length_squared(v)+distance_squared(v,v)+powr(o[i],2.0);}
"#),
    ];
    for (name, source) in cases {
        let entries = rdna3::shader::msl::compile_source(source).unwrap_or_else(|e| panic!("{name}: {e}"));
        for entry in entries {
            let path = std::env::temp_dir().join(format!("msl-feature-{}-{name}.spv", std::process::id()));
            std::fs::write(&path, &entry.spirv).unwrap();
            if let Ok(out) = std::process::Command::new("spirv-val").args(["--target-env", "vulkan1.1"]).arg(&path).output() {
                assert!(out.status.success(), "{name}: {}", String::from_utf8_lossy(&out.stderr));
            }
            let _ = std::fs::remove_file(path);
        }
    }
}
