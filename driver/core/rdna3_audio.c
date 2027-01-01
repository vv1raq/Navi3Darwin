/* RDNA 3 Audio: AZALIA (HD Audio) + ACP implementation */
#include "rdna3_audio.h"
#include "rdna3_psp.h"
#include "rdna3_gmc.h"
#include <string.h>

/* ============================================================================
 * AZALIA Implementation
 * ============================================================================ */

int rdna3_azalia_probe(rdna3_core_t* c, rdna3_azalia_t* az)
{
    const RDNA3IPEntry* ip = NULL;
    if (!c || !az) return RDNA3_E_INVAL;
    memset(az, 0, sizeof(*az));
    az->core = c;
    az->corb_dma_slot = az->rirb_dma_slot = az->dmapos_dma_slot = UINT32_MAX;
    for (unsigned i = 0; i < RDNA3_AZ_MAX_STREAMS; ++i) az->streams[i].dma_slot = UINT32_MAX;

    int rc = rdna3_ip_find(c, 13 /* RDNA3_HWID_AUDIO_AZ */, 0, &ip);
    if (rc) return rc;
    if (!ip->numBase) return RDNA3_E_DATA;

    az->az_base = ip->base[0];
    az->az_major = ip->major;
    az->az_minor = ip->minor;

    /* Read capabilities */
    rc = rdna3_azalia_reg_read(c, az, RDNA3_AZ_REG_GCAP, &az->gcap);
    if (rc) return rc;
    if (az->gcap == 0xFFFFFFFFu) return RDNA3_E_NODEV;

    uint32_t ver;
    rc = rdna3_azalia_reg_read(c, az, RDNA3_AZ_REG_VMAJ, &ver);
    if (rc) return rc;
    az->az_major = (uint8_t)ver;
    rc = rdna3_azalia_reg_read(c, az, RDNA3_AZ_REG_VMIN, &ver);
    if (rc) return rc;
    az->az_minor = (uint8_t)ver;
    rc = rdna3_azalia_reg_read(c, az, RDNA3_AZ_REG_OUTPAY, &az->out_payload);
    if (rc) return rc;
    rc = rdna3_azalia_reg_read(c, az, RDNA3_AZ_REG_INPAY, &az->in_payload);
    if (rc) return rc;

    return RDNA3_OK;
}

