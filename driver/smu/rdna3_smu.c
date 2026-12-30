#include "rdna3_smu.h"
#include "rdna3_gfx_internal.h"
#include <string.h>

/* Dword base of the THM block, resolved through IP discovery. */
uint32_t rdna3_thm_base(const rdna3_core_t* c)
{
    uint32_t base = 0;
    (void)rdna3_ip_base(c, RDNA3_HWID_THM, 0, 0, &base);
    return base;
}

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

/* ---- DAL (display) mailbox ---- */

/* Same protocol as the PPSMC mailbox, but through the display's own register
 * set: argument, response, message. The display clocks (dispclk/dppclk/dcfclk)
 * only answer here; the PPSMC mailbox returns FAILED for those messages. */
int rdna3_smu_dal_send(rdna3_core_t* c, uint32_t msg, uint32_t arg, uint32_t* out, uint32_t* resp_out)
{
    smu_regs_t r;
    uint32_t resp = 0;
    int rc;

    if (!c) return RDNA3_E_INVAL;
    if (resp_out) *resp_out = 0;
    if (c->smu_busy) return RDNA3_E_BUSY;
    if ((rc = smu_resolve(c, &r))) return rc;

    /* The DAL registers share the MP1 block, so the same base applies. */
    r.msg  = (r.base + RDNA3_MP1_SMN_C2PMSG_74) * 4;
    r.arg  = (r.base + RDNA3_MP1_SMN_C2PMSG_51) * 4;
    r.resp = (r.base + RDNA3_MP1_SMN_C2PMSG_52) * 4;

    c->smu_busy = 1;

    if ((rc = smu_wait(c, &r, &resp))) goto out;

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

/* ---- Driver table (metrics / OverDrive) ---- */

/* One 32-bit word of VRAM through the BAR0 aperture. */
static int vram_rd32(rdna3_core_t* c, uint64_t mc, uint32_t* v)
{
    if (!c->hal.mmio_read32 || c->vram_bar == 0xFF || !c->vram_aperture_valid) return RDNA3_E_NOTREADY;
    if (mc < c->vram_fb_start) return RDNA3_E_INVAL;
    uint64_t off = mc - c->vram_fb_start;
    if (off + 4u > c->vram_visible || off > 0xFFFFFFFFull) return RDNA3_E_INVAL;
    return c->hal.mmio_read32(c->hal.ctx, c->vram_bar, (uint32_t)off, v) ? RDNA3_E_IO : RDNA3_OK;
}

static int vram_wr32(rdna3_core_t* c, uint64_t mc, uint32_t v)
{
    if (!c->hal.mmio_write32 || c->vram_bar == 0xFF || !c->vram_aperture_valid) return RDNA3_E_NOTREADY;
    if (mc < c->vram_fb_start) return RDNA3_E_INVAL;
    uint64_t off = mc - c->vram_fb_start;
    if (off + 4u > c->vram_visible || off > 0xFFFFFFFFull) return RDNA3_E_INVAL;
    return c->hal.mmio_write32(c->hal.ctx, c->vram_bar, (uint32_t)off, v) ? RDNA3_E_IO : RDNA3_OK;
}

static int table_mc(rdna3_core_t* c, uint64_t* mc, uint32_t size)
{
    const RDNA3IPEntry* mp1;
    int rc;

    if (!c) return RDNA3_E_INVAL;
    if ((rc = rdna3_ip_find(c, RDNA3_HWID_MP1, 0, &mp1))) return rc;
    if (mp1->major != RDNA3_SMU_MAJOR) return RDNA3_E_UNSUPP;
    (void)rdna3_smu_set_driver_table_addr(c, 0);   /* make sure a previous address is not reused */

    /* Driver table window: a fixed reserved VRAM slot below GART, kept in the
     * BAR0-visible aperture. Reserved via the GMC layout so scanout and
     * firmware allocations cannot overlap it. */
    *mc = RDNA3_SMU_DRIVER_TABLE_MC;
    if (!c->vram_aperture_valid || *mc < c->vram_fb_start) return RDNA3_E_NOTREADY;
    if (*mc - c->vram_fb_start + size > c->vram_visible) return RDNA3_E_INVAL;
    return RDNA3_OK;
}

int rdna3_smu_set_driver_table_addr(rdna3_core_t* c, uint64_t mc_addr)
{
    if (!c) return RDNA3_E_INVAL;
    if (mc_addr & 0xFFFull) return RDNA3_E_INVAL;   /* SMU requires 4 KB alignment */

    int rc = rdna3_smu_send(c, RDNA3_SMU_MSG_SET_DRIVER_DRAM_ADDR_HIGH, (uint32_t)(mc_addr >> 32), NULL, NULL);
    if (rc) return rc;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_SET_DRIVER_DRAM_ADDR_LOW, (uint32_t)mc_addr, NULL, NULL);
}

