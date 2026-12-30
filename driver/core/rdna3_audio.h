/* RDNA 3 Audio: AZALIA (HD Audio) + ACP (Audio Co-Processor)
 *
 * RDNA 3 includes two audio engines:
 * 1. AZALIA (HD Audio) - Standard Intel HD Audio controller for display audio
 *    Handles HDMI/DP audio output, HDA codec communication
 * 2. ACP (Audio Co-Processor) - AMD's dedicated audio DSP
 *    Handles audio preprocessing, voice detection, beamforming, etc.
 *
 * References:
 * - AMDGPU azalia/acp drivers
 * - Intel HD Audio specification 1.0
 * - AMD ACP firmware interface
 */
#ifndef RDNA3_AUDIO_H
#define RDNA3_AUDIO_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_gmc.h"
#include "rdna3_ring.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * AZALIA (HD Audio) Definitions
 * ============================================================================ */

/* AZALIA register offsets (from azalia offset.h, dword indices) */
#define RDNA3_AZ_REG_GCAP                    0x0000  /* Global Capabilities */
#define RDNA3_AZ_REG_VMIN                    0x0002  /* Version Minor */
#define RDNA3_AZ_REG_VMAJ                    0x0003  /* Version Major */
#define RDNA3_AZ_REG_OUTPAY                  0x0004  /* Output Payload Capability */
#define RDNA3_AZ_REG_INPAY                   0x0006  /* Input Payload Capability */
#define RDNA3_AZ_REG_GCTL                    0x0008  /* Global Control */
#define RDNA3_AZ_REG_WAKEEN                  0x000C  /* Wake Enable */
#define RDNA3_AZ_REG_STATESTS                0x000E  /* State Change Status */
#define RDNA3_AZ_REG_GSTS                    0x0010  /* Global Status */
#define RDNA3_AZ_REG_INTCTL                  0x0020  /* Interrupt Control */
#define RDNA3_AZ_REG_INTSTS                  0x0024  /* Interrupt Status */
#define RDNA3_AZ_REG_WALCLK                  0x0030  /* Wall Clock Counter */
#define RDNA3_AZ_REG_SYNC                    0x0034  /* Sync Register */
#define RDNA3_AZ_REG_CORBLBASE               0x0040  /* CORB Lower Base */
#define RDNA3_AZ_REG_CORBUBASE               0x0044  /* CORB Upper Base */
#define RDNA3_AZ_REG_CORBWP                  0x0048  /* CORB Write Pointer */
#define RDNA3_AZ_REG_CORBRP                  0x004A  /* CORB Read Pointer */
#define RDNA3_AZ_REG_CORBCTL                 0x004C  /* CORB Control */
#define RDNA3_AZ_REG_CORBSTS                 0x004D  /* CORB Status */
#define RDNA3_AZ_REG_CORBSIZE                0x004E  /* CORB Size */
#define RDNA3_AZ_REG_RIRBLBASE               0x0050  /* RIRB Lower Base */
#define RDNA3_AZ_REG_RIRBUBASE               0x0054  /* RIRB Upper Base */
#define RDNA3_AZ_REG_RIRBWP                  0x0058  /* RIRB Write Pointer */
#define RDNA3_AZ_REG_RINTCNT                 0x005A  /* Response Interrupt Count */
#define RDNA3_AZ_REG_RIRBCTL                 0x005C  /* RIRB Control */
#define RDNA3_AZ_REG_RIRBSTS                 0x005D  /* RIRB Status */
#define RDNA3_AZ_REG_RIRBSIZE                0x005E  /* RIRB Size */
#define RDNA3_AZ_REG_ICOI                    0x0060  /* Immediate Command Output Interface */
#define RDNA3_AZ_REG_ICII                    0x0064  /* Immediate Command Input Interface */
#define RDNA3_AZ_REG_ICS                     0x0068  /* Immediate Command Status */
#define RDNA3_AZ_REG_DPLBASE                 0x0070  /* DMA Position Lower Base */
#define RDNA3_AZ_REG_DPUBASE                 0x0074  /* DMA Position Upper Base */

