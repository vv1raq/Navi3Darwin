#include "rdna3_fw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int rdna3_fw_read_file(const char* path, uint8_t** buf, uint32_t* len,
                       uint32_t max_size)
{
    if (!path || !buf || !len) return RDNA3_E_INVAL;
    *buf = NULL; *len = 0;

    FILE* f = fopen(path, "rb");
    if (!f) return RDNA3_E_NOENT;

    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return RDNA3_E_IO; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return RDNA3_E_IO; }
    if (sz == 0) { fclose(f); return RDNA3_E_DATA; }
    if ((uint64_t)sz > max_size) { fclose(f); return RDNA3_E_NOSPC; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return RDNA3_E_IO; }

    uint8_t* p = malloc((size_t)sz);
    if (!p) { fclose(f); return RDNA3_E_NOMEM; }

    size_t got = fread(p, 1, (size_t)sz, f);
    int err = ferror(f);
    fclose(f);
    if (got != (size_t)sz || err) { free(p); return RDNA3_E_IO; }

    *buf = p;
    *len = (uint32_t)sz;
    return RDNA3_OK;
}

int rdna3_fw_stage(rdna3_core_t* c, const uint8_t* data, uint32_t len,
                   uint32_t* slot, uint64_t* iova)
{
    if (!c || !data || len == 0 || !slot || !iova) return RDNA3_E_INVAL;
    if (!c->hal.dma_cpu) return RDNA3_E_UNSUPP;

    uint32_t s = 0;
    uint64_t addr = 0;
    int rc = rdna3_dma_alloc(c, len, &s, &addr);
    if (rc) return rc;

    void* opaque = NULL;
    rc = rdna3_dma_get(c, s, &opaque);
    if (rc) { rdna3_dma_free(c, s); return rc; }

    void* cpu = c->hal.dma_cpu(c->hal.ctx, opaque);
    if (!cpu) { rdna3_dma_free(c, s); return RDNA3_E_NOMEM; }

    memcpy(cpu, data, len);
    *slot = s;
    *iova = addr;
    return RDNA3_OK;
}