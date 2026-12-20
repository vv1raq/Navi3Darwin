#include "rdna3_smu.h"
#include <string.h>

/* Byte offsets of the three mailbox registers, resolved through IP discovery. */
typedef struct { uint32_t base, msg, arg, resp; } smu_regs_t;

static int smu_resolve(const rdna3_core_t* c, smu_regs_t* r)
{
    const RDNA3IPEntry* mp1;
    int rc = rdna3_ip_find(c, RDNA3_HWID_MP1, 0, &mp1);
    if (rc) return rc;
    if (mp1->major != RDNA3_SMU_MAJOR) return RDNA3_E_UNSUPP;
    if (mp1->numBase == 0) return RDNA3_E_DATA;

    r->base = mp1->base[0];
    r->msg  = (r->base + RDNA3_MP1_SMN_C2PMSG_66) * 4;     /* dwords -> bytes */
    r->arg  = (r->base + RDNA3_MP1_SMN_C2PMSG_82) * 4;
    r->resp = (r->base + RDNA3_MP1_SMN_C2PMSG_90) * 4;
    return RDNA3_OK;
}

/* Poll the response register until it is non-zero. All ones means the device is gone. */
static int smu_wait(rdna3_core_t* c, const smu_regs_t* r, uint32_t* resp)
{
    for (uint32_t i = 0; i < RDNA3_SMU_POLL_MAX; i++) {
        uint32_t v;
        int rc = rdna3_reg_read(c, r->resp, &v);
        if (rc) return rc;
        if (v == 0xFFFFFFFFu) return RDNA3_E_NODEV;
        if (v) { *resp = v; return RDNA3_OK; }
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

int rdna3_smu_send(rdna3_core_t* c, uint32_t msg, uint32_t arg, uint32_t* out, uint32_t* resp_out)
{
    smu_regs_t r;
    uint32_t resp = 0;
    int rc;

    if (!c) return RDNA3_E_INVAL;
    if (resp_out) *resp_out = 0;
    if (c->smu_busy) return RDNA3_E_BUSY;
    if ((rc = smu_resolve(c, &r))) return rc;

    c->smu_busy = 1;

    /* The previous message must have been answered before a new one is posted. */
    if ((rc = smu_wait(c, &r, &resp))) goto out;

    /* Order matters: clear the response, set the argument, and post the message last. */
    if ((rc = rdna3_reg_write(c, r.resp, 0))) goto out;
    if ((rc = rdna3_reg_write(c, r.arg, arg))) goto out;
    if ((rc = rdna3_reg_write(c, r.msg, msg))) goto out;

    if ((rc = smu_wait(c, &r, &resp))) goto out;
    if (resp_out) *resp_out = resp;
    if (resp != RDNA3_SMU_RESP_OK) { rc = RDNA3_E_REJECT; goto out; }

    if (out) rc = rdna3_reg_read(c, r.arg, out);
    else rc = RDNA3_OK;

out:
    c->smu_busy = 0;
    return rc;
}

int rdna3_smu_probe(rdna3_core_t* c)
{
    uint32_t ver = 0, ifver = 0, lo = 0, hi = 0, echo = 0;
    smu_regs_t r;
    RDNA3SMUInfo info;
    int rc;

    if (!c) return RDNA3_E_INVAL;
    c->smu_valid = 0;
    if ((rc = smu_resolve(c, &r))) return rc;

    memset(&info, 0, sizeof(info));
    {
        const RDNA3IPEntry* mp1;
        (void)rdna3_ip_find(c, RDNA3_HWID_MP1, 0, &mp1);     /* cannot fail: smu_resolve() found it */
        info.mp1Major = mp1->major; info.mp1Minor = mp1->minor; info.mp1Revision = mp1->revision;
    }
    info.mp1Base = r.base;

    /* Versions are mandatory: without them nothing else about the SMU can be trusted. */
    if ((rc = rdna3_smu_send(c, RDNA3_SMU_MSG_GET_SMU_VERSION, 0, &ver, NULL))) return rc;
    if (ver == 0) return RDNA3_E_DATA;
    if ((rc = rdna3_smu_send(c, RDNA3_SMU_MSG_GET_DRIVER_IF_VERSION, 0, &ifver, NULL))) return rc;
    info.smuVersion = ver;
    info.driverIfVersion = ifver;

    /* Best effort from here on: a failure only leaves the corresponding flag cleared. */
    if (!rdna3_smu_send(c, RDNA3_SMU_MSG_TEST, RDNA3_SMU_TEST_ARG, &echo, NULL) &&
        echo == RDNA3_SMU_TEST_ARG + 1)
        info.flags |= kRDNA3SMUFlagTestOK;

    if (!rdna3_smu_send(c, RDNA3_SMU_MSG_GET_RUNNING_FEAT_LOW, 0, &lo, NULL) &&
        !rdna3_smu_send(c, RDNA3_SMU_MSG_GET_RUNNING_FEAT_HIGH, 0, &hi, NULL)) {
        info.enabledFeatures = ((uint64_t)hi << 32) | lo;
        info.flags |= kRDNA3SMUFlagFeaturesValid;
    }

    c->smu_info = info;
    c->smu_valid = 1;
    return RDNA3_OK;
}

const char* rdna3_smu_resp_name(uint32_t resp)
{
    switch (resp) {
        case RDNA3_SMU_RESP_OK:      return "OK";
        case RDNA3_SMU_RESP_BUSY:    return "BUSY";
        case RDNA3_SMU_RESP_PREREQ:  return "PREREQ";
        case RDNA3_SMU_RESP_UNKNOWN: return "UNKNOWN_CMD";
        case RDNA3_SMU_RESP_FAILED:  return "FAILED";
        default:                     return "?";
    }
}