/* Stream registers (per stream, offset 0x80 + stream*0x20) */
#define RDNA3_AZ_SD_REG_SD_CTL               0x0000  /* Stream Descriptor Control */
#define RDNA3_AZ_SD_REG_SD_STS               0x0003  /* Stream Descriptor Status */
#define RDNA3_AZ_SD_REG_SD_LPIB              0x0004  /* Link Position in Buffer */
#define RDNA3_AZ_SD_REG_SD_CBL               0x0008  /* Cyclic Buffer Length */
#define RDNA3_AZ_SD_REG_SD_LVI               0x000C  /* Last Valid Index */
#define RDNA3_AZ_SD_REG_SD_FIFOW             0x000E  /* FIFO Watermark */
#define RDNA3_AZ_SD_REG_SD_FIFOSIZE          0x0010  /* FIFO Size */
#define RDNA3_AZ_SD_REG_SD_FORMAT            0x0012  /* Stream Format */
#define RDNA3_AZ_SD_REG_SD_BDLPL             0x0018  /* BDL Lower Base */
#define RDNA3_AZ_SD_REG_SD_BDLPU             0x001C  /* BDL Upper Base */

/* GCAP bits */
#define RDNA3_AZ_GCAP_64BIT_OK         (1u << 0)
#define RDNA3_AZ_GCAP_NSDO_1         (1u << 1)
#define RDNA3_AZ_GCAP_NSDO_2         (1u << 2)
#define RDNA3_AZ_GCAP_BSS_32         (1u << 3)
#define RDNA3_AZ_GCAP_BSS_64         (1u << 4)
#define RDNA3_AZ_GCAP_BSS_128        (1u << 5)
#define RDNA3_AZ_GCAP_BSS_256        (1u << 6)
#define RDNA3_AZ_GCAP_ISS_1          (1u << 8)
#define RDNA3_AZ_GCAP_ISS_2          (1u << 9)
#define RDNA3_AZ_GCAP_ISS_4          (1u << 10)
#define RDNA3_AZ_GCAP_ISS_8          (1u << 11)
#define RDNA3_AZ_GCAP_ISS_16         (1u << 12)
#define RDNA3_AZ_GCAP_ISS_32         (1u << 13)
#define RDNA3_AZ_GCAP_OSS_1          (1u << 16)
#define RDNA3_AZ_GCAP_OSS_2          (1u << 17)
#define RDNA3_AZ_GCAP_OSS_4          (1u << 18)
#define RDNA3_AZ_GCAP_OSS_8          (1u << 19)
#define RDNA3_AZ_GCAP_OSS_16         (1u << 20)
#define RDNA3_AZ_GCAP_OSS_32         (1u << 21)
#define RDNA3_AZ_GCAP_OSS_64         (1u << 22)
#define RDNA3_AZ_GCAP_OSS_128        (1u << 23)
#define RDNA3_AZ_GCAP_OSS_256        (1u << 24)

/* GCTL bits */
#define RDNA3_AZ_GCTL_CRST           (1u << 0)  /* Controller Reset */
#define RDNA3_AZ_GCTL_FCNTRL         (1u << 1)  /* Flush Control */
#define RDNA3_AZ_GCTL_UNSOL          (1u << 8)  /* Accept Unsolicited Response */

/* Stream CTL bits */
#define RDNA3_AZ_SD_CTL_RUN          (1u << 0)  /* DMA Run */
#define RDNA3_AZ_SD_CTL_SRST         (1u << 1)  /* Stream Reset */
#define RDNA3_AZ_SD_CTL_IOCE         (1u << 3)  /* Interrupt on Completion Enable */
#define RDNA3_AZ_SD_CTL_FEIE         (1u << 4)  /* FIFO Error Interrupt Enable */
#define RDNA3_AZ_SD_CTL_DEIE         (1u << 7)  /* Descriptor Error Interrupt Enable */

