// Shared dext <-> user-space interface. No DriverKit/IOKit dependencies.
#pragma once
#include <stdint.h>

// ABI versioning (append-only evolution).
// - MAJOR bumps on incompatible layout/selector semantic changes.
// - MINOR bumps on backward-compatible additions (new selectors/flags/fields appended).
// - Existing selector IDs and struct field offsets/sizes must remain stable.
// - Unknown selectors return kIOReturnUnsupported.
// - Struct outputs may grow; callers must accept outputSize >= expected size.
#define RDNA3_ABI_MAJOR 1
#define RDNA3_ABI_MINOR 1
#define RDNA3_ABI_VERSION ((RDNA3_ABI_MAJOR << 16) | RDNA3_ABI_MINOR)

#define RDNA3_MAX_BARS 6
#define RDNA3_MAX_DMA  16
#define RDNA3_MAX_RINGS 16

/* IOKit messages sent to interested clients (IOServiceAddInterestNotification()).
 *
 * Contract (stable, scalar argument):
 * - kRDNA3MessageEop:   argument = cumulative CP EOP count (uintptr_t). Legacy/compat.
 * - kRDNA3MessageEvent: argument = packed RDNA3 event (see RDNA3_EVENT_* helpers).
 *   Low 8 bits: event type (RDNA3Evt*). Bits 8..15: source/hub. Bits 16..63: counter/seq.
 *
 * Backpressure: the driver coalesces notifications (at most one per event type per drain
 * window) and rate-limits by dropping repeats while a flood is active; counters in
 * RDNA3IHStats expose drops/storms for polling clients. */
#ifndef iokit_vendor_specific_msg
#define iokit_vendor_specific_msg(message) (0xe0000000u | (message))
#endif
#define kRDNA3MessageEop    iokit_vendor_specific_msg(0x52444e33u) /* 'RDN3' legacy EOP */
#define kRDNA3MessageEvent  iokit_vendor_specific_msg(0x52444e34u) /* 'RDN4' generic event */

enum {
    RDNA3_EVT_NONE      = 0,
    RDNA3_EVT_EOP       = 1,  /* CP EOP; data = cumulative eop count */
    RDNA3_EVT_VM_FAULT  = 2,  /* VM/page fault; source = hub (0=GFX,1=MMHUB), data = fault count */
    RDNA3_EVT_CP_FAULT  = 3,  /* CP bad opcode/priv reg/instr; source = cp source id, data = fault count */
    RDNA3_EVT_SDMA_IRQ  = 4,  /* SDMA interrupt observed; source = instance, data = count */
    RDNA3_EVT_MES_IRQ   = 5,  /* MES interrupt observed; data = count */
    RDNA3_EVT_OVERFLOW  = 6,  /* IH ring overflow; data = overflow count */
    RDNA3_EVT_STORM     = 7,  /* IH storm throttled; data = storm count */
    RDNA3_EVT_RESET     = 8,  /* GPU reset requested/completed; source = reason, data = seq */
    RDNA3_EVT_RECOVERY  = 9   /* GPU recovery completed/failed; source = status(0=ok), data = seq */
};

static inline uintptr_t rdna3_event_pack(uint8_t type, uint8_t source, uint64_t counter)
{
    return (uintptr_t)((uint64_t)type | ((uint64_t)source << 8) | (counter << 16));
}
static inline uint8_t rdna3_event_type(uintptr_t v) { return (uint8_t)(v & 0xFFu); }
static inline uint8_t rdna3_event_source(uintptr_t v) { return (uint8_t)((v >> 8) & 0xFFu); }
static inline uint64_t rdna3_event_counter(uintptr_t v) { return ((uint64_t)v) >> 16; }

#define RDNA3_MAX_IP        256   // IP blocks kept from the IP discovery table
#define RDNA3_IP_MAX_BASES  16    // base addresses kept per IP block

enum { kRDNA3RingFlagDoorbell = 1u << 0,   // the ring is mapped to a doorbell BAR (BAR2)
       kRDNA3RingFlagFenced   = 1u << 1,   // fencing was performed on the ring
       kRDNA3RingFlagHung    = 1u << 2,   // the producer stopped filling the ring in time
       kRDNA3RingFlagIrq     = 1u << 3 };  // an interrupt was seen for the ring

