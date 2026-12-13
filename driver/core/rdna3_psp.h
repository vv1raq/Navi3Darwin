#ifndef RDNA3_PSP_H
#define RDNA3_PSP_H

#include <stdint.h>
#include "rdna3_core.h"

#define RDNA3_E_PSP_ERR (-11)

int  rdna3_psp_load_sos(rdna3_core_t* c, uint64_t fw_addr_dma, uint32_t fw_size);
void rdna3_psp_dump_status(rdna3_core_t* c);
int  rdna3_psp_load_from_file(rdna3_core_t* c, const char* path);

#endif /* RDNA3_PSP_H */