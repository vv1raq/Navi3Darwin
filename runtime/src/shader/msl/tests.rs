mod tests {
    use super::*;

    #[test]
    fn automatic_pointer_escape_through_alias_and_forwarder() {
        assert!(parse_module("thread int* f() { int x = 1; int* p = &x; return p; }").unwrap_err().contains("automatic variable"));
        assert!(parse_module("thread int* pass(thread int* p) { return p; } thread int* f() { int x = 1; return pass(&x); }").unwrap_err().contains("automatic variable"));
        assert!(parse_module("thread int* pass(thread int* p) { return p; } thread int* f(thread int* p) { return pass(p); }").is_ok());
    }

    #[test]
    fn const_updates_and_member_writes_are_rejected() {
        for source in [
            "void f() { const int x = 1; ++x; }",
            "void f() { const int x = 1; x--; }",
            "struct A { int x; }; void f() { const A a = A{1}; a.x = 2; }",
        ] { assert!(parse_module(source).is_err(), "accepted: {source}"); }
    }

    #[test]
    fn returning_reference_parameter_address_is_allowed() {
        assert!(parse_module("thread int* f(thread int& x) { return &x; }").is_ok());
        assert!(parse_module("thread int* f(thread int& x) { { int x = 1; return &x; } }").is_err());
    }

    #[test]
    fn implicit_conversion_checks_cover_unused_functions() {
        assert!(parse_module("struct A { int x; }; int f() { A x; return x; }").unwrap_err().contains("implicitly convert"));
        assert!(parse_module("void f() { int* p = 2.0f; }").unwrap_err().contains("implicitly convert"));
        assert!(parse_module("void f(thread float& x) { x = 1; }").is_ok());
    }

    #[test]
    fn invalid_value_categories_and_direct_dangling_returns() {
        assert!(parse_module("void f() { 1 = 2; }").unwrap_err().contains("lvalue"));
        assert!(parse_module("void f() { ++(1 + 2); }").unwrap_err().contains("lvalue"));
        assert!(parse_module("thread int* f() { int x = 1; return &x; }").unwrap_err().contains("automatic variable"));
    }

    #[test]
    fn const_local_assignment_and_shadowing() {
        assert!(parse_module("void f() { const int x = 1; x = 2; }").unwrap_err().contains("const variable"));
        assert!(parse_module("void f() { const int x = 1; { int x = 2; x = 3; } }").is_ok());
        assert!(parse_module("void f() { const int x = 1; { int x = 2; } x = 3; }").is_err());
    }

    #[test]
    fn semantic_checks_cover_unreferenced_functions() {
        for source in [
            "int unused() { return; }",
            "void unused() { break; }",
            "void unused() { continue; }",
            "void unused(int x) { float x; }",
            "void unused() { int x; float x; }",
            "void unused() { switch (0) { default: break; default: break; } }",
        ] {
            assert!(parse_module(source).is_err(), "accepted invalid source: {source}");
        }
        assert!(parse_module("void f(int x) { { float x; } while (true) { switch(x) { default: continue; } break; } }").is_ok());
    }

    #[test]
    fn invalid_template_values_and_duplicate_members_are_rejected() {
        assert!(parse_module("template<uchar N> struct A { int x; }; using Bad = A<256>;").unwrap_err().contains("not representable"));
        assert!(parse_module("template<uint N> struct A { int x; }; using Bad = A<-1>;").unwrap_err().contains("not representable"));
        assert!(parse_module("struct A { float x; int x; };").unwrap_err().contains("duplicate member"));
    }

    #[test]
    fn non_type_partial_specialization_deduces_extent() {
        let module = parse_module("template<int N, typename T> struct A { int primary; }; template<int M> struct A<M, float> { float data[M + 1]; }; using Result = A<3, float>;").unwrap();
        let instance = module.structs.iter().find(|s| s.fields.iter().any(|f| f.name == "data")).unwrap();
        assert_eq!(instance.fields[0].ty, Ty::Array(Box::new(Ty::Float(32)), 4));
    }

    #[test]
    fn repeated_non_type_pattern_requires_equal_values() {
        let module = parse_module("template<int N, int M> struct A { int primary; }; template<int K> struct A<K, K> { float equal; }; using Unequal = A<2, 3>; using Equal = A<2, 2>;").unwrap();
        assert!(module.structs.iter().any(|s| s.fields.iter().any(|f| f.name == "equal")));
        assert!(module.structs.iter().any(|s| s.fields.iter().any(|f| f.name == "primary")));
    }

    #[test]
    fn class_partial_specialization_deduces_pointer_element() {
        let module = parse_module("template<typename T> struct Box { int primary; }; template<typename U> struct Box<U*> { U selected; }; using Result = Box<float*>;").unwrap();
        let instance = module.structs.iter().find(|s| s.fields.iter().any(|f| f.name == "selected")).unwrap();
        assert_eq!(instance.fields[0].ty, Ty::Float(32));
    }

    #[test]
    fn ambiguous_class_partial_specializations_are_rejected() {
        let source = "template<typename T, typename U> struct Pair { int primary; }; template<typename T> struct Pair<T, float> { int a; }; template<typename T> struct Pair<float, T> { int b; }; using Bad = Pair<float, float>;";
        assert!(parse_module(source).unwrap_err().contains("ambiguous partial specialization"));
    }

    #[test]
    fn dependent_array_expression_is_evaluated_at_instantiation() {
        let module = parse_module("template<typename T, int N> struct Block { T data[N + 1]; }; using Four = Block<float, 3>;").unwrap();
        let instance = module.structs.iter().find(|s| s.fields.iter().any(|f| f.name == "data")).unwrap();
        assert_eq!(instance.fields[0].ty, Ty::Array(Box::new(Ty::Float(32)), 4));
        assert!(parse_module("template<int N> struct Block { float data[N + 1]; }; using Bad = Block<-1>;").is_err());
    }

    #[test]
    fn class_template_value_argument_sets_array_extent() {
        let module = parse_module("template<typename T, int N> struct Block { T data[N]; }; using Four = Block<float, 4>; ").unwrap();
        let instance = module.structs.iter().find(|s| s.fields.iter().any(|f| f.name == "data")).unwrap();
        assert_eq!(instance.fields[0].ty, Ty::Array(Box::new(Ty::Float(32)), 4));
    }

    #[test]
    fn explicit_function_specialization_compiles_and_checks_signature() {
        let source = "template<typename T> T value(T x) { return x; } template<> float value<float>(float x) { return x + 1.0f; } kernel void main0(device float* out [[buffer(0)]]) { out[0] = value(2.0f); }";
        assert!(compile_source(source).is_ok());
        assert!(parse_module("template<typename T> T value(T x) { return x; } template<> int value<float>(float x) { return 1; }").is_err());
    }

    #[test]
    fn template_deduction_rejects_conflicting_types_and_address_spaces() {
        let parameters = vec![TemplateParam::Type("T".into())];
        let placeholder = Ty::Struct(0xFFFF_0000);
        let mut substitutions = HashMap::new();
        assert!(deduce_template_type(&placeholder, &Ty::Float(32), &parameters, &mut substitutions));
        assert!(!deduce_template_type(&placeholder, &Ty::Int(32, true), &parameters, &mut substitutions));
        let device = Ty::Ptr(Box::new(placeholder), STORAGE_STORAGE_BUFFER);
        let constant = Ty::Ptr(Box::new(Ty::Float(32)), STORAGE_UNIFORM);
        assert!(!deduce_template_type(&device, &constant, &parameters, &mut substitutions));
    }

    #[test]
    fn namespace_symbols_remain_distinct() {
        let module = parse_module("namespace a { struct S { int x; }; int f(int x) { return x; } } namespace b { struct S { float x; }; float f(float x) { return x; } }").unwrap();
        assert!(module.struct_names.contains_key("a::S"));
        assert!(module.struct_names.contains_key("b::S"));
        assert!(module.funcs.iter().any(|f| f.name == "a::f"));
        assert!(module.funcs.iter().any(|f| f.name == "b::f"));
    }

    #[test]
    fn conflicting_function_declarations_are_rejected() {
        assert!(parse_module("int f(int x); float f(int x);").is_err());
        assert!(parse_module("int f(int x, int x);").is_err());
    }

    #[test]
    fn compiles_switch_kernel() {
        let src = r#"
#include <metal_stdlib>
using namespace metal;
kernel void main0(device uint* out [[buffer(0)]], uint gid [[thread_position_in_grid]]) {
    uint v = gid;
    switch (gid) {
        case 0: v = 10; break;
        case 1: v = 20; break;
        default: v = 30; break;
    }
    out[gid] = v;
}
"#;
        let r = compile_source(src).expect("compile");
        assert_eq!(r.len(), 1);
        assert_eq!(r[0].stage, Stage::Kernel);
        assert_eq!(r[0].entry_point, "main0");
        assert!(r[0].spirv.len() > 20);
        assert_eq!(u32::from_le_bytes([r[0].spirv[0], r[0].spirv[1], r[0].spirv[2], r[0].spirv[3]]), 0x07230203);
    }

    #[test]
    fn compiles_vertex_fragment() {
        let src = r#"
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut vs_main(uint vid [[vertex_id]]) {
    VOut o;
    o.pos = float4(float(vid), 0.0, 0.0, 1.0);
    o.uv = float2(0.0, 1.0);
    return o;
}
fragment float4 fs_main(VOut in [[stage_in]]) {
    return float4(in.uv, 0.0, 1.0);
}
"#;
        let r = compile_source(src).expect("compile");
        assert_eq!(r.len(), 2);
        assert_eq!(r[0].stage, Stage::Vertex);
        assert_eq!(r[1].stage, Stage::Fragment);
    }

    #[test]
    fn recognizes_mesh_object_tile_and_raytracing_stages() {
        let cases = [
            ("object void obj_main() {}", Stage::Object),
            ("mesh void mesh_main() {}", Stage::Mesh),
            ("tile void tile_main() {}", Stage::Tile),
            ("raygeneration void rg_main() {}", Stage::RayGeneration),
            ("intersection void is_main() {}", Stage::Intersection),
            ("anyhit void ah_main() {}", Stage::AnyHit),
            ("closesthit void ch_main() {}", Stage::ClosestHit),
            ("miss void ms_main() {}", Stage::Miss),
            ("callable void cb_main() {}", Stage::Callable),
        ];
        for (src, want) in cases {
            let r = compile_source(src).unwrap_or_else(|e| panic!("stage {} failed: {e}", want.as_str()));
            assert_eq!(r.len(), 1);
            assert_eq!(r[0].stage, want);
        }
    }
}