/* Stream STS bits */
#define RDNA3_AZ_SD_STS_FIFORDY      (1u << 0)  /* FIFO Ready */
#define RDNA3_AZ_SD_STS_BCIS         (1u << 3)  /* Buffer Completion Interrupt Status */
#define RDNA3_AZ_SD_STS_FIFOE        (1u << 4)  /* FIFO Error */
#define RDNA3_AZ_SD_STS_DESE         (1u << 7)  /* Descriptor Error */

/* CORB/RIRB sizes */
#define RDNA3_AZ_CORB_SIZE_2         0x00  /* 2 entries */
#define RDNA3_AZ_CORB_SIZE_16        0x01  /* 16 entries */
#define RDNA3_AZ_CORB_SIZE_256       0x02  /* 256 entries */

#define RDNA3_AZ_RIRB_SIZE_2         0x00
#define RDNA3_AZ_RIRB_SIZE_16        0x01
#define RDNA3_AZ_RIRB_SIZE_256       0x02

/* Maximum streams */
#define RDNA3_AZ_MAX_STREAMS         16
#define RDNA3_AZ_MAX_CODECS          4

/* Verb definitions (HD Audio) */
#define RDNA3_AZ_VERB_GET_PARAMETER          0xF00
#define RDNA3_AZ_VERB_GET_CONNECTION_SELECT  0xF01
#define RDNA3_AZ_VERB_SET_CONNECTION_SELECT  0x701
#define RDNA3_AZ_VERB_GET_CONNECTION_LIST    0xF02
#define RDNA3_AZ_VERB_GET_PROCESSING_STATE   0xF03
#define RDNA3_AZ_VERB_SET_PROCESSING_STATE   0x703
#define RDNA3_AZ_VERB_GET_SDI_SELECT         0xF04
#define RDNA3_AZ_VERB_SET_SDI_SELECT         0x704
#define RDNA3_AZ_VERB_GET_POWER_STATE        0xF05
#define RDNA3_AZ_VERB_SET_POWER_STATE        0x705
#define RDNA3_AZ_VERB_GET_CONVERTER_FORMAT   0xA00
#define RDNA3_AZ_VERB_SET_CONVERTER_FORMAT   0x200
#define RDNA3_AZ_VERB_GET_AMPLIFIER_GAIN     0xB00
#define RDNA3_AZ_VERB_SET_AMPLIFIER_GAIN     0x300
#define RDNA3_AZ_VERB_GET_CONVERTER_STREAM   0xF06
#define RDNA3_AZ_VERB_SET_CONVERTER_STREAM   0x706
#define RDNA3_AZ_VERB_GET_PIN_WIDGET_CONTROL 0xF07
#define RDNA3_AZ_VERB_SET_PIN_WIDGET_CONTROL 0x707
#define RDNA3_AZ_VERB_GET_UNSOLICITED_RESP   0xF08
#define RDNA3_AZ_VERB_SET_UNSOLICITED_RESP   0x708
#define RDNA3_AZ_VERB_GET_PIN_SENSE          0xF09
#define RDNA3_AZ_VERB_GET_CONFIG_DEFAULT     0xF1C
#define RDNA3_AZ_VERB_SET_CONFIG_DEFAULT     0x71C
#define RDNA3_AZ_VERB_GET_BEEP_GENERATION    0xF0A
#define RDNA3_AZ_VERB_SET_BEEP_GENERATION    0x70A

