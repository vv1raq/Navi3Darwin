# VCN 4.0 Encode/Decode Implementation

This document describes the complete VCN (Video Core Next) 4.0 encode/decode implementation for RDNA 3 (Navi 31/32/33).

## Overview

VCN 4.0 is the video encode/decode engine on RDNA 3 GPUs. It supports:
- **Decode**: H.264, H.265 (HEVC), VP9, AV1 (Navi 32/33)
- **Encode**: H.264, H.265 (HEVC)
- **JPEG**: Encode and decode (on supported ASICs)

The implementation follows the AMDGPU VCN 4.0.x driver model.

## Architecture

```
┌─────────────────────────────────────────────────────────────┐
│                    User Space (RADV/Mesa)                   │
│  N48N_SEL_SUBMIT → rdna3_n48n_call() → submit()             │
└──────────────────────────┬──────────────────────────────────┘
                           │
                           ▼
┌─────────────────────────────────────────────────────────────┐
│                    Kernel Space (KEXT)                      │
│  RDNA3NativeClient → OpenNative() → rdna3_n48n_open()       │
│  rdna3_n48n_set_queue(VCN_DEC/ENC/JPEG)                     │
└──────────────────────────┬──────────────────────────────────┘
                           │
                           ▼
┌─────────────────────────────────────────────────────────────┐
│                    Portable Core (C)                        │
│  submit() → VCN IB emission → VCN queue emit                │
│  rdna3_vcn_dec/enc_submit() → rdna3_vcn_dec/enc_session_*   │
└──────────────────────────┬──────────────────────────────────┘
                           │
                           ▼
┌─────────────────────────────────────────────────────────────┐
│                    Hardware (VCN 4.0)                       │
│  VCN rings (8 DECODE, 8 ENCODE, 1 JPEG)                     │
│  Firmware loaded via PSP LOAD_IP_FW                         │
└─────────────────────────────────────────────────────────────┘
```

## Components

### 1. VCN Core Driver (`driver/core/rdna3_vcn.h/c`)

| Feature | Implementation |
|---------|----------------|
| **Probe** | `rdna3_vcn_probe()` - discovers VCN IP block via IP discovery |
| **Firmware Load** | `rdna3_vcn_load_firmware()` - loads via PSP LOAD_IP_FW |
| **Ring Management** | 8 decode rings, 8 encode rings, 1 JPEG ring |
| **Session Management** | Create/destroy decode/encode sessions |
| **Job Submission** | Submit decode/encode/JPEG jobs with fence support |
| **Clock Gating** | Dynamic/static/CGC clock gating control |
| **Status/Monitoring** | VCN status register reads |

### 2. Firmware Loading

VCN firmware is loaded via PSP `LOAD_IP_FW`:
```c
rdna3_psp_load_all() → LOAD_IP_FW(VCN) → rdna3_vcn_load_firmware()
```

Firmware file: `vcn_<major>_<minor>_<revision>.bin` (e.g., `vcn_4_0_0.bin`)

### 3. Session Management

**Decode Session:**
```c
rdna3_vcn_dec_session_info_t info = {
    .codec = RDNA3_VCN_CODEC_H265,
    .width = 1920,
    .height = 1080,
    .dpb_size = 4 << 20,
    .max_ref_frames = 4,
    .bitstream_buf_mc = 0x20000000,
    .dpb_buf_mc = 0x30000000,
    .ctx_buf_mc = 0x40000000,
    .it_buf_mc = 0x50000000,
    .feedback_buf_mc = 0x60000000,
};
rdna3_vcn_session_handle_t handle;
rdna3_vcn_dec_session_create(&core, &vcn, &info, &handle);
```