int rdna3_azalia_init(rdna3_core_t* c, rdna3_azalia_t* az, rdna3_gmc_t* gmc)
{
    if (!c || !az || !gmc || !gmc->ready) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    int rc;

    /* 1. Controller Reset */
    rc = rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_GCTL, 0);
    if (rc) return rc;
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);

    /* Wait for reset to complete */
    for (uint32_t i = 0; i < 100; i++) {
        uint32_t gctl = 0;
        rdna3_azalia_reg_read(c, az, RDNA3_AZ_REG_GCTL, &gctl);
        if ((gctl & RDNA3_AZ_GCTL_CRST) == 0) break;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }

    /* 2. Setup CORB (Command Output Ring Buffer) */
    az->corb_size = 256;
    rc = rdna3_dma_alloc(c, az->corb_size * sizeof(uint32_t), &az->corb_dma_slot, &az->corb_iova);
    if (rc) return rc;
    rc = rdna3_dma_pin(c, az->corb_dma_slot);
    if (rc) { rdna3_dma_free(c, az->corb_dma_slot); return rc; }
    void* opaque;
    rc = rdna3_dma_get(c, az->corb_dma_slot, &opaque);
    if (rc) { rdna3_dma_unpin(c, az->corb_dma_slot); rdna3_dma_free(c, az->corb_dma_slot); return rc; }
    az->corb_cpu = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!az->corb_cpu) { rdna3_dma_unpin(c, az->corb_dma_slot); rdna3_dma_free(c, az->corb_dma_slot); return RDNA3_E_UNSUPP; }
    memset(az->corb_cpu, 0, az->corb_size * sizeof(uint32_t));

    /* Program CORB registers */
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_CORBLBASE, (uint32_t)az->corb_iova);
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_CORBUBASE, (uint32_t)(az->corb_iova >> 32));
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_CORBSIZE, RDNA3_AZ_CORB_SIZE_256);
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_CORBWP, 0);
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_CORBRP, 0);
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_CORBCTL, 0x02);  /* Enable CORB, no interrupt */

    /* 3. Setup RIRB (Response Input Ring Buffer) */
    az->rirb_size = 256;
    rc = rdna3_dma_alloc(c, az->rirb_size * sizeof(uint32_t), &az->rirb_dma_slot, &az->rirb_iova);
    if (rc) return rc;
    rc = rdna3_dma_pin(c, az->rirb_dma_slot);
    if (rc) { rdna3_dma_free(c, az->rirb_dma_slot); return rc; }
    rc = rdna3_dma_get(c, az->rirb_dma_slot, &opaque);
    if (rc) { rdna3_dma_unpin(c, az->corb_dma_slot); rdna3_dma_free(c, az->corb_dma_slot); rdna3_dma_free(c, az->rirb_dma_slot); return rc; }
    az->rirb_cpu = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!az->rirb_cpu) { rdna3_dma_unpin(c, az->corb_dma_slot); rdna3_dma_free(c, az->corb_dma_slot); rdna3_dma_free(c, az->rirb_dma_slot); return RDNA3_E_UNSUPP; }
    memset(az->rirb_cpu, 0, az->rirb_size * sizeof(uint32_t));

    /* Program RIRB registers */
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_RIRBLBASE, (uint32_t)az->rirb_iova);
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_RIRBUBASE, (uint32_t)(az->rirb_iova >> 32));
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_RIRBSIZE, RDNA3_AZ_RIRB_SIZE_256);
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_RIRBWP, 0);
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_RINTCNT, 1);  /* Interrupt after 1 response */
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_RIRBCTL, 0x03);  /* Enable RIRB, response interrupt */

    /* 4. Setup DMA Position Buffer */
    rc = rdna3_dma_alloc(c, 4096, &az->dmapos_dma_slot, &az->dmapos_iova);
    if (rc) return rc;
    rc = rdna3_dma_pin(c, az->dmapos_dma_slot);
    if (rc) { rdna3_dma_free(c, az->dmapos_dma_slot); return rc; }
    rc = rdna3_dma_get(c, az->dmapos_dma_slot, &opaque);
    if (rc) { rdna3_dma_unpin(c, az->dmapos_dma_slot); rdna3_dma_free(c, az->dmapos_dma_slot); return rc; }
    az->dmapos_cpu = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!az->dmapos_cpu) { rdna3_dma_unpin(c, az->dmapos_dma_slot); rdna3_dma_free(c, az->dmapos_dma_slot); return RDNA3_E_UNSUPP; }
    memset(az->dmapos_cpu, 0, 4096);

    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_DPLBASE, (uint32_t)az->dmapos_iova);
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_DPUBASE, (uint32_t)(az->dmapos_iova >> 32));

    /* 5. Enable controller */
    uint32_t gctl = 0;
    rdna3_azalia_reg_read(c, az, RDNA3_AZ_REG_GCTL, &gctl);
    gctl |= RDNA3_AZ_GCTL_CRST | RDNA3_AZ_GCTL_UNSOL;
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_GCTL, gctl);

    /* Enable global interrupt */
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_INTCTL, 0xFFFFFFFFu);

    az->gmc = gmc;
    az->core = az->core ? az->core : NULL;  /* already set in probe */

    return RDNA3_OK;
}

int rdna3_azalia_start(rdna3_core_t* c, rdna3_azalia_t* az)
{
    if (!c || !az) return RDNA3_E_INVAL;

    /* Enable unsolicited responses */
    uint32_t gctl = 0;
    rdna3_azalia_reg_read(c, az, RDNA3_AZ_REG_GCTL, &gctl);
    gctl |= RDNA3_AZ_GCTL_UNSOL;
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_GCTL, gctl);

    /* Enable global interrupt */
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_INTCTL, 0xFFFFFFFFu);

    return RDNA3_OK;
}

int rdna3_azalia_stop(rdna3_core_t* c, rdna3_azalia_t* az)
{
    if (!c || !az) return RDNA3_E_INVAL;

    /* Stop all streams */
    for (uint32_t i = 0; i < RDNA3_AZ_MAX_STREAMS; i++) {
        if (az->streams[i].running) {
            rdna3_azalia_stream_stop(c, az, i);
        }
    }

    /* Disable controller */
    int rc = rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_GCTL, 0);
    return rc ? rc : rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_INTCTL, 0);
}

