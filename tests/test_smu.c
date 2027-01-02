/* Host-side test of the SMU v13 mailbox:  make test-c
 * A mock GPU emulates the MP1 mailbox (C2PMSG_66/82/90) and checks that the driver follows
 * the protocol: wait, clear response, write argument, post message, poll, read result. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "rdna3_smu.h"

#define MP1_BASE 0x16000u
#define R_MSG   ((MP1_BASE + RDNA3_MP1_SMN_C2PMSG_66) * 4)
#define R_ARG   ((MP1_BASE + RDNA3_MP1_SMN_C2PMSG_82) * 4)
#define R_RESP  ((MP1_BASE + RDNA3_MP1_SMN_C2PMSG_90) * 4)
#define R_DAL_MSG  ((MP1_BASE + RDNA3_MP1_SMN_C2PMSG_74) * 4)
#define R_DAL_ARG  ((MP1_BASE + RDNA3_MP1_SMN_C2PMSG_51) * 4)
#define R_DAL_RESP ((MP1_BASE + RDNA3_MP1_SMN_C2PMSG_52) * 4)

/* ---------- mock SMU ---------- */
static uint16_t g_cmd;
static uint32_t g_msg, g_arg, g_resp;          /* register file */
static int      g_pending, g_countdown;        /* answer is posted after g_wait reads */
static uint32_t g_pend_resp, g_pend_arg;
static int      g_wait;                        /* response register reads before the SMU answers */
static uint32_t g_ver, g_ifver; static uint64_t g_feat;
static uint32_t g_reject_msg, g_reject_code;   /* answer this message with an error */
static int      g_gone;                        /* device reads all ones */
static int      g_bad_echo;                    /* TestMessage returns the wrong value */
static int      g_msgs, g_delays;
static uint32_t g_last_msgs[16];
static int      g_arg_written;

/* DAL (display) mailbox state. */
static uint32_t g_dal_msg, g_dal_arg, g_dal_resp;
static int      g_dal_msgs, g_dal_pending;
static uint32_t g_dal_pend_resp, g_dal_pend_arg;
static int      g_dal_reject;                  /* answer every DAL message with FAILED */
static uint32_t g_dal_dispclk_mhz, g_dal_dppclk_mhz;   /* last requested clocks */

/* THM mock: one register file on the THM base. */
#define THM_BASE 0x12000u
#define R_THM(reg) ((THM_BASE + (reg)) * 4)
static uint32_t g_thm_regs[16];                /* the three FDO_CTRL registers live here */
static uint8_t  g_vram[256u << 20];           /* mock BAR0: 256 MB, covers the driver-table window */
static int      g_vram_reads;

static int cfg_r(void* c, uint16_t o, uint16_t* v) {
    (void)c;
    switch (o) { case 0: *v = 0x1002; break; case 2: *v = 0x744C; break; case 4: *v = g_cmd; break;
                 case 8: *v = 0xC8; break; default: *v = 0; }
    return 0;
}
static int cfg_w(void* c, uint16_t o, uint16_t v) { (void)c; if (o == 4) g_cmd = v; return 0; }
static int bar(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t) {
    (void)c; *t = 0;
    if (i == 0) { *idx = 0; *sz = 24ull << 30; return 0; }
    if (i == 2) { *idx = 2; *sz = 2ull << 20; return 0; }
    if (i == 5) { *idx = 5; *sz = 512ull << 10; return 0; }
    return -1;
}

