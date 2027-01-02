/* RDNA 3 Ray Tracing / Mesh / Tile Shaders implementation */
#include "rdna3_rt.h"
#include "rdna3_psp.h"
#include "rdna3_fw.h"
#include "rdna3_gmc.h"
#include "rdna3_ring.h"
#include <string.h>

/* RT IP block HWID */
#define RDNA3_HWID_RT    295  /* RT/IP block ID for RDNA 3 */

/* RT register offsets (from RT IP block base, dword indices) */
#define RDNA3_RT_REG_VCPU_CACHE_OFFSET         0x0000
#define RDNA3_RT_REG_VCPU_CLOCK_GATING         0x0002
#define RDNA3_RT_REG_VCPU_ENGINE_CLOCK_GATING  0x0004
#define RDNA3_RT_REG_VCPU_GFX_POWER_GATING     0x0006

#define RDNA3_RT_REG_CMD_BUILD_BVH             0x0100
#define RDNA3_RT_REG_CMD_COPY_BVH              0x0110
#define RDNA3_RT_REG_CMD_DISPATCH_RAYS         0x0120
#define RDNA3_RT_REG_CMD_DISPATCH_MESH         0x0130
#define RDNA3_RT_REG_CMD_DISPATCH_TILE         0x0140

#define RDNA3_RT_REG_STATUS_COPY               0x1010
#define RDNA3_RT_REG_STATUS_DISPATCH           0x1020

/* Clock gating */
#define RDNA3_RT_CLOCK_GATING_DYN      (1u << 0)
#define RDNA3_RT_CLOCK_GATING_STATIC   (1u << 1)
#define RDNA3_RT_CLOCK_GATING_CGC      (1u << 2)

/* RT command packet format (PM4-style but for RT engine) */
#define RT_CMD_HDR(cmd, size)  (((size) << 16) | (cmd))

/* RT command opcodes */
#define RT_CMD_BUILD_BVH        0x01
#define RT_CMD_COPY_BVH         0x02
#define RT_CMD_DISPATCH_RAYS    0x03
#define RT_CMD_DISPATCH_MESH    0x04
#define RT_CMD_DISPATCH_TILE    0x05
#define RT_CMD_BUILD_PIPELINE   0x06
#define RT_CMD_BUILD_MESH_PIPE  0x07
#define RT_CMD_BUILD_TILE_PIPE  0x08

/* Build BVH command packet */
#define RT_BUILD_BVH_SIZE       16  /* dwords */

struct rt_build_bvh_packet {
    uint32_t header;        /* RT_CMD_HDR(RT_CMD_BUILD_BVH, 15) */
    uint32_t as_type;       /* BLAS/TLAS */
    uint32_t flags;         /* Build flags */
    uint32_t geometry_count;
    uint32_t instance_count;
    uint64_t geometries_mc;
    uint64_t instances_mc;
    uint64_t scratch_mc;
    uint64_t dst_mc;
    uint64_t src_mc;
    uint64_t sizes_mc;
    uint32_t reserved[2];
};

/* Copy BVH command packet */
struct rt_copy_bvh_packet {
    uint32_t header;        /* RT_CMD_HDR(RT_CMD_COPY_BVH, 7) */
    uint32_t mode;          /* 0=copy, 1=compact */
    uint64_t src_mc;
    uint64_t dst_mc;
    uint64_t sizes_mc;
    uint32_t reserved[2];
};

/* Dispatch rays command packet */
struct rt_dispatch_rays_packet {
    uint32_t header;        /* RT_CMD_HDR(RT_CMD_DISPATCH_RAYS, 10) */
    uint64_t pipeline_mc;
    uint32_t width, height, depth;
    uint64_t sbt_mc;
    uint32_t sbt_stride;
    uint64_t push_constants_mc;
    uint32_t push_constants_size;
    uint32_t reserved[2];
};

/* Dispatch mesh command packet */
struct rt_dispatch_mesh_packet {
    uint32_t header;        /* RT_CMD_HDR(RT_CMD_DISPATCH_MESH, 7) */
    uint64_t pipeline_mc;
    uint32_t x, y, z;
    uint64_t push_constants_mc;
    uint32_t push_constants_size;
    uint32_t reserved[2];
};

/* Dispatch tile command packet */
struct rt_dispatch_tile_packet {
    uint32_t header;        /* RT_CMD_HDR(RT_CMD_DISPATCH_TILE, 6) */
    uint64_t pipeline_mc;
    uint32_t x, y;
    uint64_t push_constants_mc;
    uint32_t push_constants_size;
    uint32_t reserved[2];
};

/* Build pipeline command packet */
struct rt_build_pipeline_packet {
    uint32_t header;        /* RT_CMD_HDR(RT_CMD_BUILD_PIPELINE, 8) */
    uint64_t shader_groups_mc;
    uint32_t group_count;
    uint32_t max_recursion;
    uint32_t flags;
    uint64_t pipeline_mc;
    uint64_t stack_size_mc;
    uint32_t reserved[2];
};

/* ============================================================================
 * Internal Helpers
 * ============================================================================ */

static uint32_t rt_next_as_handle(rdna3_rt_device_t* rt) {
    uint32_t handle = rt->next_as_handle++;
    if (handle == 0) handle = rt->next_as_handle++;
    return handle;
}

