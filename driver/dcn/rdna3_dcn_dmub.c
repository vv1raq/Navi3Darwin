#include "rdna3_dcn_internal.h"

static int vram_rd32(rdna3_core_t* c, uint64_t off, uint32_t* v)
{
    return c->hal.mmio_read32(c->hal.ctx, c->vram_bar, (uint32_t)off, v) ? RDNA3_E_IO : RDNA3_OK;
}

static int vram_wr32(rdna3_core_t* c, uint64_t off, uint32_t v)
{
    return c->hal.mmio_write32(c->hal.ctx, c->vram_bar, (uint32_t)off, v) ? RDNA3_E_IO : RDNA3_OK;
}

static int dmub_window(rdna3_core_t* c, uint32_t base, const uint32_t reg[4], uint64_t addr,
                       uint32_t va, uint32_t size)
{
    int rc;
    TRY(wr(c, base, reg[0], (uint32_t)addr));
    TRY(wr(c, base, reg[1], (uint32_t)(addr >> 32)));
    TRY(wr(c, base, reg[2], va));
    /* TOP_ADDRESS is 29 bits wide, bit 31 enables the window. */
    return wr(c, base, reg[3], ((va + size - 1u) & 0x1FFFFFFFu) | 0x80000000u);
}

/* psp != 0: CW0/CW1 and SEC_CNTL belong to the PSP; p->inst and p->stack are ignored. */
static int dmub_boot(rdna3_core_t* c, const rdna3_dcn_dmub_params_t* p,
                     rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags, int psp)
{
    const int first = psp ? 2 : 0;
#define CW(n) { RDNA3_DCN_DMCUB_REGION3_CW##n##_OFFSET, RDNA3_DCN_DMCUB_REGION3_CW##n##_OFFSET_HIGH, \
                RDNA3_DCN_DMCUB_REGION3_CW##n##_BASE_ADDRESS, RDNA3_DCN_DMCUB_REGION3_CW##n##_TOP_ADDRESS }
    static const uint32_t regs[6][4] = { CW(0), CW(1), CW(3), CW(4), CW(5), CW(6) };
#undef CW
    static const uint32_t va[6] = { 0x60000000u, 0x61000000u, 0x63000000u, 0x64000000u,
                                    0x65000000u, 0x66000000u };
    dcn_loc_t l;
    uint32_t fb_base, fb_off;
    int rc;

    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_DMUB));
    if (!c || !p || !dmub) return RDNA3_E_INVAL;
    const rdna3_dcn_window_t* w[6] = { &p->inst, &p->stack, &p->bios, &p->mailbox, &p->trace, &p->state };
    for (int i = first; i < 6; i++)
        if (!w[i]->mc || !w[i]->size || (w[i]->mc & 0xFFu) || w[i]->size > 0x01000000u) return RDNA3_E_INVAL;
    if (p->mailbox.size < 2u * RDNA3_DCN_DMUB_RB_SIZE) return RDNA3_E_INVAL;
    if (!c->hal.mmio_write32 || !c->vram_aperture_valid || p->mailbox.mc < c->vram_fb_start)
        return RDNA3_E_NOTREADY;
    uint64_t ring_off = p->mailbox.mc - c->vram_fb_start;
    if (ring_off + p->mailbox.size > c->vram_visible || ring_off + p->mailbox.size > 0x100000000ull)
        return RDNA3_E_INVAL;
    memset(dmub, 0, sizeof(*dmub));
    TRY(dcn_locate(c, &l));
    TRY(rd(c, l.base, RDNA3_DCN_DCN_VM_FB_LOCATION_BASE, &fb_base));
    TRY(rd(c, l.base, RDNA3_DCN_DCN_VM_FB_OFFSET, &fb_off));
    uint64_t fbb = (uint64_t)(fb_base & 0xFFFFFFu) << 24, fbo = (uint64_t)(fb_off & 0xFFFFFFu) << 24;
    for (int i = first; i < 6; i++)
        if (w[i]->mc < fbb) return RDNA3_E_INVAL;

    /* Hold DMCUB in reset while the windows change. */
    TRY(rmw(c, l.base, RDNA3_DCN_DMCUB_CNTL2, 0, 1u));
    if (!psp) TRY(rmw(c, l.base, RDNA3_DCN_DMCUB_SEC_CNTL, 0, RDNA3_DCN_M_DMCUB_SEC_CNTL__DMCUB_SEC_RESET));
    TRY(rmw(c, l.base, RDNA3_DCN_DMCUB_CNTL, RDNA3_DCN_M_DMCUB_CNTL__DMCUB_ENABLE, 0));

    for (int i = first; i < 6; i++) {
        /* CW0/CW1 take FB-relative physical addresses, the rest take MC addresses. */
        uint64_t addr = i < 2 ? w[i]->mc - fbb + fbo : w[i]->mc;
        TRY(dmub_window(c, l.base, regs[i], addr, va[i], w[i]->size));
    }
    /* SEC_RESET off, MEM_UNIT_ID = 0x20 */
    if (!psp) TRY(rmw(c, l.base, RDNA3_DCN_DMCUB_SEC_CNTL,
            RDNA3_DCN_M_DMCUB_SEC_CNTL__DMCUB_SEC_RESET | 0x3F00u, 0x20u << 8));

    for (uint32_t i = 0; i < 2u * RDNA3_DCN_DMUB_RB_SIZE; i += 4) TRY(vram_wr32(c, ring_off + i, 0));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_INBOX1_BASE_ADDRESS, va[3]));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_INBOX1_SIZE, RDNA3_DCN_DMUB_RB_SIZE));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_INBOX1_RPTR, 0));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_INBOX1_WPTR, 0));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_OUTBOX1_BASE_ADDRESS, va[3] + RDNA3_DCN_DMUB_RB_SIZE));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_OUTBOX1_SIZE, RDNA3_DCN_DMUB_RB_SIZE));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_OUTBOX1_RPTR, 0));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_OUTBOX1_WPTR, 0));
    /* Region5 mirrors CW5 (trace buffer). */
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_REGION5_OFFSET, (uint32_t)p->trace.mc));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_REGION5_OFFSET_HIGH, (uint32_t)(p->trace.mc >> 32)));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_REGION5_TOP_ADDRESS, ((p->trace.size - 1u) & 0x1FFFFFFFu) | 0x80000000u));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_SCRATCH0, 0));
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_SCRATCH14, 0)); /* boot options */

    TRY(rmw(c, l.base, RDNA3_DCN_MMHUBBUB_SOFT_RESET, 0x100u /* DMUIF_SOFT_RESET */, 0));
    TRY(rmw(c, l.base, RDNA3_DCN_DMCUB_CNTL, 0, RDNA3_DCN_M_DMCUB_CNTL__DMCUB_ENABLE));
    TRY(rmw(c, l.base, RDNA3_DCN_DMCUB_CNTL2, 1u, 0));

    /* SCRATCH0 bit 0 (dal_fw) is set by firmware once it is running. */
    for (uint32_t i = 0; i < 1000; i++) {
        uint32_t st;
        TRY(rd(c, l.base, RDNA3_DCN_DMCUB_SCRATCH0, &st));
        if (st & 1u) {
            dmub->ring_off = ring_off;
            dmub->ready = 1;
            return RDNA3_OK;
        }
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

int rdna3_dcn_dmub_boot(rdna3_core_t* c, const rdna3_dcn_dmub_params_t* p,
                        rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags)
{
    return dmub_boot(c, p, dmub, bringup_flags, 0);
}

int rdna3_dcn_dmub_gpint_command(rdna3_core_t* c, uint32_t cmd, uint32_t param, uint32_t* out_response,
                                 uint32_t timeout_ms, uint32_t bringup_flags)
{
    dcn_loc_t l;
    uint32_t cntl, v;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_DMUB));
    if (!c || cmd > 0xFFFu || param > 0xFFFFu) return RDNA3_E_INVAL;
    TRY(dcn_locate(c, &l));
    TRY(rd(c, l.base, RDNA3_DCN_DMCUB_CNTL, &cntl));
    if (!(cntl & RDNA3_DCN_M_DMCUB_CNTL__DMCUB_ENABLE)) return RDNA3_E_NOTREADY;
    uint32_t req = param | (cmd << 16) | (1u << 28);
    TRY(wr(c, l.base, RDNA3_DCN_DMCUB_GPINT_DATAIN1, req));
    for (uint32_t i = 0; i < (timeout_ms ? timeout_ms : 100u); i++) {
        TRY(rd(c, l.base, RDNA3_DCN_DMCUB_GPINT_DATAIN1, &v));
        if (v == (req & 0x0FFFFFFFu))
            return out_response ? rd(c, l.base, RDNA3_DCN_DMCUB_SCRATCH7, out_response) : RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

/* Submit one DMUB_CMD__VBIOS command and wait until firmware consumes it. */
static int dmub_vbios(rdna3_core_t* c, uint32_t base, rdna3_dcn_dmub_t* d, uint8_t sub_type,
                      const void* payload, uint32_t len)
{
    uint8_t cmd[RDNA3_DCN_DMUB_CMD_SIZE] = {0};
    uint32_t hdr = 128u | ((uint32_t)sub_type << 8) | (len << 24), rptr = 0;
    int rc;
    memcpy(cmd, &hdr, 4);
    memcpy(cmd + 4, payload, len);
    for (uint32_t i = 0; i < sizeof(cmd); i += 4) {
        uint32_t dw;
        memcpy(&dw, cmd + i, 4);
        TRY(vram_wr32(c, d->ring_off + d->wptr + i, dw));
    }
    /* Read back to flush posted BAR writes before ringing the mailbox. */
    TRY(vram_rd32(c, d->ring_off + d->wptr, &rptr));
    d->wptr = (d->wptr + RDNA3_DCN_DMUB_CMD_SIZE) % RDNA3_DCN_DMUB_RB_SIZE;
    TRY(wr(c, base, RDNA3_DCN_DMCUB_INBOX1_WPTR, d->wptr));
    for (uint32_t i = 0; i < 1000; i++) {
        TRY(rd(c, base, RDNA3_DCN_DMCUB_INBOX1_RPTR, &rptr));
        if (rptr == d->wptr) return RDNA3_OK;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    d->ready = 0; /* ring state unknown: require a reboot of DMCUB */
    return RDNA3_E_TIMEDOUT;
}

/* ---- MPC ---- */

int rdna3_dcn_mpc_connect(rdna3_core_t* c, uint32_t dpp, uint32_t opp, uint32_t bringup_flags)
{
    const RDNA3IPEntry* e;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET));
    if (!c || dpp >= RDNA3_DCN_MAX_PIPES || opp >= RDNA3_DCN_MAX_PIPES) return RDNA3_E_INVAL;
    TRY(rdna3_ip_find(c, RDNA3_HWID_DMU, 0, &e));
    if (e->numBase <= RDNA3_DCN_MPC_BASE_IDX) return RDNA3_E_DATA;
    uint32_t base = e->base[RDNA3_DCN_MPC_BASE_IDX];
    TRY(rmw(c, base, RDNA3_DCN_MPCC_TOP_SEL(dpp), 0xFu, dpp));
    TRY(rmw(c, base, RDNA3_DCN_MPCC_BOT_SEL(dpp), 0xFu, 0xFu)); /* nothing below */
    TRY(rmw(c, base, RDNA3_DCN_MPCC_OPP_ID(dpp), 0xFu, opp));
    return rmw(c, base, RDNA3_DCN_MPC_OUT_MUX(opp), 0xFu, dpp);
}