int rdna3_azalia_fini(rdna3_core_t* c, rdna3_azalia_t* az)
{
    if (!c || !az) return RDNA3_E_INVAL;

    if (!az->core) return RDNA3_OK;
    int rc = rdna3_azalia_stop(c, az);
    if (rc) return rc;

    /* Free CORB */
    if (az->corb_dma_slot < RDNA3_MAX_DMA) {
        rdna3_dma_unpin(c, az->corb_dma_slot);
        rdna3_dma_free(c, az->corb_dma_slot);
    }

    /* Free RIRB */
    if (az->rirb_dma_slot < RDNA3_MAX_DMA) {
        rdna3_dma_unpin(c, az->rirb_dma_slot);
        rdna3_dma_free(c, az->rirb_dma_slot);
    }

    /* Free DMA position buffer */
    if (az->dmapos_dma_slot < RDNA3_MAX_DMA) {
        rdna3_dma_unpin(c, az->dmapos_dma_slot);
        rdna3_dma_free(c, az->dmapos_dma_slot);
    }

    /* Close all streams */
    for (uint32_t i = 0; i < RDNA3_AZ_MAX_STREAMS; i++) {
        if (az->streams[i].dma_slot < RDNA3_MAX_DMA) {
            rdna3_dma_unpin(c, az->streams[i].dma_slot);
            rdna3_dma_free(c, az->streams[i].dma_slot);
        }
    }

    memset(az, 0, sizeof(*az));
    return RDNA3_OK;
}

/* ============================================================================
 * Codec Communication
 * ============================================================================ */

int rdna3_azalia_codec_send_verb(rdna3_core_t* c, rdna3_azalia_t* az,
                                 uint8_t codec_addr, uint32_t verb, uint32_t* response)
{
    if (!c || !az || codec_addr >= RDNA3_AZ_MAX_CODECS) return RDNA3_E_INVAL;

    /* Wait for CORB space */
    for (uint32_t i = 0; i < 1000; i++) {
        uint32_t wp = 0, rp = 0;
        rdna3_azalia_reg_read(c, az, RDNA3_AZ_REG_CORBWP, &wp);
        rdna3_azalia_reg_read(c, az, RDNA3_AZ_REG_CORBRP, &rp);
        if ((wp + 1) % az->corb_size != rp) break;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }

    /* Write verb to CORB: [31:28]=codec_addr, [27:20]=node_id, [19:8]=verb, [7:0]=payload */
    uint32_t corb_entry = (codec_addr << 28) | (verb & 0x0FFFFFFFu);
    az->corb_cpu[az->corb_wp] = corb_entry;
    az->corb_wp = (az->corb_wp + 1) % az->corb_size;
    rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_CORBWP, az->corb_wp);

    /* Wait for response in RIRB */
    if (response) {
        for (uint32_t i = 0; i < 1000; i++) {
            uint32_t rirb_wp = 0;
            rdna3_azalia_reg_read(c, az, RDNA3_AZ_REG_RIRBWP, &rirb_wp);
            if (rirb_wp != az->rirb_wp) {
                *response = az->rirb_cpu[az->rirb_wp];
                az->rirb_wp = (az->rirb_wp + 1) % az->rirb_size;
                rdna3_azalia_reg_write(c, az, RDNA3_AZ_REG_RIRBWP, az->rirb_wp);
                return RDNA3_OK;
            }
            if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
        }
        return RDNA3_E_TIMEDOUT;
    }

    return RDNA3_OK;
}

int rdna3_azalia_codec_read_param(rdna3_core_t* c, rdna3_azalia_t* az,
                                  uint8_t codec_addr, uint8_t node_id,
                                  uint16_t param, uint32_t* value)
{
    if (!c || !az || !value || codec_addr >= RDNA3_AZ_MAX_CODECS) return RDNA3_E_INVAL;

    uint32_t verb = (node_id << 20) | (RDNA3_AZ_VERB_GET_PARAMETER << 8) | param;
    uint32_t response = 0;
    int rc = rdna3_azalia_codec_send_verb(c, az, codec_addr, verb, &response);
    if (rc) return rc;
    *value = response;
    return RDNA3_OK;
}

/* ============================================================================
 * Stream Management
 * ============================================================================ */

int rdna3_azalia_stream_open(rdna3_core_t* c, rdna3_azalia_t* az,
                             uint32_t stream_id, uint32_t stream_tag,
                             uint32_t format, uint32_t channels,
                             uint32_t rate, uint32_t bits)
{
    if (!c || !az || stream_id >= RDNA3_AZ_MAX_STREAMS) return RDNA3_E_INVAL;
    if (az->streams[stream_id].running) return RDNA3_E_BUSY;

    rdna3_audio_stream_t* s = &az->streams[stream_id];
    s->stream_id = stream_id;
    s->stream_tag = stream_tag;
    s->format = format;
    s->channels = channels;
    s->rate = rate;
    s->bits_per_sample = bits;
    s->running = 0;

    /* Allocate BDL (Buffer Descriptor List) - max 256 entries */
    s->bdl_entries = 256;
    uint64_t bdl_size = s->bdl_entries * 16;  /* 16 bytes per BDL entry */
    int rc = rdna3_dma_alloc(c, bdl_size, &s->dma_slot, &s->dma_iova);
    if (rc) return rc;
    void* opaque;
    rc = rdna3_dma_get(c, s->dma_slot, &opaque);
    if (rc) { rdna3_dma_free(c, s->dma_slot); return rc; }
    s->dma_cpu = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!s->dma_cpu) { rdna3_dma_free(c, s->dma_slot); return RDNA3_E_UNSUPP; }
    memset(s->dma_cpu, 0, bdl_size);
    s->bdl_addr = s->dma_iova;

    if (rdna3_dma_pin(c, s->dma_slot)) { rdna3_dma_free(c, s->dma_slot); return RDNA3_E_NOSPC; }

    s->stream_tag = stream_tag;
    s->format = format;
    s->channels = channels;
    s->rate = rate;
    s->bits_per_sample = bits;

    az->stream_count++;
    return RDNA3_OK;
}

