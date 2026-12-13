/*
 * rdna3_psp.c - Minimal PSP firmware loading for Navi 3x (RDNA 3)
 *
 * References psp_v13_0.c from the Linux kernel (amdgpu).
 * Register access goes through the existing rdna3_reg_read/rdna3_reg_write HAL.
 */
#include "rdna3_psp.h"
#include "rdna3_core.h"
#include "rdna3_discovery.h"
#include "rdna3_fw.h"
#include <stddef.h>
#include <stdlib.h>

/*
 * PSP mailbox registers live in MP0 SMN space and are reached through the
 * indirect SMN window. The offsets below are the SMN addresses used by
 * amdgpu's psp_v13_0.c (mmMP0_SMN_C2PMSG_35 etc.), expressed as dword indices.
 * NOTE: the real driver also needs the SMN index/data registers to reach them;
 * rdna3_reg_read/write only cover the direct MMIO BAR. This is the gap that
 * must be filled before this code can talk to real hardware.
 */
#define PSP_C2PMSG_35  0x00A0  /* command / status */
#define PSP_C2PMSG_36  0x00A1  /* firmware address, high 32 bits */
#define PSP_C2PMSG_81  0x00B8  /* SOS status */

#define PSP_BL__LOAD_SOSDRV  0x20000
#define PSP_BOOTLOADER_RETRY 10

/* Read/write via the existing HAL. Returns 0 on success, negative on error. */
static int psp_read(rdna3_core_t* c, uint32_t off, uint32_t* v)
{
    return rdna3_reg_read(c, off * 4, v);
}

static int psp_write(rdna3_core_t* c, uint32_t off, uint32_t v)
{
    return rdna3_reg_write(c, off * 4, v);
}

static int rdna3_psp_wait_bootloader(rdna3_core_t* c)
{
    uint32_t val = 0;
    for (int i = 0; i < PSP_BOOTLOADER_RETRY; i++) {
        int rc = psp_read(c, PSP_C2PMSG_35, &val);
        if (rc) return rc;
        if (val & 0x80000000u) {
            if ((val & 0xFFu) != 0)
                return RDNA3_E_PSP_ERR;   /* see header */
            return RDNA3_OK;
        }
        if (c->hal.delay_ms) c->hal.delay_ms(c->hal.ctx, 1);
    }
    return RDNA3_E_TIMEDOUT;
}

int rdna3_psp_load_sos(rdna3_core_t* c, uint64_t fw_addr_dma, uint32_t fw_size)
{
    if (!c || fw_size == 0) return RDNA3_E_INVAL;

    uint32_t addr_hi = (uint32_t)(fw_addr_dma >> 32);
    int rc = psp_write(c, PSP_C2PMSG_36, addr_hi);
    if (rc) return rc;

    /* The real sequence also programs addr_lo and size (C2PMSG_37/_38/_39);
       see psp_v13_0_bootloader_load_sos. Omitted here on purpose. */

    rc = psp_write(c, PSP_C2PMSG_35, PSP_BL__LOAD_SOSDRV);
    if (rc) return rc;

    return rdna3_psp_wait_bootloader(c);
}

int rdna3_psp_load_from_file(rdna3_core_t* c, const char* path)
{
    uint8_t* data = NULL;
    uint32_t len = 0;
    uint32_t slot = 0;
    uint64_t iova = 0;
    int rc;

    rc = rdna3_fw_read_file(path, &data, &len, (uint32_t)RDNA3_FW_MAX_SIZE);
    if (rc) return rc;

    rc = rdna3_fw_stage(c, data, len, &slot, &iova);
    free(data);
    if (rc) return rc;

    rc = rdna3_psp_load_sos(c, iova, len);
    rdna3_dma_free(c, slot);
    return rc;
}
void rdna3_psp_dump_status(rdna3_core_t* c)
{
    uint32_t v35 = 0, v36 = 0, v81 = 0;
    (void)psp_read(c, PSP_C2PMSG_35, &v35);
    (void)psp_read(c, PSP_C2PMSG_36, &v36);
    (void)psp_read(c, PSP_C2PMSG_81, &v81);
    /* log v35, v36, v81 */
}