/* ---- DIO / PHY ---- */

enum { VB_ENCODER = 0, VB_TRANSMITTER = 1 };
enum { TX_DISABLE = 0, TX_ENABLE = 1, TX_VSEMPH = 11 };

static int phy_transmitter(rdna3_core_t* c, uint32_t base, rdna3_dcn_dmub_t* d,
                           const rdna3_dcn_dp_config_t* k, uint8_t action, uint8_t mode_or_laneset)
{
    /* dmub_dig_transmitter_control_data_v1_7, 60 bytes */
    uint8_t p[60] = {0};
    uint32_t symclk_10khz = (uint32_t)k->link_rate * 2700u;
    p[0] = k->phy; p[1] = action; p[2] = mode_or_laneset; p[3] = k->lane_count;
    memcpy(p + 4, &symclk_10khz, 4);
    p[8] = (uint8_t)(k->hpd_inst + 1u);
    p[9] = (uint8_t)(1u << k->dig);
    p[10] = k->connector_obj_id;
    return dmub_vbios(c, base, d, VB_TRANSMITTER, p, sizeof(p));
}

static int __attribute__((unused)) dp_set_pattern(rdna3_core_t* c, uint32_t base, uint32_t dig, uint32_t tps)
{
    int rc;
    TRY(wr(c, base, RDNA3_DCN_DP_DPHY_TRAINING_PATTERN_SEL(dig), tps - 1u));
    return wr(c, base, RDNA3_DCN_DP_LINK_CNTL(dig), 0); /* training not complete */
}

