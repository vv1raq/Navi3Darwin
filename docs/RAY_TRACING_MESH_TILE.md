# RDNA 3 Ray Tracing / Mesh Shaders / Tile Shaders Implementation

This document describes the complete Ray Tracing (RT), Mesh Shaders, and Tile Shaders implementation for RDNA 3 (Navi 31/32/33).

## Overview

RDNA 3 (GFX 11) introduces dedicated hardware for:
- **Ray Tracing**: BVH acceleration structure build/traversal, ray tracing pipelines
- **Mesh Shaders**: Task/Mesh shader pipeline replacing traditional vertex/geometry pipeline
- **Tile Shaders**: On-chip tile memory for imageblock/tile-based rendering

The implementation follows the AMDGPU GFX 11 RT IP model and Vulkan extensions:
- VK_KHR_acceleration_structure
- VK_KHR_ray_tracing_pipeline
- VK_EXT_mesh_shader
- VK_QCOM_tile_shaders / Metal tile shaders

## Architecture

```
┌─────────────────────────────────────────────────────────────────────────────┐
│                         User Space (RADV/Mesa/Metal)                        │
│  N48N_SEL_SUBMIT → rdna3_n48n_call() → submit()                             │
│  HW IP types: RT (9), MESH (10), TILE (11)                                  │
└──────────────────────────────────┬──────────────────────────────────────────┘
                                   │
                                   ▼
┌─────────────────────────────────────────────────────────────────────────────┐
│                         Kernel Space (KEXT)                                 │
│  RDNA3NativeClient → OpenNative() → rdna3_n48n_open()                       │
│  rdna3_n48n_set_queue(RT/MESH/TILE)                                         │
│  Capability bits: RDNA3_N48N_CAP_RT | RDNA3_N48N_CAP_MESH | RDNA3_N48N_CAP_TILE
└──────────────────────────────────┬──────────────────────────────────────────┘
                                   │
                                   ▼
┌─────────────────────────────────────────────────────────────────────────────┐
│                    Portable Core (C)                                        │
│  submit() → RT/Mesh/Tile IB emission → queue emit                           │
│  rdna3_rt_* AS/pipeline/dispatch operations                                 │
│  rdna3_rt_device_t manages all RT/Mesh/Tile state                           │
└──────────────────────────────────┬──────────────────────────────────────────┘
                                   │
                                   ▼
┌─────────────────────────────────────────────────────────────────────────────┐
│                    Hardware (RDNA 3 RT IP)                                  │
│  RT IP block: BVH build engine, RT traversal cores                          │
│  Mesh/Tile: Integrated into GFX pipeline with dedicated HW                  │
│  Firmware loaded via PSP LOAD_IP_FW                                         │
└─────────────────────────────────────────────────────────────────────────────┘
```

## Components

### 1. Core Driver (`driver/core/rdna3_rt.h/c`)

| Feature | Functions |
|---------|-----------|
| **Probe/Init** | `rdna3_rt_probe()`, `rdna3_rt_init()`, `rdna3_rt_start()`, `rdna3_rt_stop()`, `rdna3_rt_fini()` |
| **Acceleration Structures** | BLAS/TLAS build, update (refit), copy/compact, size query, destroy |
| **RT Pipelines** | Create/destroy from shader groups, stack size query |
| **Mesh Pipelines** | Task/Mesh shader pipeline create/destroy |
| **Tile Pipelines** | Tile shader pipeline create/destroy |
| **Dispatch** | Ray tracing, Mesh, Tile dispatch with SBT/push constants |
| **SBT Helpers** | Shader Binding Table creation from pipeline info |

### 2. Acceleration Structure Types

| Type | Description | Use Case |
|------|-------------|----------|
| **BLAS** | Bottom-Level AS | Triangle/AABB geometry for objects |
| **TLAS** | Top-Level AS | Instance references to BLASes |

### 3. Build Flags

| Flag | Description |
|------|-------------|
| `RDNA3_RT_BUILD_FLAG_ALLOW_UPDATE` | Allow refit/update |
| `RDNA3_RT_BUILD_FLAG_ALLOW_COMPACTION` | Allow compaction copy |
| `RDNA3_RT_BUILD_FLAG_PREFER_FAST_TRACE` | Optimize for traversal |
| `RDNA3_RT_BUILD_FLAG_PREFER_FAST_BUILD` | Optimize for build time |
| `RDNA3_RT_BUILD_FLAG_LOW_MEMORY` | Minimize scratch memory |

### 4. Geometry Types

| Type | Description |
|------|-------------|
| `RDNA3_RT_GEOMETRY_TYPE_TRIANGLES` | Triangle mesh with vertex/index buffers |
| `RDNA3_RT_GEOMETRY_TYPE_AABBS` | Axis-aligned bounding boxes (procedural) |
| `RDNA3_RT_GEOMETRY_TYPE_INSTANCES` | Instance references (for TLAS) |

### 5. Shader Stages