int rdna3_smu_read_metrics(rdna3_core_t* c, rdna3_smu_metrics_t* out)
{
    uint64_t mc;
    uint32_t msg_rc;
    int rc;

    if (!out) return RDNA3_E_INVAL;
    if ((rc = table_mc(c, &mc, sizeof(*out)))) return rc;

    rc = rdna3_smu_send(c, RDNA3_SMU_MSG_TRANSFER_TABLE_SMU2DRAM,
                        RDNA3_SMU_TABLE_SMU_METRICS, NULL, &msg_rc);
    if (rc) return rc;

    /* Copy raw words instead of aliasing adjacent 16-bit fields through u32*. */
    for (uint32_t off = 0; off < sizeof(*out); off += 4)
        if ((rc = vram_rd32(c, mc + off, (uint32_t*)((uint8_t*)out + off)))) return rc;
    return RDNA3_OK;
}

int rdna3_smu_read_od_table(rdna3_core_t* c, rdna3_smu_od_table_t* out)
{
    uint64_t mc;
    int rc;

    if (!out) return RDNA3_E_INVAL;
    if ((rc = table_mc(c, &mc, sizeof(*out)))) return rc;

    rc = rdna3_smu_send(c, RDNA3_SMU_MSG_TRANSFER_TABLE_SMU2DRAM,
                        RDNA3_SMU_TABLE_OVERDRIVE, NULL, NULL);
    if (rc) return rc;

    for (uint32_t off = 0; off < sizeof(*out); off += 4)
        if ((rc = vram_rd32(c, mc + off, (uint32_t*)((uint8_t*)out + off)))) return rc;
    return RDNA3_OK;
}

int rdna3_smu_write_od_table(rdna3_core_t* c, const rdna3_smu_od_table_t* in)
{
    uint64_t mc;
    int rc;

    if (!in) return RDNA3_E_INVAL;
    if ((rc = table_mc(c, &mc, sizeof(*in)))) return rc;

    for (uint32_t off = 0; off < sizeof(*in); off += 4) {
        uint32_t w;
        memcpy(&w, (const uint8_t*)in + off, sizeof(w));
        if ((rc = vram_wr32(c, mc + off, w))) return rc;
    }
    /* Flush posted VRAM writes before the SMU DMA-reads the table. */
    {
        uint32_t dummy;
        (void)vram_rd32(c, mc, &dummy);
    }
    return rdna3_smu_send(c, RDNA3_SMU_MSG_TRANSFER_TABLE_DRAM2SMU,
                          RDNA3_SMU_TABLE_OVERDRIVE, NULL, NULL);
}

/* ---- DCN clock interface (display bring-up path) ---- */

/* PPCLK_e values used by the display path (smu_v13_0_0 driver IF). DISPCLK
 * requests go through the DAL mailbox; the PPSMC mailbox rejects them. */
#define RDNA3_SMU_PPCLK_DISPCLK 1
#define RDNA3_SMU_PPCLK_DPPCLK  2
#define RDNA3_SMU_PPCLK_DCFCLK  8

static int smu_dcn_set_dispclk(void* ctx, uint32_t khz) __attribute__((unused));
static int smu_dcn_set_dppclk(void* ctx, uint32_t pipe, uint32_t khz) __attribute__((unused));
static int smu_dcn_get_dispclk(void* ctx, uint32_t* out_khz) __attribute__((unused));