int rdna3_azalia_stream_close(rdna3_core_t* c, rdna3_azalia_t* az,
                              uint32_t stream_id)
{
    if (!c || !az || stream_id >= RDNA3_AZ_MAX_STREAMS) return RDNA3_E_INVAL;

    rdna3_audio_stream_t* s = &az->streams[stream_id];
    if (!s->running && s->dma_slot >= RDNA3_MAX_DMA) return RDNA3_E_NOENT;

    rdna3_azalia_stream_stop(c, az, stream_id);

    if (s->dma_slot < RDNA3_MAX_DMA) {
        rdna3_dma_unpin(c, s->dma_slot);
        rdna3_dma_free(c, s->dma_slot);
        s->dma_slot = RDNA3_MAX_DMA;
        s->dma_cpu = NULL;
    }
    memset(s, 0, sizeof(*s));
    s->dma_slot = UINT32_MAX;
    if (az->stream_count > 0) az->stream_count--;
    return RDNA3_OK;
}

int rdna3_azalia_stream_start(rdna3_core_t* c, rdna3_azalia_t* az,
                              uint32_t stream_id)
{
    if (!c || !az || stream_id >= RDNA3_AZ_MAX_STREAMS) return RDNA3_E_INVAL;

    rdna3_audio_stream_t* s = &az->streams[stream_id];
    if (!s->bdl_addr || s->running) return RDNA3_E_INVAL;

    /* Configure stream format */
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_FORMAT, s->format);

    /* Set stream tag */
    uint32_t ctl = 0;
    rdna3_azalia_stream_reg_read(c, az, stream_id, RDNA3_AZ_SD_REG_SD_CTL, &ctl);
    ctl = (ctl & ~0xF00u) | (s->stream_tag << 8);
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_CTL, ctl);

    /* Set BDL address */
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_BDLPL, (uint32_t)s->bdl_addr);
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_BDLPU, (uint32_t)(s->bdl_addr >> 32));

    /* Set cyclic buffer length */
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_CBL, s->buffer_size);

    /* Set LVI (Last Valid Index) */
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_LVI, s->bdl_entries - 1);

    /* Enable interrupts */
    uint32_t ctl_new = 0;
    rdna3_azalia_stream_reg_read(c, az, stream_id, RDNA3_AZ_SD_REG_SD_CTL, &ctl_new);
    ctl_new |= RDNA3_AZ_SD_CTL_IOCE | RDNA3_AZ_SD_CTL_FEIE | RDNA3_AZ_SD_CTL_DEIE;
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_CTL, ctl_new);

    /* Start DMA */
    ctl_new |= RDNA3_AZ_SD_CTL_RUN;
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_CTL, ctl_new);

    s->running = 1;
    return RDNA3_OK;
}

int rdna3_azalia_stream_stop(rdna3_core_t* c, rdna3_azalia_t* az,
                             uint32_t stream_id)
{
    if (!c || !az || stream_id >= RDNA3_AZ_MAX_STREAMS) return RDNA3_E_INVAL;

    rdna3_audio_stream_t* s = &az->streams[stream_id];
    if (!s->running) return RDNA3_OK;

    /* Clear RUN bit */
    uint32_t ctl = 0;
    rdna3_azalia_stream_reg_read(c, az, stream_id, RDNA3_AZ_SD_REG_SD_CTL, &ctl);
    ctl &= ~RDNA3_AZ_SD_CTL_RUN;
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_CTL, ctl);

    /* Wait for stream to stop */
    for (uint32_t i = 0; i < 100; i++) {
        uint32_t sts = 0;
        rdna3_azalia_stream_reg_read(c, az, stream_id, RDNA3_AZ_SD_REG_SD_STS, &sts);
        if ((sts & RDNA3_AZ_SD_STS_FIFORDY) == 0) break;
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }

    /* Stream reset */
    ctl |= RDNA3_AZ_SD_CTL_SRST;
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_CTL, ctl);
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    ctl &= ~RDNA3_AZ_SD_CTL_SRST;
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_CTL, ctl);

    s->running = 0;
    return RDNA3_OK;
}

