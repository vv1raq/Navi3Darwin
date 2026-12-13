// Shared dext <-> user-space interface. No DriverKit/IOKit dependencies.
#pragma once
#include <stdint.h>

#define RDNA3_MAX_BARS 6
#define RDNA3_MAX_DMA  16

#define RDNA3_MAX_IP        256   // IP blocks kept from the IP discovery table
#define RDNA3_IP_MAX_BASES  16    // base addresses kept per IP block

enum RDNA3Selector {
    kRDNA3GetInfo = 0,   // out: struct RDNA3Info
    kRDNA3ReadReg,       // in: scalar[0]=offset            out: scalar[0]=value
    kRDNA3WriteReg,      // in: scalar[0]=offset, [1]=value (bring-up only!)
    kRDNA3AllocDMA,      // in: scalar[0]=size              out: scalar[0]=slot, [1]=IOVA
    kRDNA3FreeDMA,       // in: scalar[0]=slot
    kRDNA3GetIPSummary,  // out: struct RDNA3IPSummary
    kRDNA3GetIPEntry,    // in: scalar[0]=index (0..numIPs-1)   out: struct RDNA3IPEntry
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