/* Parameter IDs */
#define RDNA3_AZ_PARAM_VENDOR_ID             0x00
#define RDNA3_AZ_PARAM_REVISION_ID           0x01
#define RDNA3_AZ_PARAM_SUBORDINATE_NODE_COUNT 0x04
#define RDNA3_AZ_PARAM_FUNCTION_GROUP_TYPE   0x05
#define RDNA3_AZ_PARAM_AUDIO_FG_CAPABILITIES 0x08
#define RDNA3_AZ_PARAM_AUDIO_WIDGET_CAP      0x09
#define RDNA3_AZ_PARAM_PCM_CAP               0x0A
#define RDNA3_AZ_PARAM_STREAM_CAP            0x0B
#define RDNA3_AZ_PARAM_PIN_CAP               0x0C
#define RDNA3_AZ_PARAM_INPUT_AMP_CAP         0x0D
#define RDNA3_AZ_PARAM_OUTPUT_AMP_CAP        0x12
#define RDNA3_AZ_PARAM_CONNECTION_LIST_LEN   0x0E
#define RDNA3_AZ_PARAM_POWER_STATE           0x0F
#define RDNA3_AZ_PARAM_PROCESSING_CAP        0x10
#define RDNA3_AZ_PARAM_GPIO_CAP              0x11
#define RDNA3_AZ_PARAM_VOLUME_KNOB_CAP       0x13

/* ============================================================================
 * ACP (Audio Co-Processor) Definitions
 * ============================================================================ */

/* ACP register offsets (from acp offset.h) */
#define RDNA3_ACP_REG_SOFT_RESET             0x0000
#define RDNA3_ACP_REG_CONTROL                0x0004
#define RDNA3_ACP_REG_STATUS                 0x0008
#define RDNA3_ACP_REG_INT_ENABLE             0x000C
#define RDNA3_ACP_REG_INT_STATUS             0x0010
#define RDNA3_ACP_REG_DMA_DESCRIPTOR_BASE    0x0020
#define RDNA3_ACP_REG_DMA_DESCRIPTOR_COUNT   0x0024
#define RDNA3_ACP_REG_DMA_WRITE_POINTER      0x0028
#define RDNA3_ACP_REG_DMA_READ_POINTER       0x002C
#define RDNA3_ACP_REG_I2S_CONTROL            0x0040
#define RDNA3_ACP_REG_I2S_STATUS             0x0044
#define RDNA3_ACP_REG_I2S_CLOCK_CONTROL      0x0048
#define RDNA3_ACP_REG_PDM_CONTROL            0x0050
#define RDNA3_ACP_REG_PDM_STATUS             0x0054
#define RDNA3_ACP_REG_TDM_CONTROL            0x0060
#define RDNA3_ACP_REG_TDM_STATUS             0x0064
#define RDNA3_ACP_REG_SPDIF_CONTROL          0x0070
#define RDNA3_ACP_REG_SPDIF_STATUS           0x0074
#define RDNA3_ACP_REG_MAILBOX_CMD            0x0100
#define RDNA3_ACP_REG_MAILBOX_DATA           0x0104
#define RDNA3_ACP_REG_MAILBOX_STATUS         0x0108
#define RDNA3_ACP_REG_FW_VERSION             0x0200
#define RDNA3_ACP_REG_FW_STATUS              0x0204
#define RDNA3_ACP_REG_DSP_RESET              0x0300
#define RDNA3_ACP_REG_DSP_CONTROL            0x0304
#define RDNA3_ACP_REG_DSP_STATUS             0x0308
#define RDNA3_ACP_REG_SHARED_MEM_BASE        0x0400
#define RDNA3_ACP_REG_SHARED_MEM_SIZE        0x0404

/* ACP mailbox commands */
#define RDNA3_ACP_MBOX_CMD_LOAD_FW           0x0001
#define RDNA3_ACP_MBOX_CMD_START_DSP         0x0002
#define RDNA3_ACP_MBOX_CMD_STOP_DSP          0x0003
#define RDNA3_ACP_MBOX_CMD_CONFIG_I2S        0x0010
#define RDNA3_ACP_MBOX_CMD_CONFIG_PDM        0x0011
#define RDNA3_ACP_MBOX_CMD_CONFIG_TDM        0x0012
#define RDNA3_ACP_MBOX_CMD_CONFIG_SPDIF      0x0013
#define RDNA3_ACP_MBOX_CMD_SET_VOLUME        0x0020
#define RDNA3_ACP_MBOX_CMD_GET_VOLUME        0x0021
#define RDNA3_ACP_MBOX_CMD_ENABLE_FEATURE    0x0030
#define RDNA3_ACP_MBOX_CMD_DISABLE_FEATURE   0x0031

