/* SMU v13 (System Management Unit, "MP1") mailbox, as used by RDNA 3 (Navi 31/32/33).
 *
 * The SMU firmware is driven through three MP1 SMN registers, the same way amdgpu does it
 * in drivers/gpu/drm/amd/pm/swsmu/smu13/smu_v13_0.c and smu_cmn.c:
 *
 *     C2PMSG_66  message (driver -> SMU)
 *     C2PMSG_82  argument; the SMU also returns its result here
 *     C2PMSG_90  response (0 = busy / not answered yet)
 *
 * Protocol for one message:
 *   1. wait until the response register is non-zero (the previous message finished)
 *   2. response = 0, argument = arg, message = msg   (in that order)
 *   3. wait until the response register is non-zero, check it is RDNA3_SMU_RESP_OK
 *   4. read the result from the argument register
 *
 * The MP1 register base is never hard-coded: it comes from IP discovery (rdna3_ip_base()).
 *
 * Only read-only queries are implemented (versions, running feature mask). Nothing here
 * changes clocks, power limits or SMU features. The mailbox is shared hardware state:
 * serialise callers, or call it only before the device is exposed to user clients. */
#ifndef RDNA3_SMU_H
#define RDNA3_SMU_H

#include <stdint.h>
#include "rdna3_core.h"
#include "rdna3_discovery.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Dword offsets inside the MP1 block (base index 0), from mp_13_0_0_offset.h. */
#define RDNA3_MP1_SMN_C2PMSG_66  0x0282u
#define RDNA3_MP1_SMN_C2PMSG_82  0x0292u
#define RDNA3_MP1_SMN_C2PMSG_90  0x029Au

#define RDNA3_SMU_MAJOR          13       /* MP1 IP major version handled here */

/* Message IDs (smu_v13_0_0_ppsmc.h). Only the read-only ones are listed. */
enum {
    RDNA3_SMU_MSG_TEST                  = 0x01,   /* returns arg + 1 */
    RDNA3_SMU_MSG_GET_SMU_VERSION       = 0x02,
    RDNA3_SMU_MSG_GET_DRIVER_IF_VERSION = 0x03,
    RDNA3_SMU_MSG_GET_RUNNING_FEAT_LOW  = 0x0C,
    RDNA3_SMU_MSG_GET_RUNNING_FEAT_HIGH = 0x0D
};

/* Response codes (PPSMC_Result_*). */
enum {
    RDNA3_SMU_RESP_OK       = 0x01,
    RDNA3_SMU_RESP_BUSY     = 0xFC,   /* command rejected, SMU busy */
    RDNA3_SMU_RESP_PREREQ   = 0xFD,   /* command rejected, prerequisite not met */
    RDNA3_SMU_RESP_UNKNOWN  = 0xFE,   /* unknown command */
    RDNA3_SMU_RESP_FAILED   = 0xFF
};

#define RDNA3_SMU_POLL_MAX   2000u    /* polls of the response register; 1 ms apart if the HAL can sleep */
#define RDNA3_SMU_TEST_ARG   0x1234u

/* SMU firmware version: [31:24] program, [23:16] major, [15:8] minor, [7:0] debug. */
#define RDNA3_SMU_VER_PROGRAM(v) ((uint8_t)((v) >> 24))
#define RDNA3_SMU_VER_MAJOR(v)   ((uint8_t)((v) >> 16))
#define RDNA3_SMU_VER_MINOR(v)   ((uint8_t)((v) >> 8))
#define RDNA3_SMU_VER_DEBUG(v)   ((uint8_t)(v))

/* Send one message. `out` (may be NULL) receives the argument register after the SMU
 * answered; `resp` (may be NULL) receives the raw response register.
 * Returns RDNA3_OK; RDNA3_E_NOENT if IP discovery has not run or has no MP1;
 * RDNA3_E_UNSUPP if MP1 is not v13; RDNA3_E_NODEV if the device reads all ones;
 * RDNA3_E_TIMEDOUT if the SMU never answered; RDNA3_E_REJECT if it answered with an error. */
int rdna3_smu_send(rdna3_core_t* c, uint32_t msg, uint32_t arg, uint32_t* out, uint32_t* resp);

/* Query SMU version, driver interface version and running features; fills c->smu_info and
 * sets c->smu_valid. Versions are required (an error is returned and smu_valid stays 0),
 * TestMessage and the feature mask are best effort and only set flags. */
int rdna3_smu_probe(rdna3_core_t* c);

/* Human readable name of a response code ("?" if unknown). */
const char* rdna3_smu_resp_name(uint32_t resp);

#ifdef __cplusplus
}
#endif
#endif