static uint32_t rt_next_rt_pipeline(rdna3_rt_device_t* rt) {
    uint32_t handle = rt->next_rt_pipeline++;
    if (handle == 0) handle = rt->next_rt_pipeline++;
    return handle;
}

static uint32_t rt_next_mesh_pipeline(rdna3_rt_device_t* rt) {
    uint32_t handle = rt->next_mesh_pipeline++;
    if (handle == 0) handle = rt->next_mesh_pipeline++;
    return handle;
}

static uint32_t rt_next_tile_pipeline(rdna3_rt_device_t* rt) {
    uint32_t handle = rt->next_tile_pipeline++;
    if (handle == 0) handle = rt->next_tile_pipeline++;
    return handle;
}

static int rt_find_as_slot(rdna3_rt_device_t* rt, rdna3_rt_as_handle_t handle) {
    uint32_t idx = (uint32_t)(handle & 0xFFFFFFFFu);
    if (idx < 4096 && rt->as_handles[idx].used && rt->as_handles[idx].handle == handle)
        return (int)idx;
    for (uint32_t i = 0; i < 4096; i++) {
        if (rt->as_handles[i].used && rt->as_handles[i].handle == handle)
            return (int)i;
    }
    return -1;
}

static int rt_submit_packet(rdna3_core_t* c, rdna3_rt_device_t* rt,
                            const uint32_t* packet, uint32_t dwords) {
    if (!c || !rt || !packet || dwords == 0) return RDNA3_E_INVAL;
    if (rt->rt_ring_slot >= RDNA3_MAX_DMA) return RDNA3_E_NOTREADY;

    /* Get ring CPU pointer */
    void* opaque = NULL;
    int rc = rdna3_dma_get(c, rt->rt_ring_slot, &opaque);
    if (rc) return rc;
    uint8_t* ring_cpu = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!ring_cpu) return RDNA3_E_UNSUPP;

    /* Write packet to ring */
    uint32_t* ring = (uint32_t*)ring_cpu;
    uint64_t off = (uint64_t)rt->rt_doorbell * 4;
    if (c->doorbell_bar >= RDNA3_MAX_BARS || c->doorbell_bar == c->mmio_bar ||
        c->doorbell_bar == c->vram_bar || off > UINT32_MAX || (off & 7) ||
        off + 8 > c->doorbell_bar_size) return RDNA3_E_NOTREADY;
    if (rt->rt_ring_size > c->dma[rt->rt_ring_slot].size ||
        rt->rt_ring_size < 16 || rt->rt_ring_size % 4) return RDNA3_E_INVAL;
    uint32_t capacity = rt->rt_ring_size / 4 - 2;
    uint32_t wptr = __atomic_load_n(ring, __ATOMIC_RELAXED);
    uint32_t rptr = __atomic_load_n(ring + 1, __ATOMIC_ACQUIRE);
    if (wptr >= capacity || rptr >= capacity) return RDNA3_E_IO;
    if (dwords > (rptr + capacity - wptr - 1) % capacity) return RDNA3_E_BUSY;
    for (uint32_t i = 0; i < dwords; ++i)
        memcpy(&ring[2 + (wptr + i) % capacity], (const uint8_t*)packet + i * 4, 4);
    wptr = (wptr + dwords) % capacity;
    __atomic_store_n(ring, wptr, __ATOMIC_RELEASE);
    rc = rdna3_bar_write64(c, c->doorbell_bar, (uint32_t)off, wptr);
    if (rc) return rc;

    /* Wait for completion (poll status register) */
    for (uint32_t i = 0; i < 10000; i++) {
        uint32_t status = 0;
        rc = rdna3_rt_reg_read(c, rt, RDNA3_RT_REG_STATUS_BUILD, &status);
        if (rc) return rc;
        if (status == UINT32_MAX) return RDNA3_E_NODEV;
        if (status & 0x1) return RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }

    return RDNA3_E_TIMEDOUT;
}

/* ============================================================================
 * Probe / Init / Fini
 * ============================================================================ */

int rdna3_rt_probe(rdna3_core_t* c, rdna3_rt_device_t* rt) {
    const RDNA3IPEntry* ip = NULL;
    if (!c || !rt) return RDNA3_E_INVAL;
    memset(rt, 0, sizeof(*rt));
    rt->rt_ring_slot = rt->scratch_pool_slot = UINT32_MAX;

    int rc = rdna3_ip_find(c, RDNA3_HWID_RT, 0, &ip);
    if (rc) return rc;
    if (!ip->numBase) return RDNA3_E_DATA;

    rt->rt_base = ip->base[0];
    rt->rt_major = ip->major;
    rt->rt_minor = ip->minor;
    rt->rt_revision = ip->revision;
    rt->rt_version = ((uint32_t)ip->major << 16) | ((uint32_t)ip->minor << 8) | ip->revision;

    return RDNA3_OK;
}

