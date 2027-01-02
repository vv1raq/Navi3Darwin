/* RDNA 3 Ray Tracing / Mesh Shaders / Tile Shaders (RT/MT/TS) hardware support.
 *
 * RDNA 3 (GFX 11) introduces dedicated RT cores for BVH traversal,
 * mesh shader pipeline (task/mesh shaders), and tile shader support.
 *
 * This implements the hardware interface for:
 * - Acceleration Structures (BLAS/TLAS): build, update, copy, compact, refit
 * - Ray Tracing Pipelines: ray generation, intersection, any-hit, closest-hit, miss, callable
 * - Mesh Shaders: task/mesh shader pipelines with meshlet processing
 * - Tile Shaders: on-chip tile memory, imageblocks
 *
 * References:
 * - AMDGPU GFX 11 RT IP (vcn_4_0_0 style but for RT)
 * - VK_KHR_acceleration_structure, VK_KHR_ray_tracing_pipeline
 * - VK_EXT_mesh_shader, VK_QCOM_tile_shaders
 * - PM4 packet types: RT_DISPATCH, RT_BUILD_BVH, RT_COPY_BVH, etc.
 */
#ifndef RDNA3_RT_H
#define RDNA3_RT_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_gmc.h"
#include "rdna3_ring.h"
#include "rdna3_vcn.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Acceleration Structure (AS) Definitions
 * ============================================================================ */

#define RDNA3_RT_AS_TYPE_BLAS           0  /* Bottom-Level Acceleration Structure */
#define RDNA3_RT_AS_TYPE_TLAS           1  /* Top-Level Acceleration Structure */

#define RDNA3_RT_BUILD_FLAG_ALLOW_UPDATE           (1u << 0)
#define RDNA3_RT_BUILD_FLAG_ALLOW_COMPACTION       (1u << 1)
#define RDNA3_RT_BUILD_FLAG_PREFER_FAST_TRACE      (1u << 2)
#define RDNA3_RT_BUILD_FLAG_PREFER_FAST_BUILD      (1u << 3)
#define RDNA3_RT_BUILD_FLAG_LOW_MEMORY             (1u << 4)

#define RDNA3_RT_GEOMETRY_TYPE_TRIANGLES           0
#define RDNA3_RT_GEOMETRY_TYPE_AABBS               1
#define RDNA3_RT_GEOMETRY_TYPE_INSTANCES           2

#define RDNA3_RT_GEOMETRY_FLAG_OPAQUE              (1u << 0)
#define RDNA3_RT_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT (1u << 1)

#define RDNA3_RT_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE  (1u << 0)
#define RDNA3_RT_INSTANCE_FLAG_TRIANGLE_FRONT_CCW     (1u << 1)
#define RDNA3_RT_INSTANCE_FLAG_FORCE_OPAQUE           (1u << 2)
#define RDNA3_RT_INSTANCE_FLAG_FORCE_NON_OPAQUE       (1u << 3)

/* Acceleration Structure Header (64 bytes, matches VK_KHR_acceleration_structure) */
typedef struct {
    uint64_t    as_type;          /* RDNA3_RT_AS_TYPE_* */
    uint64_t    build_flags;      /* RDNA3_RT_BUILD_FLAG_* */
    uint64_t    geometry_count;
    uint64_t    geometry_desc_offset;  /* Offset to geometry descriptions */
    uint64_t    scratch_offset;        /* Scratch buffer offset */
    uint64_t    dst_offset;            /* Destination AS offset */
    uint64_t    src_offset;            /* Source AS offset (for copy/update) */
    uint64_t    reserved[8];
} rdna3_rt_as_header_t;

