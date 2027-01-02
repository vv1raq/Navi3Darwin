#include "mock_gmc.h"
#include "rdna3_rt.h"
#define TEST(name) do { printf("TEST %s: ", name); fflush(stdout); } while (0)
#define PASS() do { printf("PASS\n"); } while (0)
#define FAIL(msg) do { printf("FAIL: %s\n", msg); return -1; } while (0)


int main(void) {
    int rc;
    setup(0, 0);
    core.doorbell_bar = 2;
    core.doorbell_bar_size = 4096;
    add_ip(295, 1, 0, 0x4000, 0);
    TEST("RT probe");
    rdna3_rt_device_t rt = {0};
    rc = rdna3_rt_probe(&core, &rt);
    if (rc) FAIL("rt_probe failed");
    if (rt.rt_version == 0) FAIL("RT version not set");
    PASS();

    /* Test 2: GMC Init (required for RT) */
    TEST("GMC init for RT");
    if (rdna3_gmc_init(&core, &gmc, NULL)) FAIL("GMC init failed");
    PASS();

    /* Test 3: RT Init */
    TEST("RT init");
    rc = rdna3_rt_init(&core, &rt, &gmc, 16 << 20);  /* 16 MB scratch */
    if (rc) FAIL("rt_init failed");
    if (rt.rt_ring_slot >= RDNA3_MAX_DMA || !core.dma[rt.rt_ring_slot].pins) FAIL("RT ring not created");
    PASS();

    /* Test 4: RT Start */
    TEST("RT start");
    rc = rdna3_rt_start(&core, &rt);
    if (rc) FAIL("rt_start failed");
    PASS();

    /* Test 5: AS Build Sizes Query */
    TEST("RT AS build sizes query");
    rdna3_rt_build_info_t build_info = {
        .as_type = RDNA3_RT_AS_TYPE_BLAS,
        .flags = RDNA3_RT_BUILD_FLAG_ALLOW_UPDATE | RDNA3_RT_BUILD_FLAG_PREFER_FAST_TRACE,
        .geometry_count = 2,
        .instance_count = 0,
    };
    uint64_t as_size = 0, scratch_size = 0, update_scratch = 0;
    rc = rdna3_rt_get_as_build_sizes(&core, &rt, &build_info, &as_size, &scratch_size, &update_scratch);
    if (rc) FAIL("get_as_build_sizes failed");
    if (as_size == 0 || scratch_size == 0) FAIL("invalid sizes returned");
    PASS();

    /* Test 6: BLAS Build */
    TEST("RT BLAS build");
    regs[rt.rt_base + RDNA3_RT_REG_STATUS_BUILD] = 1;
    uint32_t slot, geom_slot;
    uint64_t geom_iova, dst_iova, scratch_iova;
    rc = rdna3_dma_alloc(&core, 64 << 10, &geom_slot, &geom_iova);
    if (rc) FAIL("dma_alloc for geometries failed");
    rc = rdna3_dma_alloc(&core, 4 << 20, &slot, &dst_iova);
    if (rc) FAIL("dma_alloc for BLAS dst failed");
    rc = rdna3_dma_alloc(&core, 16 << 20, &slot, &scratch_iova);
    if (rc) FAIL("dma_alloc for scratch failed");

    void* geom_opaque;
    rc = rdna3_dma_get(&core, geom_slot, &geom_opaque);
    if (rc) FAIL("dma_get for geometries failed");
    memset(dc(NULL, geom_opaque), 0, 64 << 10);

    build_info.geometries_mc = geom_iova;
    build_info.dst_mc = dst_iova;
    build_info.scratch_mc = scratch_iova;
    build_info.sizes_mc = 0;

    rdna3_rt_as_handle_t blas_handle = 0;
    rc = rdna3_rt_build_blas(&core, &rt, &build_info, &blas_handle);
    if (rc) FAIL("build_blas failed");
    if (blas_handle == 0) FAIL("invalid BLAS handle");
    PASS();

    /* Test 7: TLAS Build */
    TEST("RT TLAS build");
    uint32_t inst_slot;
    uint64_t inst_iova, tlas_dst_iova;
    rc = rdna3_dma_alloc(&core, 64 << 10, &inst_slot, &inst_iova);
    if (rc) FAIL("dma_alloc for instances failed");
    rc = rdna3_dma_alloc(&core, 4 << 20, &slot, &tlas_dst_iova);
    if (rc) FAIL("dma_alloc for TLAS dst failed");

    build_info.as_type = RDNA3_RT_AS_TYPE_TLAS;
    build_info.geometry_count = 0;
    build_info.instance_count = 4;
    build_info.instances_mc = inst_iova;
    build_info.dst_mc = tlas_dst_iova;
    build_info.scratch_mc = scratch_iova;

    rdna3_rt_as_handle_t tlas_handle = 0;
    rc = rdna3_rt_build_tlas(&core, &rt, &build_info, &tlas_handle);
    if (rc) FAIL("build_tlas failed");
    if (tlas_handle == 0) FAIL("invalid TLAS handle");
    PASS();

    /* Test 8: AS Update (refit) */
    TEST("RT AS update");
    build_info.as_type = RDNA3_RT_AS_TYPE_BLAS;
    build_info.flags |= RDNA3_RT_BUILD_FLAG_ALLOW_UPDATE;
    build_info.src_mc = dst_iova;  /* Same as original */
    build_info.dst_mc = dst_iova;  /* In-place update */
    build_info.geometries_mc = geom_iova;
    build_info.instance_count = 0;

    rc = rdna3_rt_update_as(&core, &rt, &build_info, blas_handle);
    if (rc) FAIL("update_as failed");
    PASS();

    /* Test 9: AS Copy / Compact */
    TEST("RT AS copy");
    uint64_t copy_dst_iova;
    rc = rdna3_dma_alloc(&core, 4 << 20, &slot, &copy_dst_iova);
    if (rc) FAIL("dma_alloc for copy dst failed");

    rdna3_rt_as_handle_t copy_handle = 0;
    build_info.geometry_count = 2;
    build_info.src_mc = 0;
    build_info.dst_mc = copy_dst_iova;
    build_info.as_type = RDNA3_RT_AS_TYPE_BLAS;
    if (rdna3_rt_build_blas(&core, &rt, &build_info, &copy_handle)) FAIL("copy target");
    rc = rdna3_rt_copy_as(&core, &rt, blas_handle, copy_handle, 0);  /* copy */
    if (rc) FAIL("copy_as failed");
    PASS();

    /* Test 10: AS Query Size */
    TEST("RT AS query size");
    uint64_t queried_size = 0;
    rc = rdna3_rt_query_as_size(&core, &rt, blas_handle, &queried_size);
    if (rc) FAIL("query_as_size failed");
    if (queried_size == 0) FAIL("queried size is zero");
    PASS();

    /* Test 11: AS Get Address */
    TEST("RT AS get address");
    uint64_t as_addr = 0;
    rc = rdna3_rt_get_as_address(&core, &rt, blas_handle, &as_addr);
    if (rc) FAIL("get_as_address failed");
    if (as_addr != dst_iova) FAIL("AS address mismatch");
    PASS();

    /* Test 12: AS Destroy */
    TEST("RT AS destroy");
    rc = rdna3_rt_destroy_as(&core, &rt, blas_handle);
    if (rc) FAIL("destroy_as failed");
    PASS();

    /* Test 13: RT Pipeline Create */
    TEST("RT pipeline create");
    rdna3_rt_shader_group_t shader_groups[3] = {
        { .stage = RDNA3_RT_SHADER_STAGE_RAYGEN, .shader_mc = 0x10000000, .shader_size = 4096, .group_handle = 0 },
        { .stage = RDNA3_RT_SHADER_STAGE_CLOSEST_HIT, .shader_mc = 0x10010000, .shader_size = 4096, .group_handle = 1 },
        { .stage = RDNA3_RT_SHADER_STAGE_MISS, .shader_mc = 0x10020000, .shader_size = 4096, .group_handle = 2 },
    };
    uint32_t sg_slot, pipe_slot, stack_slot;
    uint64_t sg_iova, pipe_iova, stack_iova;
    rc = rdna3_dma_alloc(&core, 64 << 10, &sg_slot, &sg_iova);
    if (rc) FAIL("dma_alloc for shader groups failed");
    rc = rdna3_dma_alloc(&core, 4 << 20, &pipe_slot, &pipe_iova);
    if (rc) FAIL("dma_alloc for pipeline failed");
    rc = rdna3_dma_alloc(&core, 4096, &stack_slot, &stack_iova);
    if (rc) FAIL("dma_alloc for stack size failed");

    void* sg_opaque;
    rc = rdna3_dma_get(&core, sg_slot, &sg_opaque);
    if (rc) FAIL("dma_get for shader groups failed");
    memcpy(dc(NULL, sg_opaque), shader_groups, sizeof(shader_groups));

    rdna3_rt_pipeline_info_t pipe_info = {
        .max_recursion_depth = 2,
        .shader_group_count = 3,
        .flags = 0,
        .shader_groups_mc = sg_iova,
        .pipeline_mc = pipe_iova,
        .stack_size_mc = stack_iova,
    };

    rdna3_rt_pipeline_handle_t pipe_handle = 0;
    rc = rdna3_rt_pipeline_create(&core, &rt, &pipe_info, &pipe_handle);
    if (rc) FAIL("pipeline_create failed");
    if (pipe_handle == 0) FAIL("invalid pipeline handle");
    PASS();

    /* Test 14: RT Pipeline Get Stack Size */
    TEST("RT pipeline get stack size");
    uint32_t stack_size = 0;
    rc = rdna3_rt_pipeline_get_stack_size(&core, &rt, pipe_handle, &stack_size);
    if (rc) FAIL("pipeline_get_stack_size failed");
    PASS();

    /* Test 15: RT Pipeline Destroy */
    TEST("RT pipeline destroy");
    rc = rdna3_rt_pipeline_destroy(&core, &rt, pipe_handle);
    if (rc) FAIL("pipeline_destroy failed");
    PASS();

    /* Test 16: Mesh Pipeline Create */
    TEST("Mesh pipeline create");
    uint64_t mesh_task_iova = 0x20000000, mesh_mesh_iova = 0x20010000, mesh_pipe_iova = 0x20020000;
    rdna3_mesh_pipeline_info_t mesh_info = {
        .task_shader_mc = mesh_task_iova,
        .task_shader_size = 4096,
        .mesh_shader_mc = mesh_mesh_iova,
        .mesh_shader_size = 4096,
        .max_workgroup_size = 64,
        .max_output_vertices = 64,
        .max_output_primitives = 128,
        .local_size_x = 8, .local_size_y = 8, .local_size_z = 1,
        .pipeline_mc = mesh_pipe_iova,
    };
    rdna3_mesh_pipeline_handle_t mesh_handle = 0;
    rc = rdna3_mesh_pipeline_create(&core, &rt, &mesh_info, &mesh_handle);
    if (rc) FAIL("mesh_pipeline_create failed");
    if (mesh_handle == 0) FAIL("invalid mesh pipeline handle");
    PASS();

    /* Test 17: Mesh Pipeline Destroy */
    TEST("Mesh pipeline destroy");
    rc = rdna3_mesh_pipeline_destroy(&core, &rt, mesh_handle);
    if (rc) FAIL("mesh_pipeline_destroy failed");
    PASS();

    /* Test 18: Tile Pipeline Create */
    TEST("Tile pipeline create");
    uint64_t tile_shader_iova = 0x30000000, tile_pipe_iova = 0x30010000;
    rdna3_tile_pipeline_info_t tile_info = {
        .tile_shader_mc = tile_shader_iova,
        .tile_shader_size = 4096,
        .tile_width = 16,
        .tile_height = 16,
        .threadgroup_memory = 32 << 10,
        .pipeline_mc = tile_pipe_iova,
    };
    rdna3_tile_pipeline_handle_t tile_handle = 0;
    rc = rdna3_tile_pipeline_create(&core, &rt, &tile_info, &tile_handle);
    if (rc) FAIL("tile_pipeline_create failed");
    if (tile_handle == 0) FAIL("invalid tile pipeline handle");
    PASS();

    /* Test 19: Tile Pipeline Destroy */
    TEST("Tile pipeline destroy");
    rc = rdna3_tile_pipeline_destroy(&core, &rt, tile_handle);
    if (rc) FAIL("tile_pipeline_destroy failed");
    PASS();

    /* Test 20: RT Dispatch (Ray Tracing) */
    TEST("RT dispatch");
    /* Re-create pipeline for dispatch test */
    rc = rdna3_rt_pipeline_create(&core, &rt, &pipe_info, &pipe_handle);
    if (rc) FAIL("re-create pipeline failed");

    rdna3_rt_sbt_info_t sbt_info = {
        .raygen_mc = 0x40000000,
        .miss_mc = 0x40010000,
        .miss_count = 1,
        .hit_group_mc = 0x40020000,
        .hit_group_count = 1,
        .callable_mc = 0,
        .callable_count = 0,
    };
    uint64_t sbt_mc = 0;
    uint32_t sbt_stride = 0;
    sbt_info.miss_mc = UINT64_MAX;
    assert(rdna3_rt_sbt_create(&core, &rt, &pipe_info, &sbt_info, &sbt_mc, &sbt_stride) == RDNA3_E_NOENT);
    uint64_t records[] = {0x40010000, 0x40020000};
    memcpy(sg_opaque, records, sizeof(records));
    sbt_info.miss_mc = sg_iova;
    sbt_info.hit_group_mc = sg_iova + 8;
    rc = rdna3_rt_sbt_create(&core, &rt, &pipe_info, &sbt_info, &sbt_mc, &sbt_stride);
    if (rc) FAIL("sbt_create failed");

    rdna3_rt_dispatch_info_t dispatch_info = {
        .pipeline = pipe_handle,
        .width = 1920,
        .height = 1080,
        .depth = 1,
        .sbt_mc = sbt_mc,
        .sbt_stride = sbt_stride,
        .push_constants_mc = 0,
        .push_constants_size = 0,
    };
    rc = rdna3_rt_dispatch(&core, &rt, &dispatch_info);
    if (rc) FAIL("rt_dispatch failed");
    regs[rt.rt_base + RDNA3_RT_REG_STATUS_BUILD] = 0;
    assert(rdna3_rt_dispatch(&core, &rt, &dispatch_info) == RDNA3_E_TIMEDOUT);
    regs[rt.rt_base + RDNA3_RT_REG_STATUS_BUILD] = UINT32_MAX;
    assert(rdna3_rt_dispatch(&core, &rt, &dispatch_info) == RDNA3_E_NODEV);
    regs[rt.rt_base + RDNA3_RT_REG_STATUS_BUILD] = 1;
    PASS();

    /* Test 21: Mesh Dispatch */
    TEST("Mesh dispatch");
    /* Re-create mesh pipeline */
    rc = rdna3_mesh_pipeline_create(&core, &rt, &mesh_info, &mesh_handle);
    if (rc) FAIL("re-create mesh pipeline failed");

    rdna3_mesh_dispatch_info_t mesh_dispatch = {
        .pipeline = mesh_handle,
        .x = 32, .y = 16, .z = 1,
        .push_constants_mc = 0,
        .push_constants_size = 0,
    };
    rc = rdna3_mesh_dispatch(&core, &rt, &mesh_dispatch);
    if (rc) FAIL("mesh_dispatch failed");
    PASS();

    /* Test 22: Tile Dispatch */
    TEST("Tile dispatch");
    /* Re-create tile pipeline */
    rc = rdna3_tile_pipeline_create(&core, &rt, &tile_info, &tile_handle);
    if (rc) FAIL("re-create tile pipeline failed");

    rdna3_tile_dispatch_info_t tile_dispatch = {
        .pipeline = tile_handle,
        .x = 120, .y = 68,
        .push_constants_mc = 0,
        .push_constants_size = 0,
    };
    rc = rdna3_tile_dispatch(&core, &rt, &tile_dispatch);
    if (rc) FAIL("tile_dispatch failed");
    PASS();

    /* Test 23: RT Stop */
    TEST("RT stop");
    rc = rdna3_rt_stop(&core, &rt);
    if (rc) FAIL("rt_stop failed");
    PASS();

    /* Test 24: RT Fini */
    TEST("RT fini");
    rc = rdna3_rt_fini(&core, &rt);
    if (rc) FAIL("rt_fini failed");
    PASS();

    /* Test 25: Probe Failure Cases */
    TEST("RT probe invalid IP");
    rdna3_rt_device_t rt2 = {0};
    rdna3_core_t core2 = core;
    core2.ip_valid = 0;
    rc = rdna3_rt_probe(&core2, &rt2);
    if (rc != RDNA3_E_NOENT) FAIL("expected E_NOENT for missing RT IP");
    PASS();

    assert(!rdna3_gmc_fini(&core, &gmc));
    rdna3_core_shutdown(&core);
    assert(!live);
    printf("\n=== ALL RT/MESH/TILE TESTS PASSED ===\n");
    return 0;
}