int rdna3_rt_init(rdna3_core_t* c, rdna3_rt_device_t* rt, rdna3_gmc_t* gmc, uint32_t scratch_size) {
    if (!c || !rt || !gmc || !gmc->ready) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    uint32_t ring_size = 64 << 10;  /* 64 KB ring */
    uint32_t slot = 0;
    uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, ring_size, &slot, &iova);
    if (rc) return rc;

    void* opaque = NULL;
    rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) { rdna3_dma_free(c, slot); return rc; }
    uint8_t* cpu = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) { rdna3_dma_free(c, slot); return RDNA3_E_UNSUPP; }
    memset(cpu, 0, ring_size);
    ((uint32_t*)cpu)[0] = 0;  /* wptr = 0 */
    ((uint32_t*)cpu)[1] = 0;  /* rptr = 0 */

    if (rdna3_dma_pin(c, slot)) { rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }

    /* Map ring through GART */
    uint64_t gpu = 0;
    uint32_t npages = ring_size >> 12;
    rc = rdna3_gart_map_contiguous(c, gmc, iova, npages, &gpu);
    if (rc) { rdna3_dma_unpin(c, slot); rdna3_dma_free(c, slot); return rc; }

    rt->rt_ring_slot = slot;
    rt->gmc = gmc;
    rt->rt_ring_iova = iova;
    rt->rt_ring_gpu = gpu;
    rt->rt_ring_size = ring_size;
    rt->rt_doorbell = 0x200;  /* RT doorbell index */

    /* Allocate scratch pool */
    uint32_t scratch_slot = 0;
    uint64_t scratch_iova = 0;
    rc = rdna3_dma_alloc(c, scratch_size, &scratch_slot, &scratch_iova);
    if (rc) goto fail;
    rc = rdna3_dma_pin(c, scratch_slot);
    if (rc) { rdna3_dma_free(c, scratch_slot); goto fail; }
    rt->scratch_pool_slot = scratch_slot;
    rt->scratch_pool_size = scratch_size;
    rt->scratch_pool_mc = scratch_iova;  /* Will be GART mapped when needed */

    rt->next_as_handle = 1;
    rt->next_rt_pipeline = 1;
    rt->next_mesh_pipeline = 1;
    rt->next_tile_pipeline = 1;

    return RDNA3_OK;

fail:
    if (rt->rt_ring_slot < RDNA3_MAX_DMA) {
        int unmap = rdna3_gart_unmap(c, gmc, gpu, npages);
        if (unmap) return unmap;
        rdna3_dma_unpin(c, rt->rt_ring_slot);
        rdna3_dma_free(c, rt->rt_ring_slot);
        rt->rt_ring_slot = UINT32_MAX;
        rt->gmc = NULL;
    }
    return rc;
}

int rdna3_rt_start(rdna3_core_t* c, rdna3_rt_device_t* rt) {
    if (!c || !rt) return RDNA3_E_INVAL;
    if (!rt->gmc || rt->rt_ring_slot >= RDNA3_MAX_DMA) return RDNA3_E_NOTREADY;

    int rc;

    /* Enable clock gating */
    rc = rdna3_rt_reg_write(c, rt, RDNA3_RT_REG_VCPU_CLOCK_GATING,
                            RDNA3_RT_CLOCK_GATING_DYN | RDNA3_RT_CLOCK_GATING_STATIC | RDNA3_RT_CLOCK_GATING_CGC);
    if (rc) return rc;

    rc = rdna3_rt_reg_write(c, rt, RDNA3_RT_REG_VCPU_ENGINE_CLOCK_GATING, 0xFFFFFFFFu);
    if (rc) return rc;

    /* Ring doorbell init */
    rc = rdna3_rt_reg_write(c, rt, RDNA3_RT_REG_CMD_BUILD_BVH, rt->rt_doorbell);
    if (rc) return rc;

    return RDNA3_OK;
}

int rdna3_rt_stop(rdna3_core_t* c, rdna3_rt_device_t* rt) {
    if (!c || !rt) return RDNA3_E_INVAL;

    int rc = rdna3_rt_reg_write(c, rt, RDNA3_RT_REG_VCPU_CLOCK_GATING, 0);
    return rc ? rc : rdna3_rt_reg_write(c, rt, RDNA3_RT_REG_VCPU_ENGINE_CLOCK_GATING, 0);
}

int rdna3_rt_fini(rdna3_core_t* c, rdna3_rt_device_t* rt) {
    if (!c || !rt) return RDNA3_E_INVAL;

    if (!rt->gmc) return RDNA3_OK;
    int rc = rdna3_rt_stop(c, rt);
    if (rc) return rc;

    for (unsigned i = 0; i < RDNA3_MAX_DMA; ++i) {
        if (!rt->sbt[i].pages) continue;
        rc = rdna3_gart_unmap(c, rt->gmc, rt->sbt[i].gpu, rt->sbt[i].pages);
        if (rc) return rc;
        rdna3_dma_unpin(c, rt->sbt[i].slot);
        rdna3_dma_free(c, rt->sbt[i].slot);
        rt->sbt[i].pages = 0;
    }
    /* Destroy all AS handles */
    for (uint32_t i = 0; i < 4096; i++) {
        if (rt->as_handles[i].used) {
            /* In real impl, would free AS memory */
            rt->as_handles[i].used = 0;
        }
    }

    /* Destroy pipelines */
    memset(rt->rt_pipelines, 0, sizeof(rt->rt_pipelines));
    memset(rt->mesh_pipelines, 0, sizeof(rt->mesh_pipelines));
    memset(rt->tile_pipelines, 0, sizeof(rt->tile_pipelines));

    /* Free rings */
    if (rt->rt_ring_slot < RDNA3_MAX_DMA) {
        rc = rdna3_gart_unmap(c, rt->gmc, rt->rt_ring_gpu, rt->rt_ring_size >> 12);
        if (rc) return rc;
        rdna3_dma_unpin(c, rt->rt_ring_slot);
        rdna3_dma_free(c, rt->rt_ring_slot);
    }
    if (rt->scratch_pool_slot < RDNA3_MAX_DMA) {
        rdna3_dma_unpin(c, rt->scratch_pool_slot);
        rdna3_dma_free(c, rt->scratch_pool_slot);
    }

    memset(rt, 0, sizeof(*rt));
    return RDNA3_OK;
}