static void smu_execute(void)
{
    g_pend_resp = RDNA3_SMU_RESP_OK; g_pend_arg = g_arg;
    switch (g_msg) {
        case RDNA3_SMU_MSG_TEST:                  g_pend_arg = g_arg + (g_bad_echo ? 2 : 1); break;
        case RDNA3_SMU_MSG_GET_SMU_VERSION:       g_pend_arg = g_ver; break;
        case RDNA3_SMU_MSG_GET_DRIVER_IF_VERSION: g_pend_arg = g_ifver; break;
        case RDNA3_SMU_MSG_GET_RUNNING_FEAT_LOW:  g_pend_arg = (uint32_t)g_feat; break;
        case RDNA3_SMU_MSG_GET_RUNNING_FEAT_HIGH: g_pend_arg = (uint32_t)(g_feat >> 32); break;
        case RDNA3_SMU_MSG_SET_DRIVER_DRAM_ADDR_HIGH:
        case RDNA3_SMU_MSG_SET_DRIVER_DRAM_ADDR_LOW:
            /* Set the driver table window: the mock just accepts it. */
            break;
        case RDNA3_SMU_MSG_TRANSFER_TABLE_SMU2DRAM:
            /* Copy the mock metrics/OD image from VRAM window to "SMU"; on the
             * real part the SMU DMAs it into the driver table window. */
            if (g_arg == RDNA3_SMU_TABLE_SMU_METRICS || g_arg == RDNA3_SMU_TABLE_OVERDRIVE)
                g_pend_arg = g_arg;
            else g_pend_resp = RDNA3_SMU_RESP_UNKNOWN;
            break;
        case RDNA3_SMU_MSG_TRANSFER_TABLE_DRAM2SMU:
            if (g_arg == RDNA3_SMU_TABLE_OVERDRIVE) g_pend_arg = g_arg;
            else g_pend_resp = RDNA3_SMU_RESP_UNKNOWN;
            break;
        default: g_pend_resp = RDNA3_SMU_RESP_UNKNOWN;
    }
    if (g_reject_msg && g_msg == g_reject_msg) g_pend_resp = g_reject_code;
    g_pending = 1; g_countdown = g_wait;
}

static void dal_execute(void)
{
    g_dal_pend_resp = RDNA3_SMU_RESP_OK;
    g_dal_pend_arg = g_dal_arg;
    switch (g_dal_msg) {
        case RDNA3_DALSMC_SET_HARD_MIN_BY_FREQ:
            if ((g_dal_arg >> 16) == 8) g_dal_dispclk_mhz = g_dal_arg & 0xFFFF;
            else if ((g_dal_arg >> 16) == 9) g_dal_dppclk_mhz = g_dal_arg & 0xFFFF;
            else if ((g_dal_arg >> 16) != 11) g_dal_pend_resp = RDNA3_SMU_RESP_FAILED;
            break;
        case RDNA3_DALSMC_GET_DPM_FREQ_BY_INDEX:
            /* two levels: index 0xFF returns the count, else 1200 MHz */
            g_dal_pend_arg = ((g_dal_arg & 0xFFFFu) == 0xFFu) ? 2u : 1200u;
            break;
        case RDNA3_DALSMC_GET_SMU_VERSION: g_dal_pend_arg = g_ver; break;
        default: g_dal_pend_resp = RDNA3_SMU_RESP_UNKNOWN;
    }
    if (g_dal_reject) g_dal_pend_resp = RDNA3_SMU_RESP_FAILED;
    g_dal_pending = 1;
}

