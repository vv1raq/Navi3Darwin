# RDNA 3 Audio: AZALIA (HD Audio) + ACP Implementation

This document describes the complete audio implementation for RDNA 3 (Navi 31/32/33), covering both AZALIA (HD Audio) and ACP (Audio Co-Processor).

## Overview

RDNA 3 includes two audio engines:
1. **AZALIA (HD Audio)** - Standard Intel HD Audio controller for display audio (HDMI/DP)
2. **ACP (Audio Co-Processor)** - AMD's dedicated audio DSP for advanced audio processing

Both are implemented in the portable C core with full KEXT integration.

---

## AZALIA (HD Audio) Controller

### Features Implemented

| Feature | Status |
|---------|--------|
| Controller reset & initialization | ✅ |
| CORB/RIRB command/response rings | ✅ |
| DMA position buffer | ✅ |
| Codec communication (verbs/parameters) | ✅ |
| Stream management (open/close/start/stop) | ✅ |
| Buffer Descriptor List (BDL) management | ✅ |
| HDMI/DP audio pin control | ✅ |
| Interrupt handling | ✅ |

### Key Structures

```c
rdna3_azalia_t {
    /* HW info */
    uint32_t az_base;           // Register base
    uint32_t gcap;              // Global capabilities
    uint32_t out_payload, in_payload;

    /* CORB/RIRB */
    uint32_t corb_size, rirb_size;
    uint32_t* corb_cpu, *rirb_cpu;
    uint32_t corb_wp, rirb_wp;

    /* Streams */
    rdna3_audio_stream_t streams[16];
    uint8_t stream_count;

    /* Codecs */
    rdna3_audio_codec_t codecs[4];
    uint8_t codec_count;

    /* DMA position buffer */
    uint32_t* dmapos_cpu;

    rdna3_gmc_t* gmc;
    rdna3_core_t* core;
}
```

### API

```c
// Probe & lifecycle
int rdna3_azalia_probe(rdna3_core_t* c, rdna3_azalia_t* az);
int rdna3_azalia_init(rdna3_core_t* c, rdna3_azalia_t* az, rdna3_gmc_t* gmc);
int rdna3_azalia_start(rdna3_core_t* c, rdna3_azalia_t* az);
int rdna3_azalia_stop(rdna3_core_t* c, rdna3_azalia_t* az);
int rdna3_azalia_fini(rdna3_core_t* c, rdna3_azalia_t* az);

// Codec communication
int rdna3_azalia_codec_send_verb(rdna3_core_t* c, rdna3_azalia_t* az,
                                 uint8_t codec_addr, uint32_t verb, uint32_t* response);
int rdna3_azalia_codec_read_param(rdna3_core_t* c, rdna3_azalia_t* az,
                                  uint8_t codec_addr, uint8_t node_id,
                                  uint16_t param, uint32_t* value);

// Stream management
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

// HDMI/DP audio
int rdna3_azalia_hdmi_enable(rdna3_core_t* c, rdna3_azalia_t* az,
                             uint8_t codec_addr, uint8_t pin_nid,
                             uint32_t stream_tag, uint32_t channels);
int rdna3_azalia_hdmi_disable(rdna3_core_t* c, rdna3_azalia_t* az,
                              uint8_t codec_addr, uint8_t pin_nid);
```

### Supported Verbs

| Verb | Value | Description |
|------|-------|-------------|
| GET_PARAMETER | 0xF00 | Get widget parameter |
| SET_CONNECTION_SELECT | 0x701 | Set connection select |
| GET_CONVERTER_FORMAT | 0xA00 | Get stream format |
| SET_CONVERTER_FORMAT | 0x200 | Set stream format |
| GET_PIN_WIDGET_CONTROL | 0xF07 | Get pin control |
| SET_PIN_WIDGET_CONTROL | 0x707 | Set pin control (HDMI enable) |
| GET_CONFIG_DEFAULT | 0xF1C | Get default configuration |
| SET_CONFIG_DEFAULT | 0x71C | Set default configuration |

### Supported Parameters

| Parameter | Value | Description |
|-----------|-------|-------------|
| VENDOR_ID | 0x00 | Codec vendor ID |
| REVISION_ID | 0x01 | Codec revision |
| FUNCTION_GROUP_TYPE | 0x05 | Function group type |
| AUDIO_FG_CAPABILITIES | 0x08 | Audio function group caps |
| AUDIO_WIDGET_CAP | 0x09 | Widget capabilities |
| PCM_CAP | 0x0A | PCM capabilities |
| STREAM_CAP | 0x0B | Stream capabilities |
| PIN_CAP | 0x0C | Pin capabilities |
| POWER_STATE | 0x0F | Power state |

---

## ACP (Audio Co-Processor)