/* ============================================================================
 * Acceleration Structure Operations
 * ============================================================================ */

int rdna3_rt_get_as_build_sizes(rdna3_core_t* c, rdna3_rt_device_t* rt,
                                const rdna3_rt_build_info_t* info,
                                uint64_t* as_size, uint64_t* scratch_size,
                                uint64_t* update_scratch_size) {
    if (!c || !rt || !info || !as_size || !scratch_size) return RDNA3_E_INVAL;

    /* Mock implementation: return conservative estimates */
    *as_size = 1024 * 1024;  /* 1 MB base */
    *scratch_size = 4 * 1024 * 1024;  /* 4 MB scratch */
    if (update_scratch_size) *update_scratch_size = 2 * 1024 * 1024;  /* 2 MB for update */

    /* Add per-geometry/instance overhead */
    if (info->geometry_count) {
        *as_size += info->geometry_count * 64 * 1024;  /* 64 KB per geometry */
        *scratch_size += info->geometry_count * 256 * 1024;  /* 256 KB per geometry */
    }
    if (info->instance_count) {
        *as_size += info->instance_count * 256;  /* 256 bytes per instance */
        *scratch_size += info->instance_count * 1024;  /* 1 KB per instance */
    }

    return RDNA3_OK;
}

int rdna3_rt_build_blas(rdna3_core_t* c, rdna3_rt_device_t* rt,
                        const rdna3_rt_build_info_t* info,
                        rdna3_rt_as_handle_t* handle) {
    if (!c || !rt || !info || !handle) return RDNA3_E_INVAL;
    if (info->as_type != RDNA3_RT_AS_TYPE_BLAS) return RDNA3_E_INVAL;
    if (!info->geometries_mc || !info->geometry_count) return RDNA3_E_INVAL;
    if (!info->dst_mc || !info->scratch_mc) return RDNA3_E_INVAL;

    uint32_t as_handle = rt_next_as_handle(rt);
    uint32_t idx = as_handle & 0xFFFFFFFFu;
    if (idx >= 4096) return RDNA3_E_NOSPC;

    struct rt_build_bvh_packet pkt = {0};
    pkt.header = RT_CMD_HDR(RT_CMD_BUILD_BVH, RT_BUILD_BVH_SIZE - 1);
    pkt.as_type = RDNA3_RT_AS_TYPE_BLAS;
    pkt.flags = info->flags;
    pkt.geometry_count = info->geometry_count;
    pkt.instance_count = 0;
    pkt.geometries_mc = info->geometries_mc;
    pkt.instances_mc = 0;
    pkt.scratch_mc = info->scratch_mc;
    pkt.dst_mc = info->dst_mc;
    pkt.src_mc = 0;
    pkt.sizes_mc = info->sizes_mc ? info->sizes_mc : 0;

    int rc = rt_submit_packet(c, rt, (uint32_t*)&pkt, RT_BUILD_BVH_SIZE);
    if (rc) return rc;

    rt->as_handles[idx].handle = as_handle;
    rt->as_handles[idx].type = RDNA3_RT_AS_TYPE_BLAS;
    rt->as_handles[idx].mc_addr = info->dst_mc;
    rt->as_handles[idx].size = 0;  /* Would be filled by sizes_mc query */
    rt->as_handles[idx].used = 1;

    *handle = as_handle;
    return RDNA3_OK;
}

int rdna3_rt_build_tlas(rdna3_core_t* c, rdna3_rt_device_t* rt,
                        const rdna3_rt_build_info_t* info,
                        rdna3_rt_as_handle_t* handle) {
    if (!c || !rt || !info || !handle) return RDNA3_E_INVAL;
    if (info->as_type != RDNA3_RT_AS_TYPE_TLAS) return RDNA3_E_INVAL;
    if (!info->instances_mc || !info->instance_count) return RDNA3_E_INVAL;
    if (!info->dst_mc || !info->scratch_mc) return RDNA3_E_INVAL;

    uint32_t as_handle = rt_next_as_handle(rt);
    uint32_t idx = as_handle & 0xFFFFFFFFu;
    if (idx >= 4096) return RDNA3_E_NOSPC;

    struct rt_build_bvh_packet pkt = {0};
    pkt.header = RT_CMD_HDR(RT_CMD_BUILD_BVH, RT_BUILD_BVH_SIZE - 1);
    pkt.as_type = RDNA3_RT_AS_TYPE_TLAS;
    pkt.flags = info->flags;
    pkt.geometry_count = 0;
    pkt.instance_count = info->instance_count;
    pkt.geometries_mc = 0;
    pkt.instances_mc = info->instances_mc;
    pkt.scratch_mc = info->scratch_mc;
    pkt.dst_mc = info->dst_mc;
    pkt.src_mc = 0;
    pkt.sizes_mc = info->sizes_mc ? info->sizes_mc : 0;

    int rc = rt_submit_packet(c, rt, (uint32_t*)&pkt, RT_BUILD_BVH_SIZE);
    if (rc) return rc;

    rt->as_handles[idx].handle = as_handle;
    rt->as_handles[idx].type = RDNA3_RT_AS_TYPE_TLAS;
    rt->as_handles[idx].mc_addr = info->dst_mc;
    rt->as_handles[idx].size = 0;
    rt->as_handles[idx].used = 1;

    *handle = as_handle;
    return RDNA3_OK;
}