int rdna3_azalia_stream_set_buffer(rdna3_core_t* c, rdna3_azalia_t* az,
                                   uint32_t stream_id, uint64_t bdl_addr,
                                   uint32_t bdl_entries, uint32_t buffer_size)
{
    if (!c || !az || stream_id >= RDNA3_AZ_MAX_STREAMS) return RDNA3_E_INVAL;

    rdna3_audio_stream_t* s = &az->streams[stream_id];
    if (!s->running) return RDNA3_E_NOTREADY;

    s->bdl_addr = bdl_addr;
    s->bdl_entries = bdl_entries;
    s->buffer_size = buffer_size;

    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_BDLPL, (uint32_t)bdl_addr);
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_BDLPU, (uint32_t)(bdl_addr >> 32));
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_CBL, buffer_size);
    rdna3_azalia_stream_reg_write(c, az, stream_id, RDNA3_AZ_SD_REG_SD_LVI, bdl_entries - 1);

    return RDNA3_OK;
}

/* ============================================================================
 * HDMI/DP Audio Support
 * ============================================================================ */

int rdna3_azalia_hdmi_enable(rdna3_core_t* c, rdna3_azalia_t* az,
                             uint8_t codec_addr, uint8_t pin_nid,
                             uint32_t stream_tag, uint32_t channels)
{
    if (!c || !az || codec_addr >= RDNA3_AZ_MAX_CODECS) return RDNA3_E_INVAL;

    /* Set pin widget control: enable output, set stream tag */
    uint32_t verb = (pin_nid << 20) | (RDNA3_AZ_VERB_SET_PIN_WIDGET_CONTROL << 8) |
                    (0x40 | (stream_tag << 4) | (channels - 1));  /* OUT_EN | stream | channels */
    return rdna3_azalia_codec_send_verb(c, az, codec_addr, verb, NULL);
}

int rdna3_azalia_hdmi_disable(rdna3_core_t* c, rdna3_azalia_t* az,
                              uint8_t codec_addr, uint8_t pin_nid)
{
    if (!c || !az || codec_addr >= RDNA3_AZ_MAX_CODECS) return RDNA3_E_INVAL;

    /* Disable pin widget */
    uint32_t verb = (pin_nid << 20) | (RDNA3_AZ_VERB_SET_PIN_WIDGET_CONTROL << 8) | 0x00;
    return rdna3_azalia_codec_send_verb(c, az, codec_addr, verb, NULL);
}

/* ============================================================================
 * ACP Implementation
 * ============================================================================ */

int rdna3_acp_probe(rdna3_core_t* c, rdna3_acp_t* acp)
{
    const RDNA3IPEntry* ip = NULL;
    if (!c || !acp) return RDNA3_E_INVAL;
    memset(acp, 0, sizeof(*acp));
    acp->core = c;
    acp->shmem_dma_slot = acp->dma_desc_dma_slot = UINT32_MAX;

    int rc = rdna3_ip_find(c, 14 /* RDNA3_HWID_ACP */, 0, &ip);
    if (rc) return rc;
    if (!ip->numBase) return RDNA3_E_DATA;

    acp->acp_base = ip->base[0];
    acp->acp_major = ip->major;
    acp->acp_minor = ip->minor;
    acp->acp_revision = ip->revision;

    /* Read firmware version */
    rc = rdna3_acp_reg_read(c, acp, RDNA3_ACP_REG_FW_VERSION, &acp->fw_version);
    if (rc) return rc;
    if (acp->fw_version == 0xFFFFFFFFu) return RDNA3_E_NODEV;

    rc = rdna3_acp_reg_read(c, acp, RDNA3_ACP_REG_FW_STATUS, &acp->fw_status);
    if (rc) return rc;

    return RDNA3_OK;
}

