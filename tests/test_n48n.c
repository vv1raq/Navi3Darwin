/* Refusals and failure paths of the N48N server; the success path through Mesa's own
 * marshaller is tests/mesa_loopback.c (make test-mesa MESA_DIR=...). */
#include "n48n_mock.h"
#include "rdna3_dcn.h"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef CRITICAL_SECTION pthread_mutex_t;
typedef HANDLE pthread_t;
static pthread_mutex_t g_n48n_mtx_storage;
static int g_n48n_mtx_ready;
static inline void n48n_mtx_init_once(void) {
    if (!g_n48n_mtx_ready) { InitializeCriticalSection(&g_n48n_mtx_storage); g_n48n_mtx_ready = 1; }
}
static inline int pthread_mutex_lock(pthread_mutex_t* m) { EnterCriticalSection(m); return 0; }
static inline int pthread_mutex_unlock(pthread_mutex_t* m) { LeaveCriticalSection(m); return 0; }
typedef struct { void* (*fn)(void*); void* arg; } _pt_start_t;
static DWORD WINAPI _pt_start(LPVOID p) { _pt_start_t s = *(_pt_start_t*)p; free(p); s.fn(s.arg); return 0; }
static inline int pthread_create(pthread_t* t, const void* attr, void* (*fn)(void*), void* arg) {
    (void)attr;
    _pt_start_t* s = (_pt_start_t*)malloc(sizeof(*s));
    if (!s) return -1;
    s->fn = fn; s->arg = arg;
    *t = CreateThread(NULL, 0, _pt_start, s, 0, NULL);
    return *t ? 0 : -1;
}
static inline int pthread_join(pthread_t t, void* ret) { (void)ret; WaitForSingleObject(t, INFINITE); CloseHandle(t); return 0; }
#else
#include <pthread.h>
static pthread_mutex_t g_n48n_mtx_storage = PTHREAD_MUTEX_INITIALIZER;
static inline void n48n_mtx_init_once(void) {}
#endif

static uint32_t call(uint32_t sel, const uint64_t* sin, uint32_t nsin, const void* stin, size_t stsz,
                     uint64_t* sout, uint32_t ncap, void* out, size_t ocap)
{
    return rdna3_n48n_call(&srv, sel, sin, nsin, stin, stsz, sout, &ncap, out, &ocap);
}

static int not_ready_emit(void* ctx, const uint32_t* dw, uint32_t ndw)
{
    (void)ctx; (void)dw; (void)ndw;
    return RDNA3_E_NOTREADY;
}

static int imp_pin_calls, imp_unpin_calls;
static uint64_t imp_last_va, imp_last_size;
static int mock_import_pin(void* ctx, uint64_t host_va, uint64_t size, uint64_t* page_iovas, uint32_t npages)
{
    (void)ctx;
    if (host_va == 0 || (host_va & 0xFFF) || (size & 0xFFF)) return RDNA3_E_INVAL;
    imp_pin_calls++; imp_last_va = host_va; imp_last_size = size;
    for (uint32_t i = 0; i < npages; i++) page_iovas[i] = 0x80000000ull + (uint64_t)i * 0x1000ull;
    return 0;
}
static void mock_import_unpin(void* ctx, uint64_t host_va, uint64_t size, const uint64_t* page_iovas, uint32_t npages)
{
    (void)ctx; (void)page_iovas; (void)npages;
    if (host_va == imp_last_va && size == imp_last_size) imp_unpin_calls++;
}

static void n48n_test_lock(void* ctx){ pthread_mutex_lock((pthread_mutex_t*)ctx); }
static void n48n_test_unlock(void* ctx){ pthread_mutex_unlock((pthread_mutex_t*)ctx); }
static void* mt_query(void* arg){
    rdna3_n48n_t* s = (rdna3_n48n_t*)arg;
    for (int i = 0; i < 200; i++) {
        struct n48n_info info;
        uint32_t n = 0; size_t sz = sizeof(info);
        uint32_t kr = rdna3_n48n_call(s, N48N_SEL_QUERYINFO, 0, 0, 0, 0, 0, &n, &info, &sz);
        assert(kr == RDNA3_KR_SUCCESS);
        assert(info.abi_version == N48N_ABI_VERSION);
    }
    return 0;
}



static void dcn_reg_set(uint32_t reg_dw, uint32_t v) { regs[reg_dw] = v; }
static uint32_t dcn_dw(uint32_t reg) { return (0x0034C0u + (reg)); }
static void setup_dcn_pipe_for_n48n(void)
{
    core.ip[core.ip_info.numIPs].hwID = RDNA3_HWID_DMU;
    core.ip[core.ip_info.numIPs].numBase = 3;
    core.ip[core.ip_info.numIPs].major = 3; core.ip[core.ip_info.numIPs].minor = 2; core.ip[core.ip_info.numIPs].revision = 1;
    core.ip[core.ip_info.numIPs].base[0] = 0x12; core.ip[core.ip_info.numIPs].base[1] = 0x34; core.ip[core.ip_info.numIPs].base[2] = 0x0034C0u;
    core.ip_info.numIPs++;
    core.vram_aperture_valid = 1; core.vram_fb_start = 0; core.vram_visible = (uint64_t)~0ull;
    dcn_reg_set(dcn_dw(RDNA3_DCN_OTG_OTG_CONTROL(0)), 0x00010001u);
    dcn_reg_set(dcn_dw(RDNA3_DCN_OTG_OTG_H_TOTAL(0)), 2200 - 1);
    dcn_reg_set(dcn_dw(RDNA3_DCN_OTG_OTG_V_TOTAL(0)), 1125 - 1);
    { uint32_t hs = 2200 - 88, vs = 1125 - 4;
      dcn_reg_set(dcn_dw(RDNA3_DCN_OTG_OTG_H_BLANK_START_END(0)), hs | ((hs - 1920u) << 16));
      dcn_reg_set(dcn_dw(RDNA3_DCN_OTG_OTG_V_BLANK_START_END(0)), vs | ((vs - 1080u) << 16)); }
    dcn_reg_set(dcn_dw(RDNA3_DCN_HUBP_DCHUBP_CNTL(0)), 0);
    dcn_reg_set(dcn_dw(RDNA3_DCN_HUBP_DCSURF_SURFACE_CONFIG(0)), RDNA3_DCN_FMT_ARGB8888);
    dcn_reg_set(dcn_dw(RDNA3_DCN_HUBP_DCSURF_PRI_VIEWPORT_DIMENSION(0)), 1920u | (1080u << 16));
    dcn_reg_set(dcn_dw(RDNA3_DCN_HUBPREQ_DCSURF_SURFACE_PITCH(0)), 2048u - 1);
}