/* One training phase: repeat until every lane reports `need`, applying sink-requested levels. */
static int __attribute__((unused)) dp_train_phase(rdna3_core_t* c, uint32_t base, rdna3_dcn_dmub_t* d,
                          const rdna3_dcn_dp_config_t* k, uint8_t dpcd_tps, uint8_t need, uint32_t flags)
{
    uint8_t set[4] = {0}, st[2], adj[2];
    int rc;
    TRY(dpcd_write_u8(c, k->aux_inst, 0x102, dpcd_tps, flags));
    for (int iter = 0; iter < 5; iter++) {
        for (uint32_t ln = 0; ln < k->lane_count; ln++)
            TRY(dpcd_write_u8(c, k->aux_inst, 0x103 + ln, set[ln], flags));
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
        TRY(rdna3_dcn_dpcd_read(c, k->aux_inst, 0x202, st, 2, flags));
        TRY(rdna3_dcn_dpcd_read(c, k->aux_inst, 0x206, adj, 2, flags));
        int ok = 1;
        for (uint32_t ln = 0; ln < k->lane_count; ln++)
            if (((st[ln / 2] >> ((ln & 1) * 4)) & need) != need) ok = 0;
        if (ok) return RDNA3_OK;
        for (uint32_t ln = 0; ln < k->lane_count; ln++) {
            uint8_t a = (uint8_t)(adj[ln / 2] >> ((ln & 1) * 4));
            uint8_t vs = a & 3u, pe = (a >> 2) & 3u;
            if (vs + pe > 3u) pe = (uint8_t)(3u - vs);
            set[ln] = (uint8_t)(vs | (vs == 3u ? 4u : 0u) | (pe << 3) | (pe == 3u ? 0x20u : 0u));
        }
        /* The VBIOS command takes one level for all lanes: use lane 0. */
        TRY(phy_transmitter(c, base, d, k, TX_VSEMPH, set[0]));
    }
    return RDNA3_E_TIMEDOUT;
}

