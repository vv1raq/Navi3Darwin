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
        default: g_pend_resp = RDNA3_SMU_RESP_UNKNOWN;
    }
    if (g_reject_msg && g_msg == g_reject_msg) g_pend_resp = g_reject_code;
    g_pending = 1; g_countdown = g_wait;
}

static int mr(void* c, uint8_t b, uint32_t o, uint32_t* v) {
    (void)c; assert(b == 5);
    if (g_gone) { *v = 0xFFFFFFFFu; return 0; }
    switch (o) {
        case R_RESP:
            if (g_pending && g_countdown-- <= 0) { g_resp = g_pend_resp; g_arg = g_pend_arg; g_pending = 0; }
            *v = g_resp; break;
        case R_ARG: assert(!g_pending); *v = g_arg; break;     /* result is only valid after the answer */
        default: assert(!"SMU code may only read the mailbox registers");
    }
    return 0;
}
static int mw(void* c, uint8_t b, uint32_t o, uint32_t v) {
    (void)c; assert(b == 5);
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
        default: assert(!"SMU code may only write the mailbox registers");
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
    g_ver = (1u << 24) | (78u << 16) | (10u << 8) | 3u;       /* program 1, v78.10.3 */
    g_ifver = 0x32; g_feat = 0x0000000200ABCDEFull;
    assert(rdna3_core_init(&g_core, &hal) == RDNA3_OK);
    assert(rdna3_core_probe(&g_core) == RDNA3_OK);

    g_core.ip_valid = 1;
    g_core.ip_info.numIPs = 2;
    memset(g_core.ip, 0, sizeof(g_core.ip));
    g_core.ip[0].hwID = RDNA3_HWID_GC; g_core.ip[0].numBase = 1; g_core.ip[0].major = 11; g_core.ip[0].base[0] = 0x1260;
    if (with_mp1) {
        g_core.ip[1].hwID = RDNA3_HWID_MP1; g_core.ip[1].numBase = 1; g_core.ip[1].base[0] = MP1_BASE;
        g_core.ip[1].major = mp1_major; g_core.ip[1].minor = 0; g_core.ip[1].revision = mp1_rev;
    } else {
        g_core.ip_info.numIPs = 1;
    }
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

int main(void)
{
    test_probe_ok();
    test_send();
    test_timeouts_and_gone();
    test_probe_degraded();
    test_discovery_dependency();
    assert(sizeof(RDNA3SMUInfo) == 32);
    puts("smu: OK");
    return 0;
}