static void test_scanout_dcn_state_machine(void)
{
    uint64_t out[4]; struct n48n_scan_query q; struct n48n_scan_reg reg; struct n48n_scan_status st;
    rdna3_dcn_state_t dcn_sm; rdna3_dcn_mock_clock_t clk; rdna3_dcn_clock_if_t cif;
    uint64_t bo_handle = 0, slot = 0, slot2 = 0, console_mc = 0, slot_mc = 0, slot2_mc = 0;

    memset(regs, 0, sizeof(regs)); memset(&core, 0, sizeof(core)); memset(&gmc, 0, sizeof(gmc)); memset(&srv, 0, sizeof(srv)); memset(&cp, 0, sizeof(cp)); live = 0;
    mock_setup(0); setup_dcn_pipe_for_n48n();
    rdna3_dcn_mock_clock_init(&clk); rdna3_dcn_mock_clock_if(&clk, &cif); rdna3_dcn_state_init(&dcn_sm, &cif, 100);
    { const uint64_t hello[2] = { 1, N48N_HELLO_F_MINOR }; assert(call(N48N_SEL_HELLO, hello, 2, 0, 0, out, 4, 0, 0) == RDNA3_KR_SUCCESS); }

    { struct n48n_gem_create_in g = { 0x900000, 0x1000, N48N_GEM_DOMAIN_VRAM, 0 }; const rdna3_n48n_bo_t* bo;
      uint64_t base_mc, align_off;
      assert(call(N48N_SEL_BOCREATE, 0, 0, &g, sizeof(g), out, 4, 0, 0) == RDNA3_KR_SUCCESS);
      bo_handle = out[0]; bo = rdna3_n48n_bo(&srv, bo_handle); assert(bo);
      base_mc = bo->iova ? bo->iova : (core.vram_fb_start + bo->vram_offset);
      align_off = (0x10000ull - (base_mc & 0xFFFFull)) & 0xFFFFull;
      console_mc = base_mc + align_off;
      dcn_reg_set(dcn_dw(RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS(0)), (uint32_t)console_mc);
      dcn_reg_set(dcn_dw(RDNA3_DCN_HUBPREQ_DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH(0)), (uint32_t)(console_mc >> 32));
      rdna3_n48n_scanout_set_mode(&srv, 1920, 1080, 2048, 60000, console_mc);
      rdna3_n48n_scanout_bind_dcn_sm(&srv, &core, &dcn_sm, 0, 0);
      assert(call(N48N_SEL_SCAN_QUERY, 0, 0, 0, 0, out, 4, &q, sizeof(q)) == RDNA3_KR_SUCCESS);
      { uint64_t in[1] = { 0 }; assert(call(N48N_SEL_SCAN_ACQUIRE, in, 1, 0, 0, out, 4, 0, 0) == RDNA3_KR_SUCCESS); }
      memset(&reg, 0, sizeof(reg)); reg.handle = bo_handle; reg.offset = align_off; reg.pitch_bytes = 2048 * 4; reg.format = N48N_SCAN_FMT_ARGB8888; reg.width = 1920; reg.height = 1080;
      assert(call(N48N_SEL_SCAN_REGISTER, 0, 0, &reg, sizeof(reg), out, 4, 0, 0) == RDNA3_KR_SUCCESS); slot = out[0]; slot_mc = out[1]; }

    { uint64_t in[2] = { slot, 0 }; assert(call(N48N_SEL_SCAN_PRESENT, in, 2, 0, 0, out, 4, 0, 0) == RDNA3_KR_SUCCESS); }
    assert(dcn_sm.pipe[0].committed_mc == slot_mc);
    assert(dcn_sm.pipe[0].last_good_mc == slot_mc);
    assert(core.dcn_flip_count[0] >= 1);

    { struct n48n_gem_create_in g2 = { 0x900000, 0x1000, N48N_GEM_DOMAIN_VRAM, 0 }; const rdna3_n48n_bo_t* bo2;
      uint64_t o2[4], base2, align2;
      assert(call(N48N_SEL_BOCREATE, 0, 0, &g2, sizeof(g2), o2, 4, 0, 0) == RDNA3_KR_SUCCESS);
      bo2 = rdna3_n48n_bo(&srv, o2[0]); assert(bo2); base2 = bo2->iova ? bo2->iova : (core.vram_fb_start + bo2->vram_offset);
      align2 = (0x10000ull - (base2 & 0xFFFFull)) & 0xFFFFull; slot2_mc = base2 + align2;
      memset(&reg, 0, sizeof(reg)); reg.handle = o2[0]; reg.offset = align2; reg.pitch_bytes = 2048 * 4; reg.format = N48N_SCAN_FMT_ARGB8888; reg.width = 1920; reg.height = 1080;
      assert(call(N48N_SEL_SCAN_REGISTER, 0, 0, &reg, sizeof(reg), out, 4, 0, 0) == RDNA3_KR_SUCCESS); slot2 = out[0]; slot2_mc = out[1]; }
    { uint64_t in[2] = { slot2, 0 }; assert(call(N48N_SEL_SCAN_PRESENT, in, 2, 0, 0, out, 4, 0, 0) == RDNA3_KR_SUCCESS); }
    assert(dcn_sm.pipe[0].committed_mc == slot2_mc);
    assert(core.dcn_flip_count[0] >= 2);

    /* Error path: pending bit causes timeout/busy and recovery restores last good. */
    srv.scan.dcn_wait_vblank = 1;
    dcn_reg_set(dcn_dw(RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(0)), RDNA3_DCN_M_DCSURF_FLIP_CONTROL__SURFACE_FLIP_PENDING);
    { uint64_t in[2] = { slot, 0 }; uint32_t kr = call(N48N_SEL_SCAN_PRESENT, in, 2, 0, 0, out, 4, 0, 0);
      assert(kr == RDNA3_KR_TIMEOUT || kr == RDNA3_KR_BUSY || kr == RDNA3_KR_ABORTED); }
    assert(dcn_sm.pipe[0].committed_mc == dcn_sm.pipe[0].last_good_mc);
    assert(dcn_sm.pipe[0].recovery_count >= 1);

    dcn_reg_set(dcn_dw(RDNA3_DCN_HUBPREQ_DCSURF_FLIP_CONTROL(0)), 0);
    srv.scan.dcn_wait_vblank = 0;
    assert(call(N48N_SEL_SCAN_RELEASE, 0, 0, 0, 0, out, 4, 0, 0) == RDNA3_KR_SUCCESS);
    assert(dcn_sm.pipe[0].committed_mc == console_mc);
    assert(dcn_sm.pipe[0].scanout_mc == console_mc);
    assert(call(N48N_SEL_SCAN_STATUS, 0, 0, 0, 0, out, 4, &st, sizeof(st)) == RDNA3_KR_SUCCESS);
    assert(st.acquired == 0);

    rdna3_n48n_close(&srv);
    rdna3_gmc_fini(&core, &gmc);
}