int rdna3_rt_update_as(rdna3_core_t* c, rdna3_rt_device_t* rt,
                       const rdna3_rt_build_info_t* info,
                       rdna3_rt_as_handle_t handle) {
    if (!c || !rt || !info || !handle) return RDNA3_E_INVAL;

    int idx = rt_find_as_slot(rt, handle);
    if (idx < 0) return RDNA3_E_NOENT;
    if (!(rt->as_handles[idx].type == RDNA3_RT_AS_TYPE_BLAS ||
          rt->as_handles[idx].type == RDNA3_RT_AS_TYPE_TLAS)) return RDNA3_E_INVAL;

    if (!(info->flags & RDNA3_RT_BUILD_FLAG_ALLOW_UPDATE)) return RDNA3_E_INVAL;
    if (!info->src_mc || info->src_mc != rt->as_handles[idx].mc_addr) return RDNA3_E_INVAL;

    struct rt_build_bvh_packet pkt = {0};
    pkt.header = RT_CMD_HDR(RT_CMD_BUILD_BVH, RT_BUILD_BVH_SIZE - 1);
    pkt.as_type = rt->as_handles[idx].type;
    pkt.flags = info->flags | RDNA3_RT_BUILD_FLAG_ALLOW_UPDATE;
    pkt.geometry_count = info->geometry_count;
    pkt.instance_count = info->instance_count;
    pkt.geometries_mc = info->geometries_mc;
    pkt.instances_mc = info->instances_mc;
    pkt.scratch_mc = info->scratch_mc;
    pkt.dst_mc = info->dst_mc ? info->dst_mc : rt->as_handles[idx].mc_addr;
    pkt.src_mc = info->src_mc;
    pkt.sizes_mc = info->sizes_mc ? info->sizes_mc : 0;

    int rc = rt_submit_packet(c, rt, (uint32_t*)&pkt, RT_BUILD_BVH_SIZE);
    if (rc) return rc;

    if (info->dst_mc) rt->as_handles[idx].mc_addr = info->dst_mc;
    return RDNA3_OK;
}

int rdna3_rt_copy_as(rdna3_core_t* c, rdna3_rt_device_t* rt,
                     rdna3_rt_as_handle_t src, rdna3_rt_as_handle_t dst,
                     uint32_t mode) {
    if (!c || !rt || !src || !dst) return RDNA3_E_INVAL;

    int src_idx = rt_find_as_slot(rt, src);
    int dst_idx = rt_find_as_slot(rt, dst);
    if (src_idx < 0 || dst_idx < 0) return RDNA3_E_NOENT;

    struct rt_copy_bvh_packet pkt = {0};
    pkt.header = RT_CMD_HDR(RT_CMD_COPY_BVH, 7);
    pkt.mode = mode;
    pkt.src_mc = rt->as_handles[src_idx].mc_addr;
    pkt.dst_mc = rt->as_handles[dst_idx].mc_addr;
    pkt.sizes_mc = 0;

    int rc = rt_submit_packet(c, rt, (uint32_t*)&pkt, 8);
    return rc;
}

int rdna3_rt_query_as_size(rdna3_core_t* c, rdna3_rt_device_t* rt,
                           rdna3_rt_as_handle_t handle,
                           uint64_t* size) {
    if (!c || !rt || !handle || !size) return RDNA3_E_INVAL;

    int idx = rt_find_as_slot(rt, handle);
    if (idx < 0) return RDNA3_E_NOENT;

    /* In real implementation, would read back from sizes_mc */
    *size = 1024 * 1024;  /* Mock size */
    return RDNA3_OK;
}

int rdna3_rt_destroy_as(rdna3_core_t* c, rdna3_rt_device_t* rt,
                        rdna3_rt_as_handle_t handle) {
    if (!c || !rt || !handle) return RDNA3_E_INVAL;

    int idx = rt_find_as_slot(rt, handle);
    if (idx < 0) return RDNA3_E_NOENT;

    /* In real impl, would free AS memory */
    rt->as_handles[idx].used = 0;
    return RDNA3_OK;
}

