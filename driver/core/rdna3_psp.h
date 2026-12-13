/* PSP (MP0) secure-OS boot for RDNA 3.
 *
 * Protocol from amdgpu psp_v13_0.c (psp_v13_0_bootloader_load_sos). The MP0
 * register base comes from IP discovery; the register numbers are the MP0
 * block offsets from mp_13_0_0_offset.h:
 *
 *     MP0_SMN_C2PMSG_35  0x0063   command / bootloader status (bit 31 = ready)
 *     MP0_SMN_C2PMSG_36  0x0064   firmware address >> 20
 *     MP0_SMN_C2PMSG_58  0x007a   SOS firmware version
 *     MP0_SMN_C2PMSG_81  0x0091   SOS sign of life (non-zero = running)
 *
 * The firmware must already be in GPU-visible memory. rdna3_psp_load_slot()
 * takes a host-provided DMA buffer (mapped by the user client), validates and
 * compacts the SOS payload in place, and boots from a 1 MB aligned MC address
 * inside that buffer. The buffer must be at least 2 MB so a 1 MB aligned
 * window can always be found. Whether that IOVA is actually reachable by the
 * PSP before the GMC is up is a platform property; see docs/DRIVER.md.
 */
#ifndef RDNA3_PSP_H
#define RDNA3_PSP_H

#include <stdint.h>
#include "rdna3_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Dword offsets inside the MP0 block (base index 0). */
#define RDNA3_MP0_SMN_C2PMSG_35  0x0063u
#define RDNA3_MP0_SMN_C2PMSG_36  0x0064u
#define RDNA3_MP0_SMN_C2PMSG_58  0x007Au
#define RDNA3_MP0_SMN_C2PMSG_81  0x0091u

#define RDNA3_PSP_BL__LOAD_SOSDRV  0x20000u
#define RDNA3_PSP_FW_ALIGN         (1u << 20)   /* C2PMSG_36 carries addr >> 20 */
#define RDNA3_PSP_BOOT_DELAY_MS    20u
#define RDNA3_PSP_POLL_MS          1000u
#define RDNA3_PSP_SOS_POLL_MS      2000u

/* Resolve MP0 and read the current status into c->psp_info / c->psp_valid.
 * Only reads registers. Returns RDNA3_OK even when the SOS is not running;
 * inspect kRDNA3PSPFlagSosAlive. Returns RDNA3_E_NOENT without IP discovery,
 * RDNA3_E_UNSUPP for an MP0 that is not v13, RDNA3_E_DATA for a bad entry. */
int rdna3_psp_probe(rdna3_core_t* c);

/* Boot the SOS from `fw_mc_addr` (1 MB aligned GPU/MC address). `fw_size` is
 * the SOS payload size, at most 1 MB. The payload must already be copied to
 * that address by the caller. Returns immediately with RDNA3_OK if the SOS is
 * already alive. RDNA3_E_INVAL for a misaligned/out-of-range address,
 * RDNA3_E_TIMEDOUT if the bootloader or the SOS never answered,
 * RDNA3_E_NODEV if the device reads all ones. */
int rdna3_psp_load_sos(rdna3_core_t* c, uint64_t fw_mc_addr, uint32_t fw_size);

/* Validate the .bin image held in a host-provided DMA slot, move its SOS
 * payload to a 1 MB aligned offset in the same buffer, and boot it. The host
 * must allocate at least 2 MB and fill the slot with the complete .bin file.
 * The slot must have a CPU mapping (hal.dma_cpu).
 *
 * This stages the firmware in system memory (an IODMACommand buffer). The PSP
 * may not be able to read that IOVA before the GMC is up, so rdna3_psp_load_vram()
 * is the preferred path once the BAR0 aperture is known. */
int rdna3_psp_load_slot(rdna3_core_t* c, uint32_t slot, uint32_t blob_size);

/* Preferred path: take the complete .bin from a DMA slot, validate it, copy the
 * SOS payload into VRAM through BAR0 at `vram_offset` (a VRAM offset, not an MC
 * address), and boot from `c->vram_fb_start + vram_offset`. Requires
 * rdna3_gmc_probe_aperture() to have succeeded and the payload to fit inside
 * `c->vram_visible`; the resulting MC address must be 1 MB aligned. */
int rdna3_psp_load_vram(rdna3_core_t* c, uint32_t slot, uint32_t blob_size,
                        uint64_t vram_offset);

/* Read-only refresh of c->psp_info (PSP status plus C2PMSG_58 version). */
void rdna3_psp_dump_status(rdna3_core_t* c);

#ifdef __cplusplus
}
#endif
#endif
