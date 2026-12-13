#define _POSIX_C_SOURCE 200809L   /* strdup, mkstemp */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rdna3_core.h"
#include "rdna3_fw.h"
#include "rdna3_psp.h"

#define MOCK_NREGS    4096
#define MAX_DMA       8
#define MOCK_DMA_SIZE 4096   /* one page: matches rdna3_dma_alloc() rounding */

/* Mirror PSP constants (file-local in rdna3_psp.c). */
#define PSP_C2PMSG_35        0x00A0
#define PSP_C2PMSG_36        0x00A1
#define PSP_BL__LOAD_SOSDRV  0x20000

typedef struct {
    uint32_t regs[MOCK_NREGS];
    uint32_t writes;
    uint32_t reply;
    int      cmd_seen;
    /* DMA emulation */
    uint8_t  dma_buf[MAX_DMA][MOCK_DMA_SIZE];
    uint64_t dma_iova[MAX_DMA];
    uint32_t dma_size[MAX_DMA];
    int      dma_used[MAX_DMA];
} mock_t;

/* ---------- mock HAL ---------- */

static int m_read32(void* ctx, uint8_t bar, uint32_t off, uint32_t* v)
{
    mock_t* m = ctx; (void)bar;
    if (off / 4 >= MOCK_NREGS) { *v = 0xFFFFFFFFu; return 0; }
    if (off / 4 == PSP_C2PMSG_35 && m->cmd_seen) { *v = m->reply; return 0; }
    *v = m->regs[off / 4];
    return 0;
}

static int m_write32(void* ctx, uint8_t bar, uint32_t off, uint32_t v)
{
    mock_t* m = ctx; (void)bar;
    if (off / 4 >= MOCK_NREGS) return 0;
    m->regs[off / 4] = v; m->writes++;
    if (off / 4 == PSP_C2PMSG_35 && v == PSP_BL__LOAD_SOSDRV) m->cmd_seen = 1;
    return 0;
}

static int  m_cfg16r(void* c, uint16_t o, uint16_t* v) { (void)c;(void)o; *v = 0; return 0; }
static int  m_cfg16w(void* c, uint16_t o, uint16_t v) { (void)c;(void)o;(void)v; return 0; }
static int  m_bar(void* c, uint8_t i, uint8_t* idx, uint64_t* sz, uint8_t* t)
{ (void)c;(void)i; *idx = 0; *sz = RDNA3_MMIO_MIN_SIZE; *t = 0; return 0; }

static int m_dma_alloc(void* ctx, uint64_t sz, void** o, uint64_t* iova)
{
    mock_t* m = ctx;
    for (int i = 0; i < MAX_DMA; i++) {
        if (!m->dma_used[i]) {
            if (sz > MOCK_DMA_SIZE) return RDNA3_E_NOSPC;
            m->dma_used[i] = 1;
            m->dma_size[i] = (uint32_t)sz;
            m->dma_iova[i] = 0x100000ull + (uint64_t)i * 0x10000ull;
            *o = &m->dma_buf[i];
            *iova = m->dma_iova[i];
            return 0;
        }
    }
    return RDNA3_E_NOSPC;
}

static void m_dma_free(void* ctx, void* o)
{
    mock_t* m = ctx;
    for (int i = 0; i < MAX_DMA; i++)
        if ((void*)&m->dma_buf[i] == o) { m->dma_used[i] = 0; return; }
}

static void* m_dma_cpu(void* ctx, void* o) { (void)ctx; return o; }
static void  m_delay(void* c, uint32_t ms) { (void)c;(void)ms; }

static void init_core(rdna3_core_t* c, mock_t* m)
{
    rdna3_hal_t h;
    memset(&h, 0, sizeof(h));
    h.ctx = m;
    h.cfg_read16 = m_cfg16r; h.cfg_write16 = m_cfg16w;
    h.bar_info = m_bar;
    h.mmio_read32 = m_read32; h.mmio_write32 = m_write32;
    h.dma_alloc = m_dma_alloc; h.dma_free = m_dma_free;
    h.dma_cpu = m_dma_cpu;
    h.delay_ms = m_delay;
    assert(rdna3_core_init(c, &h) == RDNA3_OK);
    c->mmio_bar = 0;
    c->mmio_size = RDNA3_MMIO_MIN_SIZE;
}

