/* Kernel half of the RADV Darwin backend: the "N48N" user-client ABI
 * (navi48_native_abi.h, from Cobalt64, MIT) on top of this project's GMC/GPUVM.
 *
 * Plain C, no DriverKit: the dext forwards ExternalMethod here, and the host tests
 * drive it through Mesa's own marshaller (ac_darwin_kext.c).
 *
 * Implemented v1.0 selectors: Hello, QueryInfo, BoCreate, BoFree, GemVa (map/unmap),
 * Ctx, Submit, WaitSeq. ReadRegs (2) and every selector 9..26 (scanout, DAL/mode,
 * host-memory import, instance-2 scanout) answer Unsupported before touching the
 * hardware. ABI minor 0 is reported, so Mesa keeps scanout (minor >= 1) and
 * host-memory import (minor >= 9) disabled; navi48_native_abi.h contains the full
 * ABI 1.11 contract, not the set this server implements.
 *
 * Every BO lives in system memory (there is no physical VRAM allocator or BAR0 CPU
 * mapping of BOs); VRAM requests are served from it. QueryInfo reports 384 MiB for each
 * heap (combined allocation cap 768 MiB, per-BO cap 256 MiB). There is no sparse/PRT,
 * compute queue or host import support.
 *
 * One client. Not thread safe: the caller serialises all calls. */
#ifndef RDNA3_N48N_H
#define RDNA3_N48N_H

#include <stddef.h>
#include <stdint.h>
#include "navi48_native_abi.h"
#include "rdna3_gmc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* IOReturn values, numeric so this file needs no IOKit. */
#define RDNA3_KR_SUCCESS          0x00000000u
#define RDNA3_KR_NO_MEMORY        0xe00002bdu
#define RDNA3_KR_NO_RESOURCES     0xe00002beu
#define RDNA3_KR_BAD_ARGUMENT     0xe00002c2u
#define RDNA3_KR_UNSUPPORTED      0xe00002c7u
#define RDNA3_KR_BUSY             0xe00002d5u
#define RDNA3_KR_TIMEOUT          0xe00002d6u
#define RDNA3_KR_NOT_READY        0xe00002d8u
#define RDNA3_KR_ABORTED          0xe00002ebu
#define RDNA3_KR_NOT_FOUND        0xe00002f0u

#define RDNA3_N48N_ABI_MINOR      1u  /* v1.0 + ReadRegs + multi-queue submit + strict selector validation */
#define RDNA3_N48N_MAX_MAPS       8192u
#define RDNA3_N48N_HEAP_CAP       (384ull << 20)  /* two heaps; together within RDNA3_VM_MAX_TABLES */
#define RDNA3_N48N_MAX_BO         (256ull << 20)
#define RDNA3_N48N_FENCE_BO_MAX   (64ull << 10)
#define RDNA3_N48N_IB_MAX_DW      0xFFFFFu
/* per IB: max INDIRECT_BUFFER (4 GFX) / SDMA IB (5); at most two fences (8 GFX / 5 SDMA) */
#define RDNA3_N48N_PM4_MAX        (N48N_MAX_IBS * 8u + 2u * 8u)

/* The GFX ring of VMID 0. emit() appends ndw dwords and rings the doorbell, all or
 * nothing; non-zero means no room. NULL = no working command processor: Submit
 * answers NotReady. */
typedef struct {
    void* ctx;
    int (*emit)(void* ctx, const uint32_t* dw, uint32_t ndw);
} rdna3_n48n_ring_t;

typedef struct {
    uint32_t ip_type;
    uint32_t ip_instance;
    uint32_t ring;
    uint32_t _pad;
    rdna3_n48n_ring_t q;
} rdna3_n48n_queue_t;

#define RDNA3_N48N_MAX_QUEUES 16u

typedef struct {
    void*    opaque;          /* hal dma handle for GTT; NULL for VRAM or free */
    uint64_t iova, size;
    uint64_t* cpu;
    uint64_t gart;            /* non-zero once used as a user fence */
    uint32_t domain;          /* placed: N48N_GEM_DOMAIN_VRAM or _GTT */
    uint32_t uncached;
    uint64_t vram_offset;     /* valid when domain == VRAM */
    uint8_t  is_vram;
} rdna3_n48n_bo_t;

typedef struct {
    uint64_t va;              /* masked to 48 bits */
    uint64_t size;
    uint32_t handle;          /* 0 = slot free */
} rdna3_n48n_map_t;

typedef struct {
    rdna3_core_t*     core;
    rdna3_gmc_t*      gmc;
    rdna3_n48n_ring_t ring;          /* legacy GFX/0/0 */
    rdna3_n48n_queue_t queues[RDNA3_N48N_MAX_QUEUES];
    uint32_t          num_queues;
    uint32_t          vmid;           /* 0 = not open */
    uint32_t          hello;
    uint32_t          gb_addr_config;
    uint32_t          lost;           /* latched: a flush or submit failed */
    uint64_t          ctx_used;       /* bit n = context id n + 1 */
    uint64_t          seq;            /* last emitted */
    rdna3_table_t     fence;          /* one page the CP writes the sequence into */
    uint64_t          fence_gart;
    uint64_t          used_vram, used_gtt;
    rdna3_n48n_bo_t   bo[N48N_MAX_BOS];
    rdna3_n48n_map_t  map[RDNA3_N48N_MAX_MAPS];
} rdna3_n48n_t;

/* `s` must be zeroed. Needs a ready GMC. ring may be NULL. Takes one VMID. */
int rdna3_n48n_open(rdna3_n48n_t* s, rdna3_core_t* c, rdna3_gmc_t* g, const rdna3_n48n_ring_t* ring);
/* Register/replace a queue emitter for (ip_type, ip_instance, ring). May be called after open. */
int rdna3_n48n_set_queue(rdna3_n48n_t* s, uint32_t ip_type, uint32_t ip_instance, uint32_t ring_id,
                         const rdna3_n48n_ring_t* q);

/* Frees everything. If the GPU is still busy after 2 s, or a TLB flush fails, the
 * memory it may still reach is deliberately leaked and an error returned. */
int rdna3_n48n_close(rdna3_n48n_t* s);

/* Same shape as IOConnectCallMethod; returns an IOReturn. *nsout / *stoutsz are
 * capacities on entry and produced sizes on return. */
uint32_t rdna3_n48n_call(rdna3_n48n_t* s, uint32_t sel,
                         const uint64_t* sin, uint32_t nsin, const void* stin, size_t stinsz,
                         uint64_t* sout, uint32_t* nsout, void* stout, size_t* stoutsz);

/* The BO behind a CPU mapping request (memory type = handle), or NULL. */
const rdna3_n48n_bo_t* rdna3_n48n_bo(const rdna3_n48n_t* s, uint64_t handle);

#ifdef __cplusplus
}
#endif
#endif