static int smu_dcn_set_dispclk(void* ctx, uint32_t khz)
{
    rdna3_core_t* c = (rdna3_core_t*)ctx;
    uint32_t mhz = khz / 1000u;
    if (!mhz) return RDNA3_E_INVAL;
    return rdna3_smu_dal_send(c, RDNA3_DALSMC_SET_HARD_MIN_BY_FREQ,
                              (RDNA3_SMU_PPCLK_DISPCLK << 16) | mhz, NULL, NULL);
}

static int smu_dcn_set_dppclk(void* ctx, uint32_t pipe, uint32_t khz)
{
    rdna3_core_t* c = (rdna3_core_t*)ctx;
    uint32_t mhz = khz / 1000u;
    if (!mhz || pipe >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    return rdna3_smu_dal_send(c, RDNA3_DALSMC_SET_HARD_MIN_BY_FREQ,
                              (RDNA3_SMU_PPCLK_DPPCLK << 16) | mhz, NULL, NULL);
}

static int smu_dcn_get_dispclk(void* ctx, uint32_t* out_khz)
{
    uint32_t levels = 0;
    int rc = rdna3_smu_dal_send((rdna3_core_t*)ctx, RDNA3_DALSMC_GET_DPM_FREQ_BY_INDEX,
                                0xFFu, &levels, NULL);   /* 0xFF: level count */
    if (rc) return rc;
    uint32_t top = 0;
    rc = rdna3_smu_dal_send((rdna3_core_t*)ctx, RDNA3_DALSMC_GET_DPM_FREQ_BY_INDEX,
                            levels ? levels - 1u : 0u, &top, NULL);
    if (rc) return rc;
    *out_khz = top * 1000u;
    return RDNA3_OK;
}

int rdna3_smu_dcn_clock_if(rdna3_core_t* core, rdna3_dcn_clock_if_t* out)
{
    if (!core || !out) return RDNA3_E_INVAL;
    memset(out, 0, sizeof(*out));
    out->ctx = core;
    out->set_dispclk_khz = smu_dcn_set_dispclk;
    out->set_dppclk_khz = smu_dcn_set_dppclk;
    out->get_dispclk_khz = smu_dcn_get_dispclk;
    return RDNA3_OK;
}

/* ---- THM fan control ---- */

static int thm_reg(rdna3_core_t* c, uint32_t off, uint32_t* v)
{
    return rdna3_reg_read(c, (rdna3_thm_base(c) + off) * 4, v);
}

static int thm_rmw(rdna3_core_t* c, uint32_t off, uint32_t mask, uint32_t val)
{
    uint32_t v;
    int rc = thm_reg(c, off, &v);
    if (rc) return rc;
    return rdna3_reg_write(c, (rdna3_thm_base(c) + off) * 4, (v & ~mask) | val);
}

int rdna3_smu_fan_set_static_duty(rdna3_core_t* c, uint8_t duty_percent)
{
    if (!c) return RDNA3_E_INVAL;
    if (duty_percent > 100) return RDNA3_E_INVAL;
    return thm_rmw(c, RDNA3_THM_CG_FDO_CTRL0, RDNA3_THM_FDO_STATIC_DUTY_MASK,
                   (uint32_t)duty_percent << RDNA3_THM_FDO_STATIC_DUTY_SHIFT);
}

int rdna3_smu_fan_set_pwm_mode(rdna3_core_t* c, uint8_t mode)
{
    if (!c) return RDNA3_E_INVAL;
    return thm_rmw(c, RDNA3_THM_CG_FDO_CTRL2, RDNA3_THM_FDO_PWM_MODE_MASK,
                   (uint32_t)mode << RDNA3_THM_FDO_PWM_MODE_SHIFT);
}

int rdna3_smu_fan_get_duty(const rdna3_core_t* c, uint8_t* duty_percent)
{
    uint32_t v;
    if (!c || !duty_percent) return RDNA3_E_INVAL;
    int rc = thm_reg((rdna3_core_t*)c, RDNA3_THM_CG_FDO_CTRL0, &v);
    if (rc) return rc;
    *duty_percent = (uint8_t)((v & RDNA3_THM_FDO_STATIC_DUTY_MASK) >> RDNA3_THM_FDO_STATIC_DUTY_SHIFT);
    return RDNA3_OK;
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

/* ---- DPM Clock Control ---- */

int rdna3_smu_set_soft_min_freq(rdna3_core_t* c, uint32_t ppclk, uint32_t mhz)
{
    if (!c || ppclk >= RDNA3_SMU_PPCLK_COUNT || mhz == 0) return RDNA3_E_INVAL;
    uint32_t arg = (ppclk << 16) | mhz;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_SET_SOFT_MIN_BY_FREQ, arg, NULL, NULL);
}

int rdna3_smu_set_hard_min_freq(rdna3_core_t* c, uint32_t ppclk, uint32_t mhz)
{
    if (!c || ppclk >= RDNA3_SMU_PPCLK_COUNT || mhz == 0) return RDNA3_E_INVAL;
    uint32_t arg = (ppclk << 16) | mhz;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_SET_HARD_MIN_BY_FREQ, arg, NULL, NULL);
}