int rdna3_acp_init(rdna3_core_t* c, rdna3_acp_t* acp, rdna3_gmc_t* gmc,
                   uint32_t shmem_size, uint32_t dma_desc_count)
{
    if (!c || !acp || !gmc || !gmc->ready) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    /* 1. Soft reset */
    int rc = rdna3_acp_reg_write(c, acp, RDNA3_ACP_REG_SOFT_RESET, 1);
    if (rc) return rc;
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 10);
    rc = rdna3_acp_reg_write(c, acp, RDNA3_ACP_REG_SOFT_RESET, 0);
    if (rc) return rc;
    if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 10);

    /* 2. Setup shared memory */
    acp->shmem_size = shmem_size ? shmem_size : (64 << 10);  /* Default 64 KB */
    uint32_t slot = 0;
    uint64_t iova = 0;
    rc = rdna3_dma_alloc(c, acp->shmem_size, &slot, &iova);
    if (rc) return rc;
    rc = rdna3_dma_pin(c, slot);
    if (rc) { rdna3_dma_free(c, slot); return rc; }
    void* opaque;
    rc = rdna3_dma_get(c, slot, &opaque);
    if (rc) { rdna3_dma_unpin(c, slot); rdna3_dma_free(c, slot); return rc; }
    acp->shmem_cpu = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!acp->shmem_cpu) { rdna3_dma_unpin(c, slot); rdna3_dma_free(c, slot); return RDNA3_E_UNSUPP; }
    memset(acp->shmem_cpu, 0, acp->shmem_size);
    acp->shmem_dma_slot = slot;
    acp->shmem_iova = iova;

    rdna3_acp_reg_write(c, acp, RDNA3_ACP_REG_SHARED_MEM_BASE, (uint32_t)iova);
    rdna3_acp_reg_write(c, acp, RDNA3_ACP_REG_SHARED_MEM_SIZE, acp->shmem_size);

    /* 3. Setup DMA descriptors */
    acp->dma_desc_count = dma_desc_count ? dma_desc_count : 64;
    rc = rdna3_dma_alloc(c, acp->dma_desc_count * sizeof(rdna3_acp_dma_desc_t),
                         &acp->dma_desc_dma_slot, &acp->dma_desc_iova);
    if (rc) return rc;
    rc = rdna3_dma_pin(c, acp->dma_desc_dma_slot);
    if (rc) { rdna3_dma_free(c, acp->dma_desc_dma_slot); return rc; }
    opaque = NULL;
    rc = rdna3_dma_get(c, acp->dma_desc_dma_slot, &opaque);
    if (rc) { rdna3_dma_unpin(c, acp->dma_desc_dma_slot); rdna3_dma_free(c, acp->dma_desc_dma_slot); return rc; }
    acp->dma_desc_cpu = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!acp->dma_desc_cpu) { rdna3_dma_unpin(c, acp->dma_desc_dma_slot); rdna3_dma_free(c, acp->dma_desc_dma_slot); return RDNA3_E_UNSUPP; }
    memset(acp->dma_desc_cpu, 0, acp->dma_desc_count * sizeof(rdna3_acp_dma_desc_t));

    rdna3_acp_reg_write(c, acp, RDNA3_ACP_REG_DMA_DESCRIPTOR_BASE, (uint32_t)acp->dma_desc_iova);
    rdna3_acp_reg_write(c, acp, RDNA3_ACP_REG_DMA_DESCRIPTOR_COUNT, acp->dma_desc_count);
    rdna3_acp_reg_write(c, acp, RDNA3_ACP_REG_DMA_WRITE_POINTER, 0);
    rdna3_acp_reg_write(c, acp, RDNA3_ACP_REG_DMA_READ_POINTER, 0);

    /* 4. Enable interrupts */
    rdna3_acp_reg_write(c, acp, RDNA3_ACP_REG_INT_ENABLE, 0xFFFFFFFFu);

    return RDNA3_OK;
}

int rdna3_acp_load_firmware(rdna3_core_t* c, rdna3_acp_t* acp,
                            uint32_t dma_slot, uint32_t blob_size)
{
    if (!c || !acp || dma_slot >= RDNA3_MAX_DMA) return RDNA3_E_INVAL;
    if (!c->dma[dma_slot].used) return RDNA3_E_NOENT;
    if (blob_size == 0 || blob_size > c->dma[dma_slot].size) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    void* opaque;
    int rc = rdna3_dma_get(c, dma_slot, &opaque);
    if (rc) return rc;
    uint8_t* fw = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!fw) return RDNA3_E_UNSUPP;

    /* Validate firmware header (ACP firmware format) */
    /* For now, assume valid and copy to shared memory */
    if (blob_size > acp->shmem_size) return RDNA3_E_INVAL;

    memcpy(acp->shmem_cpu, fw, blob_size);

    /* Send LOAD_FW command via mailbox */
    uint32_t response = 0;
    rc = rdna3_acp_mbox_send(c, acp, RDNA3_ACP_MBOX_CMD_LOAD_FW, blob_size, &response);
    if (rc) return rc;
    if (response != 0) return RDNA3_E_REJECT;

    return RDNA3_OK;
}