/* Geometry description for BLAS build */
typedef struct {
    uint32_t    geometry_type;    /* RDNA3_RT_GEOMETRY_TYPE_* */
    uint32_t    flags;            /* RDNA3_RT_GEOMETRY_FLAG_* */
    uint64_t    vertex_buffer;    /* MC address of vertex buffer */
    uint64_t    index_buffer;     /* MC address of index buffer (or 0) */
    uint32_t    vertex_stride;    /* Stride in bytes */
    uint32_t    vertex_format;    /* 0=R32G32B32_SFLOAT, 1=R16G16B16A16_SFLOAT, etc. */
    uint32_t    index_type;       /* 0=none, 1=uint16, 2=uint32 */
    uint32_t    vertex_count;
    uint32_t    index_count;      /* 0 for non-indexed */
    uint32_t    transform_offset; /* Optional transform matrix offset */
    uint32_t    reserved[3];
} rdna3_rt_geometry_desc_t;

/* Instance description for TLAS build (matches VK_ACCELERATION_STRUCTURE_INSTANCE) */
typedef struct {
    float       transform[3][4];  /* Row-major 3x4 transform matrix */
    uint32_t    instance_id:24;
    uint32_t    mask:8;
    uint32_t    instance_offset:24;
    uint32_t    flags:8;          /* RDNA3_RT_INSTANCE_FLAG_* */
    uint64_t    blas_address;     /* MC address of BLAS */
} rdna3_rt_instance_desc_t;

/* Build info for AS operations */
typedef struct {
    uint32_t    as_type;          /* RDNA3_RT_AS_TYPE_* */
    uint32_t    flags;            /* RDNA3_RT_BUILD_FLAG_* */
    uint32_t    geometry_count;
    uint32_t    instance_count;   /* For TLAS */
    uint64_t    geometries_mc;    /* MC address of geometry desc array */
    uint64_t    instances_mc;     /* MC address of instance desc array (TLAS) */
    uint64_t    scratch_mc;       /* MC address of scratch buffer */
    uint64_t    dst_mc;           /* MC address of destination AS */
    uint64_t    src_mc;           /* MC address of source AS (update/copy) */
    uint64_t    sizes_mc;         /* MC address for size query output */
} rdna3_rt_build_info_t;

/* Acceleration Structure handle (opaque to user, managed by driver) */
typedef uint64_t rdna3_rt_as_handle_t;

/* ============================================================================
 * Ray Tracing Pipeline Definitions
 * ============================================================================ */

#define RDNA3_RT_SHADER_STAGE_RAYGEN           0
#define RDNA3_RT_SHADER_STAGE_INTERSECTION     1
#define RDNA3_RT_SHADER_STAGE_ANY_HIT          2
#define RDNA3_RT_SHADER_STAGE_CLOSEST_HIT      3
#define RDNA3_RT_SHADER_STAGE_MISS             4
#define RDNA3_RT_SHADER_STAGE_CALLABLE         5

#define RDNA3_RT_MAX_SHADER_GROUPS             4096
#define RDNA3_RT_MAX_RECURSION_DEPTH           31

#define RDNA3_RT_PIPELINE_FLAG_SKIP_TRIANGLES     (1u << 0)
#define RDNA3_RT_PIPELINE_FLAG_SKIP_AABBS         (1u << 1)

typedef struct {
    uint32_t    stage;              /* RDNA3_RT_SHADER_STAGE_* */
    uint64_t    shader_mc;          /* MC address of shader binary (SPIR-V -> RDNA3 ISA) */
    uint32_t    shader_size;        /* Size in bytes */
    uint32_t    group_handle;       /* Shader group handle index */
} rdna3_rt_shader_group_t;

typedef struct {
    uint32_t    max_recursion_depth;
    uint32_t    shader_group_count;
    uint32_t    flags;              /* RDNA3_RT_PIPELINE_FLAG_* */
    uint64_t    shader_groups_mc;   /* MC address of shader group array */
    uint64_t    pipeline_mc;        /* MC address for pipeline output */
    uint64_t    stack_size_mc;      /* MC address for stack size query */
} rdna3_rt_pipeline_info_t;

typedef uint64_t rdna3_rt_pipeline_handle_t;

/* ============================================================================
 * Mesh Shader Definitions
 * ============================================================================ */

#define RDNA3_MESH_SHADER_STAGE_TASK           0
#define RDNA3_MESH_SHADER_STAGE_MESH           1