int rdna3_dcn_dp_enable(rdna3_core_t* c __attribute__((unused)), rdna3_dcn_dmub_t* d __attribute__((unused)),
                        const rdna3_dcn_dp_config_t* k, uint32_t bringup_flags)
{
    /* INCOMPLETE: DP cold bring-up via DMUB lacks:
     * - UNIPHY/PHY programming (phy_transmitter stubs are incomplete, register offsets UNVERIFIED)
     * - DP DTO pixel clock programming depends on board-specific reference clocks
     * - VBIOS command sequence via DMUB is untested on hardware
     * - Link training PHY configuration (voltage swing/pre-emphasis) is stubbed
     * Returns RDNA3_E_UNSUPP until PHY programming is implemented and validated on hardware. */
    if ((bringup_flags & (RDNA3_DCN_BRINGUP_DMUB | RDNA3_DCN_BRINGUP_LINK | RDNA3_DCN_BRINGUP_MODESET)) == 0)
        return RDNA3_E_INVAL;
    if (!k) return RDNA3_E_INVAL;
    if (k->otg >= RDNA3_DCN_MAX_PIPES || k->opp >= RDNA3_DCN_MAX_PIPES || k->dpp >= RDNA3_DCN_MAX_PIPES ||
        k->dig > 4 || k->phy > 4 || k->aux_inst >= RDNA3_DCN_MAX_AUX || k->hpd_inst >= RDNA3_DCN_MAX_HPD ||
        k->bpc != 8 || !k->pixclk_100hz || k->pixclk_100hz > 40000000u ||
        !k->dprefclk_khz || k->dprefclk_khz > 4000000u ||
        (k->lane_count != 1 && k->lane_count != 2 && k->lane_count != 4) ||
        (k->link_rate != 0x06 && k->link_rate != 0x0A && k->link_rate != 0x14 && k->link_rate != 0x1E))
        return RDNA3_E_INVAL;
    /* Payload bandwidth check: 24 bpp over 8b/10b lanes. */
    if ((uint64_t)k->pixclk_100hz * 100u * 24u > (uint64_t)k->link_rate * 270000000u * k->lane_count * 8u / 10u)
        return RDNA3_E_INVAL;
    return RDNA3_E_UNSUPP;

#if 0  /* Full implementation disabled until PHY/DP link training is complete and validated */
    dcn_loc_t l;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_DMUB | RDNA3_DCN_BRINGUP_LINK |
                                     RDNA3_DCN_BRINGUP_MODESET));
    if (!c || !d || !k) return RDNA3_E_INVAL;
    if (!d->ready) return RDNA3_E_NOTREADY;
    if (k->otg >= RDNA3_DCN_MAX_PIPES || k->opp >= RDNA3_DCN_MAX_PIPES || k->dpp >= RDNA3_DCN_MAX_PIPES ||
        k->dig > 4 || k->phy > 4 || k->aux_inst >= RDNA3_DCN_MAX_AUX || k->hpd_inst >= RDNA3_DCN_MAX_HPD ||
        k->bpc != 8 || !k->pixclk_100hz || k->pixclk_100hz > 40000000u ||
        !k->dprefclk_khz || k->dprefclk_khz > 4000000u ||
        (k->lane_count != 1 && k->lane_count != 2 && k->lane_count != 4) ||
        (k->link_rate != 0x06 && k->link_rate != 0x0A && k->link_rate != 0x14 && k->link_rate != 0x1E))
        return RDNA3_E_INVAL;
    /* Payload bandwidth check: 24 bpp over 8b/10b lanes. */
    if ((uint64_t)k->pixclk_100hz * 100u * 24u > (uint64_t)k->link_rate * 270000000u * k->lane_count * 8u / 10u)
        return RDNA3_E_INVAL;
    TRY(dcn_locate(c, &l));

    TRY(rdna3_dcn_mpc_connect(c, k->dpp, k->opp, bringup_flags));
    /* OPTC: one segment from this OPP, other segments unused. */
    TRY(wr(c, l.base, RDNA3_DCN_OPTC_DATA_SOURCE(k->otg), 0xFFF00000u | ((uint32_t)k->opp << 16)));

    /* Pixel clock from the DP DTO (amdgpu dcn3x_program_pix_clk). */
    uint32_t dccg;
    TRY(dccg_base(c, &dccg));
    TRY(wr(c, dccg, RDNA3_DCN_DP_DTO_PHASE(k->otg), k->pixclk_100hz * 100u));
    TRY(wr(c, dccg, RDNA3_DCN_DP_DTO_MODULO(k->otg), k->dprefclk_khz * 1000u));
    /* DP_DTO_ENABLE, PIPE_DTO_SRC_SEL = DP DTO */
    TRY(rmw(c, dccg, RDNA3_DCN_OTG_PIXEL_RATE_CNTL(k->otg), 0x3000u, 0x1000u | 0x10u));

    /* dig_encoder_stream_setup_parameters_v1_5 */
    uint8_t es[12] = {0};
    uint32_t pclk_10khz = k->pixclk_100hz / 100u;
    es[0] = k->dig; es[1] = 0x0F /* STREAM_SETUP */; es[2] = 0 /* DP */; es[3] = k->lane_count;
    memcpy(es + 4, &pclk_10khz, 4);
    es[8] = 2 /* 8 bpc */; es[9] = k->link_rate;
    TRY(dmub_vbios(c, l.base, d, VB_ENCODER, es, sizeof(es)));

    TRY(rmw(c, l.base, RDNA3_DCN_DIG_FE_CNTL(k->dig), 0x7u, k->otg));
    TRY(phy_transmitter(c, l.base, d, k, TX_ENABLE, 0 /* DP */));

    /* Link training. */
    uint8_t cap[3];
    TRY(dpcd_write_u8(c, k->aux_inst, 0x600, 1, bringup_flags)); /* sink D0 */
    TRY(rdna3_dcn_dpcd_read(c, k->aux_inst, 0, cap, 3, bringup_flags));
    if (cap[1] < k->link_rate || (cap[2] & 0x1Fu) < k->lane_count) { rc = RDNA3_E_UNSUPP; goto fail; }
    if ((rc = dpcd_write_u8(c, k->aux_inst, 0x100, k->link_rate, bringup_flags))) goto fail;
    if ((rc = dpcd_write_u8(c, k->aux_inst, 0x101, (uint8_t)(k->lane_count | (cap[2] & 0x80u)), bringup_flags))) goto fail;
    if ((rc = dp_set_pattern(c, l.base, k->dig, 1))) goto fail;
    if ((rc = dp_train_phase(c, l.base, d, k, 0x21, 0x1, bringup_flags))) goto fail;
    if ((rc = dp_set_pattern(c, l.base, k->dig, 2))) goto fail;
    if ((rc = dp_train_phase(c, l.base, d, k, 0x22, 0x7, bringup_flags))) goto fail;
    if ((rc = dpcd_write_u8(c, k->aux_inst, 0x102, 0, bringup_flags))) goto fail;
    if ((rc = wr(c, l.base, RDNA3_DCN_DP_LINK_CNTL(k->dig), 0x10u /* TRAINING_COMPLETE */))) goto fail;

    /* M/N = stream clock / link symbol clock, then start the stream. */
    uint32_t m = (uint32_t)((uint64_t)0x8000u * (k->pixclk_100hz / 10u) / (k->link_rate * 27000u));
    if ((rc = rmw(c, l.base, RDNA3_DCN_DP_VID_TIMING(k->dig), 0x100u, 0))) goto fail;
    if ((rc = wr(c, l.base, RDNA3_DCN_DP_VID_N(k->dig), 0x8000u))) goto fail;
    if ((rc = wr(c, l.base, RDNA3_DCN_DP_VID_M(k->dig), m))) goto fail;
    if ((rc = rmw(c, l.base, RDNA3_DCN_DP_VID_TIMING(k->dig), 0, 0x100u))) goto fail;
    if ((rc = rmw(c, l.base, RDNA3_DCN_DP_STEER_FIFO(k->dig), 0, 1u))) goto fail;
    if ((rc = rmw(c, l.base, RDNA3_DCN_DP_STEER_FIFO(k->dig), 1u, 0))) goto fail;
    if ((rc = rmw(c, l.base, RDNA3_DCN_DP_VID_STREAM_CNTL(k->dig), 0, 1u))) goto fail;
    return RDNA3_OK;