int rdna3_smu_set_soft_max_freq(rdna3_core_t* c, uint32_t ppclk, uint32_t mhz)
{
    if (!c || ppclk >= RDNA3_SMU_PPCLK_COUNT || mhz == 0) return RDNA3_E_INVAL;
    uint32_t arg = (ppclk << 16) | mhz;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_SET_SOFT_MAX_BY_FREQ, arg, NULL, NULL);
}

int rdna3_smu_set_hard_max_freq(rdna3_core_t* c, uint32_t ppclk, uint32_t mhz)
{
    if (!c || ppclk >= RDNA3_SMU_PPCLK_COUNT || mhz == 0) return RDNA3_E_INVAL;
    uint32_t arg = (ppclk << 16) | mhz;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_SET_HARD_MAX_BY_FREQ, arg, NULL, NULL);
}

int rdna3_smu_get_dpm_level_count(rdna3_core_t* c, uint32_t ppclk, uint32_t* count)
{
    if (!c || !count || ppclk >= RDNA3_SMU_PPCLK_COUNT) return RDNA3_E_INVAL;
    uint32_t arg = (ppclk << 16) | 0xFFu;  /* index 0xFF = level count query */
    return rdna3_smu_send(c, RDNA3_SMU_MSG_GET_DPM_LEVEL_COUNT, arg, count, NULL);
}

int rdna3_smu_get_dpm_freq_by_index(rdna3_core_t* c, uint32_t ppclk, uint32_t index, uint32_t* mhz)
{
    if (!c || !mhz || ppclk >= RDNA3_SMU_PPCLK_COUNT) return RDNA3_E_INVAL;
    uint32_t arg = (ppclk << 16) | index;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_GET_DPM_FREQ_BY_INDEX, arg, mhz, NULL);
}

int rdna3_smu_get_dpm_voltage(rdna3_core_t* c, uint32_t ppclk, uint32_t* mv)
{
    if (!c || !mv || ppclk >= RDNA3_SMU_PPCLK_COUNT) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_GET_DPM_VOLTAGE, ppclk, mv, NULL);
}

/* ---- Power Profile Management ---- */

int rdna3_smu_get_power_profile_mode(rdna3_core_t* c, uint32_t* mode)
{
    if (!c || !mode) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_GET_POWER_PROFILE_MODE, 0, mode, NULL);
}

int rdna3_smu_set_power_profile_mode(rdna3_core_t* c, uint32_t mode)
{
    if (!c) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_SET_POWER_PROFILE_MODE, mode, NULL, NULL);
}

/* ---- GFXOFF Control ---- */

int rdna3_smu_enter_gfxoff(rdna3_core_t* c)
{
    if (!c) return RDNA3_E_INVAL;
    /* Request GFXOFF entry; SMU will coordinate with RLC PG/CG */
    return rdna3_smu_send(c, RDNA3_SMU_MSG_ENTER_GFXOFF, 0, NULL, NULL);
}

int rdna3_smu_exit_gfxoff(rdna3_core_t* c)
{
    if (!c) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_EXIT_GFXOFF, 0, NULL, NULL);
}

int rdna3_smu_notify_gfxoff_state(rdna3_core_t* c, uint8_t entering)
{
    if (!c) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_NOTIFY_GFXOFF_STATE, entering, NULL, NULL);
}