**Encode Session:**
```c
rdna3_vcn_enc_session_info_t info = {
    .codec = RDNA3_VCN_ENC_CODEC_H265,
    .width = 1920,
    .height = 1080,
    .framerate_num = 30,
    .framerate_den = 1,
    .bitrate = 5000000,
    .max_bitrate = 6000000,
    .vbv_buffer_size = 1000000,
    .gop_size = 30,
    .profile = 100,
    .level = 41,
    .enable_bframe = 1,
    .bitstream_buf_mc = 0x70000000,
    .ctx_buf_mc = 0x80000000,
    .enc_buf_mc = 0x90000000,
    .feedback_buf_mc = 0xA0000000,
};
rdna3_vcn_enc_session_create(&core, &vcn, &info, &handle);
```

### 4. Job Submission

```c
rdna3_vcn_job_t job = {
    .session_handle = handle,
    .session_type = RDNA3_VCN_SESSION_DECODE_H265,
    .cmd_buf_mc = 0xB0000000,
    .cmd_buf_size = 4096,
    .fence_mc = 0xC0000000,
    .fence_value = 1,
};
rdna3_vcn_dec_submit(&core, &vcn, &job);
rdna3_vcn_wait_fence(&core, &vcn, 0xC0000000, 1, 1000);
```

### 5. N48N/RADV Integration

**Queue Registration:**
```c
rdna3_n48n_ring_t vcn_ring = {0};
rdna3_n48n_set_queue(srv, N48N_HW_IP_VCN_DEC, 0, 0, &vcn_ring);
rdna3_n48n_set_queue(srv, N48N_HW_IP_VCN_ENC, 0, 0, &vcn_ring);
rdna3_n48n_set_queue(srv, N48N_HW_IP_VCN_JPEG, 0, 0, &vcn_ring);
```

**Submit Path:**
- `N48N_SEL_SUBMIT` → `submit()` → VCN IB emission
- VCN IBs use `PKT3(IT_INDIRECT_BUFFER)` with VMID 0
- Fences use `WRITE_DATA` fallback (no VCN-specific EOP yet)

**Capability Bit:** `RDNA3_N48N_CAP_VCN` (bit 3)

### 6. KEXT Integration

**IVars Addition:**
```c
rdna3_vcn_t* vcn;  // optional VCN encode/decode
```

**Firmware Loading:** VCN firmware loaded via `rdna3_psp_load_all()` in `LoadAllFirmware()`

**Initialization:** In `StartFirmware()`:
```c
rdna3_vcn_config_t vcn_cfg = { .enable_clock_gating = 1 };
rdna3_vcn_init(&core, vcn, &gmc, &vcn_cfg);
rdna3_vcn_start(&core, vcn);
```

**Queue Binding:** In `OpenNative()`:
```c
rdna3_n48n_set_queue(srv, N48N_HW_IP_VCN_DEC, 0, 0, &vcn_ring);
rdna3_n48n_set_queue(srv, N48N_HW_IP_VCN_ENC, 0, 0, &vcn_ring);
rdna3_n48n_set_queue(srv, N48N_HW_IP_VCN_JPEG, 0, 0, &vcn_ring);
n48n->caps |= RDNA3_N48N_CAP_VCN;
```

### 7. Supported Codecs

| Codec | Decode | Encode | Notes |
|-------|--------|--------|-------|
| H.264 | ✅ | ✅ | Baseline/High |
| H.265/HEVC | ✅ | ✅ | Main/Main 10 |
| VP9 | ✅ | ❌ | Profile 0/2 |
| AV1 | ✅ (Navi 32/33) | ❌ | |
| JPEG | ✅ | ✅ | Baseline |

### 8. Hardware Requirements

| Component | Requirement |
|-----------|-------------|
| **GPU** | Navi 31/32/33 (RDNA 3) |
| **VCN IP** | Version 4.0.0 or 4.0.4 |
| **Firmware** | `vcn_4_0_0.bin` or `vcn_4_0_4.bin` |
| **PSP** | Must be running (SOS loaded) |
| **GMC/VM** | Initialized with VMID for VCN |
| **PSP** | For firmware loading via LOAD_IP_FW |

### 9. Testing

Host test: `make test-c` → runs `test_vcn`