fail:
    (void)phy_transmitter(c, l.base, d, k, TX_DISABLE, 0);
    return rc;
#endif
}

/* ---- DCCG / HUBBUB / DPP / OPP ---- */

int rdna3_dcn_dccg_set_dppclk(rdna3_core_t* c __attribute__((unused)), uint32_t dpp __attribute__((unused)),
                              uint32_t dppclk_khz __attribute__((unused)), uint32_t ref_dppclk_khz __attribute__((unused)),
                              uint32_t bringup_flags)
{
    /* INCOMPLETE: Returns RDNA3_E_UNSUPP. DPPCLK DTO programming without SMU clock programming.
     * DML does not calculate required DPPCLK; values supplied by caller may be incorrect. */
    if ((bringup_flags & RDNA3_DCN_BRINGUP_DCCG) == 0) return RDNA3_E_INVAL;
    return RDNA3_E_UNSUPP;

#if 0  /* Full implementation disabled until SMU clock programming and DML are complete */
    uint32_t base;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_DCCG));
    if (!c || dpp >= RDNA3_DCN_MAX_PIPES || !dppclk_khz || !ref_dppclk_khz || dppclk_khz > ref_dppclk_khz)
        return RDNA3_E_INVAL;
    TRY(dccg_base(c, &base));
    uint32_t phase = (uint32_t)((255ull * dppclk_khz + ref_dppclk_khz - 1u) / ref_dppclk_khz);
    TRY(wr(c, base, RDNA3_DCN_DPPCLK_DTO_PARAM(dpp), phase | (255u << 16)));
    return rmw(c, base, RDNA3_DCN_DPPCLK_DTO_CTRL, 0, 1u << (dpp * 4u));