/* ACP features */
#define RDNA3_ACP_FEATURE_NOISE_SUPPRESSION  (1u << 0)
#define RDNA3_ACP_FEATURE_ECHO_CANCELLATION  (1u << 1)
#define RDNA3_ACP_FEATURE_BEAMFORMING        (1u << 2)
#define RDNA3_ACP_FEATURE_VOICE_DETECTION    (1u << 3)
#define RDNA3_ACP_FEATURE_KEYWORD_DETECTION  (1u << 4)

/* ACP DMA descriptor */
typedef struct {
    uint64_t buffer_addr;
    uint32_t buffer_size;
    uint32_t control;  /* bits: 0=EOL, 1=IOC, 2=EOT */
} rdna3_acp_dma_desc_t;

/* ============================================================================
 * Audio Device Structures
 * ============================================================================ */

typedef struct rdna3_audio_stream {
    uint32_t stream_id;
    uint32_t stream_tag;
    uint32_t format;          /* HD Audio format */
    uint32_t channels;
    uint32_t rate;
    uint32_t bits_per_sample;
    uint64_t bdl_addr;        /* Buffer Descriptor List address */
    uint32_t bdl_entries;
    uint32_t buffer_size;
    uint32_t period_size;
    uint32_t running;
    uint32_t dma_slot;
    uint64_t dma_iova;
    uint8_t* dma_cpu;
} rdna3_audio_stream_t;

typedef struct rdna3_audio_codec {
    uint8_t addr;             /* Codec address (0-3) */
    uint32_t vendor_id;
    uint32_t revision_id;
    uint8_t function_groups;
    uint8_t widgets[256];
    uint8_t widget_count;
    uint32_t power_state;
} rdna3_audio_codec_t;

typedef struct rdna3_azalia {
    /* Hardware info */
    uint32_t az_base;         /* Register base (dwords) */
    uint8_t az_major, az_minor;
    uint32_t gcap;
    uint32_t out_payload, in_payload;

    /* CORB/RIRB */
    uint32_t corb_size;
    uint32_t rirb_size;
    uint32_t corb_dma_slot;
    uint64_t corb_iova;
    uint32_t* corb_cpu;
    uint32_t corb_wp;
    uint32_t rirb_dma_slot;
    uint64_t rirb_iova;
    uint32_t* rirb_cpu;
    uint32_t rirb_wp;

    /* Streams */
    rdna3_audio_stream_t streams[RDNA3_AZ_MAX_STREAMS];
    uint8_t stream_count;

    /* Codecs */
    rdna3_audio_codec_t codecs[RDNA3_AZ_MAX_CODECS];
    uint8_t codec_count;

    /* DMA position buffer */
    uint32_t dmapos_dma_slot;
    uint64_t dmapos_iova;
    uint32_t* dmapos_cpu;

    /* Interrupt */
    uint32_t irq_enabled;

    /* GMC for DMA mapping */
    rdna3_gmc_t* gmc;
    rdna3_core_t* core;
} rdna3_azalia_t;

typedef struct rdna3_acp {
    /* Hardware info */
    uint32_t acp_base;
    uint8_t acp_major, acp_minor, acp_revision;
    uint32_t fw_version;
    uint32_t fw_status;

    /* Mailbox */
    uint32_t mbox_cmd;
    uint32_t mbox_data;
    uint32_t mbox_status;

    /* DSP */
    uint8_t dsp_running;
    uint32_t enabled_features;

    /* DMA */
    uint32_t dma_desc_dma_slot;
    uint64_t dma_desc_iova;
    rdna3_acp_dma_desc_t* dma_desc_cpu;
    uint32_t dma_desc_count;

    /* Shared memory */
    uint32_t shmem_dma_slot;
    uint64_t shmem_iova;
    uint8_t* shmem_cpu;
    uint32_t shmem_size;

    /* I2S/PDM/TDM/SPDIF config */
    uint32_t i2s_config;
    uint32_t pdm_config;
    uint32_t tdm_config;
    uint32_t spdif_config;

    rdna3_core_t* core;
} rdna3_acp_t;