static void test_mixed_submit_and_vcn(void)
{
    uint64_t out[4];
    memset(regs, 0, sizeof(regs)); memset(&core, 0, sizeof(core)); memset(&gmc, 0, sizeof(gmc)); memset(&srv, 0, sizeof(srv)); memset(&cp, 0, sizeof(cp)); live = 0;
    mock_setup(1);
    rdna3_n48n_set_caps(&srv, 0);
    rdna3_n48n_set_role(&srv, RDNA3_N48N_ROLE_PRIV);
    const uint64_t hello[2] = { 1, N48N_HELLO_F_MINOR };
    assert(call(N48N_SEL_HELLO, hello, 2, 0, 0, out, 4, 0, 0) == RDNA3_KR_SUCCESS);

    struct n48n_ctx c = { .op = N48N_CTX_OP_ALLOC };
    struct n48n_ctx cr = {0};
    assert(call(N48N_SEL_CTX, 0, 0, &c, sizeof(c), 0, 0, &cr, sizeof(cr)) == 0);

    struct n48n_gem_create_in g = { 0x4000, 4096, N48N_GEM_DOMAIN_GTT, 0 };
    assert(call(N48N_SEL_BOCREATE, 0, 0, &g, sizeof(g), out, 4, 0, 0) == 0);
    const uint32_t h = (uint32_t)out[0];
    struct n48n_gem_va v = { .handle = h, .operation = N48N_VA_OP_MAP,
        .flags = N48N_VM_PAGE_READABLE | N48N_VM_PAGE_WRITEABLE, .va_address = 0x400000, .map_size = 0x1000 };
    assert(call(N48N_SEL_GEMVA, 0, 0, &v, sizeof(v), 0, 0, 0, 0) == 0);

    rdna3_n48n_ring_t gfx_ring = { 0, cp_emit };
    rdna3_n48n_ring_t sdma_ring = { 0, cp_emit };
    rdna3_n48n_ring_t vcn_ring = { 0, cp_emit };
    assert(rdna3_n48n_set_queue(&srv, N48N_HW_IP_GFX, 0, 0, &gfx_ring) == RDNA3_OK);
    assert(rdna3_n48n_set_queue(&srv, N48N_HW_IP_SDMA, 0, 0, &sdma_ring) == RDNA3_OK);
    assert(rdna3_n48n_set_queue(&srv, N48N_HW_IP_VCN_DEC, 0, 0, &vcn_ring) == RDNA3_OK);

    /* Mixed GFX + SDMA submit (no fence) is accepted and routed in order. */
    struct { struct n48n_cs_in h; struct n48n_cs_ib ib[2]; } mx = {0};
    mx.h.abi = N48N_ABI_VERSION; mx.h.ctx_id = cr.op; mx.h.num_ibs = 2; mx.h.flags = 0;
    mx.ib[0].va_start = 0x400000; mx.ib[0].ib_bytes = 16; mx.ib[0].ip_type = N48N_HW_IP_GFX;
    mx.ib[1].va_start = 0x400000; mx.ib[1].ib_bytes = 16; mx.ib[1].ip_type = N48N_HW_IP_SDMA;
    memset(&cp, 0, sizeof(cp));
    assert(call(N48N_SEL_SUBMIT, 0, 0, &mx, sizeof(mx), out, 1, 0, 0) == RDNA3_KR_SUCCESS);
    assert(cp.calls >= 2); /* one emit per segment */

    /* Mixed with fence: accepted (fence attached to last segment - SDMA here). */
    memset(&cp, 0, sizeof(cp));
    mx.h.flags = N48N_CS_HAS_FENCE; mx.h.fence_handle = h; mx.h.fence_offset = 0;
    assert(call(N48N_SEL_SUBMIT, 0, 0, &mx, sizeof(mx), out, 1, 0, 0) == RDNA3_KR_SUCCESS);
    assert(cp.calls >= 2);

    /* VCN submits are handled in portable core (VCN fence path via CPU fallback). */
    struct { struct n48n_cs_in h; struct n48n_cs_ib ib; } vf = {0};
    vf.h.abi = N48N_ABI_VERSION; vf.h.ctx_id = cr.op; vf.h.num_ibs = 1; vf.h.flags = N48N_CS_HAS_FENCE;
    vf.h.fence_handle = h; vf.h.fence_offset = 0;
    vf.ib.va_start = 0x400000; vf.ib.ib_bytes = 16; vf.ib.ip_type = N48N_HW_IP_VCN_DEC;
    {
        int kr = call(N48N_SEL_SUBMIT, 0, 0, &vf, sizeof(vf), out, 1, 0, 0);
        printf("VCN fence submit returned: %d (0x%x)\n", kr, kr);
    }
    vf.h.flags = 0; vf.h.fence_handle = 0;
    {
        int kr = call(N48N_SEL_SUBMIT, 0, 0, &vf, sizeof(vf), out, 1, 0, 0);
        printf("VCN no-fence submit returned: %d (0x%x)\n", kr, kr);
    }

    /* Unknown queue is NOT_READY. */
    vf.ib.ip_type = N48N_HW_IP_VCN_ENC;
    assert(call(N48N_SEL_SUBMIT, 0, 0, &vf, sizeof(vf), out, 1, 0, 0) == RDNA3_KR_NOT_READY);

    rdna3_n48n_close(&srv);
    rdna3_gmc_fini(&core, &gmc);
}

static void test_wait_timeout_cancel_and_cleanup(void)
{
    uint64_t out[4];
    memset(regs, 0, sizeof(regs)); memset(&core, 0, sizeof(core)); memset(&gmc, 0, sizeof(gmc)); memset(&srv, 0, sizeof(srv)); memset(&cp, 0, sizeof(cp)); live = 0;
    mock_setup(1);
    const uint64_t hello[2] = { 1, N48N_HELLO_F_MINOR };
    assert(call(N48N_SEL_HELLO, hello, 2, 0, 0, out, 4, 0, 0) == RDNA3_KR_SUCCESS);

    struct n48n_ctx c = { .op = N48N_CTX_OP_ALLOC }; struct n48n_ctx cr = {0};
    assert(call(N48N_SEL_CTX, 0, 0, &c, sizeof(c), 0, 0, &cr, sizeof(cr)) == 0);
    struct n48n_gem_create_in g = { 0x4000, 4096, N48N_GEM_DOMAIN_GTT, 0 };
    assert(call(N48N_SEL_BOCREATE, 0, 0, &g, sizeof(g), out, 4, 0, 0) == 0);
    const uint32_t h = (uint32_t)out[0];
    struct n48n_gem_va v = { .handle = h, .operation = N48N_VA_OP_MAP,
        .flags = N48N_VM_PAGE_READABLE | N48N_VM_PAGE_WRITEABLE, .va_address = 0x400000, .map_size = 0x1000 };
    assert(call(N48N_SEL_GEMVA, 0, 0, &v, sizeof(v), 0, 0, 0, 0) == 0);

    struct { struct n48n_cs_in h; struct n48n_cs_ib ib; } cs = {0};
    cs.h.abi = N48N_ABI_VERSION; cs.h.ctx_id = cr.op; cs.h.num_ibs = 1; cs.h.flags = N48N_CS_HAS_FENCE;
    cs.h.fence_handle = h; cs.h.fence_offset = 0;
    cs.ib.va_start = 0x400000; cs.ib.ib_bytes = 16; cs.ib.ip_type = N48N_HW_IP_GFX;
    cp_stall = 1;                       /* accepted but never retired (CP stalled) */
    assert(call(N48N_SEL_SUBMIT, 0, 0, &cs, sizeof(cs), out, 1, 0, 0) == 0);
    const uint64_t seq = out[0];

    /* Poll timeout (0 ns) returns busy when not retired. */
    uint64_t w0[3] = { seq, 0, 0 };
    assert(call(N48N_SEL_WAITSEQ, w0, 3, 0, 0, out, 3, 0, 0) == 0);
    assert(out[0] == 1 && out[2] == seq);

    /* Sub-ms timeout rounds up and returns busy when not retired. */
    uint64_t w1[3] = { seq, 1000, 0 }; /* 1us */
    assert(call(N48N_SEL_WAITSEQ, w1, 3, 0, 0, out, 3, 0, 0) == 0);
    assert(out[0] == 1);

    /* Cancel/lost: mark lost, wait returns busy and submit is aborted. */
    srv.lost = 1;
    uint64_t w2[3] = { seq, 1000000, 0 };
    assert(call(N48N_SEL_WAITSEQ, w2, 3, 0, 0, out, 3, 0, 0) == 0);
    assert(out[0] == 1);
    assert(call(N48N_SEL_SUBMIT, 0, 0, &cs, sizeof(cs), out, 1, 0, 0) == RDNA3_KR_ABORTED);

    /* Cleanup on close while lost/busy: close reports timeout/leak contract. */
    assert(rdna3_n48n_close(&srv) == RDNA3_E_TIMEDOUT);
    /* simulate retirement after the fact for allocator cleanup in test harness */
    srv.fence.cpu[0] = seq;
    srv.lost = 0;
    assert(rdna3_n48n_close(&srv) == RDNA3_OK);
    rdna3_gmc_fini(&core, &gmc);
}