#define RDNA3_MESH_MAX_WORKGROUP_SIZE          256
#define RDNA3_MESH_MAX_OUTPUT_VERTICES         256
#define RDNA3_MESH_MAX_OUTPUT_PRIMITIVES       512

typedef struct {
    uint64_t    task_shader_mc;       /* MC address of task shader (or 0) */
    uint32_t    task_shader_size;
    uint64_t    mesh_shader_mc;       /* MC address of mesh shader */
    uint32_t    mesh_shader_size;
    uint32_t    max_workgroup_size;
    uint32_t    max_output_vertices;
    uint32_t    max_output_primitives;
    uint32_t    local_size_x, local_size_y, local_size_z;
    uint64_t    pipeline_mc;          /* MC address for pipeline output */
} rdna3_mesh_pipeline_info_t;

typedef uint64_t rdna3_mesh_pipeline_handle_t;

/* ============================================================================
 * Tile Shader Definitions
 * ============================================================================ */

#define RDNA3_TILE_SHADER_STAGE_TILE           0

#define RDNA3_TILE_MAX_WIDTH                   32
#define RDNA3_TILE_MAX_HEIGHT                  32
#define RDNA3_TILE_MAX_THREADGROUP_MEMORY      (64 << 10)

typedef struct {
    uint64_t    tile_shader_mc;       /* MC address of tile shader */
    uint32_t    tile_shader_size;
    uint32_t    tile_width;
    uint32_t    tile_height;
    uint32_t    threadgroup_memory;
    uint64_t    pipeline_mc;          /* MC address for pipeline output */
} rdna3_tile_pipeline_info_t;

typedef uint64_t rdna3_tile_pipeline_handle_t;

/* ============================================================================
 * RT/MT/TS Device State
 * ============================================================================ */

typedef struct rdna3_rt_device {
    /* RT IP block info */
    uint32_t        rt_version;
    uint32_t        rt_base;          /* Register base (dwords) */
    uint8_t         rt_major, rt_minor, rt_revision;

    /* Rings for RT operations */
    uint32_t        rt_ring_slot;
    uint64_t        rt_ring_iova;
    uint64_t        rt_ring_gpu;
    uint32_t        rt_ring_size;
    uint32_t        rt_doorbell;

    /* Scratch buffer management */
    uint64_t        scratch_pool_mc;
    uint64_t        scratch_pool_size;
    uint32_t        scratch_pool_slot;
    struct {
        uint64_t gpu;
        uint32_t slot, pages;
    } sbt[RDNA3_MAX_DMA];

    /* AS handle allocator */
    uint32_t        next_as_handle;
    struct {
        rdna3_rt_as_handle_t handle;
        uint8_t              type;       /* RDNA3_RT_AS_TYPE_* */
        uint64_t             mc_addr;    /* MC address of AS */
        uint64_t             size;
        uint8_t              used;
    } as_handles[4096];

    /* Pipeline handles */
    uint32_t        next_rt_pipeline;
    uint32_t        next_mesh_pipeline;
    uint32_t        next_tile_pipeline;

    struct {
        rdna3_rt_pipeline_handle_t handle;
        uint64_t                   mc_addr;
        uint32_t                   stack_size;
        uint8_t                    used;
    } rt_pipelines[1024];

    struct {
        rdna3_mesh_pipeline_handle_t handle;
        uint64_t                     mc_addr;
        uint8_t                      used;
    } mesh_pipelines[1024];

    struct {
        rdna3_tile_pipeline_handle_t handle;
        uint64_t                     mc_addr;
        uint8_t                      used;
    } tile_pipelines[1024];

    /* GMC/VM for AS buffers */
    rdna3_gmc_t*    gmc;
    uint32_t        vmid;
    rdna3_vram_layout_t* vram_layout;

    /* Mapper for pipeline/shader buffers */
    rdna3_gfx_mapper_t mapper;
} rdna3_rt_device_t;

/* ============================================================================
 * RT Device Management
 * ============================================================================ */

/* Probe RT IP block (read-only) */
int rdna3_rt_probe(rdna3_core_t* c, rdna3_rt_device_t* rt);