int rdna3_rt_get_as_address(rdna3_core_t* c, rdna3_rt_device_t* rt,
                            rdna3_rt_as_handle_t handle,
                            uint64_t* mc_addr) {
    if (!c || !rt || !handle || !mc_addr) return RDNA3_E_INVAL;

    int idx = rt_find_as_slot(rt, handle);
    if (idx < 0) return RDNA3_E_NOENT;

    *mc_addr = rt->as_handles[idx].mc_addr;
    return RDNA3_OK;
}

/* ============================================================================
 * Ray Tracing Pipeline Operations
 * ============================================================================ */

int rdna3_rt_pipeline_create(rdna3_core_t* c, rdna3_rt_device_t* rt,
                             const rdna3_rt_pipeline_info_t* info,
                             rdna3_rt_pipeline_handle_t* handle) {
    if (!c || !rt || !info || !handle) return RDNA3_E_INVAL;
    if (!info->shader_groups_mc || !info->shader_group_count) return RDNA3_E_INVAL;
    if (info->shader_group_count > RDNA3_RT_MAX_SHADER_GROUPS) return RDNA3_E_INVAL;

    uint32_t pipe_handle = rt_next_rt_pipeline(rt);
    uint32_t idx = pipe_handle & 0x3FF;  /* 1024 pipelines */

    struct rt_build_pipeline_packet pkt = {0};
    pkt.header = RT_CMD_HDR(RT_CMD_BUILD_PIPELINE, 8);
    pkt.shader_groups_mc = info->shader_groups_mc;
    pkt.group_count = info->shader_group_count;
    pkt.max_recursion = info->max_recursion_depth;
    pkt.flags = info->flags;
    pkt.pipeline_mc = info->pipeline_mc;
    pkt.stack_size_mc = info->stack_size_mc ? info->stack_size_mc : 0;

    int rc = rt_submit_packet(c, rt, (uint32_t*)&pkt, 12);
    if (rc) return rc;

    rt->rt_pipelines[idx].handle = pipe_handle;
    rt->rt_pipelines[idx].mc_addr = info->pipeline_mc;
    rt->rt_pipelines[idx].stack_size = 0;  /* Would be read from stack_size_mc */
    rt->rt_pipelines[idx].used = 1;

    *handle = pipe_handle;
    return RDNA3_OK;
}

int rdna3_rt_pipeline_destroy(rdna3_core_t* c, rdna3_rt_device_t* rt,
                              rdna3_rt_pipeline_handle_t handle) {
    if (!c || !rt || !handle) return RDNA3_E_INVAL;

    uint32_t idx = (uint32_t)(handle & 0x3FF);
    if (idx >= 1024 || !rt->rt_pipelines[idx].used || rt->rt_pipelines[idx].handle != handle)
        return RDNA3_E_NOENT;

    rt->rt_pipelines[idx].used = 0;
    return RDNA3_OK;
}

int rdna3_rt_pipeline_get_stack_size(rdna3_core_t* c, rdna3_rt_device_t* rt,
                                     rdna3_rt_pipeline_handle_t handle,
                                     uint32_t* stack_size) {
    if (!c || !rt || !handle || !stack_size) return RDNA3_E_INVAL;

    uint32_t idx = (uint32_t)(handle & 0x3FF);
    if (idx >= 1024 || !rt->rt_pipelines[idx].used || rt->rt_pipelines[idx].handle != handle)
        return RDNA3_E_NOENT;

    *stack_size = rt->rt_pipelines[idx].stack_size;
    return RDNA3_OK;
}

/* ============================================================================
 * Mesh Shader Pipeline Operations
 * ============================================================================ */

int rdna3_mesh_pipeline_create(rdna3_core_t* c, rdna3_rt_device_t* rt,
                               const rdna3_mesh_pipeline_info_t* info,
                               rdna3_mesh_pipeline_handle_t* handle) {
    if (!c || !rt || !info || !handle) return RDNA3_E_INVAL;
    if (!info->mesh_shader_mc || !info->mesh_shader_size) return RDNA3_E_INVAL;

    uint32_t pipe_handle = rt_next_mesh_pipeline(rt);
    uint32_t idx = pipe_handle & 0x3FF;

    /* Build pipeline packet (simplified) */
    struct {
        uint32_t header;
        uint64_t task_shader_mc;
        uint32_t task_shader_size;
        uint64_t mesh_shader_mc;
        uint32_t mesh_shader_size;
        uint32_t max_workgroup_size;
        uint32_t max_output_vertices;
        uint32_t max_output_primitives;
        uint32_t local_size_x, local_size_y, local_size_z;
        uint64_t pipeline_mc;
        uint32_t reserved[2];
    } pkt = {0};

    pkt.header = RT_CMD_HDR(RT_CMD_BUILD_MESH_PIPE, 14);
    pkt.task_shader_mc = info->task_shader_mc;
    pkt.task_shader_size = info->task_shader_size;
    pkt.mesh_shader_mc = info->mesh_shader_mc;
    pkt.mesh_shader_size = info->mesh_shader_size;
    pkt.max_workgroup_size = info->max_workgroup_size;
    pkt.max_output_vertices = info->max_output_vertices;
    pkt.max_output_primitives = info->max_output_primitives;
    pkt.local_size_x = info->local_size_x;
    pkt.local_size_y = info->local_size_y;
    pkt.local_size_z = info->local_size_z;
    pkt.pipeline_mc = info->pipeline_mc;

    int rc = rt_submit_packet(c, rt, (uint32_t*)&pkt, 18);
    if (rc) return rc;

    rt->mesh_pipelines[idx].handle = pipe_handle;
    rt->mesh_pipelines[idx].mc_addr = info->pipeline_mc;
    rt->mesh_pipelines[idx].used = 1;

    *handle = pipe_handle;
    return RDNA3_OK;
}

