#![cfg(feature = "accel")]
mod common;
use common::compile_source;

#[test]
fn operators() {
    compile_source(r#"
        struct N { int x; };
        N operator+(N a, N b) { return N{a.x+b.x}; }
        N operator+(N a, int b) { return N{a.x+b}; }
        N operator-(N a) { return N{-a.x}; }
        bool operator==(N a, N b) { return a.x == b.x; }
        kernel void k(device int* out [[buffer(0)]]) {
            N a = N{1}; N b = N{2}; N c = -(a+b)+3;
            out[0] = c == a ? 1 : c.x;
        }"#).unwrap();
}

#[test]
fn member_operator() {
    compile_source("struct N { int x; int operator*(int b) const { return x*b; } };
        kernel void k(device int* out [[buffer(0)]]) { N a = N{2}; out[0] = a*4; }").unwrap();
}

#[test]
fn layout() {
    compile_source("kernel void k(device int* out [[buffer(0)]]) {
        int i = 1; float3 v; auto a = float2(1.0); int t[sizeof(i)];
        static_assert(sizeof(v)==16); static_assert(sizeof(a)==8);
        static_assert(sizeof(t)==16); static_assert(sizeof(out)==8);
        static_assert(sizeof(*out)==4); static_assert(alignof(v)==16);
        static_assert(sizeof(v.xy + a)==8); static_assert(sizeof(i < 3)==1);
        { short i = 1; static_assert(sizeof(i)==2); }
        static_assert(sizeof(i)==4);
        out[0] = sizeof(i++) + sizeof v + sizeof(t[0]) + i;
    }").unwrap();
}

#[test]
fn reassigned_alias_escape() {
    let src = "thread int* bad(thread int* input, bool flag) {
        int local = 1; thread int* p = input; if (flag) p = &local; return p;
    } kernel void k() {}";
    assert!(compile_source(src).unwrap_err().contains("automatic"));
}

#[test]
fn operator_forms() {
    compile_source("struct N { int x; int operator[](int i) const { return x+i; }
        int operator()(int i) const { return x*i; } };
        template<typename T> int operator+(N a, T b) { return a.x + int(b); }
        kernel void k(device int* out [[buffer(0)]]) {
            N a = N{3}; out[0] = a[1] + a(2) + (a + 4u);
        }").unwrap();
}

#[test]
fn invalid_operator_declarations() {
    for bad in ["int operator+(int a, int b);", "int operator!(N a, N b);", "int operator[](N a, int i);"] {
        assert!(compile_source(&format!("struct N {{ int x; }}; {bad} kernel void k() {{}}")).is_err());
    }
}

#[test]
fn aliases() {
    compile_source("kernel void k(device int* out [[buffer(0)]]) {
        device int* p = out + 1; auto q = 2 + p; q[0] = p[1]; p = out; *p = 1;
        p += 2; *p++ = 4; *--p = 8; p -= 1u; *p = 2;
    }").unwrap();
}

#[test]
fn thread_pointer() {
    compile_source("kernel void k(device int* out [[buffer(0)]]) {
        int i = 3; thread int* p = &i; *p = 5; out[0] = i;
    }").unwrap();
}

#[test]
fn pointer_casts() {
    let src = "kernel void k(device uint* out [[buffer(0)]]) {
        atomic_fetch_add_explicit((device atomic_uint*)out, 1u, memory_order_relaxed);
        reinterpret_cast<device uint*>(out)[1] = 4u;
    }";
    compile_source(src).unwrap();
    assert!(compile_source(&src.replace("(device atomic_uint*)", "(thread atomic_uint*)")).is_err());
}