/* ---------- helpers ---------- */

static char* make_temp_file(const uint8_t* data, uint32_t len)
{
    char* path = strdup("/tmp/rdna3_fw_XXXXXX");
    assert(path);
    int fd = mkstemp(path);
    assert(fd >= 0);
    if (len) assert(write(fd, data, len) == (ssize_t)len);
    close(fd);
    return path;
}

/* ---------- tests ---------- */

static void test_read_file_ok(void)
{
    const uint8_t payload[] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x01 };
    char* p = make_temp_file(payload, sizeof(payload));

    uint8_t* buf = NULL; uint32_t len = 0;
    int rc = rdna3_fw_read_file(p, &buf, &len, 1 << 20);
    assert(rc == RDNA3_OK);
    assert(len == sizeof(payload));
    assert(memcmp(buf, payload, len) == 0);
    free(buf);
    unlink(p); free(p);
}

static void test_read_file_missing(void)
{
    uint8_t* buf = NULL; uint32_t len = 0;
    int rc = rdna3_fw_read_file("/no/such/file.bin", &buf, &len, 1 << 20);
    assert(rc == RDNA3_E_NOENT);
    assert(buf == NULL);
}

static void test_read_file_too_big(void)
{
    uint8_t payload[64]; memset(payload, 0xAA, sizeof(payload));
    char* p = make_temp_file(payload, sizeof(payload));

    uint8_t* buf = NULL; uint32_t len = 0;
    int rc = rdna3_fw_read_file(p, &buf, &len, 16);   /* cap 16 < 64 */
    assert(rc == RDNA3_E_NOSPC);
    assert(buf == NULL);
    unlink(p); free(p);
}

static void test_read_file_empty(void)
{
    char* p = make_temp_file(NULL, 0);
    uint8_t* buf = NULL; uint32_t len = 0;
    int rc = rdna3_fw_read_file(p, &buf, &len, 1 << 20);
    assert(rc == RDNA3_E_DATA);
    unlink(p); free(p);
}

static void test_stage_copies_bytes(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    const uint8_t src[] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    uint32_t slot = 0; uint64_t iova = 0;
    int rc = rdna3_fw_stage(&c, src, sizeof(src), &slot, &iova);
    assert(rc == RDNA3_OK);
    assert(memcmp(m.dma_buf[slot], src, sizeof(src)) == 0);
    assert(iova == m.dma_iova[slot]);
    assert(m.dma_used[slot] == 1);

    assert(rdna3_dma_free(&c, slot) == RDNA3_OK);
    assert(m.dma_used[slot] == 0);
}

static void test_stage_requires_dma_cpu(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    c.hal.dma_cpu = NULL;   /* simulate a HAL without CPU mapping */

    const uint8_t src[] = { 1, 2, 3, 4 };
    uint32_t slot = 0; uint64_t iova = 0;
    int rc = rdna3_fw_stage(&c, src, sizeof(src), &slot, &iova);
    assert(rc == RDNA3_E_UNSUPP);
}

static void test_load_from_file_success(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);
    m.reply = 0x80000000u;

    const uint8_t payload[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07 };
    char* p = make_temp_file(payload, sizeof(payload));

    int rc = rdna3_psp_load_from_file(&c, p);
    assert(rc == RDNA3_OK);
    assert(m.writes >= 2);                    /* addr + command */
    assert(m.regs[PSP_C2PMSG_35] == PSP_BL__LOAD_SOSDRV);

    /* the DMA slot must be released afterwards */
    int used = 0;
    for (int i = 0; i < MAX_DMA; i++) used += m.dma_used[i];
    assert(used == 0);

    unlink(p); free(p);
}

static void test_load_from_file_missing(void)
{
    rdna3_core_t c; mock_t m;
    memset(&m, 0, sizeof(m));
    init_core(&c, &m);

    int rc = rdna3_psp_load_from_file(&c, "/no/such/file.bin");
    assert(rc == RDNA3_E_NOENT);
    assert(m.writes == 0);                    /* nothing touched */
}

int main(void)
{
    test_read_file_ok();
    test_read_file_missing();
    test_read_file_too_big();
    test_read_file_empty();
    test_stage_copies_bytes();
    test_stage_requires_dma_cpu();
    test_load_from_file_success();
    test_load_from_file_missing();

    printf("fw: OK\n");
    return 0;
}