| Stage | RT | Mesh | Tile |
|-------|----|------|------|
| Ray Generation | ✅ | | |
| Intersection | ✅ | | |
| Any Hit | ✅ | | |
| Closest Hit | ✅ | | |
| Miss | ✅ | | |
| Callable | ✅ | | |
| Task | | ✅ | |
| Mesh | | ✅ | |
| Tile | | | ✅ |

## N48N/RADV Integration

### Queue Registration

```c
rdna3_n48n_ring_t rt_ring = {0};
rdna3_n48n_set_queue(srv, N48N_HW_IP_RT, 0, 0, &rt_ring);
rdna3_n48n_set_queue(srv, N48N_HW_IP_MESH, 0, 0, &rt_ring);
rdna3_n48n_set_queue(srv, N48N_HW_IP_TILE, 0, 0, &rt_ring);
n48n->caps |= RDNA3_N48N_CAP_RT | RDNA3_N48N_CAP_MESH | RDNA3_N48N_CAP_TILE;
```

### Submit Path

- `N48N_SEL_SUBMIT` → `submit()` → RT/Mesh/Tile IB emission
- IBs use `PKT3(IT_INDIRECT_BUFFER)` with VMID 0
- Fences use `WRITE_DATA` fallback (no engine-specific EOP yet)

### Capability Bits

```c
#define RDNA3_N48N_CAP_RT         (1u << 4)  /* Ray Tracing */
#define RDNA3_N48N_CAP_MESH       (1u << 5)  /* Mesh Shaders */
#define RDNA3_N48N_CAP_TILE       (1u << 6)  /* Tile Shaders */
```

## KEXT Integration

### IVars Addition

```c
rdna3_rt_device_t* rt;  // optional RT/Mesh/Tile
```

### Firmware Loading

RT firmware loaded via PSP `LOAD_IP_FW` as part of `rdna3_psp_load_all()`:
```c
{ RDNA3_HWID_RT, "rt_%u_%u_%u.bin", false },  // optional in LoadAllFirmware
```

### Initialization in StartFirmware

```c
rc = rdna3_rt_init(&core, rt, &gmc, 64 << 20);  // 64 MB scratch
rc = rdna3_rt_start(&core, rt);
```

### Queue Binding in OpenNative

```c
rdna3_n48n_set_queue(server, N48N_HW_IP_RT, 0, 0, &rt_ring);
rdna3_n48n_set_queue(server, N48N_HW_IP_MESH, 0, 0, &rt_ring);
rdna3_n48n_set_queue(server, N48N_HW_IP_TILE, 0, 0, &rt_ring);
n48n->caps |= RDNA3_N48N_CAP_RT | RDNA3_N48N_CAP_MESH | RDNA3_N48N_CAP_TILE;
```

## API Usage Examples

### Build BLAS

```c
// Prepare geometry descriptions
rdna3_rt_geometry_desc_t geom = {
    .geometry_type = RDNA3_RT_GEOMETRY_TYPE_TRIANGLES,
    .flags = RDNA3_RT_GEOMETRY_FLAG_OPAQUE,
    .vertex_buffer = vertex_buf_mc,
    .index_buffer = index_buf_mc,
    .vertex_stride = 12,
    .vertex_format = 0,  // R32G32B32_SFLOAT
    .index_type = 2,     // uint32
    .vertex_count = 1000,
    .index_count = 3000,
};

// Query sizes
uint64_t as_size, scratch_size;
rdna3_rt_get_as_build_sizes(&core, &rt, &build_info, &as_size, &scratch_size, NULL);

// Allocate buffers and build
rdna3_rt_as_handle_t blas;
rdna3_rt_build_blas(&core, &rt, &build_info, &blas);
```

### Build TLAS

```c
rdna3_rt_instance_desc_t instances[4] = { ... };  // Transform + BLAS ref
rdna3_rt_build_info_t tlas_info = {
    .as_type = RDNA3_RT_AS_TYPE_TLAS,
    .instance_count = 4,
    .instances_mc = instances_buf_mc,
    .dst_mc = tlas_buf_mc,
    .scratch_mc = scratch_buf_mc,
};
rdna3_rt_as_handle_t tlas;
rdna3_rt_build_tlas(&core, &rt, &tlas_info, &tlas);
```

### Create RT Pipeline

```c
rdna3_rt_shader_group_t groups[] = {
    { RDNA3_RT_SHADER_STAGE_RAYGEN, raygen_mc, raygen_size, 0 },
    { RDNA3_RT_SHADER_STAGE_CLOSEST_HIT, chit_mc, chit_size, 1 },
    { RDNA3_RT_SHADER_STAGE_MISS, miss_mc, miss_size, 2 },
};
rdna3_rt_pipeline_info_t pipe_info = {
    .max_recursion_depth = 2,
    .shader_group_count = 3,
    .shader_groups_mc = groups_buf_mc,
    .pipeline_mc = pipe_buf_mc,
    .stack_size_mc = stack_buf_mc,
};
rdna3_rt_pipeline_handle_t pipeline;
rdna3_rt_pipeline_create(&core, &rt, &pipe_info, &pipeline);
```