int rdna3_acp_start(rdna3_core_t* c, rdna3_acp_t* acp)
{
    if (!c || !acp) return RDNA3_E_INVAL;

    uint32_t response = 0;
    int rc = rdna3_acp_mbox_send(c, acp, RDNA3_ACP_MBOX_CMD_START_DSP, 0, &response);
    if (rc) return rc;
    if (response != 0) return RDNA3_E_REJECT;

    acp->dsp_running = 1;
    return RDNA3_OK;
}

int rdna3_acp_stop(rdna3_core_t* c, rdna3_acp_t* acp)
{
    if (!c || !acp) return RDNA3_E_INVAL;

    if (!acp->dsp_running) return RDNA3_OK;

    uint32_t response = 0;
    int rc = rdna3_acp_mbox_send(c, acp, RDNA3_ACP_MBOX_CMD_STOP_DSP, 0, &response);
    if (rc) return rc;

    acp->dsp_running = 0;
    return RDNA3_OK;
}

int rdna3_acp_fini(rdna3_core_t* c, rdna3_acp_t* acp)
{
    if (!c || !acp) return RDNA3_E_INVAL;

    if (!acp->core) return RDNA3_OK;
    int rc = rdna3_acp_stop(c, acp);
    if (rc) return rc;

    /* Free shared memory */
    if (acp->shmem_dma_slot < RDNA3_MAX_DMA) {
        rdna3_dma_unpin(c, acp->shmem_dma_slot);
        rdna3_dma_free(c, acp->shmem_dma_slot);
    }

    /* Free DMA descriptors */
    if (acp->dma_desc_dma_slot < RDNA3_MAX_DMA) {
        rdna3_dma_unpin(c, acp->dma_desc_dma_slot);
        rdna3_dma_free(c, acp->dma_desc_dma_slot);
    }

    memset(acp, 0, sizeof(*acp));
    return RDNA3_OK;
}

/* ============================================================================
 * ACP Mailbox Communication
 * ============================================================================ */

int rdna3_acp_mbox_send(rdna3_core_t* c, rdna3_acp_t* acp,
                        uint32_t cmd, uint32_t data, uint32_t* response)
{
    if (!c || !acp) return RDNA3_E_INVAL;

    /* Wait for mailbox ready */
    for (uint32_t i = 0; i < 1000; i++) {
        uint32_t status = 0;
        rdna3_acp_reg_read(c, acp, RDNA3_ACP_REG_MAILBOX_STATUS, &status);
        if ((status & 1) == 0) break;  /* Ready */
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }

    /* Write data and command */
    rdna3_acp_reg_write(c, acp, RDNA3_ACP_REG_MAILBOX_DATA, data);
    rdna3_acp_reg_write(c, acp, RDNA3_ACP_REG_MAILBOX_CMD, cmd);

    /* Wait for response */
    for (uint32_t i = 0; i < 1000; i++) {
        uint32_t status = 0;
        rdna3_acp_reg_read(c, acp, RDNA3_ACP_REG_MAILBOX_STATUS, &status);
        if (status & 2) {  /* Response ready */
            uint32_t resp = 0;
            rdna3_acp_reg_read(c, acp, RDNA3_ACP_REG_MAILBOX_DATA, &resp);
            if (response) *response = resp;
            return RDNA3_OK;
        }
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }

    return RDNA3_E_TIMEDOUT;
}

/* ============================================================================
 * ACP Feature Control
 * ============================================================================ */

int rdna3_acp_enable_feature(rdna3_core_t* c, rdna3_acp_t* acp,
                             uint32_t feature)
{
    if (!c || !acp) return RDNA3_E_INVAL;
    if (!acp->dsp_running) return RDNA3_E_NOTREADY;

    uint32_t response = 0;
    int rc = rdna3_acp_mbox_send(c, acp, RDNA3_ACP_MBOX_CMD_ENABLE_FEATURE, feature, &response);
    if (rc) return rc;
    if (response != 0) return RDNA3_E_REJECT;

    acp->enabled_features |= feature;
    return RDNA3_OK;
}

int rdna3_acp_disable_feature(rdna3_core_t* c, rdna3_acp_t* acp,
                              uint32_t feature)
{
    if (!c || !acp) return RDNA3_E_INVAL;

    uint32_t response = 0;
    int rc = rdna3_acp_mbox_send(c, acp, RDNA3_ACP_MBOX_CMD_DISABLE_FEATURE, feature, &response);
    if (rc) return rc;
    if (response != 0) return RDNA3_E_REJECT;

    acp->enabled_features &= ~feature;
    return RDNA3_OK;
}