enum RDNA3Selector {
    kRDNA3GetInfo = 0,   // out: struct RDNA3Info
    kRDNA3ReadReg,       // in: scalar[0]=offset            out: scalar[0]=value
    kRDNA3Reserved2,     // was WriteReg; removed, always kIOReturnUnsupported
    kRDNA3AllocDMA,      // in: scalar[0]=size              out: scalar[0]=slot, [1]=IOVA
    kRDNA3FreeDMA,       // in: scalar[0]=slot
    kRDNA3GetIPSummary,  // out: struct RDNA3IPSummary
    kRDNA3GetIPEntry,    // in: scalar[0]=index (0..numIPs-1)   out: struct RDNA3IPEntry
    kRDNA3GetSMUInfo,    // out: struct RDNA3SMUInfo (kIOReturnNotReady if the SMU probe did not run or failed)
    kRDNA3GetGMCInfo,    // out: struct RDNA3GMCInfo (kIOReturnNotReady if the GMC was not set up)
    kRDNA3GetPSPInfo,    // out: struct RDNA3PSPInfo (kIOReturnNotReady if IP discovery did not find MP0)
    kRDNA3LoadFirmware,  // in: scalar[0]=DMA slot, scalar[1]=size of the .bin in it
    kRDNA3LoadFirmwareVram, // in: scalar[0]=DMA slot, [1]=size, [2]=VRAM offset (BAR0-relative)
    kRDNA3GetRingInfo,   // out: struct RDNA3RingSummary
    kRDNA3AllocRing,     // in: scalar[0]=nslots; out: scalar[0]=ring index
    kRDNA3FreeRing,      // in: scalar[0]=ring index
    kRDNA3BindRingVmid,  // in: scalar[0]=ring index, scalar[1]=vmid
    kRDNA3LoadGCFirmware, // in: scalar[0]=DMA slot, [1]=size, [2]=kind
    kRDNA3MesMapQueue,   // in: queue type, pipe, queue, doorbell, MQD IOVA, WPTR IOVA, PT IOVA, VMID (VMID must be a registered GMC GPUVM context; PT IOVA must match that VMID's root page table)
    kRDNA3MesRemoveQueue,// in: queue type, pipe, queue
    kRDNA3MesCreateQueue,// in: scalar[0]=type,[1]=pipe,[2]=queue,[3]=vmid,[4]=owner_lo,[5]=owner_hi
    kRDNA3MesDestroyQueue,// in: scalar[0]=type,[1]=pipe,[2]=queue,[3]=owner_lo,[4]=owner_hi
    kRDNA3MesSuspendQueue,// in: scalar[0]=type,[1]=pipe,[2]=queue,[3]=owner_lo,[4]=owner_hi
    kRDNA3MesResumeQueue, // in: scalar[0]=type,[1]=pipe,[2]=queue,[3]=owner_lo,[4]=owner_hi
    kRDNA3Submit,        // in: scalar[0]=ring index, [1]=DMA slot, [2]=dword count
    kRDNA3GetRingHead,   // in: scalar[0]=ring index; out: scalar[0]=wptr
    kRDNA3GetDCNInfo,    // out: struct RDNA3DCNInfo (read-only DCN 3.2 probe)
    kRDNA3DCNSetScanout, // in: scalar[0]=pipe, scalar[1]=GPU (MC) address
    kRDNA3GetIHStats,    // out: struct RDNA3IHStats (kIOReturnNotReady if IH is not set up)
    kRDNA3GfxSmoke,      // in: scalar[0]=timeout_ms (0 => default). out: scalar[0]=fence. Bring-up only.
    kRDNA3GetGfxStatus,  // out: struct RDNA3GfxStatus
    kRDNA3GfxReset,      // no args: GRBM soft reset of GFX/CP
    kRDNA3SdmaSmoke,     // in: scalar[0]=instance, scalar[1]=timeout_ms. out: scalar[0]=fence
    kRDNA3GetMesStatus,  // out: struct RDNA3MesStatus
    kRDNA3GetSdmaStatus, // out: struct RDNA3SdmaStatus
    kRDNA3DCNPageFlip,   // in: scalar[0]=pipe, [1]=mc_addr, [2]=wait_vblank  out: struct RDNA3DCNFlipStatus
    kRDNA3DCNGetFlipStatus, // in: scalar[0]=pipe  out: struct RDNA3DCNFlipStatus
    kRDNA3DCNGetVblank,  // in: scalar[0]=pipe  out: struct RDNA3DCNVblank
    kRDNA3DCNWaitVblank, // in: scalar[0]=pipe, [1]=timeout_ms  out: struct RDNA3DCNVblank
    kRDNA3DCNSetMode,    // in: struct RDNA3DCNModeSet  out: struct RDNA3DCNInfo (refreshed)
    kRDNA3DCNDisablePipe,// in: scalar[0]=pipe, [1]=flags
    kRDNA3DCNHpdRead,    // in: scalar[0]=hpd  out: struct RDNA3DCNHpd
    kRDNA3DCNListOutputs,// out: struct RDNA3DCNOutputs
    kRDNA3DCNReadEdid,   // in: scalar[0]=aux_inst  out: 128 bytes EDID
    kRDNA3GPUReset,      // no args: targeted CP/GFX reset (bring-up only)
    kRDNA3GPURecovery,   // no args: full recovery (bring-up only)
    kRDNA3RecoverSource, // in: scalar[0]=kind (1=CP/GFX,2=SDMA,3=MES), scalar[1]=instance
    kRDNA3SubmitIB,      // in: scalar[0]=ring, [1]=dmaSlot, [2]=dwordCount, [3]=flags
    kRDNA3WaitFence,     // in: scalar[0]=dmaSlot, [1]=offsetBytes, [2]=valueLo, [3]=valueHi, [4]=timeoutMs
    kRDNA3SignalFence,   // in: scalar[0]=dmaSlot, [1]=offsetBytes, [2]=valueLo, [3]=valueHi
    kRDNA3SelectorCount
};

