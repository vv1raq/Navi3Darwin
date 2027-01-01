#include "mock_gmc.h"
#include "rdna3_vcn.h"
#include "rdna3_rt.h"
#include "rdna3_audio.h"

static rdna3_vcn_t vcn;
static rdna3_rt_device_t rt;
static rdna3_azalia_t az;
static rdna3_acp_t acp;

int main(void)
{
    setup(0, 0);
    add_ip(RDNA3_HWID_VCN, 4, 0, 0x3000, 0);
    add_ip(295, 1, 0, 0x4000, 0);
    add_ip(RDNA3_HWID_AUDIO_AZ, 1, 0, 0x5000, 0);
    add_ip(RDNA3_HWID_ACP, 1, 0, 0x6000, 0);
    regs[0x6000 + RDNA3_ACP_REG_MAILBOX_STATUS] = 2;
    assert(!rdna3_gmc_init(&core, &gmc, NULL));
    uint32_t slot;
    uint64_t iova;
    assert(!rdna3_dma_alloc(&core, 4096, &slot, &iova) && slot == 0);
    int baseline = live;
    void* owner = core.dma[0].opaque;
    assert(owner);

    /* Reject the second ring after the first was pinned and mapped. */
    rdna3_vcn_config_t bad = { .enc_ring_size = 4 };
    assert(!rdna3_vcn_probe(&core, &vcn));
    assert(rdna3_vcn_init(&core, &vcn, &gmc, &bad) == RDNA3_E_INVAL);
    assert(live == baseline && core.dma[0].opaque == owner);
    for (unsigned pass = 0; pass < 2; ++pass) {
        assert(!rdna3_vcn_probe(&core, &vcn));
        assert(!rdna3_vcn_init(&core, &vcn, &gmc, NULL));
        assert(!rdna3_vcn_start(&core, &vcn));
        uint64_t ring = vcn.ring_gpus[RDNA3_VCN_RING_DEC_0];
        assert(!rdna3_gart_validate_range(&gmc, ring, 65536));
        assert(!rdna3_vcn_fini(&core, &vcn));
        assert(rdna3_gart_validate_range(&gmc, ring, 4096) == RDNA3_E_NOENT);
        assert(!rdna3_rt_probe(&core, &rt));
        assert(!rdna3_rt_init(&core, &rt, &gmc, 65536));
        assert(!rdna3_rt_start(&core, &rt));
        ring = rt.rt_ring_gpu;
        assert(!rdna3_rt_fini(&core, &rt));
        assert(rdna3_gart_validate_range(&gmc, ring, 4096) == RDNA3_E_NOENT);
        assert(!rdna3_azalia_probe(&core, &az));
        assert(!rdna3_azalia_init(&core, &az, &gmc));
        assert(!rdna3_azalia_start(&core, &az));
        assert(!rdna3_azalia_fini(&core, &az));
        assert(!rdna3_acp_probe(&core, &acp));
        assert(!rdna3_acp_init(&core, &acp, &gmc, 65536, 64));
        assert(!rdna3_acp_start(&core, &acp));
        assert(!rdna3_acp_fini(&core, &acp));
        assert(live == baseline && core.dma[0].opaque == owner);
    }
    assert(!rdna3_dma_free(&core, slot));
    assert(!rdna3_gmc_fini(&core, &gmc) && !live);
    puts("VCN, RT, AZALIA and ACP lifecycle: OK");
    return 0;
}