/* ---- PPT / TDC Limits ---- */

int rdna3_smu_set_ppt_limit(rdna3_core_t* c, uint32_t watts_x100)
{
    if (!c) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_SET_PPT_LIMIT, watts_x100, NULL, NULL);
}

int rdna3_smu_set_tdc_limit(rdna3_core_t* c, uint32_t amps_x100)
{
    if (!c) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_SET_TDC_LIMIT, amps_x100, NULL, NULL);
}

int rdna3_smu_get_thermal_limit(rdna3_core_t* c, int16_t* temp_c)
{
    if (!c || !temp_c) return RDNA3_E_INVAL;
    uint32_t out = 0;
    int rc = rdna3_smu_send(c, RDNA3_SMU_MSG_GET_THERMAL_LIMIT, 0, &out, NULL);
    if (rc) return rc;
    *temp_c = (int16_t)out;
    return RDNA3_OK;
}

/* ---- Fan Control via SMU ---- */

int rdna3_smu_set_fan_speed_rpm(rdna3_core_t* c, uint32_t rpm)
{
    if (!c) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_SET_FAN_SPEED_RPM, rpm, NULL, NULL);
}

int rdna3_smu_set_fan_speed_pwm(rdna3_core_t* c, uint8_t pwm_percent)
{
    if (!c) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_SET_FAN_SPEED_PWM, pwm_percent, NULL, NULL);
}

/* ---- PCIe Link Power Management ---- */

int rdna3_smu_set_pcie_speed_cap(rdna3_core_t* c, uint8_t target_speed)
{
    if (!c || target_speed < 1 || target_speed > 4) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_SET_PCIE_SPEED_CAP, target_speed, NULL, NULL);
}

int rdna3_smu_set_pcie_width_cap(rdna3_core_t* c, uint8_t target_width)
{
    if (!c) return RDNA3_E_INVAL;
    if (target_width != 1 && target_width != 2 && target_width != 4 &&
        target_width != 8 && target_width != 16) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_SET_PCIE_WIDTH_CAP, target_width, NULL, NULL);
}

int rdna3_smu_enable_l1_l2(rdna3_core_t* c, uint32_t l1_l2_mask)
{
    if (!c) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_ENABLE_L1_L2, l1_l2_mask, NULL, NULL);
}

/* ---- S0ix / Deep Sleep ---- */

int rdna3_smu_allow_s0ix(rdna3_core_t* c, uint8_t allow)
{
    if (!c) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_ALLOW_S0IX, allow, NULL, NULL);
}

int rdna3_smu_get_s0ix_status(rdna3_core_t* c, uint64_t* residency_us)
{
    if (!c || !residency_us) return RDNA3_E_INVAL;
    /* SMU returns 64-bit residency in two 32-bit halves via arg register */
    uint32_t lo = 0, hi = 0;
    int rc = rdna3_smu_send(c, RDNA3_SMU_MSG_GET_S0IX_STATUS, 0, &lo, NULL);
    if (rc) return rc;
    /* For 64-bit return, the SMU may use a different convention; try reading again */
    rc = rdna3_smu_send(c, RDNA3_SMU_MSG_GET_S0IX_STATUS, 1, &hi, NULL);
    if (rc) return rc;
    *residency_us = ((uint64_t)hi << 32) | lo;
    return RDNA3_OK;
}

/* ---- BACO (Bus Active, Chip Off) ---- */

int rdna3_smu_baco_enter(rdna3_core_t* c)
{
    if (!c) return RDNA3_E_INVAL;
    /* BACO entry: full dGPU power off while keeping PCIe link alive.
     * Requires: GFXOFF entered, display off, SMU firmware supports it. */
    return rdna3_smu_send(c, RDNA3_SMU_MSG_BACO_ENTER, 0, NULL, NULL);
}

int rdna3_smu_baco_exit(rdna3_core_t* c)
{
    if (!c) return RDNA3_E_INVAL;
    return rdna3_smu_send(c, RDNA3_SMU_MSG_BACO_EXIT, 0, NULL, NULL);
}