typedef struct {
    uint16_t vendorID;
    uint16_t deviceID;
    uint8_t  revision;
    uint8_t  mmioBarIndex;     // BAR chosen for MMIO registers
    uint8_t  _pad[2];
    uint64_t barSize[RDNA3_MAX_BARS];
    uint8_t  barIndex[RDNA3_MAX_BARS];
    uint8_t  barType[RDNA3_MAX_BARS];
} RDNA3Info;

// IP discovery results (see driver/core/rdna3_discovery.h).
enum { kRDNA3IPFlag64BitBase = 1u << 0,   // table stores 64-bit base addresses
       kRDNA3IPFlagTruncated = 1u << 1 }; // more IPs/bases than the fixed arrays could hold

typedef struct {
    uint64_t tmrOffset;       // VRAM offset the binary was read from
    uint32_t vramSizeMB;      // RCC_CONFIG_MEMSIZE
    uint32_t binarySize;      // header binary_size
    uint16_t binVerMajor;
    uint16_t binVerMinor;
    uint16_t tableVersion;    // IP discovery table version
    uint16_t numDies;
    uint16_t numIPs;          // entries available through kRDNA3GetIPEntry
    uint16_t totalIPs;        // entries present in the table
    uint32_t flags;           // kRDNA3IPFlag*
} RDNA3IPSummary;

typedef struct {
    uint16_t hwID;            // hardware ID (soc15_hw_ip.h)
    uint8_t  instance;
    uint8_t  numBase;         // base addresses in the table (may exceed RDNA3_IP_MAX_BASES)
    uint8_t  major;
    uint8_t  minor;
    uint8_t  revision;
    uint8_t  extra;           // table v<3: bits[3:0] harvest; v>=3: [3:0] sub-revision, [7:4] variant
    uint32_t base[RDNA3_IP_MAX_BASES];   // register base, in dwords
} RDNA3IPEntry;

// SMU v13 (MP1 mailbox) probe results (see driver/smu/rdna3_smu.h). Read-only data cached at
// start; user space cannot send arbitrary SMU messages.
enum { kRDNA3SMUFlagTestOK        = 1u << 0,   // TestMessage echoed argument + 1
       kRDNA3SMUFlagFeaturesValid = 1u << 1 }; // enabledFeatures was read successfully

typedef struct {
    uint64_t enabledFeatures;   // running SMU feature mask (valid if kRDNA3SMUFlagFeaturesValid)
    uint32_t smuVersion;        // raw: [31:24] program, [23:16] major, [15:8] minor, [7:0] debug
    uint32_t driverIfVersion;   // driver <-> SMU interface version
    uint32_t mp1Base;           // MP1 register base (dwords) the mailbox was reached through
    uint32_t flags;             // kRDNA3SMUFlag*
    uint8_t  mp1Major;          // MP1 IP version from IP discovery
    uint8_t  mp1Minor;
    uint8_t  mp1Revision;
    uint8_t  _pad;
    uint32_t _reserved;
} RDNA3SMUInfo;

// GMC / GPUVM state (see driver/gmc/rdna3_gmc.h). All addresses are GPU (MC) byte addresses
// except fbOffset, which is the physical base of VRAM used in page table entries.
enum { kRDNA3GMCFlagLargeBAR = 1u << 0 };   // BAR0 covers all of VRAM

