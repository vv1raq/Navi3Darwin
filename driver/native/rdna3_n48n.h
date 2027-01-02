/* Kernel half of the RADV Darwin backend: the "N48N" user-client ABI
 * (navi48_native_abi.h, from Cobalt64, MIT) on top of this project's GMC/GPUVM.
 *
 * Plain C, no DriverKit: the dext forwards ExternalMethod here, and the host tests
 * drive it through Mesa's own marshaller (ac_darwin_kext.c).
 *
 * Implemented selectors: Hello, QueryInfo, ReadRegs, BoCreate, BoFree, BoImportHost,
 * GemVa (map/unmap, incl. PRT/sparse flag), Ctx, Submit, WaitSeq, scanout/WSI
 * (Query/Acquire/Register/Present/Status/Release) with software-tracked state and
 * optional DCN hook points (bind_dcn_sm for real DCN page-flip/restore), and ScanoutX
 * instance-2 selectors (22..26) as software-tracked state gated by RDNA3_N48N_CAP_SCANX
 * with optional DCN hook points.
 * Host import requires an importer callback (platform wires IOMemoryDescriptor;
 * tests provide a mock) and validates alignment, ownership/lifecycle and per-client
 * caps (including scattered/non-contiguous page lists). Imported pages are pinned by
 * importer and unpinned on BoFree/close (or leaked on unsafe busy-timeout close).
 *
 * DAL/mode-trial/metal-nub selectors (15..20) are explicitly restricted in this
 * portable core (no HW validation, no DAL/SMU/DCN clock programming): they validate
 * shape/args and return stable ABI-shaped DENIED/NOT_READY/NOT_FOUND/UNSUPPORTED
 * results. Platform/kext code may replace these with real implementations.
 *
 * Submit supports mixed-queue IB batches routed by (ip_type, ip_instance, ring) and
 * emits in-order segments. GFX/COMPUTE use PM4 INDIRECT_BUFFER; SDMA uses SDMA v6
 * INDIRECT_BUFFER/FENCE packets. VCN (DEC/ENC/JPEG) uses an explicit portable wrapper
 * packet emitted to a registered VCN queue; fenced VCN submits return UNSUPPORTED
 * (no CPU fence fallback). Cross-queue fence ordering is not guaranteed by portable core.
 *
 * VRAM BOs use the GMC VRAM allocator when available; otherwise/system BOs use DMA.
 * Imported BOs are SYSTEM pages pinned by the importer and mapped per-page.
 *
 * Threading: caller may provide mtx; when set, call/close/set_queue serialize
 * internally. When NULL, caller must serialize (legacy behavior). */
#ifndef RDNA3_N48N_H
#define RDNA3_N48N_H

#include <stddef.h>
#include <stdint.h>
#include "navi48_native_abi.h"
#include "rdna3_gmc.h"
#include "rdna3_dcn.h"
#include "rdna3_mes.h"

/* Forward declarations for VCN and RT types */
typedef struct rdna3_vcn rdna3_vcn_t;
typedef struct rdna3_rt_device rdna3_rt_device_t;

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
#define RDNA3_KR_NOT_PRIVILEGED   0xe00002c1u

#define RDNA3_N48N_ABI_MINOR      11u  /* portable core: ReadRegs, queues, strict validation, PRT/sparse, host import, scanout+scanoutX software state, shaped DAL/mode/nub restrictions */
#define RDNA3_N48N_MAX_MAPS       8192u
#define RDNA3_N48N_HEAP_CAP       (384ull << 20)  /* two heaps; together within RDNA3_VM_MAX_TABLES */
#define RDNA3_N48N_MAX_BO         (256ull << 20)
#define RDNA3_N48N_FENCE_BO_MAX   (64ull << 10)
#define RDNA3_N48N_IB_MAX_DW      0xFFFFFu
/* per IB: max GFX INDIRECT_BUFFER (4 DW) or SDMA INDIRECT (6 DW) + up to 7 NOP pad DWs;
 * fences: up to two 64-bit fences (8 DW each for GFX or SDMA) + up to 7 NOP pad DWs. */