/* Initialize RT device: create ring, allocate scratch pool */
int rdna3_rt_init(rdna3_core_t* c, rdna3_rt_device_t* rt, rdna3_gmc_t* gmc, uint32_t scratch_size);

/* Start RT engine */
int rdna3_rt_start(rdna3_core_t* c, rdna3_rt_device_t* rt);

/* Stop RT engine */
int rdna3_rt_stop(rdna3_core_t* c, rdna3_rt_device_t* rt);

/* Destroy RT device */
int rdna3_rt_fini(rdna3_core_t* c, rdna3_rt_device_t* rt);

/* ============================================================================
 * Acceleration Structure Operations
 * ============================================================================ */

/* Get required sizes for AS build (pre-build query) */
int rdna3_rt_get_as_build_sizes(rdna3_core_t* c, rdna3_rt_device_t* rt,
                                const rdna3_rt_build_info_t* info,
                                uint64_t* as_size, uint64_t* scratch_size,
                                uint64_t* update_scratch_size);

/* Build BLAS from geometries */
int rdna3_rt_build_blas(rdna3_core_t* c, rdna3_rt_device_t* rt,
                        const rdna3_rt_build_info_t* info,
                        rdna3_rt_as_handle_t* handle);

/* Build TLAS from instances */
int rdna3_rt_build_tlas(rdna3_core_t* c, rdna3_rt_device_t* rt,
                        const rdna3_rt_build_info_t* info,
                        rdna3_rt_as_handle_t* handle);

/* Update AS (refit) - requires ALLOW_UPDATE flag */
int rdna3_rt_update_as(rdna3_core_t* c, rdna3_rt_device_t* rt,
                       const rdna3_rt_build_info_t* info,
                       rdna3_rt_as_handle_t handle);

/* Copy AS (with optional compaction) */
int rdna3_rt_copy_as(rdna3_core_t* c, rdna3_rt_device_t* rt,
                     rdna3_rt_as_handle_t src, rdna3_rt_as_handle_t dst,
                     uint32_t mode);  /* 0=copy, 1=compact */

/* Query AS size after build (for compaction) */
int rdna3_rt_query_as_size(rdna3_core_t* c, rdna3_rt_device_t* rt,
                           rdna3_rt_as_handle_t handle,
                           uint64_t* size);

/* Destroy AS */
int rdna3_rt_destroy_as(rdna3_core_t* c, rdna3_rt_device_t* rt,
                        rdna3_rt_as_handle_t handle);

/* Get AS MC address from handle */
int rdna3_rt_get_as_address(rdna3_core_t* c, rdna3_rt_device_t* rt,
                            rdna3_rt_as_handle_t handle,
                            uint64_t* mc_addr);

/* ============================================================================
 * Ray Tracing Pipeline Operations
 * ============================================================================ */

/* Create RT pipeline from shader groups */
int rdna3_rt_pipeline_create(rdna3_core_t* c, rdna3_rt_device_t* rt,
                             const rdna3_rt_pipeline_info_t* info,
                             rdna3_rt_pipeline_handle_t* handle);

/* Destroy RT pipeline */
int rdna3_rt_pipeline_destroy(rdna3_core_t* c, rdna3_rt_device_t* rt,
                              rdna3_rt_pipeline_handle_t handle);

/* Get RT pipeline stack size */
int rdna3_rt_pipeline_get_stack_size(rdna3_core_t* c, rdna3_rt_device_t* rt,
                                     rdna3_rt_pipeline_handle_t handle,
                                     uint32_t* stack_size);

/* ============================================================================
 * Mesh Shader Pipeline Operations
 * ============================================================================ */

/* Create mesh shader pipeline */
int rdna3_mesh_pipeline_create(rdna3_core_t* c, rdna3_rt_device_t* rt,
                               const rdna3_mesh_pipeline_info_t* info,
                               rdna3_mesh_pipeline_handle_t* handle);

/* Destroy mesh shader pipeline */
int rdna3_mesh_pipeline_destroy(rdna3_core_t* c, rdna3_rt_device_t* rt,
                                rdna3_mesh_pipeline_handle_t handle);