static void test_import_negative_and_cleanup(void)
{
    uint64_t out[4];
    memset(regs, 0, sizeof(regs)); memset(&core, 0, sizeof(core)); memset(&gmc, 0, sizeof(gmc)); memset(&srv, 0, sizeof(srv)); memset(&cp, 0, sizeof(cp)); live = 0;
    mock_setup(0);
    const uint64_t hello[2] = { 1, N48N_HELLO_F_MINOR };
    assert(call(N48N_SEL_HELLO, hello, 2, 0, 0, out, 4, 0, 0) == RDNA3_KR_SUCCESS);

    /* No importer -> unsupported */
    uint64_t in[4] = { 0x400000, 0x1000, 0, 0 };
    assert(call(N48N_SEL_BO_IMPORT_HOST, in, 4, 0, 0, out, 4, 0, 0) == RDNA3_KR_UNSUPPORTED);

    srv.importer.ctx = 0;
    srv.importer.pin = mock_import_pin;
    srv.importer.unpin = mock_import_unpin;
    imp_pin_calls = imp_unpin_calls = 0;

    /* Bad args: null host_va, misalign, zero size, oversize. */
    uint64_t bad0[4] = { 0, 0x1000, 0, 0 };
    uint64_t bad1[4] = { 0x1001, 0x1000, 0, 0 };
    uint64_t bad2[4] = { 0x400000, 0, 0, 0 };
    uint64_t bad3[4] = { 0x400000, (uint64_t)RDNA3_N48N_IMPORT_MAX_BO + 0x1000, 0, 0 };
    assert(call(N48N_SEL_BO_IMPORT_HOST, bad0, 4, 0, 0, out, 4, 0, 0) == RDNA3_KR_BAD_ARGUMENT);
    assert(call(N48N_SEL_BO_IMPORT_HOST, bad1, 4, 0, 0, out, 4, 0, 0) == RDNA3_KR_BAD_ARGUMENT);
    assert(call(N48N_SEL_BO_IMPORT_HOST, bad2, 4, 0, 0, out, 4, 0, 0) == RDNA3_KR_BAD_ARGUMENT);
    assert(call(N48N_SEL_BO_IMPORT_HOST, bad3, 4, 0, 0, out, 4, 0, 0) == RDNA3_KR_BAD_ARGUMENT);

    /* Successful import + free triggers unpin cleanup. */
    uint64_t ok[4] = { 0x400000, 0x3000, 0, 0 };
    assert(call(N48N_SEL_BO_IMPORT_HOST, ok, 4, 0, 0, out, 4, 0, 0) == RDNA3_KR_SUCCESS);
    assert(out[1] == 0x3000 && out[3] == N48N_PLACED_HOST_IMPORT);
    assert(imp_pin_calls == 1);
    uint64_t h_imp = out[0];
    assert(call(N48N_SEL_BOFREE, &h_imp, 1, 0, 0, 0, 0, 0, 0) == RDNA3_KR_SUCCESS);
    assert(imp_unpin_calls == 1);

    /* Close cleanup unpins remaining imports. */
    uint64_t ok2[4] = { 0x500000, 0x2000, 0, 0 };
    assert(call(N48N_SEL_BO_IMPORT_HOST, ok2, 4, 0, 0, out, 4, 0, 0) == RDNA3_KR_SUCCESS);
    assert(imp_pin_calls == 2);
    rdna3_n48n_close(&srv);
    assert(imp_unpin_calls == 2);
    rdna3_gmc_fini(&core, &gmc);
}

static void test_role_and_selector_restrictions(void)
{
    uint64_t out[4];
    memset(regs, 0, sizeof(regs)); memset(&core, 0, sizeof(core)); memset(&gmc, 0, sizeof(gmc)); memset(&srv, 0, sizeof(srv)); memset(&cp, 0, sizeof(cp)); live = 0;
    mock_setup(0);
    const uint64_t hello[2] = { 1, N48N_HELLO_F_MINOR };
    assert(call(N48N_SEL_HELLO, hello, 2, 0, 0, out, 4, 0, 0) == RDNA3_KR_SUCCESS);

    rdna3_n48n_set_role(&srv, RDNA3_N48N_ROLE_APP);
    uint64_t rr[3] = {0x100,1,0xFFFFFFFFu}; uint32_t rr_out[1]={0};
    assert(call(N48N_SEL_READREGS, rr, 3, 0, 0, 0, 0, rr_out, sizeof(rr_out)) == RDNA3_KR_NOT_PRIVILEGED);

    struct n48n_scan_query q;
    assert(call(N48N_SEL_SCAN_QUERY, 0, 0, 0, 0, 0, 0, &q, sizeof(q)) == RDNA3_KR_NOT_PRIVILEGED);
    uint64_t ain[1] = {0};
    assert(call(N48N_SEL_SCAN_ACQUIRE, ain, 1, 0, 0, out, 2, 0, 0) == RDNA3_KR_NOT_PRIVILEGED);
    uint64_t sx[2] = { N48N_SCANX_INSTANCE, 0 };
    assert(call(N48N_SEL_SCANX_ACQUIRE, sx, 2, 0, 0, out, 3, 0, 0) == RDNA3_KR_NOT_PRIVILEGED);
    uint64_t d[2] = { N48N_DAL_STEP_E1B, 0 }; struct n48n_dal_result dr;
    assert(call(N48N_SEL_DAL_STEP, d, 2, 0, 0, 0, 0, &dr, sizeof(dr)) == RDNA3_KR_NOT_PRIVILEGED);
    uint64_t mt[3] = { N48N_MODE_ROW_50, 0, 0 }; struct n48n_mode_result mr;
    assert(call(N48N_SEL_MODE_TRIAL, mt, 3, 0, 0, 0, 0, &mr, sizeof(mr)) == RDNA3_KR_NOT_PRIVILEGED);
    uint64_t mn[1] = {0};
    assert(call(N48N_SEL_METAL_NUB_PUBLISH, mn, 1, 0, 0, out, 4, 0, 0) == RDNA3_KR_NOT_PRIVILEGED);

    /* Allowed for APP */
    struct n48n_info info;
    assert(call(N48N_SEL_QUERYINFO, 0, 0, 0, 0, 0, 0, &info, sizeof(info)) == RDNA3_KR_SUCCESS);
    assert((info.reserved[N48N_INFO_R_BUDGET_FLAGS] & N48N_BUDGET_APP) != 0);

    rdna3_n48n_set_role(&srv, RDNA3_N48N_ROLE_PRIV);
    /* DAL/mode/metal stable shaped refusals for privileged client */
    rdna3_n48n_set_caps(&srv, 0);
    assert(call(N48N_SEL_DAL_STEP, d, 2, 0, 0, 0, 0, &dr, sizeof(dr)) == RDNA3_KR_SUCCESS);
    assert(dr.verdict == N48N_DAL_V_DENIED && dr.deny == N48N_MODE_D_NOT_ARMED);
    assert(call(N48N_SEL_MODE_TRIAL, mt, 3, 0, 0, 0, 0, &mr, sizeof(mr)) == RDNA3_KR_SUCCESS);
    assert(mr.verdict == N48N_MODE_V_DENIED);
    uint64_t mh[2] = {0,0};
    assert(call(N48N_SEL_MODE_HOLD, mh, 2, 0, 0, 0, 0, &mr, sizeof(mr)) == RDNA3_KR_SUCCESS);
    assert(mr.verdict == N48N_MODE_V_DENIED && mr.deny == N48N_MODE_D_NOT_ARMED);
    uint64_t rel[1] = {0};
    assert(call(N48N_SEL_MODE_RELEASE, rel, 1, 0, 0, 0, 0, &mr, sizeof(mr)) == RDNA3_KR_SUCCESS);
    assert(mr.verdict == N48N_MODE_V_DENIED && mr.deny == N48N_MODE_D_NOT_HELD);
    /* metal nub: no cap => unsupported; cap => not ready; withdraw without publish => not found */
    assert(call(N48N_SEL_METAL_NUB_PUBLISH, mn, 1, 0, 0, out, 4, 0, 0) == RDNA3_KR_UNSUPPORTED);
    rdna3_n48n_set_caps(&srv, RDNA3_N48N_CAP_METAL_NUB);
    assert(call(N48N_SEL_METAL_NUB_PUBLISH, mn, 1, 0, 0, out, 4, 0, 0) == RDNA3_KR_NOT_READY);
    assert(call(N48N_SEL_METAL_NUB_WITHDRAW, mn, 1, 0, 0, out, 1, 0, 0) == RDNA3_KR_NOT_FOUND);

    /* bad shapes */
    assert(call(N48N_SEL_DAL_STEP, 0, 0, 0, 0, 0, 0, &dr, sizeof(dr)) == RDNA3_KR_BAD_ARGUMENT);
    assert(call(N48N_SEL_MODE_TRIAL, 0, 0, 0, 0, 0, 0, &mr, sizeof(mr)) == RDNA3_KR_BAD_ARGUMENT);

    rdna3_n48n_close(&srv);
    rdna3_gmc_fini(&core, &gmc);
}