#define RDNA3_N48N_PM4_MAX        (N48N_MAX_IBS * 16u + 4u * 8u + 16u)
#define RDNA3_N48N_IMPORT_MAX_BO  N48N_IMPORT_MAX_BO
#define RDNA3_N48N_IMPORT_CAP     N48N_IMPORT_CAP

/* Client roles (portable model). Privileged/kernel-equivalent clients may access
 * debug/scanout/control selectors. APP clients are restricted to a safe subset
 * (Hello/QueryInfo/BoCreate/BoFree/GemVa/Ctx/Submit/WaitSeq/BoImportHost). */
#define RDNA3_N48N_ROLE_PRIV      0u
#define RDNA3_N48N_ROLE_APP       1u

/* Optional serialization callbacks. NULL = caller serializes externally. */
typedef struct {
    void* ctx;
    void (*lock)(void* ctx);
    void (*unlock)(void* ctx);
} rdna3_n48n_lock_t;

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

/* Optional host-memory importer for BO_IMPORT_HOST. The portable core does not know
 * about IOMemoryDescriptor; the platform/kext shim or tests provide this. */
typedef struct {
    void* ctx;
    /* Pin caller-owned host pages and return one bus/iova per 4KB page. */
    int (*pin)(void* ctx, uint64_t host_va, uint64_t size, uint64_t* page_iovas, uint32_t npages);
    /* Release previously pinned pages. */
    void (*unpin)(void* ctx, uint64_t host_va, uint64_t size, const uint64_t* page_iovas, uint32_t npages);
} rdna3_n48n_importer_t;

typedef struct {
    void*    opaque;          /* hal dma handle for GTT; NULL for VRAM/import or free */
    uint64_t iova, size;
    uint64_t* cpu;
    uint64_t gart;            /* non-zero once used as a user fence */
    uint32_t domain;          /* placed: N48N_GEM_DOMAIN_VRAM, _GTT, or imported */
    uint32_t uncached;
    uint64_t vram_offset;     /* valid when domain == VRAM */
    uint8_t  is_vram;
    uint8_t  is_import;       /* caller-owned host memory pinned via importer */
    uint64_t host_va;
    rdna3_table_t import_tbl; /* holds npages page IOVAs (uint64_t[npages]) */
    uint32_t import_npages;
} rdna3_n48n_bo_t;

typedef struct {
    uint64_t va;              /* masked to 48 bits */
    uint64_t size;
    uint32_t handle;          /* 0 = slot free */
} rdna3_n48n_map_t;

typedef struct {
    uint32_t acquired;
    uint32_t front_slot;
    uint32_t pending_slot;
    uint32_t mode_valid;
    uint32_t w, h, pitch_px, refresh_mhz;
    uint64_t console_mc;
    uint64_t plane_mc;
    uint64_t presents;
    uint64_t latched;
    uint64_t replaced;
    uint64_t repeats;
    uint64_t vupdates;
    uint64_t last_latch_frame;
    uint64_t frame_base;
    uint32_t slot_used[N48N_SCAN_MAX_SLOTS];
    uint64_t slot_mc[N48N_SCAN_MAX_SLOTS];
    uint64_t slot_bo[N48N_SCAN_MAX_SLOTS];
    uint64_t slot_off[N48N_SCAN_MAX_SLOTS];
    uint32_t slot_pitch[N48N_SCAN_MAX_SLOTS];
    uint32_t slot_flags[N48N_SCAN_MAX_SLOTS];
    uint32_t slot_presents[N48N_SCAN_MAX_SLOTS];
    uint32_t slot_latches[N48N_SCAN_MAX_SLOTS];
    /* Optional real DCN binding (item 5): when set, present/acquire/release
     * program DCN hardware in addition to tracking software state. */
    rdna3_core_t* dcn_core;
    void*         dcn_sm;      /* rdna3_dcn_state_t*, opaque to avoid header cycle */
    uint32_t      dcn_pipe;
    uint32_t      dcn_bound;
    uint32_t      dcn_wait_vblank; /* 1 = wait for flip/vblank on present */
} rdna3_n48n_scan_t;