int rdna3_smu_get_baco_state(rdna3_core_t* c, uint8_t* state)
{
    if (!c || !state) return RDNA3_E_INVAL;
    uint32_t out = 0;
    int rc = rdna3_smu_send(c, RDNA3_SMU_MSG_GET_BACO_STATE, 0, &out, NULL);
    if (rc) return rc;
    *state = (uint8_t)out;
    return RDNA3_OK;
}

/* ---- RLC Power Gating (PG/CG) ---- */

/* RLC CGCG (Clock Gating) control registers (GC 11.0, base index 1) */
#define RDNA3_RLC_CGCG_CGLS_CTRL        0x2B86u
#define RDNA3_RLC_CGCG_CGLS_CTRL__CGCG_EN_MASK  0x00000001u
#define RDNA3_RLC_CGCG_CGLS_CTRL__CGCG_EN_SHIFT 0

#define RDNA3_RLC_PG_CNTL               0x2B84u
#define RDNA3_RLC_PG_CNTL__PG_EN_MASK   0x00000001u
#define RDNA3_RLC_PG_CNTL__PG_EN_SHIFT  0
#define RDNA3_RLC_PG_CNTL__SMU_HANDSHAKE_OFF_MASK  0x00000010u
#define RDNA3_RLC_PG_CNTL__SMU_HANDSHAKE_OFF_SHIFT 4

static int rlc_reg_read(rdna3_core_t* c, const rdna3_gfx_t* gfx, uint32_t reg, uint32_t* out)
{
    if (!c || !gfx || !gc_has_base1(gfx) || !out) return RDNA3_E_INVAL;
    uint32_t byte_off = (gfx->gc_base1 + reg) * 4u;
    return rdna3_reg_read(c, byte_off, out) ? RDNA3_E_IO : RDNA3_OK;
}

static int rlc_reg_write(rdna3_core_t* c, const rdna3_gfx_t* gfx, uint32_t reg, uint32_t val)
{
    if (!c || !gfx || !gc_has_base1(gfx)) return RDNA3_E_INVAL;
    uint32_t byte_off = (gfx->gc_base1 + reg) * 4u;
    return rdna3_reg_write(c, byte_off, val) ? RDNA3_E_IO : RDNA3_OK;
}

int rdna3_rlc_enable_cgcg(rdna3_core_t* c, const rdna3_gfx_t* gfx, uint8_t enable)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    uint32_t v = 0;
    int rc = rlc_reg_read(c, gfx, RDNA3_RLC_CGCG_CGLS_CTRL, &v);
    if (rc) return rc;
    if (enable) v |= RDNA3_RLC_CGCG_CGLS_CTRL__CGCG_EN_MASK;
    else        v &= ~RDNA3_RLC_CGCG_CGLS_CTRL__CGCG_EN_MASK;
    return rlc_reg_write(c, gfx, RDNA3_RLC_CGCG_CGLS_CTRL, v);
}

int rdna3_rlc_enable_pg(rdna3_core_t* c, const rdna3_gfx_t* gfx, uint8_t enable)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    uint32_t v = 0;
    int rc = rlc_reg_read(c, gfx, RDNA3_RLC_PG_CNTL, &v);
    if (rc) return rc;
    if (enable) v |= RDNA3_RLC_PG_CNTL__PG_EN_MASK;
    else        v &= ~RDNA3_RLC_PG_CNTL__PG_EN_MASK;
    return rlc_reg_write(c, gfx, RDNA3_RLC_PG_CNTL, v);
}

int rdna3_rlc_gfxoff_handshake(rdna3_core_t* c, const rdna3_gfx_t* gfx, uint8_t enable)
{
    if (!c || !gfx) return RDNA3_E_INVAL;
    uint32_t v = 0;
    int rc = rlc_reg_read(c, gfx, RDNA3_RLC_PG_CNTL, &v);
    if (rc) return rc;
    if (enable) v |= RDNA3_RLC_PG_CNTL__SMU_HANDSHAKE_OFF_MASK;
    else        v &= ~RDNA3_RLC_PG_CNTL__SMU_HANDSHAKE_OFF_MASK;
    return rlc_reg_write(c, gfx, RDNA3_RLC_PG_CNTL, v);
}