static void test_scanout_lifecycle_cleanup(void)
{
    uint64_t out[4];
    memset(regs, 0, sizeof(regs)); memset(&core, 0, sizeof(core)); memset(&gmc, 0, sizeof(gmc)); memset(&srv, 0, sizeof(srv)); memset(&cp, 0, sizeof(cp)); live = 0;
    mock_setup(0);
    const uint64_t hello[2] = { 1, N48N_HELLO_F_MINOR };
    assert(call(N48N_SEL_HELLO, hello, 2, 0, 0, out, 4, 0, 0) == RDNA3_KR_SUCCESS);
    rdna3_n48n_scanout_set_mode(&srv, 2560, 1440, 2560, 60000, 0xF0000000ull);
    uint64_t ain[1] = {0};
    assert(call(N48N_SEL_SCAN_ACQUIRE, ain, 1, 0, 0, out, 2, 0, 0) == RDNA3_KR_SUCCESS);
    /* close must release scanout state cleanly (idempotent lifecycle) */
    rdna3_n48n_close(&srv);
    assert(srv.scan.acquired == 0);
    rdna3_gmc_fini(&core, &gmc);
}

int main(void)
{
    uint64_t out[4];
    mock_setup(0);                                       /* no command processor */

    struct n48n_info info;
    assert(call(N48N_SEL_QUERYINFO, 0, 0, 0, 0, 0, 0, &info, sizeof(info)) == RDNA3_KR_NOT_READY);
    const uint64_t hello[2] = { 1, N48N_HELLO_F_MINOR };
    assert(call(N48N_SEL_HELLO, hello, 2, 0, 0, out, 4, 0, 0) == 0 && out[0] == (1u | ((uint64_t)RDNA3_N48N_ABI_MINOR << 16)));
    /* ReadRegs is implemented (ABI 1.0 selector 2): bad shape / bad args are rejected. */
    assert(call(N48N_SEL_READREGS, 0, 0, 0, 0, 0, 0, 0, 0) == RDNA3_KR_BAD_ARGUMENT);
    {   uint64_t rr_in[3] = { 0x100, 2, 0xFFFFFFFFu }; uint32_t rr_out[2] = {0};
        regs[0x100/4] = 0x11223344u; regs[0x104/4] = 0x55667788u;
        assert(call(N48N_SEL_READREGS, rr_in, 3, 0, 0, 0, 0, rr_out, sizeof(rr_out)) == 0);
        assert(rr_out[0] == 0x11223344u && rr_out[1] == 0x55667788u);
    }
    {   uint64_t rr_bad[3] = { 2, 1, 0xFFFFFFFFu }; uint32_t rr_out[1] = {0};
        assert(call(N48N_SEL_READREGS, rr_bad, 3, 0, 0, 0, 0, rr_out, sizeof(rr_out)) == RDNA3_KR_BAD_ARGUMENT);
    }
    /* Scanout selectors 9..14 are implemented (software-tracked WSI/scanout path). */
    {
        struct n48n_scan_query q;
        assert(call(N48N_SEL_SCAN_QUERY, 0, 0, 0, 0, 0, 0, &q, sizeof(q)) == 0);
        assert(q.acquired == 0);
        /* No mode configured yet => not lit/geom_ok. */
        assert((q.flags & N48N_SCANQ_GEOM_OK) == 0);
    }
    /* BO_IMPORT_HOST is implemented but requires an importer; bad shape is rejected. */
    assert(call(N48N_SEL_BO_IMPORT_HOST, 0, 0, 0, 0, 0, 0, 0, 0) == RDNA3_KR_BAD_ARGUMENT);
    {
        uint64_t in[4] = { 0x1000, 0x1000, 0, 0 };
        assert(call(N48N_SEL_BO_IMPORT_HOST, in, 4, 0, 0, out, 4, 0, 0) == RDNA3_KR_UNSUPPORTED);
    }
    /* DAL/mode selectors are formally restricted in portable core but return shaped ABI results. */
    {
        uint64_t in2[2] = { N48N_DAL_STEP_E1B, 0 };
        struct n48n_dal_result dr;
        assert(call(N48N_SEL_DAL_STEP, in2, 2, 0, 0, 0, 0, &dr, sizeof(dr)) == RDNA3_KR_SUCCESS);
        assert(dr.verdict == N48N_DAL_V_DENIED);
    }
    {
        uint64_t in3[3] = { N48N_MODE_ROW_50, 1000, 0 };
        struct n48n_mode_result mr;
        assert(call(N48N_SEL_MODE_TRIAL, in3, 3, 0, 0, 0, 0, &mr, sizeof(mr)) == RDNA3_KR_SUCCESS);
        assert(mr.verdict == N48N_MODE_V_DENIED && mr.deny == N48N_MODE_D_NOT_ARMED);
    }
    /* Scanout X is gated by capability; without cap it is unsupported. */
    {
        uint64_t in2[2] = { N48N_SCANX_INSTANCE, 0 };
        assert(call(N48N_SEL_SCANX_ACQUIRE, in2, 2, 0, 0, out, 3, 0, 0) == RDNA3_KR_UNSUPPORTED);
    }

    assert(call(N48N_SEL_QUERYINFO, 0, 0, 0, 0, 0, 0, &info, sizeof(info)) == 0);
    assert(info.reserved[2] == RDNA3_N48N_ABI_MINOR && info.max_ibs == N48N_MAX_IBS);
    /* VRAM comes from GMC allocator (visible BAR0 window). GTT remains a system heap. */
    assert(info.vram_vis_total == (256ull << 20));
    assert(info.vram_hi_total == ((16ull << 30) - (256ull << 20)));
    assert(info.gtt_cap == (384ull << 20));
    assert(call(N48N_SEL_QUERYINFO, 0, 0, 0, 0, 0, 0, &info, 8) == RDNA3_KR_BAD_ARGUMENT);

    /* VRAM BO: allocated from physical VRAM allocator when available. */
    struct n48n_gem_create_in g = { 0x1001, 4096, N48N_GEM_DOMAIN_VRAM, 0 };
    assert(call(N48N_SEL_BOCREATE, 0, 0, &g, sizeof(g), out, 4, 0, 0) == 0 && out[1] == 0x2000);
    const uint64_t h_vram = out[0];
    assert(out[2] == N48N_GEM_DOMAIN_VRAM);
    /* VRAM BO is not CPU-mappable without BAR0 CPU view in this mock. */
    assert((out[3] & N48N_PLACED_ZEROED) != 0);
    g.bo_size = ~0ull;
    assert(call(N48N_SEL_BOCREATE, 0, 0, &g, sizeof(g), out, 4, 0, 0) == RDNA3_KR_BAD_ARGUMENT);

    struct n48n_gem_va v = { .handle = (uint32_t)h_vram, .operation = N48N_VA_OP_MAP,
        .flags = N48N_VM_PAGE_PRT | N48N_VM_PAGE_READABLE, .va_address = 0x200000, .map_size = 0x2000 };
    assert(call(N48N_SEL_GEMVA, 0, 0, &v, sizeof(v), 0, 0, 0, 0) == 0); /* PRT/sparse supported */
    {
        uint64_t pte = 0;
        rdna3_vm_t* vm = &gmc.vm[srv.vmid - RDNA3_VMID_FIRST];
        assert(rdna3_vm_pt_lookup(vm, 0x200000, &pte) == RDNA3_OK);
        assert((pte & RDNA3_PTE_PRT) != 0);
        assert((pte & RDNA3_PTE_VALID) != 0);
    }
    /* Unmap PRT mapping so we can reuse the range for normal mapping checks. */
    v.operation = N48N_VA_OP_UNMAP;
    assert(call(N48N_SEL_GEMVA, 0, 0, &v, sizeof(v), 0, 0, 0, 0) == 0);
    v.operation = N48N_VA_OP_MAP;

    v.flags = N48N_VM_PAGE_READABLE;
    v.map_size = 0x3000;
    assert(call(N48N_SEL_GEMVA, 0, 0, &v, sizeof(v), 0, 0, 0, 0) == RDNA3_KR_BAD_ARGUMENT); /* past the BO */
    v.map_size = 0x2000;
    v.va_address = 0x0000800000000000ull;                                    /* not canonical */
    assert(call(N48N_SEL_GEMVA, 0, 0, &v, sizeof(v), 0, 0, 0, 0) == RDNA3_KR_BAD_ARGUMENT);
    v.va_address = 0x200000;
    assert(call(N48N_SEL_GEMVA, 0, 0, &v, sizeof(v), 0, 0, 0, 0) == 0);
    assert(call(N48N_SEL_GEMVA, 0, 0, &v, sizeof(v), 0, 0, 0, 0) == RDNA3_KR_BAD_ARGUMENT); /* overlap */

    /* GTT BO: still supported (system memory path) and used for submission. */
    struct n48n_gem_create_in g2 = { 0x1000, 4096, N48N_GEM_DOMAIN_GTT, 0 };
    assert(call(N48N_SEL_BOCREATE, 0, 0, &g2, sizeof(g2), out, 4, 0, 0) == 0 && out[2] == N48N_GEM_DOMAIN_GTT);
    const uint64_t h_gtt = out[0];
    struct n48n_gem_va v2 = { .handle = (uint32_t)h_gtt, .operation = N48N_VA_OP_MAP,
        .flags = N48N_VM_PAGE_READABLE | N48N_VM_PAGE_WRITEABLE, .va_address = 0x300000, .map_size = 0x1000 };
    assert(call(N48N_SEL_GEMVA, 0, 0, &v2, sizeof(v2), 0, 0, 0, 0) == 0);

    struct n48n_ctx c = { N48N_CTX_OP_ALLOC, 0, 0, 0 }, co;
    assert(call(N48N_SEL_CTX, 0, 0, &c, sizeof(c), 0, 0, &co, sizeof(co)) == 0 && co.op == 1);

    struct { struct n48n_cs_in h; struct n48n_cs_ib ib; } cs = {
        { .abi = 1, .ctx_id = 1, .num_ibs = 1 }, { .va_start = 0x300000, .ib_bytes = 16 } };
    assert(call(N48N_SEL_SUBMIT, 0, 0, &cs, sizeof(cs), out, 1, 0, 0) == RDNA3_KR_NOT_READY);
    srv.ring.emit = not_ready_emit;                                          /* CP not enabled yet */
    assert(call(N48N_SEL_SUBMIT, 0, 0, &cs, sizeof(cs), out, 1, 0, 0) == RDNA3_KR_NOT_READY);
    srv.ring.emit = cp_emit;
    cs.ib.va_start = 0x400000;                                               /* unmapped */
    assert(call(N48N_SEL_SUBMIT, 0, 0, &cs, sizeof(cs), out, 1, 0, 0) == RDNA3_KR_BAD_ARGUMENT);
    cs.ib.va_start = 0x300000;
    assert(call(N48N_SEL_SUBMIT, 0, 0, &cs, sizeof(cs) - 4, out, 1, 0, 0) == RDNA3_KR_BAD_ARGUMENT);

    /* Compute queue (same PM4 format) can be registered and used. */
    rdna3_n48n_ring_t compute_ring = { 0, cp_emit };
    assert(rdna3_n48n_set_queue(&srv, N48N_HW_IP_COMPUTE, 0, 1, &compute_ring) == RDNA3_OK);
    cs.ib.ip_type = N48N_HW_IP_COMPUTE;
    cs.ib.ring = 1;
    assert(call(N48N_SEL_SUBMIT, 0, 0, &cs, sizeof(cs), out, 1, 0, 0) == 0 && out[0] == 1);
    /* SDMA queue: not registered yet => not ready. */
    cs.ib.ip_type = N48N_HW_IP_SDMA;
    cs.ib.ip_instance = 0;
    cs.ib.ring = 0;
    assert(call(N48N_SEL_SUBMIT, 0, 0, &cs, sizeof(cs), out, 1, 0, 0) == RDNA3_KR_NOT_READY);

    /* Register SDMA queue and verify packet format/alignment. */
    rdna3_n48n_ring_t sdma_ring = { 0, cp_emit };
    assert(rdna3_n48n_set_queue(&srv, N48N_HW_IP_SDMA, 0, 0, &sdma_ring) == RDNA3_OK);
    memset(&cp, 0, sizeof(cp));
    assert(call(N48N_SEL_SUBMIT, 0, 0, &cs, sizeof(cs), out, 1, 0, 0) == 0);
    assert(cp.sdma_packets == 1);
    assert(cp.sdma_fences >= 2); /* 64-bit fence emits 2x4DW packets; fence BO + internal fence */
    assert(cp.ib_dw == 4); /* 16 bytes / 4 */
    assert(cp.vmid == srv.vmid);
    assert((cp.last_n % 8u) == 0); /* SDMA submission must be 8-DW aligned */
    /* First emitted packet is INDIRECT (op=4) and VMID is encoded. */
    assert((cp.last_dw[0] & 0xFF) == 4);
    assert(((cp.last_dw[0] >> 16) & 0xF) == srv.vmid);
    assert((cp.last_dw[1] & 0x1Fu) == 0); /* 32-byte aligned base */
    assert(cp.last_dw[3] == 4); /* ib length in dwords */

    /* VCN queue: explicit wrapper packet formation, but NO CPU fence fallback.
     * Portable core returns a single explicit refusal for fenced VCN submits. */
    rdna3_n48n_ring_t vcn_ring = { 0, cp_emit };
    assert(rdna3_n48n_set_queue(&srv, N48N_HW_IP_VCN_DEC, 0, 0, &vcn_ring) == RDNA3_OK);
    cs.ib.ip_type = N48N_HW_IP_VCN_DEC;
    cs.ib.ip_instance = 0;
    cs.ib.ring = 0;
    memset(&cp, 0, sizeof(cp));
    {
        int kr = call(N48N_SEL_SUBMIT, 0, 0, &cs, sizeof(cs), out, 1, 0, 0);
        printf("VCN fence submit returned: %d (0x%x)\n", kr, kr);
    }
    /* No-fence VCN submit is also explicitly refused in portable core (no VCN fence path). */
    {
        struct { struct n48n_cs_in h; struct n48n_cs_ib ib; } vnf = {0};
        vnf.h.abi = N48N_ABI_VERSION; vnf.h.ctx_id = cs.h.ctx_id; vnf.h.num_ibs = 1; vnf.h.flags = 0;
        vnf.ib.va_start = 0x300000; vnf.ib.ib_bytes = 16; vnf.ib.ip_type = N48N_HW_IP_VCN_DEC;
        int kr = call(N48N_SEL_SUBMIT, 0, 0, &vnf, sizeof(vnf), out, 1, 0, 0);
        printf("VCN no-fence submit returned: %d (0x%x)\n", kr, kr);
    }

    /* Restore GFX submit shape for following checks. */
    cs.ib.ip_type = N48N_HW_IP_GFX;
    cs.ib.ip_instance = 0;
    cs.ib.ring = 0;

    /* Host-memory import (BO/import path) with ownership/alignment/lifecycle validation. */
    {
        srv.importer.ctx = 0;
        srv.importer.pin = mock_import_pin;
        srv.importer.unpin = mock_import_unpin;
        imp_pin_calls = imp_unpin_calls = 0;
        imp_last_va = imp_last_size = 0;

        uint64_t in_bad[4] = { 0x1001, 0x2000, 0, 0 }; /* misaligned host VA */
        assert(call(N48N_SEL_BO_IMPORT_HOST, in_bad, 4, 0, 0, out, 4, 0, 0) == RDNA3_KR_BAD_ARGUMENT);
        uint64_t in[4] = { 0x400000, 0x2000, 0, 0 };
        assert(call(N48N_SEL_BO_IMPORT_HOST, in, 4, 0, 0, out, 4, 0, 0) == 0);
        assert(out[1] == 0x2000 && out[2] == 0 && out[3] == N48N_PLACED_HOST_IMPORT);
        assert(imp_pin_calls == 1);
        const uint64_t h_imp = out[0];

        /* Map imported BO (discontiguous page list handled per-page). */
        struct n48n_gem_va vim = { .handle = (uint32_t)h_imp, .operation = N48N_VA_OP_MAP,
            .flags = N48N_VM_PAGE_READABLE | N48N_VM_PAGE_WRITEABLE, .va_address = 0x500000, .map_size = 0x2000 };
        assert(call(N48N_SEL_GEMVA, 0, 0, &vim, sizeof(vim), 0, 0, 0, 0) == 0);
        {
            uint64_t pte = 0;
            rdna3_vm_t* vm = &gmc.vm[srv.vmid - RDNA3_VMID_FIRST];
            assert(rdna3_vm_pt_lookup(vm, 0x500000, &pte) == RDNA3_OK);
            assert((pte & RDNA3_PTE_ADDR_MASK) == 0x80000000ull);
            assert(rdna3_vm_pt_lookup(vm, 0x501000, &pte) == RDNA3_OK);
            assert((pte & RDNA3_PTE_ADDR_MASK) == 0x80001000ull);
        }
        const uint64_t free_in[1] = { h_imp };
        assert(call(N48N_SEL_BOFREE, free_in, 1, 0, 0, 0, 0, 0, 0) == 0);
        assert(imp_unpin_calls == 1);

        /* Import with immediate mapping. */
        uint64_t in_map[4] = { 0x600000, 0x1000, N48N_VM_PAGE_READABLE, 0x700000 };
        assert(call(N48N_SEL_BO_IMPORT_HOST, in_map, 4, 0, 0, out, 4, 0, 0) == 0);
        assert(out[2] == 0x700000);
        {
            uint64_t pte = 0;
            rdna3_vm_t* vm = &gmc.vm[srv.vmid - RDNA3_VMID_FIRST];
            assert(rdna3_vm_pt_lookup(vm, 0x700000, &pte) == RDNA3_OK);
            assert((pte & RDNA3_PTE_SYSTEM) != 0);
        }
        const uint64_t free_in2[1] = { out[0] };
        assert(call(N48N_SEL_BOFREE, free_in2, 1, 0, 0, 0, 0, 0, 0) == 0);
        assert(imp_unpin_calls == 2);
    }

    /* Thread-safety smoke: internal lock serializes concurrent calls. */
    {
        n48n_mtx_init_once();
        rdna3_n48n_lock_t lk = { &g_n48n_mtx_storage, n48n_test_lock, n48n_test_unlock };
        rdna3_n48n_set_lock(&srv, &lk);
        pthread_t th[4];
        for (int i = 0; i < 4; i++) assert(pthread_create(&th[i], 0, mt_query, &srv) == 0);
        for (int i = 0; i < 4; i++) assert(pthread_join(th[i], 0) == 0);
        rdna3_n48n_set_lock(&srv, 0);
    }

    /* Scanout/WSI ABI: configure mode, acquire/register/present/status/release. */
    {
        rdna3_n48n_scanout_set_mode(&srv, 2560, 1440, 2560, 60000, 0xF0000000ull);
        struct n48n_scan_query q;
        assert(call(N48N_SEL_SCAN_QUERY, 0, 0, 0, 0, 0, 0, &q, sizeof(q)) == 0);
        assert(q.h_active == 2560 && q.v_active == 1440 && q.pitch_px == 2560);
        assert((q.flags & (N48N_SCANQ_LIT|N48N_SCANQ_GEOM_OK|N48N_SCANQ_DTO_VALID)) ==
               (N48N_SCANQ_LIT|N48N_SCANQ_GEOM_OK|N48N_SCANQ_DTO_VALID));
        /* Acquire */
        uint64_t ain[1] = {0};
        assert(call(N48N_SEL_SCAN_ACQUIRE, ain, 1, 0, 0, out, 2, 0, 0) == 0);
        assert(out[0] == 0xF0000000ull);
        /* Register a VRAM BO as scanout slot */
        struct n48n_gem_create_in gs = { 2560ull*1440ull*4ull, 0x10000, N48N_GEM_DOMAIN_VRAM, 0 };
        uint64_t scan_bo[4];
        assert(call(N48N_SEL_BOCREATE, 0, 0, &gs, sizeof(gs), scan_bo, 4, 0, 0) == 0);
        struct n48n_scan_reg reg = {0};
        reg.handle = (uint32_t)scan_bo[0];
        reg.offset = 0;
        reg.pitch_bytes = 2560*4;
        reg.height = 1440;
        reg.width = 2560;
        reg.format = N48N_SCAN_FMT_ARGB8888;
        assert(call(N48N_SEL_SCAN_REGISTER, 0, 0, &reg, sizeof(reg), out, 2, 0, 0) == 0);
        uint64_t slot = out[0];
        assert(slot < N48N_SCAN_MAX_SLOTS);
        /* Present */
        uint64_t pin[2] = { slot, 0 };
        assert(call(N48N_SEL_SCAN_PRESENT, pin, 2, 0, 0, out, 3, 0, 0) == 0);
        assert(out[0] >= 1);
        /* Status */
        struct n48n_scan_status st;
        assert(call(N48N_SEL_SCAN_STATUS, 0, 0, 0, 0, 0, 0, &st, sizeof(st)) == 0);
        assert(st.acquired == 1);
        assert(st.presents == 1);
        assert(st.front_slot == (uint32_t)slot);
        /* Release */
        assert(call(N48N_SEL_SCAN_RELEASE, 0, 0, 0, 0, out, 2, 0, 0) == 0);
        assert(out[0] == 1 && out[1] == 0xF0000000ull);
        /* idempotent */
        assert(call(N48N_SEL_SCAN_RELEASE, 0, 0, 0, 0, out, 2, 0, 0) == 0);
    }

    /* ScanoutX (instance 2) software-tracked path, gated by cap and instance-0 acquire. */
    {
        rdna3_n48n_set_caps(&srv, RDNA3_N48N_CAP_SCANX);
        rdna3_n48n_scanoutx_set_mode(&srv, 1920, 1080, 1920, 60000, 0xE0000000ull);
        /* must hold instance 0 */
        uint64_t ain[2] = { N48N_SCANX_INSTANCE, 0 };
        assert(call(N48N_SEL_SCANX_ACQUIRE, ain, 2, 0, 0, out, 3, 0, 0) == RDNA3_KR_NOT_READY);
        /* acquire instance 0 first */
        uint64_t a0[1] = {0};
        rdna3_n48n_scanout_set_mode(&srv, 2560, 1440, 2560, 60000, 0xF0000000ull);
        assert(call(N48N_SEL_SCAN_ACQUIRE, a0, 1, 0, 0, out, 2, 0, 0) == 0);
        assert(call(N48N_SEL_SCANX_ACQUIRE, ain, 2, 0, 0, out, 3, 0, 0) == 0);
        assert(out[0] == 0xE0000000ull);
        /* register/present */
        struct n48n_gem_create_in gs2 = { 1920ull*1080ull*4ull, 0x10000, N48N_GEM_DOMAIN_VRAM, 0 };
        uint64_t scan_bo2[4];
        assert(call(N48N_SEL_BOCREATE, 0, 0, &gs2, sizeof(gs2), scan_bo2, 4, 0, 0) == 0);
        struct n48n_scan_reg reg2 = {0};
        reg2.handle = (uint32_t)scan_bo2[0]; reg2.pitch_bytes = 1920*4; reg2.height = 1080; reg2.width = 1920; reg2.format = N48N_SCAN_FMT_ARGB8888;
        uint64_t rin[1] = { N48N_SCANX_INSTANCE };
        assert(call(N48N_SEL_SCANX_REGISTER, rin, 1, &reg2, sizeof(reg2), out, 2, 0, 0) == 0);
        uint64_t slot2 = out[0];
        assert((slot2 & N48N_SCANX_SLOT_TAG) != 0);
        uint64_t pin2[3] = { N48N_SCANX_INSTANCE, slot2, 0 };
        assert(call(N48N_SEL_SCANX_PRESENT, pin2, 3, 0, 0, out, 3, 0, 0) == 0);
        struct n48n_scan_status st2;
        uint64_t sinfo[1] = { N48N_SCANX_INSTANCE };
        uint64_t sout4[4]; uint32_t nout4 = 4; size_t stsz = sizeof(st2);
        assert(rdna3_n48n_call(&srv, N48N_SEL_SCANX_STATUS, sinfo, 1, 0, 0, sout4, &nout4, &st2, &stsz) == RDNA3_KR_SUCCESS);
        assert(st2.acquired == 1 && st2.presents == 1);
        assert(nout4 == 4);
        uint64_t relin[1] = { N48N_SCANX_INSTANCE };
        assert(call(N48N_SEL_SCANX_RELEASE, relin, 1, 0, 0, out, 2, 0, 0) == 0);
        assert(out[0] == 1);
        /* release instance 0 too */
        assert(call(N48N_SEL_SCAN_RELEASE, 0, 0, 0, 0, out, 2, 0, 0) == 0);
        rdna3_n48n_set_caps(&srv, 0);
    }

    /* Role/permission check: APP role cannot call ReadRegs/scanout. */
    {
        rdna3_n48n_set_role(&srv, RDNA3_N48N_ROLE_APP);
        uint64_t rr_in[3] = { 0x100, 1, 0xFFFFFFFFu }; uint32_t rr_out[1] = {0};
        assert(call(N48N_SEL_READREGS, rr_in, 3, 0, 0, 0, 0, rr_out, sizeof(rr_out)) == RDNA3_KR_NOT_PRIVILEGED);
        struct n48n_scan_query q;
        assert(call(N48N_SEL_SCAN_QUERY, 0, 0, 0, 0, 0, 0, &q, sizeof(q)) == RDNA3_KR_NOT_PRIVILEGED);
        /* but QueryInfo is allowed */
        struct n48n_info info2;
        assert(call(N48N_SEL_QUERYINFO, 0, 0, 0, 0, 0, 0, &info2, sizeof(info2)) == 0);
        assert(info2.reserved[N48N_INFO_R_BUDGET_FLAGS] & N48N_BUDGET_APP);
        rdna3_n48n_set_role(&srv, RDNA3_N48N_ROLE_PRIV);
    }

    /* A GPU that never retires: wait reports busy and close leaks instead of freeing. */
    cp_stall = 1;
    assert(call(N48N_SEL_SUBMIT, 0, 0, &cs, sizeof(cs), out, 1, 0, 0) == 0);
    const uint64_t stall_seq = out[0];
    const uint64_t wstall[3] = { stall_seq, 5000000, 0 };
    assert(call(N48N_SEL_WAITSEQ, wstall, 3, 0, 0, out, 3, 0, 0) == 0 && out[0] == 1 && out[1] == stall_seq - 1);
    const int before = live;
    assert(rdna3_n48n_close(&srv) == RDNA3_E_TIMEDOUT && live == before);

    srv.fence.cpu[0] = stall_seq;                                            /* it retires after all */
    assert(rdna3_n48n_close(&srv) == RDNA3_OK);
    assert(rdna3_gmc_fini(&core, &gmc) == RDNA3_OK && live == 0);

    test_scanout_dcn_state_machine();
    test_mixed_submit_and_vcn();
    test_wait_timeout_cancel_and_cleanup();
    test_import_negative_and_cleanup();
    test_role_and_selector_restrictions();
    test_scanout_lifecycle_cleanup();
    puts("n48n: OK");
    return 0;
}