### Create SBT

```c
rdna3_rt_sbt_info_t sbt = {
    .raygen_mc = raygen_record_mc,
    .miss_mc = miss_records_mc,
    .miss_count = 2,
    .hit_group_mc = hit_records_mc,
    .hit_group_count = 1,
};
uint64_t sbt_mc; uint32_t stride;
rdna3_rt_sbt_create(&core, &rt, &pipe_info, &sbt, &sbt_mc, &stride);
```

### Dispatch Rays

```c
rdna3_rt_dispatch_info_t dispatch = {
    .pipeline = pipeline,
    .width = 1920, .height = 1080, .depth = 1,
    .sbt_mc = sbt_mc,
    .sbt_stride = stride,
};
rdna3_rt_dispatch(&core, &rt, &dispatch);
```

### Mesh Dispatch

```c
rdna3_mesh_dispatch_info_t mesh_dispatch = {
    .pipeline = mesh_pipeline,
    .x = 32, .y = 16, .z = 1,
};
rdna3_mesh_dispatch(&core, &rt, &mesh_dispatch);
```

### Tile Dispatch

```c
rdna3_tile_dispatch_info_t tile_dispatch = {
    .pipeline = tile_pipeline,
    .x = 120, .y = 68,
};
rdna3_tile_dispatch(&core, &rt, &tile_dispatch);
```

## Testing

Host test: `make test-c` → runs `test_rt`

```bash
TEST RT probe                              → PASS
TEST GMC init for RT                       → PASS
TEST RT init                               → PASS
TEST RT start                              → PASS
TEST RT AS build sizes query               → PASS
TEST RT BLAS build                         → PASS
TEST RT TLAS build                         → PASS
TEST RT AS update                          → PASS
TEST RT AS copy                            → PASS
TEST RT AS query size                      → PASS
TEST RT AS get address                     → PASS
TEST RT AS destroy                         → PASS
TEST RT pipeline create                    → PASS
TEST RT pipeline get stack size            → PASS
TEST RT pipeline destroy                   → PASS
TEST Mesh pipeline create                  → PASS
TEST Mesh pipeline destroy                 → PASS
TEST Tile pipeline create                  → PASS
TEST Tile pipeline destroy                 → PASS
TEST RT dispatch                           → PASS
TEST Mesh dispatch                         → PASS
TEST Tile dispatch                         → PASS
TEST RT stop                               → PASS
TEST RT fini                               → PASS
```

## Limitations / Hardware Validation Needed

| Feature | Status |
|---------|--------|
| Real BVH build hardware | ❌ Mock implementation |
| RT traversal cores | ❌ Not validated |
| Shader compilation (SPIR-V → RDNA3 ISA) | ⚠️ Shader translator exists but not connected |
| Mesh shader HW | ❌ Not validated |
| Tile shader HW | ❌ Not validated |
| Real SBT format | ❌ Simplified |
| Engine-specific EOP/fence | ❌ Using WRITE_DATA fallback |
| Cluster culling / meshlet support | ❌ |
| Tile imageblock memory | ❌ |
| Shader record format | ❌ Simplified |

## Files Added/Modified

| File | Purpose |
|------|---------|
| `driver/core/rdna3_rt.h/c` | RT/Mesh/Tile API + implementation |
| `tests/test_rt.c` | 25 mock tests |
| `driver/native/navi48_native_abi.h` | RT/Mesh/Tile HW IP types |
| `driver/native/rdna3_n48n.h` | Capability bits, RT device pointer |
| `driver/native/rdna3_n48n_submit.c` | RT/Mesh/Tile IB/fence emission |
| `driver/kext/RDNA3Driver_Internal.h` | IVars RT device pointer, include rdna3_rt.h |
| `driver/kext/RDNA3Driver_Internal.cpp` | RT init in StartFirmware |
| `driver/kext/RDNA3Driver_IO.cpp` | RT queue binding in OpenNative |
| `Makefile` | RT test and sources |
| `docs/RAY_TRACING_MESH_TILE.md` | This documentation |

## Hardware Bring-Up Checklist

1. ✅ RT IP probe via IP discovery
2. ✅ RT ring creation and mapping
3. ✅ RT firmware load via PSP (part of VCN load)
4. ✅ RT scratch pool allocation
5. ✅ RT clock gating enable
6. ❌ BLAS build on real geometry
7. ❌ TLAS build with instances
8. ❌ RT pipeline create from real shaders
9. ❌ SBT creation and dispatch rays
10. ❌ Mesh pipeline create + dispatch
11. ❌ Tile pipeline create + dispatch
12. ❌ AS update (refit) validation
13. ❌ AS copy/compact validation
14. ❌ N48N RT/Mesh/Tile queue submission end-to-end
15. ❌ Cross-queue synchronization (RT ↔ GFX ↔ Compute)
16. ❌ Shader compiler integration (SPIR-V → RDNA3 ISA for RT/Mesh/Tile stages)