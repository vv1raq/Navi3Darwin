// Общий интерфейс dext <-> user space. Без зависимостей от DriverKit/IOKit.
#pragma once
#include <stdint.h>

#define RDNA3_MAX_BARS 6
#define RDNA3_MAX_DMA  16

enum RDNA3Selector {
    kRDNA3GetInfo = 0,   // out: struct RDNA3Info
    kRDNA3ReadReg,       // in: scalar[0]=offset            out: scalar[0]=value
    kRDNA3WriteReg,      // in: scalar[0]=offset, [1]=value (ТОЛЬКО для bring-up!)
    kRDNA3AllocDMA,      // in: scalar[0]=size              out: scalar[0]=slot, [1]=IOVA
    kRDNA3FreeDMA,       // in: scalar[0]=slot
    kRDNA3SelectorCount
};

typedef struct {
    uint16_t vendorID;
    uint16_t deviceID;
    uint8_t  revision;
    uint8_t  mmioBarIndex;     // найденный BAR с регистрами
    uint8_t  _pad[2];
    uint64_t barSize[RDNA3_MAX_BARS];
    uint8_t  barIndex[RDNA3_MAX_BARS];
    uint8_t  barType[RDNA3_MAX_BARS];
} RDNA3Info;