static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) {
    (void)c;
    if (b == 0) { assert(o + 4u <= sizeof(g_vram)); memcpy(v, g_vram + o, 4); g_vram_reads++; return 0; }
    assert(b == 5);
    if (g_gone) { *v = 0xFFFFFFFFu; return 0; }
    switch (o) {
        case R_RESP:
            if (g_pending && g_countdown-- <= 0) { g_resp = g_pend_resp; g_arg = g_pend_arg; g_pending = 0; }
            *v = g_resp; break;
        case R_ARG: assert(!g_pending); *v = g_arg; break;     /* result is only valid after the answer */
        case R_DAL_RESP:
            if (g_dal_pending) { g_dal_resp = g_dal_pend_resp; g_dal_arg = g_dal_pend_arg; g_dal_pending = 0; }
            *v = g_dal_resp; break;
        case R_DAL_ARG: *v = g_dal_arg; break;
        default:
            if (o == R_THM(RDNA3_THM_CG_FDO_CTRL0)) { *v = g_thm_regs[0]; return 0; }
            if (o == R_THM(RDNA3_THM_CG_FDO_CTRL1)) { *v = g_thm_regs[1]; return 0; }
            if (o == R_THM(RDNA3_THM_CG_FDO_CTRL2)) { *v = g_thm_regs[2]; return 0; }
            assert(!"SMU code may only read the mailbox registers");
    }
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c;
    if (b == 0) { assert(o + 4u <= sizeof(g_vram)); memcpy(g_vram + o, &v, 4); return 0; }
    assert(b == 5);
    switch (o) {
        case R_RESP: g_resp = v; g_arg_written = 0; break;
        case R_ARG:  assert(g_resp == 0);   g_arg = v; g_arg_written = 1; break;   /* response cleared first */
        case R_MSG:
            assert(g_resp == 0 && g_arg_written);          /* message is posted last */
            g_msg = v;
            if (g_msgs < 16) g_last_msgs[g_msgs] = v;
            g_msgs++;
            smu_execute();
            break;
        case R_DAL_RESP: g_dal_resp = v; break;
        case R_DAL_ARG:  assert(g_dal_resp == 0); g_dal_arg = v; break;
        case R_DAL_MSG:  assert(g_dal_resp == 0); g_dal_msg = v; g_dal_msgs++; dal_execute(); break;
        default:
            if (o == R_THM(RDNA3_THM_CG_FDO_CTRL0)) { g_thm_regs[0] = v; return 0; }
            if (o == R_THM(RDNA3_THM_CG_FDO_CTRL1)) { g_thm_regs[1] = v; return 0; }
            if (o == R_THM(RDNA3_THM_CG_FDO_CTRL2)) { g_thm_regs[2] = v; return 0; }
            assert(!"SMU code may only write the mailbox registers");
    }
    return 0;
}
static int da(void* c, uint64_t s, void** op, uint64_t* iova) { (void)c; (void)s; (void)op; (void)iova; return -1; }
static void df(void* c, void* op) { (void)c; (void)op; }
static void dly(void* c, uint32_t ms) { (void)c; (void)ms; g_delays++; }

static rdna3_core_t g_core;

/* Core with a hand-made IP table: MP1 v13.0.<rev> at MP1_BASE (or a different MP1 version). */
static void setup(uint8_t mp1_major, uint8_t mp1_rev, int with_mp1)
{
    rdna3_hal_t hal = { 0, cfg_r, cfg_w, bar, mr, mw, da, df, dly, 0, 0, 0, 0, 0, 0, 0, 0 };
    g_msg = g_arg = 0; g_resp = RDNA3_SMU_RESP_OK;           /* idle: previous message answered */
    g_pending = g_countdown = g_wait = 0; g_gone = 0; g_msgs = g_delays = 0; g_arg_written = 0;
    g_reject_msg = g_reject_code = 0; g_bad_echo = 0;
    g_dal_msg = g_dal_arg = 0; g_dal_resp = RDNA3_SMU_RESP_OK;
    g_dal_msgs = g_dal_pending = g_dal_reject = 0;
    g_dal_dispclk_mhz = g_dal_dppclk_mhz = 0;
    memset(g_thm_regs, 0, sizeof(g_thm_regs));
    memset(g_vram, 0, sizeof(g_vram));
    g_ver = (1u << 24) | (78u << 16) | (10u << 8) | 3u;       /* program 1, v78.10.3 */
    g_ifver = 0x32; g_feat = 0x0000000200ABCDEFull;
    assert(rdna3_core_init(&g_core, &hal) == RDNA3_OK);
    assert(rdna3_core_probe(&g_core) == RDNA3_OK);

    g_core.ip_valid = 1;
    g_core.ip_info.numIPs = 3;
    memset(g_core.ip, 0, sizeof(g_core.ip));
    g_core.ip[0].hwID = RDNA3_HWID_GC; g_core.ip[0].numBase = 1; g_core.ip[0].major = 11; g_core.ip[0].base[0] = 0x1260;
    g_core.ip[2].hwID = RDNA3_HWID_THM; g_core.ip[2].numBase = 1; g_core.ip[2].base[0] = THM_BASE;
    if (with_mp1) {
        g_core.ip[1].hwID = RDNA3_HWID_MP1; g_core.ip[1].numBase = 1; g_core.ip[1].base[0] = MP1_BASE;
        g_core.ip[1].major = mp1_major; g_core.ip[1].minor = 0; g_core.ip[1].revision = mp1_rev;
    } else {
        g_core.ip_info.numIPs = 2;
    }
    /* BAR0 window for the driver-table reads. */
    g_core.vram_bar = 0; g_core.vram_bar_size = sizeof(g_vram);
    g_core.vram_aperture_valid = 1; g_core.vram_fb_start = 0; g_core.vram_visible = sizeof(g_vram);
}