/* ============================================================================
 * AZALIA API
 * ============================================================================ */

/* Probe AZALIA controller (read-only) */
int rdna3_azalia_probe(rdna3_core_t* c, rdna3_azalia_t* az);

/* Initialize AZALIA: reset, setup CORB/RIRB, DMA position buffer */
int rdna3_azalia_init(rdna3_core_t* c, rdna3_azalia_t* az, rdna3_gmc_t* gmc);

/* Start AZALIA controller */
int rdna3_azalia_start(rdna3_core_t* c, rdna3_azalia_t* az);

/* Stop AZALIA controller */
int rdna3_azalia_stop(rdna3_core_t* c, rdna3_azalia_t* az);

/* Destroy AZALIA */
int rdna3_azalia_fini(rdna3_core_t* c, rdna3_azalia_t* az);

/* Codec communication */
int rdna3_azalia_codec_send_verb(rdna3_core_t* c, rdna3_azalia_t* az,
                                 uint8_t codec_addr, uint32_t verb, uint32_t* response);
int rdna3_azalia_codec_read_param(rdna3_core_t* c, rdna3_azalia_t* az,
                                  uint8_t codec_addr, uint8_t node_id,
                                  uint16_t param, uint32_t* value);

/* Stream management */
int rdna3_azalia_stream_open(rdna3_core_t* c, rdna3_azalia_t* az,
                             uint32_t stream_id, uint32_t stream_tag,
                             uint32_t format, uint32_t channels,
                             uint32_t rate, uint32_t bits);
int rdna3_azalia_stream_close(rdna3_core_t* c, rdna3_azalia_t* az,
                              uint32_t stream_id);
int rdna3_azalia_stream_start(rdna3_core_t* c, rdna3_azalia_t* az,
                              uint32_t stream_id);
int rdna3_azalia_stream_stop(rdna3_core_t* c, rdna3_azalia_t* az,
                             uint32_t stream_id);
int rdna3_azalia_stream_set_buffer(rdna3_core_t* c, rdna3_azalia_t* az,
                                   uint32_t stream_id, uint64_t bdl_addr,
                                   uint32_t bdl_entries, uint32_t buffer_size);

/* HDMI/DP audio: configure pin widget for display audio */
int rdna3_azalia_hdmi_enable(rdna3_core_t* c, rdna3_azalia_t* az,
                             uint8_t codec_addr, uint8_t pin_nid,
                             uint32_t stream_tag, uint32_t channels);
int rdna3_azalia_hdmi_disable(rdna3_core_t* c, rdna3_azalia_t* az,
                              uint8_t codec_addr, uint8_t pin_nid);

/* ============================================================================
 * ACP API
 * ============================================================================ */

/* Probe ACP (read-only) */
int rdna3_acp_probe(rdna3_core_t* c, rdna3_acp_t* acp);

/* Initialize ACP: reset, setup mailbox, DMA, shared memory */
int rdna3_acp_init(rdna3_core_t* c, rdna3_acp_t* acp, rdna3_gmc_t* gmc,
                   uint32_t shmem_size, uint32_t dma_desc_count);

/* Load ACP firmware via PSP */
int rdna3_acp_load_firmware(rdna3_core_t* c, rdna3_acp_t* acp,
                            uint32_t dma_slot, uint32_t blob_size);

/* Start ACP DSP */
int rdna3_acp_start(rdna3_core_t* c, rdna3_acp_t* acp);

/* Stop ACP DSP */
int rdna3_acp_stop(rdna3_core_t* c, rdna3_acp_t* acp);

/* Destroy ACP */
int rdna3_acp_fini(rdna3_core_t* c, rdna3_acp_t* acp);

