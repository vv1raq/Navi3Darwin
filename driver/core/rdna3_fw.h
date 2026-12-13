/* Firmware file loading: read a .bin from disk, stage it into a DMA slot. */
#ifndef RDNA3_FW_H
#define RDNA3_FW_H

#include <stdint.h>
#include "rdna3_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_FW_MAX_SIZE (32ull * 1024 * 1024)

int rdna3_fw_read_file(const char* path, uint8_t** buf, uint32_t* len,
                       uint32_t max_size);

int rdna3_fw_stage(rdna3_core_t* c, const uint8_t* data, uint32_t len,
                   uint32_t* slot, uint64_t* iova);

#ifdef __cplusplus
}
#endif
#endif