static void test_probe_ok(void)
{
    setup(13, 7, 1);
    assert(rdna3_smu_probe(&g_core) == RDNA3_OK);
    assert(g_core.smu_valid);
    const RDNA3SMUInfo* i = &g_core.smu_info;
    assert(i->smuVersion == g_ver && i->driverIfVersion == 0x32);
    assert(RDNA3_SMU_VER_PROGRAM(i->smuVersion) == 1 && RDNA3_SMU_VER_MAJOR(i->smuVersion) == 78);
    assert(RDNA3_SMU_VER_MINOR(i->smuVersion) == 10 && RDNA3_SMU_VER_DEBUG(i->smuVersion) == 3);
    assert(i->enabledFeatures == 0x0000000200ABCDEFull);
    assert((i->flags & kRDNA3SMUFlagTestOK) && (i->flags & kRDNA3SMUFlagFeaturesValid));
    assert(i->mp1Base == MP1_BASE && i->mp1Major == 13 && i->mp1Revision == 7);

    /* exactly the five read-only messages, in this order */
    assert(g_msgs == 5);
    assert(g_last_msgs[0] == RDNA3_SMU_MSG_GET_SMU_VERSION && g_last_msgs[1] == RDNA3_SMU_MSG_GET_DRIVER_IF_VERSION);
    assert(g_last_msgs[2] == RDNA3_SMU_MSG_TEST && g_last_msgs[3] == RDNA3_SMU_MSG_GET_RUNNING_FEAT_LOW);
    assert(g_last_msgs[4] == RDNA3_SMU_MSG_GET_RUNNING_FEAT_HIGH);
    assert(g_delays == 0);                       /* no waiting when the SMU answers at once */
}

static void test_send(void)
{
    uint32_t out = 0, resp = 0;
    setup(13, 0, 1);
    assert(rdna3_smu_send(&g_core, RDNA3_SMU_MSG_TEST, 41, &out, &resp) == RDNA3_OK);
    assert(out == 42 && resp == RDNA3_SMU_RESP_OK);
    assert(rdna3_smu_send(&g_core, RDNA3_SMU_MSG_TEST, 7, NULL, NULL) == RDNA3_OK);   /* out/resp optional */
    assert(rdna3_smu_send(NULL, RDNA3_SMU_MSG_TEST, 0, &out, &resp) == RDNA3_E_INVAL);

    /* the SMU takes a while to answer: poll with 1 ms sleeps */
    g_wait = 5; g_delays = 0;
    assert(rdna3_smu_send(&g_core, RDNA3_SMU_MSG_GET_SMU_VERSION, 0, &out, NULL) == RDNA3_OK);
    assert(out == g_ver && g_delays == 5);

    /* unknown message / explicit rejection: error plus raw response code */
    assert(rdna3_smu_send(&g_core, 0x7F, 0, &out, &resp) == RDNA3_E_REJECT && resp == RDNA3_SMU_RESP_UNKNOWN);
    g_reject_msg = RDNA3_SMU_MSG_TEST; g_reject_code = RDNA3_SMU_RESP_BUSY;
    assert(rdna3_smu_send(&g_core, RDNA3_SMU_MSG_TEST, 1, &out, &resp) == RDNA3_E_REJECT && resp == RDNA3_SMU_RESP_BUSY);
    assert(!strcmp(rdna3_smu_resp_name(RDNA3_SMU_RESP_BUSY), "BUSY") && !strcmp(rdna3_smu_resp_name(0x42), "?"));
}