typedef struct {
    uint64_t vramSize;
    uint64_t visibleVramSize;   // VRAM reachable by the CPU through BAR0
    uint64_t fbStart, fbEnd;    // VRAM aperture (inclusive end)
    uint64_t fbOffset;
    uint64_t gartStart, gartEnd;
    uint64_t sysApertureLow, sysApertureHigh;   // system aperture (inclusive end)
    uint32_t gcVersion;         // major << 16 | minor << 8 | revision
    uint32_t mmhubVersion;
    uint32_t flags;             // kRDNA3GMCFlag*
    uint32_t numVMIDs;          // VMIDs available to the driver
} RDNA3GMCInfo;

// PSP (MP0) state (see driver/core/rdna3_psp.h). Read-only snapshot for user space.
enum { kRDNA3PSPFlagValid    = 1u << 0,   // MP0 was found in the IP discovery table
       kRDNA3PSPFlagSosAlive = 1u << 1,   // C2PMSG_81 != 0: the secure OS is running
       kRDNA3PSPFlagFwLoaded = 1u << 2 }; // this driver booted the SOS in this session

typedef struct {
    uint64_t fwMcAddr;      // GPU (MC) address the SOS was booted from, 1 MB aligned
    uint32_t mp0Base;       // MP0 register base from IP discovery, in dwords
    uint32_t sosVersion;    // C2PMSG_58, valid when the SOS is alive
    uint32_t status;        // C2PMSG_81
    uint32_t bootloader;    // C2PMSG_35
    uint32_t fwSize;        // SOS payload size in bytes
    uint32_t flags;         // kRDNA3PSPFlag*
} RDNA3PSPInfo;

// Rings (see driver/core/rdna3_ring.h). One ring per ring-capable IP block
// (GFX, SDMA, IH); the doorbell BAR (BAR2) maps them.
typedef struct {
    uint32_t index;        // ring index
    uint32_t used;         // 1 = allocated
    uint32_t slot;         // DMA slot holding the ring buffer, 0xFFFFFFFF if none
    uint32_t ip_index;     // index into the discovery table, 0xFFFFFFFF if none
    uint32_t base;         // IP block register base (dwords)
    uint32_t nslots;       // ring slots
    uint32_t wptr;         // next slot the producer will write
    uint32_t rptr;         // next slot the consumer has read
    uint32_t size;         // ring buffer size in bytes
    uint32_t doorbell;     // BAR index of the doorbell BAR
    uint32_t flags;        // kRDNA3RingFlag*
    uint32_t vmid;         // bound VMID (0 = not bound)
    uint32_t irq_index;    // interrupt index, 0xFFFFFFFF if not attached
    uint32_t irq_source;   // interrupt source handle, 0xFFFFFFFF if none
    uint64_t iova;         // ring buffer address (GPU/system DMA space), 0 if none
} RDNA3Ring;

typedef struct {
    uint32_t count;
    RDNA3Ring rings[RDNA3_MAX_RINGS];
} RDNA3RingSummary;

// DCN 3.2 display (see driver/dcn/rdna3_dcn.h). Structures mirror rdna3_dcn_* types.
#define RDNA3_DCN_MAX_PIPES 4
#define RDNA3_DCN_MAX_OUTPUTS 6

typedef struct {
    uint8_t  pipe;
    uint8_t  otgEnabled;
    uint8_t  hubpActive;
    uint8_t  bpp;
    uint32_t pixelFormat;
    uint32_t hTotal, vTotal;
    uint32_t hActive, vActive;
    uint32_t pitchPixels;
    uint32_t viewportW, viewportH;
    uint64_t surfaceMc;
    uint64_t vramOffset;
    uint8_t  inVram;
    uint8_t  cpuVisible;
    uint8_t  swMode;
    uint8_t  pipeAligned;
    uint8_t  numPipes;
    uint8_t  pipeInterleave;
    uint8_t  dccEnable;
    uint8_t  dccIndBlk;
    uint16_t _padLayout;
    uint64_t metaSurfaceMc;
} RDNA3DCNPipe;

typedef struct {
    uint8_t  major, minor, revision;
    uint8_t  npipes;
    uint8_t  activePipes;
    uint8_t  _pad[3];
    uint32_t base;
    RDNA3DCNPipe pipe[RDNA3_DCN_MAX_PIPES];
} RDNA3DCNInfo;

typedef struct {
    uint8_t  pipe;
    uint8_t  pending;
    uint8_t  locked;
    uint8_t  _pad;
    uint64_t currentMc;
    uint64_t requestedMc;
    uint64_t flipCount;
} RDNA3DCNFlipStatus;

typedef struct {
    uint8_t  pipe;
    uint8_t  inVblank;
    uint8_t  inActive;
    uint8_t  vUpdatePending;
    uint32_t vCount;
    uint32_t hCount;
    uint64_t vblankCount;
} RDNA3DCNVblank;

