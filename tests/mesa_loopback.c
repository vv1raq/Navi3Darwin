/* Mesa's ac_darwin_kext.c (the code RADV runs on macOS) against rdna3_n48n.c, with the
 * IOKit transport replaced by a function call. No GPU: see n48n_mock.h. */
#include <errno.h>
#include "ac_darwin_kext.h"
#include "n48n_mock.h"

int acd_mock_open(struct acd_kext** o) { (void)o; return -ENODEV; }
int acd_kext_open_iokit(struct acd_kext** o) { (void)o; return -ENODEV; }

static int lb_call(void* x, uint32_t sel, const uint64_t* sin, uint32_t nsin, const void* stin, size_t stsz,
                   uint64_t* sout, uint32_t* nsout, void* stout, size_t* stoutsz)
{
    (void)x;
    return (int)rdna3_n48n_call(&srv, sel, sin, nsin, stin, stsz, sout, nsout, stout, stoutsz);
}
static int lb_map(void* x, uint32_t h, void** addr, size_t* size)
{
    (void)x;
    const rdna3_n48n_bo_t* b = rdna3_n48n_bo(&srv, h);
    if (!b) return (int)RDNA3_KR_NOT_FOUND;
    *addr = b->cpu; *size = (size_t)b->size;
    return 0;
}
static int lb_unmap(void* x, uint32_t h, void* a) { (void)x; (void)h; (void)a; return 0; }

int main(void)
{
    mock_setup(1);
    const struct acd_kext_ops ops = { .call = lb_call, .map = lb_map, .unmap = lb_unmap };
    struct acd_kext* k = acd_kext_create(&ops, 0);
    assert(k);

    struct acd_hello hello;
    assert(acd_kext_hello(k, &hello) == 0 && hello.abi == 1 &&
           hello.minor == RDNA3_N48N_ABI_MINOR && hello.vmid == 1);
    struct n48n_info info;
    assert(acd_kext_query_info(k, &info) == 0 && info.gb_addr_config == 0x545 &&
           info.gtt_cap == (384ull << 20) && info.reserved[2] == RDNA3_N48N_ABI_MINOR);

    struct acd_bo_created ib, fence;
    struct n48n_gem_create_in in = { 4096, 4096, N48N_GEM_DOMAIN_GTT, 0 };
    assert(acd_kext_bo_create(k, &in, &ib) == 0 && acd_kext_bo_create(k, &in, &fence) == 0);
    void *ibp, *fp; size_t sz;
    assert(acd_kext_bo_map(k, ib.handle, &ibp, &sz) == 0 && sz == 4096);
    assert(acd_kext_bo_map(k, fence.handle, &fp, &sz) == 0);
    *(uint32_t*)ibp = 0xC0001000u;                         /* PM4 NOP */

    /* RADV places IBs in the high half of the address space. */
    struct drm_amdgpu_gem_va va = { .handle = ib.handle, .operation = AMDGPU_VA_OP_MAP,
        .flags = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_EXECUTABLE,
        .va_address = 0xFFFF800000200000ull, .map_size = 4096 };
    assert(acd_kext_gem_va(k, &va) == 0);

    struct n48n_ctx c = { .op = N48N_CTX_OP_ALLOC }, co;
    assert(acd_kext_ctx(k, &c, &co) == 0 && co.op == 1);

    /* 70 IBs: Mesa splits them into two Submits, the user fence goes on the last. */
    struct n48n_cs_ib ibs[70];
    for (int i = 0; i < 70; i++)
        ibs[i] = (struct n48n_cs_ib){ .va_start = va.va_address, .ib_bytes = 4 };
    ibs[0].ip_type = 99;                                         /* unknown IP type is not supported */
    struct acd_cs_plan plan = { .ctx_id = 1, .ibs = ibs, .n_ibs = 70, .has_fence = true,
                                .fence_handle = fence.handle, .fence_offset = 16 };
    uint64_t seq = 0;
    assert(acd_kext_submit(k, &plan, &seq) == -EINVAL && seq == 0); /* unknown IP refused, nothing submitted */
    assert(cp.ibs == 0);

    /* Compute queue: supported when registered (same PM4 IB format as GFX on this backend). */
    rdna3_n48n_ring_t compute_ring = { 0, cp_emit };
    assert(rdna3_n48n_set_queue(&srv, N48N_HW_IP_COMPUTE, 0, 0, &compute_ring) == RDNA3_OK);
    for (int i = 0; i < 70; i++) ibs[i].ip_type = N48N_HW_IP_COMPUTE;
    assert(acd_kext_submit(k, &plan, &seq) == 0 && seq == 2);
    assert(cp.ibs == 70 && cp.ib_dw == 1 && cp.vmid == 1 && cp.first_dword == 0xC0001000u);
    assert(((uint64_t*)fp)[2] == 2);

    /* GFX queue still works (v1.0 path). */
    for (int i = 0; i < 70; i++) ibs[i].ip_type = N48N_HW_IP_GFX;
    uint64_t seq2 = 0;
    assert(acd_kext_submit(k, &plan, &seq2) == 0 && seq2 == 4);
    assert(cp.ibs == 140);
    assert(((uint64_t*)fp)[2] == 4);
    bool busy = true;
    assert(acd_kext_wait_deadline(k, seq, ACD_TIMEOUT_INFINITE, &busy) == 0 && !busy);

    va.operation = AMDGPU_VA_OP_UNMAP;
    assert(acd_kext_gem_va(k, &va) == 0);
    assert(acd_kext_bo_free(k, ib.handle) == 0 && acd_kext_bo_free(k, fence.handle) == 0);
    assert(acd_kext_bo_free(k, fence.handle) == -ENOENT);
    acd_kext_destroy(k);
    assert(rdna3_n48n_close(&srv) == RDNA3_OK);
    assert(rdna3_gmc_fini(&core, &gmc) == RDNA3_OK && live == 0);
    puts("mesa loopback: OK");
    return 0;
}