#endif
}

static uint32_t __attribute__((unused)) wm_cycles(uint32_t ns, uint32_t refclk_mhz, uint32_t max)
{
    uint64_t v = (uint64_t)ns * refclk_mhz / 1000u;
    return v > max ? max : (uint32_t)v;
}

int rdna3_dcn_hubbub_set_watermarks(rdna3_core_t* c __attribute__((unused)),
                                    const rdna3_dcn_watermarks_t* w __attribute__((unused)),
                                    uint32_t refclk_mhz __attribute__((unused)), uint32_t bringup_flags)
{
    /* INCOMPLETE: Returns RDNA3_E_UNSUPP. Watermark values must come from DML (not ported).
     * Caller-supplied values may be incorrect and cause display underruns. */
    if ((bringup_flags & RDNA3_DCN_BRINGUP_MODESET) == 0) return RDNA3_E_INVAL;
    return RDNA3_E_UNSUPP;

#if 0  /* Full implementation disabled until DML is ported */
    dcn_loc_t l;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET));
    if (!c || !w || !refclk_mhz || refclk_mhz > 1000u || !w->urgent_ns || !w->urgent_latency_ns ||
        !w->sr_enter_ns || !w->sr_exit_ns || !w->uclk_pstate_ns || !w->fclk_pstate_ns)
        return RDNA3_E_INVAL;
    TRY(dcn_locate(c, &l));
    for (uint32_t s = 0; s < 4; s++) {
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_DATA_URGENCY_WATERMARK(s), wm_cycles(w->urgent_ns, refclk_mhz, 0x3fff)));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_REFCYC_PER_TRIP_TO_MEMORY(s), wm_cycles(w->urgent_latency_ns, refclk_mhz, 0x3fff)));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_ALLOW_SR_ENTER_WATERMARK(s), wm_cycles(w->sr_enter_ns, refclk_mhz, 0xffff)));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_ALLOW_SR_EXIT_WATERMARK(s), wm_cycles(w->sr_exit_ns, refclk_mhz, 0xffff)));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_UCLK_PSTATE_CHANGE_WATERMARK(s), wm_cycles(w->uclk_pstate_ns, refclk_mhz, 0xffff)));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_FCLK_PSTATE_CHANGE_WATERMARK(s), wm_cycles(w->fclk_pstate_ns, refclk_mhz, 0xffff)));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_FRAC_URG_BW_NOM(s), w->frac_urg_bw_nom));
        TRY(wr(c, l.base, RDNA3_DCN_DCHUBBUB_ARB_FRAC_URG_BW_FLIP(s), w->frac_urg_bw_flip));
    }
    return RDNA3_OK;
#endif
}

