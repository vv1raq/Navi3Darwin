mod tests {
    use super::*;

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