typedef struct {
    uint8_t  hpd;
    uint8_t  connected;
    uint8_t  rxInt;
    uint8_t  enabled;
    uint32_t rawStatus;
    uint32_t rawControl;
} RDNA3DCNHpd;

typedef struct {
    uint8_t  id;
    uint8_t  type;
    uint8_t  auxInst;
    uint8_t  hpdInst;
    int8_t   pipe;
    uint8_t  connected;
    uint8_t  _pad[2];
} RDNA3DCNOutput;

typedef struct {
    uint8_t count;
    uint8_t _pad[3];
    RDNA3DCNOutput out[RDNA3_DCN_MAX_OUTPUTS];
} RDNA3DCNOutputs;

typedef struct {
    uint32_t hActive, vActive;
    uint32_t hTotal, vTotal;
    uint32_t hSyncStart, hSyncEnd;
    uint32_t vSyncStart, vSyncEnd;
    uint32_t pixelFormat;
    uint32_t pitchPixels;
    uint64_t mcAddr;
    uint32_t pipe;
    uint32_t flags; /* RDNA3_DCN_BRINGUP_* */
} RDNA3DCNModeSet;

// IH statistics (see rdna3_ih_stats_t in driver/core/rdna3_ih.h). Mirrored in the shared ABI
// for the kRDNA3GetIHStats selector.
typedef struct {
    uint64_t batches;
    uint64_t entries;
    uint64_t unhandled;
    uint64_t overflows;
    uint64_t cpEop;
    uint64_t cpFaults;
    uint64_t vmFaults;
    uint64_t lastVmFaultAddr;
    uint16_t lastVmFaultPasid;
    uint8_t  lastVmFaultVmid;
    uint8_t  lastVmFaultHub;
    uint8_t  lastCpFaultSource;
    uint8_t  _pad[3];
    uint64_t sdmaIrqs;
    uint64_t mesIrqs;
    uint64_t vmFaultRetries;
    uint64_t storms;
    uint32_t lastVmFaultStatus;
    uint32_t notifyDropped;    /* event notifications coalesced/dropped by backpressure */
    /* Extended diagnostics (ring1/retry CAM/doorbell). */
    uint64_t ring1Entries;
    uint64_t ring1Overflows;
    uint32_t lastGfxhubFaultStatus;
    uint32_t lastMmhubFaultStatus;
    uint8_t  doorbellMode;
    uint8_t  doorbellFallback;
    uint8_t  ring1DoorbellMode;
    uint8_t  ring1DoorbellFallback;
    uint32_t retryCamPending;
    uint32_t retryCamServiced;
    uint64_t lastTimestamp;
} RDNA3IHStats;

typedef struct {
    uint32_t stage;
    uint32_t failStage;
    int32_t  error;
    uint32_t cpStat;
    uint32_t rbActive;
    uint32_t grbmSoftReset;
    uint32_t rlcCntl;
    uint32_t meCntl;
    uint32_t mecCntl;
    uint32_t rbCntl;
    uint32_t gfxEnabled;
    uint32_t rlcLoaded;
    uint32_t pfpLoaded;
    uint32_t meLoaded;
    uint32_t mecLoaded;
    uint32_t ringSize;
    uint64_t ringGpu;
    uint64_t wbGpu;
} RDNA3GfxStatus;

typedef struct {
    uint32_t ready;
    uint32_t booted;
    uint32_t running;
    uint32_t hwResourcesSet;
    uint32_t kiqReady;
    uint32_t kiqBooted;
    uint32_t kiqRunning;
    uint32_t queueCount;
    uint32_t ucodeVersion;
    uint32_t dataVersion;
    uint32_t ringSize;
    uint64_t ringIova;
    uint64_t wptr;
    uint64_t nextFence;
    /* ABI 1.1+ MES lifecycle/status extensions */
    uint32_t hwResources1Set;
    uint32_t schedulingConfigSet;
    uint32_t logEnabled;
    uint32_t logSize;
    uint32_t kiqHwResourcesSet;
    uint32_t schqInitialized;
    uint32_t reserved[2];
} RDNA3MesStatus;

typedef struct {
    uint32_t numInstances;
    int32_t  error;
    uint32_t enabled[2];
    uint32_t ringSize[2];
    uint64_t ringGpu[2];
    uint64_t wbGpu[2];
    uint32_t wptr[2];
    uint32_t statusReg[2];
    uint32_t rbCntl[2];
    uint32_t f32Cntl[2];
} RDNA3SdmaStatus;