int rdna3_dcn_dpp_setup(rdna3_core_t* c __attribute__((unused)), uint32_t dpp __attribute__((unused)),
                        uint32_t width __attribute__((unused)), uint32_t height __attribute__((unused)),
                        uint32_t bringup_flags)
{
    /* INCOMPLETE: Returns RDNA3_E_UNSUPP. DPP setup is a stub (1:1 ARGB8888, scaler/CM bypass).
     * Real hardware needs proper CSC, gamma, scaler, LUT programming per mode. */
    if ((bringup_flags & RDNA3_DCN_BRINGUP_MODESET) == 0) return RDNA3_E_INVAL;
    return RDNA3_E_UNSUPP;

#if 0  /* Full implementation disabled until complete DPP programming is implemented */
    dcn_loc_t l;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET));
    if (!c || dpp >= RDNA3_DCN_MAX_PIPES || !width || !height || width > 0x3fffu || height > 0x3fffu)
        return RDNA3_E_INVAL;
    TRY(dcn_locate(c, &l));
    TRY(rmw(c, l.base, RDNA3_DCN_DPP_CONTROL(dpp), 0, 0x10u /* DPP_CLOCK_ENABLE */));
    TRY(wr(c, l.base, RDNA3_DCN_CNVC_SURFACE_PIXEL_FORMAT(dpp), RDNA3_DCN_FMT_ARGB8888));
    /* expansion, alpha, CNVC bypass off; identity crossbar */
    TRY(rmw(c, l.base, RDNA3_DCN_FORMAT_CONTROL(dpp), 0x3F003111u, 0));
    TRY(wr(c, l.base, RDNA3_DCN_CM_CONTROL(dpp), 1u /* CM_BYPASS */));
    TRY(rmw(c, l.base, RDNA3_DCN_SCL_MODE(dpp), 0x7u, 6u /* DSCL_BYPASS */));
    TRY(wr(c, l.base, RDNA3_DCN_RECOUT_START(dpp), 0));
    TRY(wr(c, l.base, RDNA3_DCN_RECOUT_SIZE(dpp), width | (height << 16)));
    return wr(c, l.base, RDNA3_DCN_MPC_SIZE(dpp), width | (height << 16));
#endif
}

int rdna3_dcn_opp_setup(rdna3_core_t* c __attribute__((unused)), uint32_t opp __attribute__((unused)),
                        uint32_t width __attribute__((unused)), uint32_t bringup_flags)
{
    /* INCOMPLETE: Returns RDNA3_E_UNSUPP. OPP/OPTC setup is a stub (RGB 8bpc, no ODM combine).
     * Real hardware needs proper bit-depth, dithering, FMT, and ODM programming per mode. */
    if ((bringup_flags & RDNA3_DCN_BRINGUP_MODESET) == 0) return RDNA3_E_INVAL;
    return RDNA3_E_UNSUPP;

#if 0  /* Full implementation disabled until complete OPP/OPTC programming is implemented */
    dcn_loc_t l;
    int rc;
    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_MODESET));
    if (!c || opp >= RDNA3_DCN_MAX_PIPES || !width || width > 0x1fffu) return RDNA3_E_INVAL;
    TRY(dcn_locate(c, &l));
    TRY(rmw(c, l.base, RDNA3_DCN_OPP_PIPE_CONTROL(opp), 0, 1u /* OPP_PIPE_CLOCK_EN */));
    TRY(wr(c, l.base, RDNA3_DCN_FMT_CONTROL(opp), 0));           /* RGB */
    TRY(wr(c, l.base, RDNA3_DCN_FMT_BIT_DEPTH_CONTROL(opp), 0)); /* no dithering/truncation */
    TRY(rmw(c, l.base, RDNA3_DCN_OPPBUF_CONTROL(opp), 0x0FF73FFFu, width));
    /* OPTC instance matches the OPP in this one-to-one pipe mapping. */
    return rmw(c, l.base, RDNA3_DCN_OPTC_WIDTH_CONTROL(opp), 0x1FFFu, width);
#endif
}

/* ---- DMUB firmware + VBIOS staging ---- */

static int vram_byte(rdna3_core_t* c, uint32_t off, uint8_t* out)
{
    uint32_t v;
    int rc = vram_rd32(c, off & ~3u, &v);
    if (!rc) *out = (uint8_t)(v >> ((off & 3u) * 8u));
    return rc;
}

/* Size of the VBIOS image the firmware left at VRAM offset 0 (as amdgpu_read_bios_from_vram). */
static int vbios_probe(rdna3_core_t* c, uint32_t* size)
{
    uint32_t w, p;
    int rc;
    TRY(vram_rd32(c, 0, &w));
    if ((w & 0xFFFFu) != 0xAA55u) return RDNA3_E_NOENT;
    uint32_t n = ((w >> 16) & 0xFFu) * 512u;
    TRY(vram_rd32(c, 0x48, &p));
    p &= 0xFFFFu; /* ATOM ROM header pointer */
    if (n < 0x200u || p + 8u > n) return RDNA3_E_DATA;
    for (uint32_t i = 0; i < 4; i++) {
        uint8_t b;
        TRY(vram_byte(c, p + 4u + i, &b));
        if (b != (uint8_t)"ATOM"[i]) return RDNA3_E_DATA;
    }
    *size = n;
    return RDNA3_OK;
}