/* ============================================================================
 * Tile Shader Pipeline Operations
 * ============================================================================ */

/* Create tile shader pipeline */
int rdna3_tile_pipeline_create(rdna3_core_t* c, rdna3_rt_device_t* rt,
                               const rdna3_tile_pipeline_info_t* info,
                               rdna3_tile_pipeline_handle_t* handle);

/* Destroy tile shader pipeline */
int rdna3_tile_pipeline_destroy(rdna3_core_t* c, rdna3_rt_device_t* rt,
                                rdna3_tile_pipeline_handle_t handle);

/* ============================================================================
 * Dispatch/Submit Operations
 * ============================================================================ */

/* RT dispatch (ray tracing) */
typedef struct {
    rdna3_rt_pipeline_handle_t pipeline;
    uint32_t    width, height, depth;
    uint64_t    sbt_mc;           /* Shader Binding Table MC address */
    uint32_t    sbt_stride;       /* Stride between SBT records */
    uint64_t    push_constants_mc;
    uint32_t    push_constants_size;
} rdna3_rt_dispatch_info_t;

int rdna3_rt_dispatch(rdna3_core_t* c, rdna3_rt_device_t* rt,
                      const rdna3_rt_dispatch_info_t* info);

/* Mesh shader dispatch */
typedef struct {
    rdna3_mesh_pipeline_handle_t pipeline;
    uint32_t    x, y, z;          /* Workgroup count */
    uint64_t    push_constants_mc;
    uint32_t    push_constants_size;
} rdna3_mesh_dispatch_info_t;

int rdna3_mesh_dispatch(rdna3_core_t* c, rdna3_rt_device_t* rt,
                        const rdna3_mesh_dispatch_info_t* info);

/* Tile shader dispatch */
typedef struct {
    rdna3_tile_pipeline_handle_t pipeline;
    uint32_t    x, y;             /* Tile grid dimensions */
    uint64_t    push_constants_mc;
    uint32_t    push_constants_size;
} rdna3_tile_dispatch_info_t;

int rdna3_tile_dispatch(rdna3_core_t* c, rdna3_rt_device_t* rt,
                        const rdna3_tile_dispatch_info_t* info);

/* ============================================================================
 * Shader Binding Table (SBT) Helpers
 * ============================================================================ */

#define RDNA3_RT_SBT_RECORD_SIZE      32  /* bytes per SBT record */

typedef struct {
    uint64_t    raygen_mc;        /* Raygen shader record */
    uint64_t    miss_mc;          /* Miss shader records (array) */
    uint32_t    miss_count;
    uint64_t    hit_group_mc;     /* Hit group records (array) */
    uint32_t    hit_group_count;
    uint64_t    callable_mc;      /* Callable shader records (array) */
    uint32_t    callable_count;
} rdna3_rt_sbt_info_t;

/* Create SBT buffer from shader group handles */
int rdna3_rt_sbt_create(rdna3_core_t* c, rdna3_rt_device_t* rt,
                        const rdna3_rt_pipeline_info_t* pipeline_info,
                        const rdna3_rt_sbt_info_t* sbt_info,
                        uint64_t* sbt_mc, uint32_t* sbt_stride);

/* ============================================================================
 * Register Access Helpers
 * ============================================================================ */

#define RDNA3_RT_REG_STATUS_BUILD 0x1000u
static inline int rdna3_rt_reg_read(rdna3_core_t* c, rdna3_rt_device_t* rt,
                                    uint32_t reg, uint32_t* value) {
    if (!c || !rt || !value) return RDNA3_E_INVAL;
    uint32_t byte_off = (rt->rt_base + reg) * 4u;
    return rdna3_reg_read(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

static inline int rdna3_rt_reg_write(rdna3_core_t* c, rdna3_rt_device_t* rt,
                                     uint32_t reg, uint32_t value) {
    if (!c || !rt) return RDNA3_E_INVAL;
    uint32_t byte_off = (rt->rt_base + reg) * 4u;
    return rdna3_reg_write(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

#ifdef __cplusplus
}
#endif
#endif /* RDNA3_RT_H */