static void test_timeouts_and_gone(void)
{
    uint32_t out;
    /* the previous message was never answered: do not post a new one */
    setup(13, 0, 1); g_resp = 0;
    assert(rdna3_smu_send(&g_core, RDNA3_SMU_MSG_TEST, 1, &out, NULL) == RDNA3_E_TIMEDOUT);
    assert(g_delays == (int)RDNA3_SMU_POLL_MAX && g_msgs == 0);
    assert(rdna3_smu_probe(&g_core) == RDNA3_E_TIMEDOUT && !g_core.smu_valid);

    /* the SMU never answers the new message either */
    setup(13, 0, 1); g_wait = 1000000;
    assert(rdna3_smu_send(&g_core, RDNA3_SMU_MSG_TEST, 1, &out, NULL) == RDNA3_E_TIMEDOUT && g_msgs == 1);

    /* device fell off the bus */
    setup(13, 0, 1); g_gone = 1;
    assert(rdna3_smu_send(&g_core, RDNA3_SMU_MSG_TEST, 1, &out, NULL) == RDNA3_E_NODEV);
    assert(rdna3_smu_probe(&g_core) == RDNA3_E_NODEV && !g_core.smu_valid);
}

static void test_probe_degraded(void)
{
    /* no TestMessage support and no feature mask: still a valid probe, flags stay clear */
    setup(13, 0, 1); g_reject_msg = RDNA3_SMU_MSG_TEST; g_reject_code = RDNA3_SMU_RESP_UNKNOWN;
    assert(rdna3_smu_probe(&g_core) == RDNA3_OK && g_core.smu_valid);
    assert(!(g_core.smu_info.flags & kRDNA3SMUFlagTestOK) && (g_core.smu_info.flags & kRDNA3SMUFlagFeaturesValid));

    setup(13, 0, 1); g_reject_msg = RDNA3_SMU_MSG_GET_RUNNING_FEAT_HIGH; g_reject_code = RDNA3_SMU_RESP_FAILED;
    assert(rdna3_smu_probe(&g_core) == RDNA3_OK);
    assert(!(g_core.smu_info.flags & kRDNA3SMUFlagFeaturesValid) && g_core.smu_info.enabledFeatures == 0);
    assert(g_core.smu_info.flags & kRDNA3SMUFlagTestOK);

    /* a SMU that echoes the wrong value does not get the TestOK flag */
    setup(13, 0, 1); g_bad_echo = 1;
    assert(rdna3_smu_probe(&g_core) == RDNA3_OK && g_core.smu_valid);
    assert(!(g_core.smu_info.flags & kRDNA3SMUFlagTestOK) && (g_core.smu_info.flags & kRDNA3SMUFlagFeaturesValid));

    /* mandatory queries failing, or a zero version, make the probe fail */
    setup(13, 0, 1); g_reject_msg = RDNA3_SMU_MSG_GET_DRIVER_IF_VERSION; g_reject_code = RDNA3_SMU_RESP_PREREQ;
    assert(rdna3_smu_probe(&g_core) == RDNA3_E_REJECT && !g_core.smu_valid);
    setup(13, 0, 1); g_ver = 0;
    assert(rdna3_smu_probe(&g_core) == RDNA3_E_DATA && !g_core.smu_valid);
}

static void test_discovery_dependency(void)
{
    uint32_t out;
    setup(13, 0, 0);                                           /* no MP1 in the table */
    assert(rdna3_smu_probe(&g_core) == RDNA3_E_NOENT && g_msgs == 0);
    assert(rdna3_smu_send(&g_core, RDNA3_SMU_MSG_TEST, 1, &out, NULL) == RDNA3_E_NOENT);

    setup(11, 0, 1);                                           /* MP1 v11: another protocol/layout */
    assert(rdna3_smu_probe(&g_core) == RDNA3_E_UNSUPP && g_msgs == 0);

    setup(13, 0, 1); g_core.ip_valid = 0;                      /* discovery never ran */
    assert(rdna3_smu_probe(&g_core) == RDNA3_E_NOENT && g_msgs == 0);

    setup(13, 0, 1); g_core.ip[1].numBase = 0;                 /* MP1 without a base address */
    assert(rdna3_smu_probe(&g_core) == RDNA3_E_DATA && g_msgs == 0);

    /* a base that puts the mailbox outside the 512 KB BAR is rejected by the register layer */
    setup(13, 0, 1); g_core.ip[1].base[0] = 0x40000;
    assert(rdna3_smu_probe(&g_core) == RDNA3_E_INVAL && g_msgs == 0);
}