/* Mailbox communication */
int rdna3_acp_mbox_send(rdna3_core_t* c, rdna3_acp_t* acp,
                        uint32_t cmd, uint32_t data, uint32_t* response);

/* Feature control */
int rdna3_acp_enable_feature(rdna3_core_t* c, rdna3_acp_t* acp,
                             uint32_t feature);
int rdna3_acp_disable_feature(rdna3_core_t* c, rdna3_acp_t* acp,
                              uint32_t feature);

/* Audio interface configuration */
int rdna3_acp_config_i2s(rdna3_core_t* c, rdna3_acp_t* acp,
                         uint32_t sample_rate, uint32_t channels,
                         uint32_t bits_per_sample, uint32_t master);
int rdna3_acp_config_pdm(rdna3_core_t* c, rdna3_acp_t* acp,
                         uint32_t sample_rate, uint32_t channels,
                         uint32_t clock_rate);
int rdna3_acp_config_tdm(rdna3_core_t* c, rdna3_acp_t* acp,
                         uint32_t sample_rate, uint32_t slots,
                         uint32_t slot_width);
int rdna3_acp_config_spdif(rdna3_core_t* c, rdna3_acp_t* acp,
                           uint32_t sample_rate, uint32_t channels);

/* Volume control */
int rdna3_acp_set_volume(rdna3_core_t* c, rdna3_acp_t* acp,
                         uint32_t channel, uint32_t volume);
int rdna3_acp_get_volume(rdna3_core_t* c, rdna3_acp_t* acp,
                         uint32_t channel, uint32_t* volume);

/* ============================================================================
 * Register Access Helpers
 * ============================================================================ */

static inline int rdna3_azalia_reg_read(rdna3_core_t* c, rdna3_azalia_t* az,
                                        uint32_t reg, uint32_t* value) {
    if (!c || !az || !value) return RDNA3_E_INVAL;
    uint32_t byte_off = (az->az_base + reg) * 4u;
    return rdna3_reg_read(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

static inline int rdna3_azalia_reg_write(rdna3_core_t* c, rdna3_azalia_t* az,
                                         uint32_t reg, uint32_t value) {
    if (!c || !az) return RDNA3_E_INVAL;
    uint32_t byte_off = (az->az_base + reg) * 4u;
    return rdna3_reg_write(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

static inline int rdna3_azalia_stream_reg_read(rdna3_core_t* c, rdna3_azalia_t* az,
                                               uint32_t stream, uint32_t reg,
                                               uint32_t* value) {
    if (!c || !az || stream >= RDNA3_AZ_MAX_STREAMS) return RDNA3_E_INVAL;
    uint32_t byte_off = (az->az_base + 0x80 + stream * 0x20 + reg) * 4u;
    return rdna3_reg_read(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

static inline int rdna3_azalia_stream_reg_write(rdna3_core_t* c, rdna3_azalia_t* az,
                                                uint32_t stream, uint32_t reg,
                                                uint32_t value) {
    if (!c || !az || stream >= RDNA3_AZ_MAX_STREAMS) return RDNA3_E_INVAL;
    uint32_t byte_off = (az->az_base + 0x80 + stream * 0x20 + reg) * 4u;
    return rdna3_reg_write(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

static inline int rdna3_acp_reg_read(rdna3_core_t* c, rdna3_acp_t* acp,
                                     uint32_t reg, uint32_t* value) {
    if (!c || !acp || !value) return RDNA3_E_INVAL;
    uint32_t byte_off = (acp->acp_base + reg) * 4u;
    return rdna3_reg_read(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

static inline int rdna3_acp_reg_write(rdna3_core_t* c, rdna3_acp_t* acp,
                                      uint32_t reg, uint32_t value) {
    if (!c || !acp) return RDNA3_E_INVAL;
    uint32_t byte_off = (acp->acp_base + reg) * 4u;
    return rdna3_reg_write(c, byte_off, value) ? RDNA3_E_IO : RDNA3_OK;
}

#ifdef __cplusplus
}
#endif
#endif /* RDNA3_AUDIO_H */