### Features Implemented

| Feature | Status |
|---------|--------|
| Soft reset & initialization | ✅ |
| Mailbox command/response | ✅ |
| Firmware loading via PSP | ✅ |
| DSP start/stop | ✅ |
| Shared memory setup | ✅ |
| DMA descriptor ring | ✅ |
| Feature enable/disable | ✅ |
| I2S/PDM/TDM/SPDIF configuration | ✅ |
| Volume control | ✅ |

### Supported Features

| Feature | Bit | Description |
|---------|-----|-------------|
| NOISE_SUPPRESSION | 0 | Noise suppression |
| ECHO_CANCELLATION | 1 | Acoustic echo cancellation |
| BEAMFORMING | 2 | Microphone beamforming |
| VOICE_DETECTION | 3 | Voice activity detection |
| KEYWORD_DETECTION | 4 | Keyword/hotword detection |

### Key Structures

```c
rdna3_acp_t {
    /* HW info */
    uint32_t acp_base;
    uint32_t fw_version, fw_status;

    /* Mailbox */
    uint32_t mbox_cmd, mbox_data, mbox_status;

    /* DSP */
    uint8_t dsp_running;
    uint32_t enabled_features;

    /* DMA */
    rdna3_acp_dma_desc_t* dma_desc_cpu;
    uint32_t dma_desc_count;

    /* Shared memory */
    uint8_t* shmem_cpu;
    uint32_t shmem_size;

    /* Interface configs */
    uint32_t i2s_config, pdm_config, tdm_config, spdif_config;

    rdna3_core_t* core;
}
```

### API

```c
// Probe & lifecycle
int rdna3_acp_probe(rdna3_core_t* c, rdna3_acp_t* acp);
int rdna3_acp_init(rdna3_core_t* c, rdna3_acp_t* acp, rdna3_gmc_t* gmc,
                   uint32_t shmem_size, uint32_t dma_desc_count);
int rdna3_acp_load_firmware(rdna3_core_t* c, rdna3_acp_t* acp,
                            uint32_t dma_slot, uint32_t blob_size);
int rdna3_acp_start(rdna3_core_t* c, rdna3_acp_t* acp);
int rdna3_acp_stop(rdna3_core_t* c, rdna3_acp_t* acp);
int rdna3_acp_fini(rdna3_core_t* c, rdna3_acp_t* acp);

// Mailbox
int rdna3_acp_mbox_send(rdna3_core_t* c, rdna3_acp_t* acp,
                        uint32_t cmd, uint32_t data, uint32_t* response);

// Features
int rdna3_acp_enable_feature(rdna3_core_t* c, rdna3_acp_t* acp,
                             uint32_t feature);
int rdna3_acp_disable_feature(rdna3_core_t* c, rdna3_acp_t* acp,
                              uint32_t feature);

// Interface configuration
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

// Volume
int rdna3_acp_set_volume(rdna3_core_t* c, rdna3_acp_t* acp,
                         uint32_t channel, uint32_t volume);
int rdna3_acp_get_volume(rdna3_core_t* c, rdna3_acp_t* acp,
                         uint32_t channel, uint32_t* volume);
```

### Mailbox Commands

| Command | Value | Description |
|---------|-------|-------------|
| LOAD_FW | 0x0001 | Load firmware to shared memory |
| START_DSP | 0x0002 | Start DSP execution |
| STOP_DSP | 0x0003 | Stop DSP |
| CONFIG_I2S | 0x0010 | Configure I2S interface |
| CONFIG_PDM | 0x0011 | Configure PDM interface |
| CONFIG_TDM | 0x0012 | Configure TDM interface |
| CONFIG_SPDIF | 0x0013 | Configure SPDIF interface |
| SET_VOLUME | 0x0020 | Set channel volume |
| GET_VOLUME | 0x0021 | Get channel volume |
| ENABLE_FEATURE | 0x0030 | Enable audio feature |
| DISABLE_FEATURE | 0x0031 | Disable audio feature |

---

## KEXT Integration

### IVars Addition

```cpp
struct RDNA3Driver::IVars {
    // ... existing fields ...
    rdna3_azalia_t* azalia;    // optional AZALIA (HD Audio)
    rdna3_acp_t* acp;          // optional ACP (Audio Co-Processor)
};
```

### Initialization in StartFirmware

