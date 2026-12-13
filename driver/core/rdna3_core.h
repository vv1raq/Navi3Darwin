/* RDNA3 core — чистый C, без зависимостей от DriverKit.
 * Вся работа с железом идёт через HAL-колбэки, поэтому ядро
 * компилируется внутри dext и тестируется на хосте с mock-HAL. */
#ifndef RDNA3_CORE_H
#define RDNA3_CORE_H

#include <stdint.h>
#include "RDNA3Shared.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_OK        0
#define RDNA3_E_INVAL  (-1)
#define RDNA3_E_NODEV  (-2)
#define RDNA3_E_NOMEM  (-3)
#define RDNA3_E_NOSPC  (-4)
#define RDNA3_E_IO     (-5)
#define RDNA3_E_NOENT  (-6)

#define AMD_VENDOR_ID  0x1002

/* BAR регистров RDNA 3 — 512 KB (BAR5). Doorbell BAR2 = 2 MB, поэтому
 * верхняя граница 1 MB отсекает doorbell. */
#define RDNA3_MMIO_MIN_SIZE (128ull * 1024)
#define RDNA3_MMIO_MAX_SIZE (1024ull * 1024)
#define RDNA3_DMA_MAX_SIZE  (256ull * 1024 * 1024)

typedef struct rdna3_hal {
    void* ctx;
    int  (*cfg_read16)(void* ctx, uint16_t off, uint16_t* v);
    int  (*cfg_write16)(void* ctx, uint16_t off, uint16_t v);
    int  (*bar_info)(void* ctx, uint8_t i, uint8_t* mem_index, uint64_t* size, uint8_t* type);
    int  (*mmio_read32)(void* ctx, uint8_t bar, uint32_t off, uint32_t* v);
    int  (*mmio_write32)(void* ctx, uint8_t bar, uint32_t off, uint32_t v);
    /* Выделить DMA-буфер; opaque — платформенный хэндл, iova — адрес для GPU. */
    int  (*dma_alloc)(void* ctx, uint64_t size, void** opaque, uint64_t* iova);
    void (*dma_free)(void* ctx, void* opaque);
} rdna3_hal_t;

typedef struct {
    void*    opaque;
    uint64_t iova;
    uint64_t size;
    uint8_t  used;
} rdna3_dma_slot_t;

typedef struct rdna3_core {
    rdna3_hal_t      hal;
    RDNA3Info        info;
    uint8_t          mmio_bar;      /* 0xFF = не найден */
    uint64_t         mmio_size;
    rdna3_dma_slot_t dma[RDNA3_MAX_DMA];
} rdna3_core_t;

int  rdna3_is_supported(uint16_t vendor, uint16_t device);
int  rdna3_core_init(rdna3_core_t* c, const rdna3_hal_t* hal);
int  rdna3_core_probe(rdna3_core_t* c);      /* ID, bus master, поиск MMIO BAR */
void rdna3_core_shutdown(rdna3_core_t* c);   /* освобождает все DMA-слоты */

int  rdna3_reg_read(rdna3_core_t* c, uint32_t off, uint32_t* v);
int  rdna3_reg_write(rdna3_core_t* c, uint32_t off, uint32_t v);

int  rdna3_dma_alloc(rdna3_core_t* c, uint64_t size, uint32_t* slot, uint64_t* iova);
int  rdna3_dma_free(rdna3_core_t* c, uint32_t slot);
int  rdna3_dma_get(rdna3_core_t* c, uint32_t slot, void** opaque);

#ifdef __cplusplus
}
#endif
#endif
