/* IP discovery: finds out which IP blocks (GC, SDMA, MMHUB, NBIO, MP0, ...) the GPU
 * contains and where their registers live.
 *
 * The firmware leaves a "discovery binary" in the last 64 KB of VRAM. It is parsed
 * the same way amdgpu does (drivers/gpu/drm/amd/amdgpu/amdgpu_discovery.c), so
 * the register bases of every IP block can be looked up instead of hard-coded.
 *
 * - rdna3_discovery_parse()  pure: bytes -> table. Host-testable, validates everything.
 * - rdna3_discovery_load()   reads the binary out of VRAM through MM_INDEX/MM_DATA
 *                            and fills the table in the core.
 * - rdna3_ip_*()             lookups on the loaded table.
 */
#ifndef RDNA3_DISCOVERY_H
#define RDNA3_DISCOVERY_H

#include <stdint.h>
#include "rdna3_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RDNA3_DISCOVERY_BINARY_SIGNATURE 0x28211407u
#define RDNA3_DISCOVERY_TABLE_SIGNATURE  0x53445049u   /* "IPDS" */
#define RDNA3_DISCOVERY_TMR_OFFSET       (64u << 10)   /* from the end of VRAM */
#define RDNA3_DISCOVERY_TMR_SIZE         (10u << 10)   /* default amount to read */
#define RDNA3_DISCOVERY_BUF_SIZE         (16u << 10)   /* buffer rdna3_discovery_load() needs */

/* Registers in the MMIO BAR (byte offsets; amdgpu_discovery.c lists them in dwords). */
#define RDNA3_REG_MM_INDEX          (0x0u * 4)
#define RDNA3_REG_MM_DATA           (0x1u * 4)
#define RDNA3_REG_MM_INDEX_HI       (0x6u * 4)
#define RDNA3_REG_RCC_CONFIG_MEMSIZE (0xde3u * 4)      /* VRAM size in MB */
#define RDNA3_REG_DRIVER_SCRATCH_0  (0x94u * 4)        /* TMR offset, low  */
#define RDNA3_REG_DRIVER_SCRATCH_1  (0x95u * 4)        /* TMR offset, high */
#define RDNA3_REG_DRIVER_SCRATCH_2  (0x96u * 4)        /* TMR size         */
#define RDNA3_REG_MP0_C2PMSG_33     (0x16061u * 4)     /* bit 31: IFWI init done */

/* A subset of the hardware IDs from amdgpu's soc15_hw_ip.h. */
enum {
    RDNA3_HWID_MP1    = 1,   RDNA3_HWID_MP2   = 2,   RDNA3_HWID_THM   = 3,
    RDNA3_HWID_SMUIO  = 4,   RDNA3_HWID_FUSE  = 5,   RDNA3_HWID_CLKA  = 6,
    RDNA3_HWID_PWR    = 10,  RDNA3_HWID_GC    = 11,  RDNA3_HWID_VCN   = 12,
    RDNA3_HWID_AUDIO_AZ = 13, RDNA3_HWID_ACP   = 14,
    RDNA3_HWID_MMHUB  = 34,  RDNA3_HWID_ATHUB = 35,  RDNA3_HWID_OSSSYS = 40,
    RDNA3_HWID_HDP    = 41,  RDNA3_HWID_SDMA0 = 42,  RDNA3_HWID_SDMA1 = 43,
    RDNA3_HWID_DF     = 46,  RDNA3_HWID_PCIE  = 70,  RDNA3_HWID_NBIF  = 108,
    RDNA3_HWID_UMC    = 150, RDNA3_HWID_MP0   = 255, RDNA3_HWID_DMU   = 271
};

/* Parse a discovery binary of `len` valid bytes. Fills `sum` (tmrOffset/vramSizeMB are
 * left for the caller) and up to max_ents entries. Returns RDNA3_OK, RDNA3_E_INVAL for
 * bad arguments, RDNA3_E_DATA for a corrupt or unsupported binary. */
int rdna3_discovery_parse(const uint8_t* bin, uint32_t len, RDNA3IPSummary* sum,
                          RDNA3IPEntry* ents, uint32_t max_ents);

/* Read the binary from VRAM into buf (buf_size >= RDNA3_DISCOVERY_BUF_SIZE) and parse
 * it into the core. Uses MM_INDEX/MM_DATA, which are shared state: call this before
 * the device is exposed to user clients, or serialise it with register access. */
int rdna3_discovery_load(rdna3_core_t* c, uint8_t* buf, uint32_t buf_size);

/* Lookups; they return RDNA3_E_NOENT when discovery has not run or the IP is absent. */
int rdna3_ip_find(const rdna3_core_t* c, uint16_t hw_id, uint8_t instance, const RDNA3IPEntry** out);
int rdna3_ip_base(const rdna3_core_t* c, uint16_t hw_id, uint8_t instance, uint32_t base_idx, uint32_t* base);
int rdna3_ip_get(const rdna3_core_t* c, uint32_t index, const RDNA3IPEntry** out);   /* by table position */
uint32_t rdna3_ip_count(const rdna3_core_t* c, uint16_t hw_id);   /* instances of hw_id */
const char* rdna3_ip_name(uint16_t hw_id);                         /* "?" if unknown */

#ifdef __cplusplus
}
#endif
#endif