/* Scanout instance 2 (M6 / ScanoutX, selectors 22..26). Software-tracked state;
 * real DCN programming is platform-specific and can be wired similarly to scan. */
typedef struct {
    uint32_t acquired;
    uint32_t front_slot;
    uint32_t pending_slot;
    uint32_t mode_valid;
    uint32_t w, h, pitch_px, refresh_mhz;
    uint64_t console_mc;
    uint64_t plane_mc;
    uint64_t presents;
    uint64_t latched;
    uint64_t replaced;
    uint64_t repeats;
    uint64_t vupdates;
    uint64_t restores;
    uint64_t restore_failures;
    uint64_t write_refusals;
    uint64_t write_failures;
    uint64_t last_latch_frame;
    uint64_t frame_base;
    uint32_t slot_used[N48N_SCAN_MAX_SLOTS];
    uint64_t slot_mc[N48N_SCAN_MAX_SLOTS];
    uint64_t slot_bo[N48N_SCAN_MAX_SLOTS];
    uint64_t slot_off[N48N_SCAN_MAX_SLOTS];
    uint32_t slot_pitch[N48N_SCAN_MAX_SLOTS];
    uint32_t slot_flags[N48N_SCAN_MAX_SLOTS];
    uint32_t slot_presents[N48N_SCAN_MAX_SLOTS];
    uint32_t slot_latches[N48N_SCAN_MAX_SLOTS];
    /* Optional real DCN binding (state machine). */
    rdna3_core_t* dcn_core;
    void*         dcn_sm;      /* rdna3_dcn_state_t* */
    uint32_t      dcn_pipe;
    uint32_t      dcn_bound;
    uint32_t      dcn_wait_vblank;
} rdna3_n48n_scanx_t;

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
    /* Scratch owned by this session, serialized by rdna3_n48n_call. */
    uint32_t          submit_pm4[RDNA3_N48N_PM4_MAX];
    uint64_t          used_vram, used_gtt, used_import;
    rdna3_n48n_importer_t importer;  /* optional, for BO_IMPORT_HOST */
    rdna3_n48n_lock_t  mtx;           /* optional internal serializer */
    rdna3_n48n_scan_t scan;          /* scanout/WSI state (software-tracked) */
    rdna3_n48n_scanx_t scanx;        /* scanout instance 2 state (software-tracked) */
    uint32_t          role;          /* RDNA3_N48N_ROLE_* */
    uint32_t          caps;          /* RDNA3_N48N_CAP_* */
    uint32_t          metal_nub_published;
    uint32_t          metal_nub_id;
    uint32_t          mode_busy;
    uint32_t          mode_latched;
    uint32_t          m6_table_gen;
    rdna3_mes_t*      mes;            /* optional MES scheduler */
    uint64_t          mes_owner;      /* ownership tag for MES queues (0 => use vmid) */
    rdna3_vcn_t*      vcn;            /* optional VCN encode/decode */
    rdna3_rt_device_t* rt;            /* optional RT/Mesh/Tile */
    rdna3_n48n_bo_t   bo[N48N_MAX_BOS];
    rdna3_n48n_map_t  maps[RDNA3_N48N_MAX_MAPS];
} rdna3_n48n_t;

/* Capability bits for portable-core feature gating. */
#define RDNA3_N48N_CAP_SCANX      (1u << 0)  /* allow selectors 22..26 (software model) */
#define RDNA3_N48N_CAP_MODE       (1u << 1)  /* platform provides real mode/DAL handling (not set in portable core) */
#define RDNA3_N48N_CAP_METAL_NUB  (1u << 2)  /* allow metal nub publish/withdraw software state */
#define RDNA3_N48N_CAP_VCN        (1u << 3)  /* allow VCN encode/decode (requires VCN driver) */
#define RDNA3_N48N_CAP_RT         (1u << 4)  /* allow Ray Tracing (requires RT driver) */
#define RDNA3_N48N_CAP_MESH       (1u << 5)  /* allow Mesh Shaders (requires RT driver) */
#define RDNA3_N48N_CAP_TILE       (1u << 6)  /* allow Tile Shaders (requires RT driver) */