```bash
TEST VCN probe                    → PASS
TEST GMC init for VCN             → PASS
TEST VCN init                     → PASS
TEST VCN start                    → PASS
TEST VCN firmware load (decode)   → PASS
TEST VCN decode session create    → PASS
TEST VCN encode session create    → PASS
TEST VCN decode submit            → PASS
TEST VCN encode submit            → PASS
TEST VCN session destroy          → PASS
TEST VCN clock gating             → PASS
TEST VCN status                   → PASS
TEST VCN stop                     → PASS
TEST VCN fini                     → PASS
```

### 10. Limitations / TODO

| Feature | Status |
|---------|--------|
| AV1 decode | Partial (Navi 32/33 only) |
| VCN-specific EOP/fence | ❌ Using WRITE_DATA fallback |
| Multi-pipe decode | ✅ 8 rings round-robin |
| Rate control (CBR/VBR) | ⚠️ Basic parameters only |
| Temporal layers | ❌ |
| Scalable Video Coding (SVC) | ❌ |
| Low-latency encode | ❌ |
| HDR metadata (SEI) | ❌ |
| Protected content (DRM) | ❌ |

### 11. Files Added/Modified

| File | Purpose |
|------|---------|
| `driver/core/rdna3_vcn.h` | VCN API header |
| `driver/core/rdna3_vcn.c` | VCN implementation |
| `tests/test_vcn.c` | Host tests |
| `driver/native/rdna3_n48n.h` | VCN capability bit, N48N struct |
| `driver/native/rdna3_n48n_submit.c` | VCN IB/fence emission |
| `driver/kext/RDNA3Driver_Internal.h` | IVars VCN field |
| `driver/kext/RDNA3Driver_Internal.cpp` | VCN init in StartFirmware |
| `driver/kext/RDNA3Driver_IO.cpp` | VCN queue binding in OpenNative |
| `Makefile` | VCN test and sources |

### 12. Hardware Bring-Up Checklist

1. ✅ VCN firmware validated (`test_fw_resources.c`)
2. ✅ VCN probe via IP discovery
3. ✅ VCN rings created and mapped
4. ✅ VCN firmware loaded via PSP
5. ✅ VCN clock gating enabled
6. ❌ Decode session create on hardware
7. ❌ Encode session create on hardware
8. ❌ Frame decode/encode submit
9. ❌ Fence completion wait
10. ❌ N48N VCN queue submission
11. ❌ AV1 decode validation (Navi 32/33)
12. ❌ JPEG encode/decode validation

### 13. VCN Register Map (Key Registers)

| Register | Offset | Purpose |
|----------|--------|---------|
| `VCN_CLOCK_GATING` | 0x0002 | Dynamic/static/CGC gating |
| `VCN_ENGINE_CLOCK_GATING` | 0x0004 | Per-engine clock gating |
| `VCN_GFX_POWER_GATING` | 0x0006 | Power gating control |
| `CMD_DEC_0..7` | 0x0100-0x0107 | Decode doorbells |
| `CMD_ENC_0..7` | 0x0200-0x0207 | Encode doorbells |
| `CMD_JPEG` | 0x0300 | JPEG doorbell |
| `STATUS_DEC_0..7` | 0x1000-0x1007 | Decode status |
| `STATUS_ENC_0..7` | 0x1100-0x1107 | Encode status |
| `STATUS_JPEG` | 0x1200 | JPEG status |

### 14. VCN Command Packet Format

```
Header: [15:0] size (dwords-1) | [23:16] command | [31:24] flags
Body:   Command-specific parameters
```

Example: `DECODE_SESSION_CREATE` (cmd=0x01, size=16 dwords)
```
dw0: 0x0010_0100  (size=16, cmd=0x01)
dw1: session_handle
dw2: codec (0=H264, 1=H265, 2=VP9, 3=AV1)
dw3: width
dw4: height
dw5-6: dpb_buf_mc (64-bit)
dw7-8: ctx_buf_mc (64-bit)
dw9-10: it_buf_mc (64-bit)
dw11-12: bitstream_buf_mc (64-bit)
dw13: dpb_size
dw14: max_ref_frames
dw15: enable_crop
dw16: padding
```