static int dmub_range_free(rdna3_core_t* c, uint64_t off)
{
    const uint64_t end = off + RDNA3_DCN_DMUB_VRAM_SPAN;
    rdna3_dcn_info_t info;
    int rc;
    if (c->vram_layout) {
        rdna3_vram_region_t conflict;
        TRY(rdna3_vram_layout_check_visible(c->vram_layout, off, RDNA3_DCN_DMUB_VRAM_SPAN, &conflict));
    }
    for (uint32_t i = 0; i < c->vram_reserved_count && i < 4u; i++) {
        uint64_t s = c->vram_reserved[i].offset, n = c->vram_reserved[i].size;
        if (n && off < s + n && s < end) return RDNA3_E_NOSPC;
    }
    TRY(rdna3_dcn_probe(c, &info));
    for (uint32_t i = 0; i < RDNA3_DCN_MAX_PIPES; i++) {
        const rdna3_dcn_pipe_t* p = &info.pipe[i];
        if (!p->hubp_active || !p->in_vram) continue;
        uint64_t n = rdna3_dcn_surface_span_bytes(p);
        if (!n || (off < p->vram_offset + n && p->vram_offset < end)) return RDNA3_E_NOSPC;
    }
    return RDNA3_OK;
}

static int dmub_load(rdna3_core_t* c, const uint8_t* fw, uint32_t fw_len, uint64_t vram_offset,
                     rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags, int psp)
{
    /* Offsets inside the span. */
    enum { INST = 0, STACK = 0x200000, BIOS = 0x2C0000, MAIL = 0x3C0000, TRACE = 0x3D0000,
           STATE = 0x3E0000, END = 0x3F0000 };
    enum { PSP_HDR = 0x100, PSP_FOOTER = 0x100 };
    uint32_t bios_size = 0;
    int rc;

    TRY(check_bringup(bringup_flags, RDNA3_DCN_BRINGUP_DMUB));
    if (!c || !fw || !dmub || fw_len < 40u) return RDNA3_E_INVAL;
    if (!c->hal.mmio_read32 || !c->hal.mmio_write32 || c->vram_bar == 0xFF || !c->vram_aperture_valid)
        return RDNA3_E_NOTREADY;

    rdna3_fw_dmub_t dfw;
    rc = rdna3_fw_parse_dmub(fw, fw_len, &dfw);
    if (rc) return rc;
    uint32_t ucode_off = dfw.ucode_offset, inst = dfw.inst_const_bytes;
    if (inst <= PSP_HDR + PSP_FOOTER) return RDNA3_E_DATA;
    uint32_t code = inst - PSP_HDR - PSP_FOOTER;
    const uint8_t* src = fw + ucode_off + PSP_HDR;
    if (code > STACK - INST) return RDNA3_E_UNSUPP;

    if ((vram_offset & 0xFFFu) || vram_offset < RDNA3_VRAM_RESERVED_PREFIX ||
        vram_offset > 0x100000000ull - RDNA3_DCN_DMUB_VRAM_SPAN ||
        vram_offset + RDNA3_DCN_DMUB_VRAM_SPAN > c->vram_visible)
        return RDNA3_E_INVAL;
    TRY(vbios_probe(c, &bios_size));
    if (bios_size > MAIL - BIOS) return RDNA3_E_UNSUPP;
    TRY(dmub_range_free(c, vram_offset));

    for (uint32_t i = 0; i < END; i += 4) TRY(vram_wr32(c, vram_offset + i, 0));
    for (uint32_t i = 0; !psp && i < code; i += 4) {
        uint32_t dw = 0;
        memcpy(&dw, src + i, code - i < 4u ? code - i : 4u);
        TRY(vram_wr32(c, vram_offset + INST + i, dw));
    }
    for (uint32_t i = 0; i < bios_size; i += 4) {
        uint32_t dw;
        TRY(vram_rd32(c, i, &dw));
        TRY(vram_wr32(c, vram_offset + BIOS + i, dw));
    }
    uint32_t last;
    TRY(vram_rd32(c, vram_offset + BIOS + bios_size - 4u, &last)); /* flush */

    const uint64_t mc = c->vram_fb_start + vram_offset;
    rdna3_dcn_dmub_params_t p = {
        .inst    = { mc + INST,  code },
        .stack   = { mc + STACK, 0xA0000 },   /* 128 KB stack + 512 KB context */
        .bios    = { mc + BIOS,  bios_size },
        .mailbox = { mc + MAIL,  2u * RDNA3_DCN_DMUB_RB_SIZE },
        .trace   = { mc + TRACE, 0x10000 },
        .state   = { mc + STATE, 0x10000 },
    };
    return dmub_boot(c, &p, dmub, bringup_flags, psp);
}

int rdna3_dcn_dmub_load(rdna3_core_t* c, const uint8_t* fw, uint32_t fw_len, uint64_t vram_offset,
                        rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags)
{
    return dmub_load(c, fw, fw_len, vram_offset, dmub, bringup_flags, 0);
}

int rdna3_dcn_dmub_start_psp(rdna3_core_t* c, const uint8_t* fw, uint32_t fw_len, uint64_t vram_offset,
                             rdna3_dcn_dmub_t* dmub, uint32_t bringup_flags)
{
    return dmub_load(c, fw, fw_len, vram_offset, dmub, bringup_flags, 1);
}

/* ---- Mock SMU clock interface ---- */