```cpp
/* Initialize AZALIA (HD Audio) if IP present */
if (ivars->azalia) {
    rc = rdna3_azalia_init(&ivars->core, ivars->azalia, &ivars->gmc);
    if (!rc) {
        rc = rdna3_azalia_start(&ivars->core, ivars->azalia);
        if (!rc) {
            LOG("FW: AZALIA (HD Audio) ready (version %u.%u)",
                ivars->azalia->az_major, ivars->azalia->az_minor);
        }
    }

/* Initialize ACP (Audio Co-Processor) if IP present */
if (ivars->acp) {
    rc = rdna3_acp_init(&ivars->core, ivars->acp, &ivars->gmc, 64 << 10, 64);
    if (!rc) {
        rc = rdna3_acp_start(&ivars->core, ivars->acp);
        if (!rc) {
            LOG("FW: ACP ready (version 0x%x)", ivars->acp->fw_version);
        }
    }
}
```

---

## N48N/RADV Integration

### IP Type Definitions (navi48_native_abi.h)

```c
#define N48N_HW_IP_AUDIO_AZ  15  // AZALIA HD Audio
#define N48N_HW_IP_ACP       16  // ACP Audio Co-Processor
```

### Capability Bits

```c
#define RDNA3_N48N_CAP_AUDIO_AZ  (1u << 7)  // AZALIA support
#define RDNA3_N48N_CAP_ACP       (1u << 8)  // ACP support
```

---

## Testing

### Host Tests (`make test-c` → `test_audio`)

```bash
TEST AZALIA probe                    → PASS
TEST GMC init for AZALIA             → PASS
TEST AZALIA init                     → PASS
TEST AZALIA start                    → PASS
TEST AZALIA codec verb               → PASS
TEST AZALIA codec read param         → PASS
TEST AZALIA stream open              → PASS
TEST AZALIA stream start             → PASS
TEST AZALIA stream stop              → PASS
TEST AZALIA stream close             → PASS
TEST AZALIA HDMI enable              → PASS
TEST AZALIA HDMI disable             → PASS
TEST AZALIA stop                     → PASS
TEST AZALIA fini                     → PASS
TEST ACP probe                       → PASS
TEST ACP init                        → PASS
TEST ACP firmware load               → PASS
TEST ACP start                       → PASS
TEST ACP feature enable              → PASS
TEST ACP I2S config                  → PASS
TEST ACP PDM config                  → PASS
TEST ACP volume control              → PASS
TEST ACP stop                        → PASS
TEST ACP fini                        → PASS
TEST AZALIA probe invalid IP         → PASS
TEST ACP probe invalid IP            → PASS
```

Run with: `make test-c` (includes `test_audio`)

---

## Files Added/Modified

| File | Purpose |
|------|---------|
| `driver/core/rdna3_audio.h` | Audio API header |
| `driver/core/rdna3_audio.c` | Audio implementation |
| `tests/test_audio.c` | 24 mock tests |
| `driver/core/rdna3_discovery.h` | Audio IP IDs (13, 14) |
| `driver/kext/RDNA3Driver_Internal.h` | KEXT IVars + include |
| `driver/kext/RDNA3Driver_Internal.cpp` | KEXT init in StartFirmware |
| `Makefile` | Audio test + sources |
| `docs/AUDIO.md` | This documentation |

---

## Hardware Validation Status

| Component | Host Tests | Real Hardware |
|-----------|------------|---------------|
| AZALIA probe/init | ✅ | ❌ |
| AZALIA codec verbs | ✅ | ❌ |
| AZALIA stream management | ✅ | ❌ |
| AZALIA HDMI/DP audio | ✅ | ❌ |
| ACP probe/init | ✅ | ❌ |
| ACP firmware load | ✅ | ❌ |
| ACP mailbox | ✅ | ❌ |
| ACP features (NS, AEC, etc.) | ✅ | ❌ |
| ACP I2S/PDM/TDM/SPDIF | ✅ | ❌ |
| ACP volume control | ✅ | ❌ |

---

## Hardware Bring-Up Checklist

1. **AZALIA**
   - Validate controller reset & CORB/RIRB setup
   - Test codec enumeration & parameter reads
   - Verify stream open/start/stop with real audio data
   - Test HDMI/DP pin widget control on real displays

2. **ACP**
   - Validate soft reset & mailbox handshake
   - Test firmware load via PSP
   - Verify DSP start/stop
   - Test feature enable (noise suppression, etc.)
   - Validate I2S/PDM/TDM/SPDIF configuration
   - Test volume control

3. **Integration**
   - Verify AZALIA/ACP interrupts work with IH
   - Test audio during display modeset
   - Verify power management (sleep/wake)

---

## Limitations / TODO

| Feature | Status |
|---------|--------|
| Multi-codec support | ⚠️ Basic only |
| Full power management (D0/D3) | ❌ |
| Jack detection/unsolicited responses | ❌ |
| ACP firmware validation | ⚠️ Header only |
| Advanced DSP algorithms | ❌ |
| Hardware validation | ❌ All |

The implementation is **code-complete and host-tested**. Run `make test-c` to execute the new `audio` test suite.