/* `s` must be zeroed. Needs a ready GMC. ring may be NULL. Takes one VMID. */
int rdna3_n48n_open(rdna3_n48n_t* s, rdna3_core_t* c, rdna3_gmc_t* g, const rdna3_n48n_ring_t* ring);
/* Optional: install internal serializer before concurrent use. */
void rdna3_n48n_set_lock(rdna3_n48n_t* s, const rdna3_n48n_lock_t* mtx);
/* Register/replace a queue emitter for (ip_type, ip_instance, ring). May be called after open. */
int rdna3_n48n_set_queue(rdna3_n48n_t* s, uint32_t ip_type, uint32_t ip_instance, uint32_t ring_id,
                         const rdna3_n48n_ring_t* q);

/* Bind optional MES scheduler for queue lifecycle (create/map/unmap/destroy/suspend/resume).
 * owner_tag identifies this client/process for ownership enforcement; 0 uses VMID-derived tag. */
void rdna3_n48n_bind_mes(rdna3_n48n_t* s, rdna3_mes_t* mes, uint64_t owner_tag);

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

/* Configure software-reported scanout mode (for WSI/scanout path). When not set,
 * Query reports no lit/geom_ok mode and Acquire fails with NOT_READY. */
void rdna3_n48n_scanout_set_mode(rdna3_n48n_t* s, uint32_t w, uint32_t h, uint32_t pitch_px,
                                 uint32_t refresh_mhz, uint64_t console_mc);

/* Bind scanout to a real DCN pipe. When bound, Acquire validates pipe state,
 * Present programs a DCN page flip, Release restores console_mc. Pass core=NULL
 * to unbind. Must be called while serialized (same rules as other calls). */
void rdna3_n48n_scanout_bind_dcn(rdna3_n48n_t* s, rdna3_core_t* core, uint32_t pipe, uint32_t wait_vblank);

/* Bind scanout to a real DCN pipe + software state machine. Present uses
 * rdna3_dcn_atomic_flip_sm() (tearing protection/timeout/recovery) and
 * acquire/release update DCN state. Pass core/st=NULL to unbind. */
void rdna3_n48n_scanout_bind_dcn_sm(rdna3_n48n_t* s, rdna3_core_t* core, rdna3_dcn_state_t* st,
                                    uint32_t pipe, uint32_t wait_vblank);
void rdna3_n48n_scanoutx_bind_dcn_sm(rdna3_n48n_t* s, rdna3_core_t* core, rdna3_dcn_state_t* st,
                                     uint32_t pipe, uint32_t wait_vblank);
/* Configure scanout instance 2 mode (software-tracked). */
void rdna3_n48n_scanoutx_set_mode(rdna3_n48n_t* s, uint32_t w, uint32_t h, uint32_t pitch_px,
                                  uint32_t refresh_mhz, uint64_t console_mc);

/* Configure scanout instance 2 (ScanoutX / selectors 22..26). */
void rdna3_n48n_scanoutx_set_mode(rdna3_n48n_t* s, uint32_t w, uint32_t h, uint32_t pitch_px,
                                  uint32_t refresh_mhz, uint64_t console_mc);
/* Set client role (RDNA3_N48N_ROLE_*). */
void rdna3_n48n_set_role(rdna3_n48n_t* s, uint32_t role);
/* Enable/disable portable capability bits (RDNA3_N48N_CAP_*). */
void rdna3_n48n_set_caps(rdna3_n48n_t* s, uint32_t caps);


#ifdef __cplusplus
}
#endif
#endif

