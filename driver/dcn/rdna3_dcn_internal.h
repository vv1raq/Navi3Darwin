#ifndef RDNA3_DCN_INTERNAL_H
#define RDNA3_DCN_INTERNAL_H

#include "rdna3_dcn.h"
#include "rdna3_fw.h"
#include "rdna3_vram.h"
#include "rdna3_smu.h"
#include <string.h>

#define FLD(v, name) (((v) & RDNA3_DCN_M_##name) >> RDNA3_DCN_S_##name)

typedef struct { uint32_t base; uint8_t major, minor, rev; } dcn_loc_t;

static inline int dcn_locate(const rdna3_core_t* c, dcn_loc_t* l)
{
    const RDNA3IPEntry* e;
    int rc = rdna3_ip_find(c, RDNA3_HWID_DMU, 0, &e);
    if (rc) return rc;
    if (e->major != RDNA3_DCN_MAJOR || e->minor != RDNA3_DCN_MINOR) return RDNA3_E_UNSUPP;
    if (e->numBase <= RDNA3_DCN_BASE_IDX) return RDNA3_E_DATA;
    l->base = e->base[RDNA3_DCN_BASE_IDX];
    l->major = e->major; l->minor = e->minor; l->rev = e->revision;
    return RDNA3_OK;
}

static inline int rd(rdna3_core_t* c, uint32_t base, uint32_t reg, uint32_t* v)
{
    return rdna3_reg_read(c, (base + reg) * 4u, v);
}

static inline int wr(rdna3_core_t* c, uint32_t base, uint32_t reg, uint32_t v)
{
    return rdna3_reg_write(c, (base + reg) * 4u, v);
}

static inline int check_bringup(uint32_t flags, uint32_t need)
{
    return (flags & need) == need ? RDNA3_OK : RDNA3_E_INVAL;
}

static inline int dccg_base(const rdna3_core_t* c, uint32_t* base)
{
    dcn_loc_t l;
    const RDNA3IPEntry* e;
    int rc = dcn_locate(c, &l);
    if (rc) return rc;
    rc = rdna3_ip_find(c, RDNA3_HWID_DMU, 0, &e);
    if (rc) return rc;
    if (e->numBase <= RDNA3_DCN_DCCG_BASE_IDX) return RDNA3_E_DATA;
    *base = e->base[RDNA3_DCN_DCCG_BASE_IDX];
    return RDNA3_OK;
}

static inline int rmw(rdna3_core_t* c, uint32_t base, uint32_t reg, uint32_t clr, uint32_t set)
{
    uint32_t v = 0; int rc = rd(c, base, reg, &v);
    if (rc) return rc;
    v = (v & ~clr) | set;
    return wr(c, base, reg, v);
}


#define TRY(x) do { if ((rc = (x))) return rc; } while (0)

int validate_scanout_target(rdna3_core_t* c, const rdna3_dcn_pipe_t* cur, uint64_t mc_addr);
int dpcd_read_u8(rdna3_core_t* c, uint32_t aux_inst, uint32_t addr, uint8_t* v, uint32_t bringup_flags);
int dpcd_write_u8(rdna3_core_t* c, uint32_t aux_inst, uint32_t addr, uint8_t v, uint32_t bringup_flags);
#endif