int rdna3_mesh_pipeline_destroy(rdna3_core_t* c, rdna3_rt_device_t* rt,
                                rdna3_mesh_pipeline_handle_t handle) {
    if (!c || !rt || !handle) return RDNA3_E_INVAL;

    uint32_t idx = (uint32_t)(handle & 0x3FF);
    if (idx >= 1024 || !rt->mesh_pipelines[idx].used || rt->mesh_pipelines[idx].handle != handle)
        return RDNA3_E_NOENT;

    rt->mesh_pipelines[idx].used = 0;
    return RDNA3_OK;
}

/* ============================================================================
 * Tile Shader Pipeline Operations
 * ============================================================================ */

int rdna3_tile_pipeline_create(rdna3_core_t* c, rdna3_rt_device_t* rt,
                               const rdna3_tile_pipeline_info_t* info,
                               rdna3_tile_pipeline_handle_t* handle) {
    if (!c || !rt || !info || !handle) return RDNA3_E_INVAL;
    if (!info->tile_shader_mc || !info->tile_shader_size) return RDNA3_E_INVAL;
    if (info->tile_width > RDNA3_TILE_MAX_WIDTH || info->tile_height > RDNA3_TILE_MAX_HEIGHT)
        return RDNA3_E_INVAL;

    uint32_t pipe_handle = rt_next_tile_pipeline(rt);
    uint32_t idx = pipe_handle & 0x3FF;

    struct {
        uint32_t header;
        uint64_t tile_shader_mc;
        uint32_t tile_shader_size;
        uint32_t tile_width, tile_height;
        uint32_t threadgroup_memory;
        uint64_t pipeline_mc;
        uint32_t reserved[2];
    } pkt = {0};

    pkt.header = RT_CMD_HDR(RT_CMD_BUILD_TILE_PIPE, 8);
    pkt.tile_shader_mc = info->tile_shader_mc;
    pkt.tile_shader_size = info->tile_shader_size;
    pkt.tile_width = info->tile_width;
    pkt.tile_height = info->tile_height;
    pkt.threadgroup_memory = info->threadgroup_memory;
    pkt.pipeline_mc = info->pipeline_mc;

    int rc = rt_submit_packet(c, rt, (uint32_t*)&pkt, 12);
    if (rc) return rc;

    rt->tile_pipelines[idx].handle = pipe_handle;
    rt->tile_pipelines[idx].mc_addr = info->pipeline_mc;
    rt->tile_pipelines[idx].used = 1;

    *handle = pipe_handle;
    return RDNA3_OK;
}

int rdna3_tile_pipeline_destroy(rdna3_core_t* c, rdna3_rt_device_t* rt,
                                rdna3_tile_pipeline_handle_t handle) {
    if (!c || !rt || !handle) return RDNA3_E_INVAL;

    uint32_t idx = (uint32_t)(handle & 0x3FF);
    if (idx >= 1024 || !rt->tile_pipelines[idx].used || rt->tile_pipelines[idx].handle != handle)
        return RDNA3_E_NOENT;

    rt->tile_pipelines[idx].used = 0;
    return RDNA3_OK;
}

/* ============================================================================
 * Dispatch Operations
 * ============================================================================ */

int rdna3_rt_dispatch(rdna3_core_t* c, rdna3_rt_device_t* rt,
                      const rdna3_rt_dispatch_info_t* info) {
    if (!c || !rt || !info) return RDNA3_E_INVAL;
    if (!info->pipeline || !info->sbt_mc) return RDNA3_E_INVAL;

    uint32_t idx = (uint32_t)(info->pipeline & 0x3FF);
    if (idx >= 1024 || !rt->rt_pipelines[idx].used)
        return RDNA3_E_NOENT;

    struct rt_dispatch_rays_packet pkt = {0};
    pkt.header = RT_CMD_HDR(RT_CMD_DISPATCH_RAYS, 10);
    pkt.pipeline_mc = rt->rt_pipelines[idx].mc_addr;
    pkt.width = info->width;
    pkt.height = info->height;
    pkt.depth = info->depth;
    pkt.sbt_mc = info->sbt_mc;
    pkt.sbt_stride = info->sbt_stride;
    pkt.push_constants_mc = info->push_constants_mc;
    pkt.push_constants_size = info->push_constants_size;

    return rt_submit_packet(c, rt, (uint32_t*)&pkt, 14);
}

