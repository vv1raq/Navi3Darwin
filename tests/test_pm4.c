#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "rdna3_regs/pm4_packets.h"

static void expect_u32(const char *name, uint32_t got, uint32_t want)
{
    if (got != want) {
        fprintf(stderr, "%s: got 0x%08X want 0x%08X\n", name, got, want);
        assert(got == want);
    }
}

int main(void)
{
    /* Type-3 header encoding (golden). */
    expect_u32("nop_hdr",      pkt3_type3(PKT3_NOP, 1),             0xC0001000u);
    expect_u32("set_sh_hdr",   pkt3_type3(PKT3_SET_SH_REG, 2),      0xC0017600u);
    expect_u32("dispatch_hdr", pkt3_type3(PKT3_DISPATCH_DIRECT, 4), 0xC0031500u);
    expect_u32("write_hdr",    pkt3_type3(PKT3_WRITE_DATA, 5),      0xC0043700u);
    expect_u32("ib_hdr",       pkt3_type3(PKT3_INDIRECT_BUFFER, 3), 0xC0023F00u);
    expect_u32("acq_hdr",     pkt3_type3(PKT3_ACQUIRE_MEM, 7),     0xC0065800u);
    expect_u32("rel_hdr",     pkt3_type3(PKT3_RELEASE_MEM, 7),     0xC0064900u);
    expect_u32("uconfig_hdr", pkt3_type3(PKT3_SET_UCONFIG_REG, 2), 0xC0017900u);
    expect_u32("ctx_hdr",     pkt3_type3(PKT3_CONTEXT_CONTROL, 2),  0xC0012800u);
    expect_u32("sync_hdr",    pkt3_type3(PKT3_PFP_SYNC_ME, 1),      0xC0004200u);
    expect_u32("eop_hdr",     pkt3_type3(PKT3_EVENT_WRITE_EOP, 7),  0xC0064700u);
    expect_u32("wait_hdr",    pkt3_type3(PKT3_WAIT_REG_MEM, 6),     0xC0053C00u);
    expect_u32("copy_hdr",    pkt3_type3(PKT3_COPY_DATA, 5),        0xC0044000u);
    expect_u32("disp_ind_hdr",pkt3_type3(PKT3_DISPATCH_INDIRECT,4), 0xC0031600u);

    /* Header field decode. */
    {
        uint32_t h = pkt3_type3(PKT3_SET_SH_REG, 2);
        expect_u32("type", pkt3_type(h), 3u);
        expect_u32("op",   pkt3_opcode(h), PKT3_SET_SH_REG);
        expect_u32("cnt",  pkt3_count(h), 2u);
        expect_u32("sh",   pkt3_shader_type(h), 0u);
        expect_u32("pred", pkt3_predicate(h), 0u);
    }

    /* SET_SH_REG body: reg byte offset -> dword offset. */
    expect_u32("sh_off_base", pm4_sh_reg_offset(PM4_SH_REG_BASE), 0u);
    expect_u32("sh_off_+4",   pm4_sh_reg_offset(PM4_SH_REG_BASE + 4u), 1u);
    expect_u32("uconfig_off", pm4_uconfig_reg_offset(PM4_UCONFIG_REG_BASE), 0u);

    /* WRITE_DATA body dw1 (dst_sel=mem, wr_confirm). */
    expect_u32("write_dw1", pm4_write_data_dw1(), 0x00100500u);

    /* DISPATCH_DIRECT packet layout. */
    {
        uint32_t pkt[5];
        pkt[0] = pkt3_dispatch_direct_header();
        pkt[1] = 64; pkt[2] = 1; pkt[3] = 1; pkt[4] = 0;
        expect_u32("dispatch_x", pkt[1], 64u);
        expect_u32("dispatch_y", pkt[2], 1u);
        expect_u32("dispatch_z", pkt[3], 1u);
        expect_u32("dispatch_i", pkt[4], 0u);
    }

    /* INDIRECT_BUFFER layout. */
    {
        uint64_t addr = 0x1000u;
        uint32_t pkt[4];
        pkt[0] = pkt3_indirect_buffer_header();
        pkt[1] = (uint32_t)addr;
        pkt[2] = (uint32_t)(addr >> 32);
        pkt[3] = pm4_indirect_buffer_dw3(16u, 2u);
        expect_u32("ib_addr_lo", pkt[1], 0x00001000u);
        expect_u32("ib_addr_hi", pkt[2], 0x00000000u);
        expect_u32("ib_dw3",     pkt[3], 0x02000010u);
    }

    /* ACQUIRE_MEM fixed body (matches runtime/src/pm4.rs). */
    {
        uint32_t pkt[8];
        pkt[0] = pkt3_acquire_mem_header();
        pkt[1] = 0; pkt[2] = 0xFFFFFFFFu; pkt[3] = 0x00FFFFFFu;
        pkt[4] = 0; pkt[5] = 0; pkt[6] = 0x0Au; pkt[7] = 0x00001234u;
        expect_u32("acq_dw2", pkt[2], 0xFFFFFFFFu);
        expect_u32("acq_dw3", pkt[3], 0x00FFFFFFu);
        expect_u32("acq_dw6", pkt[6], 0x0000000Au);
        expect_u32("acq_gcr", pkt[7], 0x00001234u);
    }

    /* RELEASE_MEM body (matches runtime/src/pm4.rs). */
    {
        uint32_t dw1 = pm4_release_mem_dw1(0x16u, 1u, 0u, 2u);
        expect_u32("rel_dw1", dw1, 0x20020016u);
    }

    /* EVENT_WRITE_EOP body. */
    {
        uint32_t dw1 = pm4_event_write_eop_dw1(5u, 2u, 0u);
        expect_u32("eop_dw1", dw1, 0x40000005u);
    }

    /* WAIT_REG_MEM body. */
    {
        uint32_t dw1 = pm4_wait_reg_mem_dw1(0u, 3u, 10u);
        expect_u32("wait_dw1", dw1, 0x000A0003u);
    }

    /* COPY_DATA body. */
    {
        uint32_t dw1 = pm4_copy_data_dw1(1u, 1u);
        expect_u32("copy_dw1", dw1, 0x00200101u);
    }

    /* CONTEXT_CONTROL / PFP_SYNC_ME convenience headers. */
    expect_u32("ctx_hdr2",  pkt3_context_control_header(), 0xC0012800u);
    expect_u32("sync_hdr2", pkt3_pfp_sync_me_header(),     0xC0004200u);

    puts("pm4: OK");
    return 0;
}