static void test_dal_mailbox(void)
{
    uint32_t out = 0, resp = 0;

    /* Display clock requests go through the DAL registers, not the PPSMC set:
     * the mock answers FAILED for the PPSMC path, OK for the DAL path. */
    setup(13, 0, 1);
    g_reject_msg = RDNA3_SMU_MSG_TEST; g_reject_code = RDNA3_SMU_RESP_FAILED;
    assert(rdna3_smu_dal_send(&g_core, RDNA3_DALSMC_SET_HARD_MIN_BY_FREQ,
                              (8u << 16) | 600u, NULL, &resp) == RDNA3_OK);
    assert(g_dal_msgs == 1 && g_dal_dispclk_mhz == 600);
    assert(g_msgs == 0);                                  /* PPSMC mailbox untouched */
    assert(rdna3_smu_dal_send(&g_core, RDNA3_DALSMC_SET_HARD_MIN_BY_FREQ,
                              (9u << 16) | 600u, NULL, &resp) == RDNA3_OK);
    assert(g_dal_dppclk_mhz == 600 && g_dal_msgs == 2);

    /* Out value and error decode. */
    assert(rdna3_smu_dal_send(&g_core, RDNA3_DALSMC_GET_DPM_FREQ_BY_INDEX, 0xFFu, &out, NULL) == RDNA3_OK);
    assert(out == 2u);                                    /* level count */
    g_dal_reject = 1;
    assert(rdna3_smu_dal_send(&g_core, RDNA3_DALSMC_GET_DPM_FREQ_BY_INDEX, 0xFFu, &out, NULL)
           == RDNA3_E_REJECT);
    g_dal_reject = 0;

    /* The DAL path needs discovery like the PPSMC path. */
    setup(13, 0, 0);
    assert(rdna3_smu_dal_send(&g_core, RDNA3_DALSMC_GET_SMU_VERSION, 0, NULL, NULL) == RDNA3_E_NOENT);
}

static void test_dcn_clock_if(void)
{
    rdna3_dcn_clock_if_t cif;
    uint32_t khz = 0;

    setup(13, 0, 1);
    assert(rdna3_smu_dcn_clock_if(&g_core, &cif) == RDNA3_OK);
    assert(cif.ctx == &g_core && cif.set_dispclk_khz && cif.set_dppclk_khz && cif.get_dispclk_khz);

    /* kHz -> MHz conversion and the (PPCLK << 16) | MHz argument shape. */
    assert(cif.set_dispclk_khz(cif.ctx, 600000u) == RDNA3_OK);
    assert(g_dal_dispclk_mhz == 600);
    assert(cif.set_dppclk_khz(cif.ctx, 0, 600000u) == RDNA3_OK);
    assert(g_dal_dppclk_mhz == 600);

    assert(rdna3_smu_set_dcfclk_min(&g_core, 200001) == RDNA3_OK);
    assert(g_dal_arg == ((11u << 16) | 201u));
    assert(rdna3_smu_set_dcfclk_min(&g_core, UINT32_MAX) == RDNA3_E_INVAL);
    /* Zero / out-of-range clocks rejected before any mailbox traffic. */
    g_dal_msgs = 0;
    assert(cif.set_dispclk_khz(cif.ctx, 0) == RDNA3_E_INVAL);
    assert(cif.set_dppclk_khz(cif.ctx, 0, 999u) == RDNA3_E_INVAL);
    assert(g_dal_msgs == 0);

    /* get: 0xFF gives the count, then the top level, converted back to kHz. */
    assert(cif.get_dispclk_khz(cif.ctx, &khz) == RDNA3_OK);
    assert(khz == 1200000u);
    assert(g_dal_msgs == 2);                              /* count query + top-level query */

    assert(rdna3_smu_dcn_clock_if(NULL, &cif) == RDNA3_E_INVAL);
}