int rdna3_mesh_dispatch(rdna3_core_t* c, rdna3_rt_device_t* rt,
                        const rdna3_mesh_dispatch_info_t* info) {
    if (!c || !rt || !info) return RDNA3_E_INVAL;
    if (!info->pipeline) return RDNA3_E_INVAL;

    uint32_t idx = (uint32_t)(info->pipeline & 0x3FF);
    if (idx >= 1024 || !rt->mesh_pipelines[idx].used)
        return RDNA3_E_NOENT;

    struct rt_dispatch_mesh_packet pkt = {0};
    pkt.header = RT_CMD_HDR(RT_CMD_DISPATCH_MESH, 7);
    pkt.pipeline_mc = rt->mesh_pipelines[idx].mc_addr;
    pkt.x = info->x;
    pkt.y = info->y;
    pkt.z = info->z;
    pkt.push_constants_mc = info->push_constants_mc;
    pkt.push_constants_size = info->push_constants_size;

    return rt_submit_packet(c, rt, (uint32_t*)&pkt, 11);
}

int rdna3_tile_dispatch(rdna3_core_t* c, rdna3_rt_device_t* rt,
                        const rdna3_tile_dispatch_info_t* info) {
    if (!c || !rt || !info) return RDNA3_E_INVAL;
    if (!info->pipeline) return RDNA3_E_INVAL;

    uint32_t idx = (uint32_t)(info->pipeline & 0x3FF);
    if (idx >= 1024 || !rt->tile_pipelines[idx].used)
        return RDNA3_E_NOENT;

    struct rt_dispatch_tile_packet pkt = {0};
    pkt.header = RT_CMD_HDR(RT_CMD_DISPATCH_TILE, 6);
    pkt.pipeline_mc = rt->tile_pipelines[idx].mc_addr;
    pkt.x = info->x;
    pkt.y = info->y;
    pkt.push_constants_mc = info->push_constants_mc;
    pkt.push_constants_size = info->push_constants_size;

    return rt_submit_packet(c, rt, (uint32_t*)&pkt, 10);
}

/* ============================================================================
 * SBT Creation Helper
 * ============================================================================ */

int rdna3_rt_sbt_create(rdna3_core_t* c, rdna3_rt_device_t* rt,
                        const rdna3_rt_pipeline_info_t* pipeline_info,
                        const rdna3_rt_sbt_info_t* sbt_info,
                        uint64_t* sbt_mc, uint32_t* sbt_stride) {
    if (!c || !rt || !pipeline_info || !sbt_info || !sbt_mc || !sbt_stride)
        return RDNA3_E_INVAL;

    if (!rt->gmc || !c->hal.dma_cpu) return RDNA3_E_NOTREADY;
    const uint64_t addresses[] = {sbt_info->miss_mc, sbt_info->hit_group_mc, sbt_info->callable_mc};
    const uint32_t counts[] = {sbt_info->miss_count, sbt_info->hit_group_count, sbt_info->callable_count};
    const uint8_t* sources[3] = {0};
    uint64_t total_records = 1;
    for (unsigned j = 0; j < 3; ++j) {
        if (!counts[j]) continue;
        total_records += counts[j];
        for (unsigned i = 0; i < RDNA3_MAX_DMA; ++i) {
            const rdna3_dma_slot_t* d = &c->dma[i];
            if (!d->used || addresses[j] < d->iova) continue;
            uint64_t off = addresses[j] - d->iova;
            if (off > d->size || counts[j] > (d->size - off) / 8) continue;
            const uint8_t* bytes = c->hal.dma_cpu(c->hal.ctx, d->opaque);
            if (!bytes) return RDNA3_E_IO;
            sources[j] = bytes + off;
            break;
        }
        if (!sources[j]) return RDNA3_E_NOENT;
    }
    /* Calculate SBT size and stride */
    uint32_t record_size = RDNA3_RT_SBT_RECORD_SIZE;
    uint32_t stride = (record_size + 255) & ~255;  /* 256-byte aligned */
    uint64_t total_size = (total_records * stride + 4095u) & ~4095ull;
    if (total_size / 4096 > rt->gmc->gart_pages) return RDNA3_E_NOSPC;

    /* Allocate SBT buffer */
    uint32_t slot = 0;
    uint64_t iova = 0;
    int rc = rdna3_dma_alloc(c, total_size, &slot, &iova);
    if (rc) return rc;

    void* opaque = NULL;
    rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) { rdna3_dma_free(c, slot); return rc; }
    uint8_t* cpu = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) { rdna3_dma_free(c, slot); return RDNA3_E_UNSUPP; }
    memset(cpu, 0, total_size);

    if (rdna3_dma_pin(c, slot)) { rdna3_dma_free(c, slot); return RDNA3_E_NOSPC; }

    /* Map through GART */
    uint64_t gpu = 0;
    uint32_t npages = (total_size + 4095) >> 12;
    rc = rdna3_gart_map_contiguous(c, rt->gmc, iova, npages, &gpu);
    if (rc) { rdna3_dma_unpin(c, slot); rdna3_dma_free(c, slot); return rc; }

    /* Build SBT records */
    uint8_t* ptr = cpu;
    /* Raygen */
    memcpy(ptr, &sbt_info->raygen_mc, 8);
    ptr += stride;
    for (unsigned j = 0; j < 3; ++j)
        for (uint32_t i = 0; i < counts[j]; ++i, ptr += stride)
            memcpy(ptr, sources[j] + (uint64_t)i * 8, 8);
    rt->sbt[slot].gpu = gpu;
    rt->sbt[slot].slot = slot;
    rt->sbt[slot].pages = npages;
    *sbt_stride = stride;
    *sbt_mc = gpu;
    return RDNA3_OK;
}
