#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "rdna3_core.h"
#include "rdna3_psp.h"

/* Mirror the constants from rdna3_psp.c (they are file-local there).
 * If you move them to rdna3_psp.h, delete these duplicates. */
#define PSP_C2PMSG_35        0x00A0
#define PSP_C2PMSG_36        0x00A1
#define PSP_C2PMSG_81        0x00B8
#define PSP_BL__LOAD_SOSDRV  0x20000

#define MOCK_NREGS 4096

typedef struct {
    uint32_t regs[MOCK_NREGS];
    uint32_t writes;
    uint32_t reply;      /* value C2PMSG_35 returns after the load command */
    int      cmd_seen;   /* set once PSP_BL__LOAD_SOSDRV was written */
} mock_t;

/* ---------- mock HAL ---------- */

static int mock_read32(void* ctx, uint8_t bar, uint32_t off, uint32_t* v)
{
    mock_t* m = ctx;
    (void)bar;
    if (off / 4 >= MOCK_NREGS) { *v = 0xFFFFFFFFu; return 0; }
    if (off / 4 == PSP_C2PMSG_35 && m->cmd_seen) {
        *v = m->reply;          /* PSP has answered the load command */
        return 0;
    }
    *v = m->regs[off / 4];
    return 0;
}

static int mock_write32(void* ctx, uint8_t bar, uint32_t off, uint32_t v)
{
    mock_t* m = ctx;
    (void)bar;
    if (off / 4 >= MOCK_NREGS) return 0;
    m->regs[off / 4] = v;
    m->writes++;
    if (off / 4 == PSP_C2PMSG_35 && v == PSP_BL__LOAD_SOSDRV)
        m->cmd_seen = 1;        /* from now on, reads return m->reply */
    return 0;
}

/* Trivial stubs for the HAL callbacks the PSP code does not use. */
static int  st_cfg_read16(void* c, uint16_t o, uint16_t* v)  { (void)c;(void)o; *v = 0; return 0; }
static int  st_cfg_write16(void* c, uint16_t o, uint16_t v)  { (void)c;(void)o;(void)v; return 0; }
static int  st_bar_info(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t)
{ (void)c;(void)i; *idx = 0; *sz = RDNA3_MMIO_MIN_SIZE; *t = 0; return 0; }
static int  st_dma_alloc(void* c, uint64_t sz, void** o, uint64_t* iova)
{ (void)c;(void)sz; *o = (void*)1; *iova = 0x1000; return 0; }
static void st_dma_free(void* c, void* o) { (void)c;(void)o; }
static void st_delay(void* c, uint32_t ms) { (void)c;(void)ms; }

static void init_core(rdna3_core_t* c, mock_t* m)
{
    rdna3_hal_t h;
    memset(&h, 0, sizeof(h));
    h.ctx          = m;
    h.cfg_read16   = st_cfg_read16;
    h.cfg_write16  = st_cfg_write16;
    h.bar_info     = st_bar_info;
    h.mmio_read32  = mock_read32;
    h.mmio_write32 = mock_write32;
    h.dma_alloc    = st_dma_alloc;
    h.dma_free     = st_dma_free;
    h.delay_ms     = st_delay;
    assert(rdna3_core_init(c, &h) == RDNA3_OK);
    /* Bypass probe: set the MMIO window so reg_read/write work. */
    c->mmio_bar  = 0;
    c->mmio_size = RDNA3_MMIO_MIN_SIZE;
}

/* ---------- tests ---------- */

static void test_success(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    m.reply = 0x80000000u;   /* bit 31 set, low byte zero: success */

    int rc = rdna3_psp_load_sos(&c, 0x100000000ull, 0x40000);
    assert(rc == RDNA3_OK);

    /* addr_hi of 0x1_0000_0000 is 1 */
    assert(m.regs[PSP_C2PMSG_36] == 0x1);
    /* the command that was written is still visible in the register file */
    assert(m.regs[PSP_C2PMSG_35] == PSP_BL__LOAD_SOSDRV);
    /* exactly two writes: C2PMSG_36, then C2PMSG_35 */
    assert(m.writes == 2);
}

static void test_error(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    m.reply = 0x80000005u;   /* ready, but low byte = error code 5 */

    int rc = rdna3_psp_load_sos(&c, 0x1000, 0x1000);
    assert(rc == RDNA3_E_PSP_ERR);
}

static void test_timeout(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    m.reply = 0;             /* bit 31 never set: bootloader never ready */

    int rc = rdna3_psp_load_sos(&c, 0x1000, 0x1000);
    assert(rc == RDNA3_E_TIMEDOUT);
}

static void test_zero_size(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    int rc = rdna3_psp_load_sos(&c, 0x1000, 0);
    assert(rc == RDNA3_E_INVAL);
    assert(m.writes == 0);   /* nothing must be programmed */
}

static void test_dump_status(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    m.regs[PSP_C2PMSG_35] = 0x80000000u;
    m.regs[PSP_C2PMSG_36] = 0x12345678u;
    m.regs[PSP_C2PMSG_81] = 0xDEADBEEFu;

    rdna3_psp_dump_status(&c);   /* must not crash and must not write */
    assert(m.writes == 0);
}

int main(void)
{
    test_success();
    test_error();
    test_timeout();
    test_zero_size();
    test_dump_status();

    printf("psp: OK\n");
    return 0;
}