/* ============================================================================
 * ACP Audio Interface Configuration
 * ============================================================================ */

int rdna3_acp_config_i2s(rdna3_core_t* c, rdna3_acp_t* acp,
                         uint32_t sample_rate, uint32_t channels,
                         uint32_t bits_per_sample, uint32_t master)
{
    if (!c || !acp) return RDNA3_E_INVAL;

    uint32_t config = (sample_rate & 0xFFFF) |
                      ((channels & 0xFF) << 16) |
                      ((bits_per_sample & 0x1F) << 24) |
                      ((master & 1) << 29);

    uint32_t response = 0;
    int rc = rdna3_acp_mbox_send(c, acp, RDNA3_ACP_MBOX_CMD_CONFIG_I2S, config, &response);
    if (rc) return rc;
    if (response != 0) return RDNA3_E_REJECT;

    acp->i2s_config = config;
    return RDNA3_OK;
}

int rdna3_acp_config_pdm(rdna3_core_t* c, rdna3_acp_t* acp,
                         uint32_t sample_rate, uint32_t channels,
                         uint32_t clock_rate)
{
    if (!c || !acp) return RDNA3_E_INVAL;

    uint32_t config = (sample_rate & 0xFFFF) |
                      ((channels & 0xFF) << 16) |
                      ((clock_rate & 0xFFFF) << 24);

    uint32_t response = 0;
    int rc = rdna3_acp_mbox_send(c, acp, RDNA3_ACP_MBOX_CMD_CONFIG_PDM, config, &response);
    if (rc) return rc;
    if (response != 0) return RDNA3_E_REJECT;

    acp->pdm_config = config;
    return RDNA3_OK;
}

int rdna3_acp_config_tdm(rdna3_core_t* c, rdna3_acp_t* acp,
                         uint32_t sample_rate, uint32_t slots,
                         uint32_t slot_width)
{
    if (!c || !acp) return RDNA3_E_INVAL;

    uint32_t config = (sample_rate & 0xFFFF) |
                      ((slots & 0xFF) << 16) |
                      ((slot_width & 0x1F) << 24);

    uint32_t response = 0;
    int rc = rdna3_acp_mbox_send(c, acp, RDNA3_ACP_MBOX_CMD_CONFIG_TDM, config, &response);
    if (rc) return rc;
    if (response != 0) return RDNA3_E_REJECT;

    acp->tdm_config = config;
    return RDNA3_OK;
}

int rdna3_acp_config_spdif(rdna3_core_t* c, rdna3_acp_t* acp,
                           uint32_t sample_rate, uint32_t channels)
{
    if (!c || !acp) return RDNA3_E_INVAL;

    uint32_t config = (sample_rate & 0xFFFF) |
                      ((channels & 0xFF) << 16);

    uint32_t response = 0;
    int rc = rdna3_acp_mbox_send(c, acp, RDNA3_ACP_MBOX_CMD_CONFIG_SPDIF, config, &response);
    if (rc) return rc;
    if (response != 0) return RDNA3_E_REJECT;

    acp->spdif_config = config;
    return RDNA3_OK;
}

/* ============================================================================
 * ACP Volume Control
 * ============================================================================ */

int rdna3_acp_set_volume(rdna3_core_t* c, rdna3_acp_t* acp,
                         uint32_t channel, uint32_t volume)
{
    if (!c || !acp) return RDNA3_E_INVAL;
    if (channel > 7) return RDNA3_E_INVAL;
    if (volume > 100) volume = 100;

    uint32_t data = (channel << 8) | (volume & 0xFF);
    uint32_t response = 0;
    int rc = rdna3_acp_mbox_send(c, acp, RDNA3_ACP_MBOX_CMD_SET_VOLUME, data, &response);
    if (rc) return rc;
    if (response != 0) return RDNA3_E_REJECT;

    return RDNA3_OK;
}

int rdna3_acp_get_volume(rdna3_core_t* c, rdna3_acp_t* acp,
                         uint32_t channel, uint32_t* volume)
{
    if (!c || !acp || !volume) return RDNA3_E_INVAL;
    if (channel > 7) return RDNA3_E_INVAL;

    uint32_t data = channel;
    uint32_t response = 0;
    int rc = rdna3_acp_mbox_send(c, acp, RDNA3_ACP_MBOX_CMD_GET_VOLUME, data, &response);
    if (rc) return rc;
    if (response & 0x80000000) return RDNA3_E_REJECT;

    *volume = response & 0xFF;
    return RDNA3_OK;
}