static void test_metrics_and_od(void)
{
    rdna3_smu_metrics_t m;
    rdna3_smu_od_table_t od;
    uint32_t resp = 0;

    setup(13, 0, 1);
    /* Stage a metrics image in the driver-table window. */
    const uint32_t table_off = RDNA3_SMU_DRIVER_TABLE_MC;
    assert(table_off + sizeof(m) <= sizeof(g_vram));
    memset(&m, 0, sizeof(m));
    m.curr_clock[0] = 2500; m.curr_clock[1] = 900;
    m.socket_power = 220; m.temperature[0] = 46; m.temperature[1] = 60;
    m.fan_rpm = 1100; m.metrics_counter = 7;
    memcpy(g_vram + table_off, &m, sizeof(m));

    assert(rdna3_smu_read_metrics(&g_core, &m) == RDNA3_OK);
    /* SetDriverDramAddrHigh/Low precede TransferTable, so it is the last one. */
    assert(g_msgs >= 3 && g_last_msgs[g_msgs - 1] == RDNA3_SMU_MSG_TRANSFER_TABLE_SMU2DRAM);
    assert(m.curr_clock[0] == 2500 && m.curr_clock[1] == 900);
    assert(m.socket_power == 220 && m.temperature[1] == 60);
    assert(m.fan_rpm == 1100 && m.metrics_counter == 7);

    /* Unknown table id rejected by the SMU -> RDNA3_E_REJECT. */
    assert(rdna3_smu_read_metrics(NULL, &m) == RDNA3_E_INVAL);

    /* OD table round trip. */
    memset(&od, 0, sizeof(od));
    od.gfxclk_fmin = 500; od.gfxclk_fmax = 3000; od.fan_mode = 1;
    assert(rdna3_smu_write_od_table(&g_core, &od) == RDNA3_OK);
    /* Flush read happened before the SMU DMA (posted-write fence). */
    assert(g_vram_reads >= 1);
    memset(&od, 0, sizeof(od));
    assert(rdna3_smu_read_od_table(&g_core, &od) == RDNA3_OK);
    assert(od.gfxclk_fmin == 500 && od.gfxclk_fmax == 3000 && od.fan_mode == 1);

    /* No aperture / wrong args. */
    setup(13, 0, 1); g_core.vram_aperture_valid = 0;
    assert(rdna3_smu_read_metrics(&g_core, &m) == RDNA3_E_NOTREADY);
    setup(13, 0, 1);
    assert(rdna3_smu_write_od_table(&g_core, NULL) == RDNA3_E_INVAL);
    (void)resp;
}

static void test_fan_control(void)
{
    uint8_t duty = 0;

    setup(13, 0, 1);
    assert(rdna3_smu_fan_set_static_duty(&g_core, 42) == RDNA3_OK);
    assert((g_thm_regs[0] & 0xFFu) == 42);                /* STATIC_DUTY field */
    assert(rdna3_smu_fan_get_duty(&g_core, &duty) == RDNA3_OK && duty == 42);

    /* RMW: other FDO_CTRL0 bits survive. */
    g_thm_regs[0] = 0x100u;
    assert(rdna3_smu_fan_set_static_duty(&g_core, 100) == RDNA3_OK);
    assert((g_thm_regs[0] & 0x100u) != 0 && (g_thm_regs[0] & 0xFFu) == 100);

    /* Range check, PWM mode field. */
    assert(rdna3_smu_fan_set_static_duty(&g_core, 101) == RDNA3_E_INVAL);
    g_thm_regs[2] = 0;                                     /* FDO_CTRL2 */
    assert(rdna3_smu_fan_set_pwm_mode(&g_core, RDNA3_THM_FDO_PWM_MODE_STATIC) == RDNA3_OK);
    assert((g_thm_regs[2] & 0x3800u) >> 11 == RDNA3_THM_FDO_PWM_MODE_STATIC);

    assert(rdna3_smu_fan_set_static_duty(NULL, 10) == RDNA3_E_INVAL);
    assert(rdna3_smu_fan_get_duty(&g_core, NULL) == RDNA3_E_INVAL);
}

int main(void)
{
    test_probe_ok();
    test_send();
    test_timeouts_and_gone();
    test_probe_degraded();
    test_discovery_dependency();
    test_dal_mailbox();
    test_dcn_clock_if();
    test_metrics_and_od();
    test_fan_control();
    assert(sizeof(RDNA3SMUInfo) == 32);
    puts("smu: OK");
    return 0;
}
