#include "RDNA3Driver_Internal.h"

OSDefineMetaClassAndStructors(RDNA3Driver, IOService)

static bool MatchesFirmwareCatalog(rdna3_core_t* core)
{
    const auto* cat = rdna3_fw_catalog_for(core->info.vendorID, core->info.deviceID);
    if (!cat || !core->ip_valid || (core->ip_info.flags & kRDNA3IPFlagTruncated)) return false;
    static const struct { uint32_t id; rdna3_fw_kind_t kind; } blocks[] = {
        { RDNA3_HWID_MP0, RDNA3_FW_SOS }, { RDNA3_HWID_MP1, RDNA3_FW_SMU },
        { RDNA3_HWID_GC, RDNA3_FW_PFP }, { RDNA3_HWID_SDMA0, RDNA3_FW_SDMA },
        { RDNA3_HWID_VCN, RDNA3_FW_VCN }
    };
    for (const auto& block : blocks) {
        const RDNA3IPEntry* ip = nullptr;
        if (rdna3_ip_find(core, block.id, 0, &ip) || !ip || !ip->numBase ||
            rdna3_fw_catalog_check(cat, block.kind, ip->major, ip->minor, ip->revision)) {
            LOG("FW: missing or mismatched %s IP %u", cat->family, block.id);
            return false;
        }
    }
    return true;
}

static void ClosePCI(RDNA3Driver* driver, RDNA3Driver::IVars* iv)
{
    if (!iv->opened) return;
    if (iv->enabledMaster) iv->pci->setBusMasterEnable(false);
    if (iv->enabledMemory) iv->pci->setMemoryEnable(false);
    iv->enabledMemory = iv->enabledMaster = false;
    iv->pci->close(driver);
    iv->opened = false;
}

void RDNA3Driver::Lock() { DriverLock(ivars); }
void RDNA3Driver::Unlock() { DriverUnlock(ivars); }

bool RDNA3Driver::init(OSDictionary* dict)
{
    if (!IOService::init(dict)) return false;
    ivars = (IVars*)IOMallocZero(sizeof(IVars));
    if (!ivars) return false;
    memset(ivars, 0, sizeof(*ivars));
    ivars->lock = IOLockAlloc();
    if (!ivars->lock) {
        IOFree(ivars, sizeof(IVars));
        ivars = nullptr;
        return false;
    }
    ivars->gfx.ring_slot = 0xFFFFFFFFu;
    ivars->ih.ring_slot = 0xFFFFFFFFu;
    ivars->ih.dummy_slot = 0xFFFFFFFFu;
    ivars->ih.ring1_slot = 0xFFFFFFFFu;
    ivars->mes.fw[0].slot = ivars->mes.fw[0].data_slot = 0xFFFFFFFFu;
    ivars->mes.fw[1].slot = ivars->mes.fw[1].data_slot = 0xFFFFFFFFu;
    ivars->mes.mes_ring_slot = 0xFFFFFFFFu;
    ivars->mes.schq_mqd_slot = 0xFFFFFFFFu;
    ivars->mes.log_slot = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < RDNA3_SDMA_MAX_INSTANCES; i++) {
        ivars->sdma.ring[i].ring_slot = 0xFFFFFFFFu;
        for (uint32_t q = 0; q < RDNA3_SDMA_MAX_QUEUES; q++)
            ivars->sdma.queues[i][q].ring_slot = 0xFFFFFFFFu;
    }
    ivars->ihLogBudget = RDNA3_IH_LOG_BUDGET;
    return true;
}

void RDNA3Driver::free()
{
    if (ivars) {
        if (ivars->lock) { IOLockFree(ivars->lock); ivars->lock = nullptr; }
        IOFree(ivars, sizeof(IVars));
        ivars = nullptr;
    }
    IOService::free();
}

bool RDNA3Driver::start(IOService* provider)
{
    if (!IOService::start(provider)) return false;

    ivars->pci = OSDynamicCast(IOPCIDevice, provider);
    if (!ivars->pci) return false;
    ivars->pci->retain();

    removeProperty("RDNA3AcceleratorReady");

    rdna3_hal_t hal = {};
    hal.ctx = ivars;
    hal.cfg_read16 = hCfgRead16;
    hal.cfg_write16 = hCfgWrite16;
    hal.bar_info = hBarInfo;
    hal.mmio_read32 = hMmioRead32;
    hal.mmio_write32 = hMmioWrite32;
    hal.dma_alloc = hDmaAlloc;
    hal.dma_free = hDmaFree;
    hal.delay_ms = hDelayMs;
    hal.cfg_read32 = hCfgRead32;
    hal.cfg_write32 = hCfgWrite32;
    hal.bar_reassign = hBarReassign; /* gated: RDNA3Bringup + RDNA3RebarResize */
    hal.dma_cpu = hDmaCpu;
    hal.irq_create = hIrqCreate;
    hal.irq_destroy = hIrqDestroy;
    hal.irq_dispatch = nullptr;      // IH handlers do the dispatch
    hal.mmio_write64 = hMmioWrite64;

    int rc = rdna3_core_init(&ivars->core, &hal);
    if (!rc) rc = rdna3_core_probe_passive(&ivars->core);
    if (rc) {
        LOG("probe failed %d", rc);
        RollbackBringup(true);
        return false;
    }
    setProperty("RDNA3DeviceID", (unsigned long long)ivars->core.info.deviceID, 16);
    setProperty("RDNA3VRAMBarBytes", ivars->core.vram_bar_size, 64);
    setProperty("RDNA3MMIOBarBytes", ivars->core.mmio_size, 64);
    LOG("GPU %04x:%04x rev %02x, MMIO BAR%u (%llu KB), VRAM BAR%u (%llu MB), doorbell BAR%u (%llu KB)",
        ivars->core.info.vendorID, ivars->core.info.deviceID, ivars->core.info.revision,
        ivars->core.mmio_bar, (unsigned long long)(ivars->core.mmio_size >> 10),
        ivars->core.vram_bar, (unsigned long long)(ivars->core.vram_bar_size >> 20),
        ivars->core.doorbell_bar, (unsigned long long)(ivars->core.doorbell_bar_size >> 10));

    // Missing or malformed settings must never enable hardware access.
    if (getProperty("RDNA3SafeProbe") != kOSBooleanFalse) {
        setProperty("RDNA3Mode", "PCI-only");
        LOG("Safe Probe: PCI metadata only; no PCI open, MMIO, DMA, PM or accelerator");
        registerService();
        return true; // started stays false: reject both user-client types.
    }
    ivars->workLoop = IOWorkLoop::workLoop();
    if (!ivars->workLoop || ivars->pci->isOpen() || !ivars->pci->open(this)) {
        LOG("cannot start discovery: unavailable workloop or PCI provider busy");
        RollbackBringup(true);
        return false;
    }
    ivars->opened = true;
    const uint16_t command = ivars->pci->configRead16(kIOPCIConfigCommand);
    if (command == 0xffff) { RollbackBringup(true); return false; }
    ivars->enabledMemory = !(command & 2);
    if (ivars->enabledMemory) ivars->pci->setMemoryEnable(true);
    ivars->coreReady = true;
    setProperty("RDNA3Mode", "Discovery");
    LOG("Discovery: reading IP table before enabling engines");
    DiscoverIPs();
    if (getProperty("RDNA3Bringup") == kOSBooleanTrue) {
        if (!MatchesFirmwareCatalog(&ivars->core)) {
            LOG("bring-up refused: IP discovery does not match PCI firmware catalog");
            RollbackBringup(true);
            return false;
        }
        ivars->enabledMaster = !(command & 4);
        if (ivars->enabledMaster) ivars->pci->setBusMasterEnable(true);
        ivars->hardwareEnabled = true;
        setProperty("RDNA3Mode", "Bringup");
    }

    rdna3_rebar_t rebar;
    if (!rdna3_rebar_query(&ivars->core, &rebar))
        LOG("BAR0: %llu MB, resizable (supported size mask 0x%x)",
            1ull << rebar.current_code, rebar.supported);
    else
        LOG("BAR0: %llu MB, no resizable BAR capability", ivars->core.info.barSize[0] >> 20);

    /* Explicitly gated BAR0 resize path (bring-up only, no HW validation).
     * Dangerous: disabled by default. Requires RDNA3Bringup + RDNA3RebarResize and
     * optional RDNA3RebarMB target. Runs after IP validation, before PSP. */
    OSBoolean* rebarGate = OSDynamicCast(OSBoolean, getProperty("RDNA3RebarResize"));
    OSNumber* rebarMB = OSDynamicCast(OSNumber, getProperty("RDNA3RebarMB"));
    if (BringupRequested() && rebarGate == kOSBooleanTrue && rebarMB) {
        uint64_t want = ((uint64_t)rebarMB->unsigned64BitValue()) << 20;
        rdna3_rebar_t rb = {};
        if (want && rdna3_rebar_query(&ivars->core, &rb) == RDNA3_OK) {
            uint8_t best = rb.current_code;
            if (rdna3_rebar_best_code(&rb, want, &best) == RDNA3_OK) {
                int rrc = rdna3_rebar_resize(&ivars->core, best);
                if (rrc == RDNA3_OK) {
                    /* Refresh BAR classification/mapping after a real size change. */
                    InvalidateBarMap(ivars, 0);
                    int rfr = rdna3_core_refresh_bars(&ivars->core);
                    LOG("BAR0 resize: want %llu MB code %u -> rc %d (now %llu MB, refresh rc %d, vram_bar=%u doorbell_bar=%u mmio_bar=%u)",
                        want >> 20, best, rrc, ivars->core.info.barSize[0] >> 20, rfr,
                        ivars->core.vram_bar, ivars->core.doorbell_bar, ivars->core.mmio_bar);
                } else {
                    LOG("BAR0 resize: want %llu MB code %u -> rc %d (kept %llu MB). "
                        "Enable Above 4G Decoding/Resizable BAR in firmware or ensure platform can reassign BAR0.",
                        want >> 20, best, rrc, ivars->core.info.barSize[0] >> 20);
                }
            } else {
                LOG("BAR0 resize: requested %llu MB not supported by device (supported mask 0x%x)", want >> 20, rb.supported);
            }
        } else if (want) {
            LOG("BAR0 resize: requested %llu MB but no resizable BAR0 capability/query failed", want >> 20);
        }
    }

    // Read-only: MC base of VRAM and the BAR0-visible size. Needed to stage the SOS through
    // BAR0 before the GMC is programmed (see LoadFirmwareVram()). Runs in every mode.
    if (rdna3_gmc_probe_aperture(&ivars->core) == RDNA3_OK) {
        LOG("VRAM aperture: fb_start 0x%llx, %llu MB BAR0 visible",
            ivars->core.vram_fb_start, ivars->core.vram_visible >> 20);
    } else {
        LOG("VRAM aperture probe failed; firmware can only use the system DMA slot");
    }

    // Bring-up order: IP discovery -> PSP SOS -> GMC/SMU. The GMC and the SMU mailbox are not
    // touched until the secure OS is running, because the firmware owns the GFXHUB/SMU state.
    // If the VBIOS did not leave the SOS running, the rest is deferred until user space uploads
    // card-specific PSP SOS blob through kRDNA3LoadFirmwareVram / kRDNA3LoadFirmware.
    if (BringupRequested()) {
        if (InitPSP()) {
            InitGMC();
            if (!ivars->gmc.ready) {
                LOG("GMC bring-up failed; rolling back partial initialization");
                RollbackBringup(true);
                return false;
            }
            LoadAllFirmware();
            if (ivars->pspOwnsFirmware && !ivars->pspFwLoaded) {
                LOG("PSP firmware load failed; rolling back partial initialization");
                RollbackBringup(true);
                return false;
            }
            ProbeSMU();
            LoadDMUB();
            // Rings (GFX, SDMA, IH) and the doorbell BAR (BAR2) mapping need the GMC.
            InitRings();
            if (!ivars->ringsCreated) {
                LOG("Ring bring-up failed; rolling back partial initialization");
                RollbackBringup(true);
                return false;
            }
            StartFirmware();
            if (ivars->pspFwLoaded && !ivars->gfx.gfx_enabled) {
                LOG("GFX/engine start failed after PSP firmware load; rolling back partial initialization");
                RollbackBringup(true);
                return false;
            }
        } else {
            LOG("PSP SOS is not running; upload card-specific PSP SOS blob with kRDNA3LoadFirmwareVram / "
                "kRDNA3LoadFirmware; GMC/SMU/ring/FW bring-up deferred");
        }
    } else {
        LOG("PSP, SMU and GMC skipped (discovery mode)");
    }

    // Firmware and queue initialization are driven by user-space uploads (kRDNA3LoadFirmware /
    // kRDNA3LoadFirmwareVram / kRDNA3LoadGCFirmware) once bring-up mode is enabled.

    const bool ready = BringupRequested() && ivars->gmc.ready && ivars->ringsCreated &&
                       ivars->pspFwLoaded && ivars->gfx.gfx_enabled;
    if (BringupRequested()) {
        ivars->bringupFlags = 0;
        if (OSDynamicCast(OSBoolean, getProperty("RDNA3DMUBLoad")) == kOSBooleanTrue)
            ivars->bringupFlags |= RDNA3_DCN_BRINGUP_DMUB;
        if (OSDynamicCast(OSBoolean, getProperty("RDNA3PSPLoad")) == kOSBooleanTrue)
            ivars->bringupFlags |= RDNA3_DCN_BRINGUP_DCCG | RDNA3_DCN_BRINGUP_LINK; /* implies clock control */
        if (OSDynamicCast(OSBoolean, getProperty("RDNA3Bringup")) == kOSBooleanTrue)
            ivars->bringupFlags |= RDNA3_DCN_BRINGUP_MODESET;
        if (ivars->bringupFlags & RDNA3_DCN_BRINGUP_DMUB)
            ivars->bringupFlags |= RDNA3_DCN_BRINGUP_ALL;
    }
    if (ready && ivars->core.smu_valid && getProperty("RDNA3EnablePM") == kOSBooleanTrue) {
        PMinit();
        ivars->pmInitialized = true;
        provider->joinPMtree(this);

        /* Power states:
         * 0: Off / Sleep (BACO - Bus Active Chip Off, full dGPU power gate)
         * 1: GFXOFF (graphics engine power gated, display/memory alive)
         * 2: Idle (clocks gated, engines ready)
         * 3: Performance (full clocks, all engines active)
         */
        static IOPMPowerState kPowerStates[] = {
            { kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },                                    // 0: Off/Sleep (BACO)
            { kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },   // 1: GFXOFF
            { kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },   // 2: Idle
            { kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 }    // 3: Performance
        };
        registerPowerDriver(this, kPowerStates, 4);
    }

    ivars->started = true;
    if (ready && getProperty("RDNA3EnableAccelerator") == kOSBooleanTrue) {
        setProperty("MetalPluginName", "Navi3MetalPlugin");
        setProperty("MetalPluginClassName", "Navi3MetalDevice");
        setProperty("MetalPlugin", "Navi3MetalPlugin");
        setProperty("IOAcceleratorFamily", true);
        setProperty("IOAcceleratorClassName", "RDNA3Accelerator");
        setProperty("RDNA3AcceleratorReady", kOSBooleanTrue);
    }
    registerService();
    return true;
}

// Allocate GFX ring storage and bring up the interrupt handler.
void RDNA3Driver::InitRings()
{
    if (!ivars || ivars->stopping) return;

    bool gfxReady = false;
    bool sdmaReady = false;
    bool sdmaStarted = false;

    if (rdna3_gfx_probe(&ivars->core, &ivars->gfx) == RDNA3_OK) {
        SetGfxMapper(ivars);
        int grc = rdna3_gfx_init_ring(&ivars->core, &ivars->gfx, RDNA3_GFX_RING_SIZE);
        if (grc == RDNA3_OK) {
            ivars->gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
            MapGfxRing(ivars);
            if (ivars->gfx_ring_gart == 0) {
                LOG("GFX ring GART map failed");
                (void)rdna3_gfx_stop(&ivars->core, &ivars->gfx);
            } else {
                (void)rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
                gfxReady = true;
            }
        } else {
            LOG("GFX ring init failed: %d", grc);
        }
    } else {
        LOG("GFX probe failed; GFX ring not initialized");
    }

    if (rdna3_sdma_probe(&ivars->core, &ivars->sdma) == RDNA3_OK) {
        int src = rdna3_sdma_ring_init(&ivars->core, &ivars->sdma, 0, RDNA3_SDMA_RING_SIZE);
        if (src == RDNA3_OK) {
            MapSdmaRing(ivars);
            if (ivars->sdma_ring_gart == 0) {
                LOG("SDMA ring GART map failed");
                rdna3_sdma_fini(&ivars->core, &ivars->sdma);
            } else {
                (void)rdna3_sdma_emit_init(&ivars->sdma_emit, &ivars->core, &ivars->sdma, 0);
                /* Boot path: optional direct FW load (none here) + start + status/error checks.
                 * Firmware may be PSP-loaded later; failure is non-fatal for ring allocation,
                 * but we must not mark SDMA as started. */
                int brc = rdna3_sdma_boot(&ivars->core, &ivars->sdma, 0, nullptr, 0);
                if (brc) {
                    LOG("SDMA0 boot/start skipped/failed: %d (firmware/hw bring-up may be required)", brc);
                    /* sdma_boot leaves ERROR state on start/verify failure; keep DMA/ring state
                     * for later PSP-driven start, but do not report started. */
                } else {
                    LOG("SDMA0 ring started (status verified)");
                    sdmaStarted = true;
                }
                sdmaReady = true;
            }
        } else {
            LOG("SDMA ring init failed: %d", src);
        }
    } else {
        LOG("SDMA probe failed; SDMA ring not initialized");
    }

    /* IH is optional: without it rings stay polled. */
    (void)InitIH();
    (void)rdna3_mes_probe(&ivars->core, &ivars->mes);

    if (rdna3_ring_create_all(&ivars->core, RDNA3_RING_DEFAULT_SLOTS) != RDNA3_OK) {
        LOG("ring setup failed; rolling back ring/IH/GFX/SDMA bring-up");
        rdna3_ring_destroy_all(&ivars->core);
        StopIH();
        if (sdmaReady) {
            if (sdmaStarted)
                (void)rdna3_sdma_stop(&ivars->core, &ivars->sdma, 0);
            UnmapSdmaRing(ivars);
            rdna3_sdma_fini(&ivars->core, &ivars->sdma);
            rdna3_sdma_emit_fini(&ivars->sdma_emit);
            ResetSdmaState(&ivars->sdma);
        }
        if (gfxReady) {
            (void)rdna3_gfx_stop(&ivars->core, &ivars->gfx);
            UnmapGfxRing(ivars);
            rdna3_gfx_ring_fini(&ivars->gfx_ring);
            ResetGfxState(&ivars->gfx);
        }
        ivars->ringsCreated = false;
        return;
    }
    ivars->ringsCreated = true;

    if (!ivars->ihReady) return;        // no interrupt vector: rings stay polled
    for (uint32_t i = 0; i < ivars->core.nrings; i++) {
        if (rdna3_ring_irq_attach(&ivars->core, i) == RDNA3_OK)
            LOG("ring %u attached to interrupt source", i);
    }
}

// Interrupt handler bring-up. Order matters: the MSI source is armed first, so that the vector
// the IH raises as soon as it is enabled cannot be lost; the ring is enabled last. Not fatal:
// without it the driver still works, rings are just not interrupt driven. Runs on the workloop.
bool RDNA3Driver::InitIH()
{
    if (!ivars || !ivars->workLoop) return false;
    if (ivars->ihReady) return true;
    if (ivars->ih.valid || ivars->irqSource) {
        /* Clean up a stale partial state before reinitializing. */
        StopIH();
    }

    // 1. Find an interrupt vector. Try indices 0..N and pick the first that can be attached.
    //    Optional property RDNA3IHInterruptIndex forces a specific index (HW verification).
    int index = -1;
    int forcedIndex = -1;
    OSNumber* forceProp = OSDynamicCast(OSNumber, ivars->pci->getProperty("RDNA3IHInterruptIndex"));
    if (forceProp) forcedIndex = (int)forceProp->unsigned32BitValue();
    const int first = (forcedIndex >= 0) ? forcedIndex : 0;
    const int last  = (forcedIndex >= 0) ? forcedIndex : (int)RDNA3_IH_MAX_MSI_INDEX - 1;
    for (int i = first; i <= last && i < (int)RDNA3_IH_MAX_MSI_INDEX; i++) {
        IOInterruptEventSource* test = IOInterruptEventSource::interruptEventSource(
            this,
            (IOInterruptEventSource::Action)&RDNA3Driver::InterruptOccurred,
            ivars->pci, i);
        if (test) {
            ivars->irqSource = test;
            index = i;
            break;
        }
    }
    if (index < 0 || !ivars->irqSource) {
        LOG("IH: no interrupt vector on this device; interrupts disabled");
        return false;
    }
    /* MSI/MSI-X verification is HW-dependent; we record the selected vector index.
     * Delivery is verified by IH selftest counters/timestamps after enable. */
    LOG("IH: selected interrupt index %d", index);

    // 2. Ring memory, dummy page, default handlers.
    // Doorbell RPTR mode: opt-in (RDNA3IHUseDoorbell=true). Falls back to MMIO when BAR2 is
    // not mapped/valid; core also verifies and records fallback.
    uint32_t doorbell0 = 0;
    uint32_t doorbell1 = 0;
    OSBoolean* dbProp = OSDynamicCast(OSBoolean, ivars->pci->getProperty("RDNA3IHUseDoorbell"));
    if (dbProp == kOSBooleanTrue) {
        OSNumber* db0 = OSDynamicCast(OSNumber, ivars->pci->getProperty("RDNA3IHDoorbellIndex"));
        OSNumber* db1 = OSDynamicCast(OSNumber, ivars->pci->getProperty("RDNA3IHRing1DoorbellIndex"));
        doorbell0 = db0 ? db0->unsigned32BitValue() : 8u;
        doorbell1 = db1 ? db1->unsigned32BitValue() : (doorbell0 ? doorbell0 + 1u : 0u);
    }
    int rc = rdna3_ih_init(&ivars->core, &ivars->ih, RDNA3_IH_RING_SIZE, doorbell0);
    if (rc) { LOG("IH: init failed: %d", rc); StopIH(); return false; }
    // Ring 1: retry page faults. Best-effort; failure is not fatal for ring 0.
    int rc1 = rdna3_ih_init_ring1(&ivars->core, &ivars->ih, RDNA3_IH_RING_SIZE, doorbell1);
    if (rc1) LOG("IH: ring1 init skipped: %d", rc1);
    rc = rdna3_ih_install_default_handlers(&ivars->ih);
    if (rc) { LOG("IH: handler setup failed: %d", rc); StopIH(); return false; }

    /* Bind MES so IH can drain MES logs asynchronously. */
    rdna3_ih_set_mes(&ivars->ih, &ivars->mes,
                     [](rdna3_core_t* c, void* mes) {
                         (void)rdna3_mes_irq_handle(c, (rdna3_mes_t*)mes);
                     });

    // 3. With the GMC up the PSP owns IH_CHICKEN (see rdna3_ih.h), so address the ring through
    //    the GART; without it fall back to the bus address.
    if (ivars->gmc.ready) {
        uint32_t npages = (uint32_t)(RDNA3_IH_TOTAL_SIZE(ivars->ih.ring_size) / RDNA3_GPU_PAGE_SIZE);
        uint64_t pages[(RDNA3_IH_RING_SIZE + RDNA3_IH_WB_SIZE) / RDNA3_GPU_PAGE_SIZE];
        uint64_t gpu = 0;
        if (npages <= sizeof(pages) / sizeof(pages[0])) {
            for (uint32_t i = 0; i < npages; i++)
                pages[i] = ivars->ih.ring_iova + (uint64_t)i * RDNA3_GPU_PAGE_SIZE;
            rc = rdna3_gart_map(&ivars->core, &ivars->gmc, pages, npages, &gpu);
        } else {
            rc = RDNA3_E_NOSPC;
        }
        if (rc) { LOG("IH: GART mapping failed: %d", rc); StopIH(); return false; }
        ivars->ih.ring_gpu = gpu;

        if (ivars->ih.ring1_valid) {
            uint32_t np1 = (uint32_t)(RDNA3_IH_TOTAL_SIZE(ivars->ih.ring1_size) / RDNA3_GPU_PAGE_SIZE);
            uint64_t gpu1 = 0;
            if (np1 <= sizeof(pages) / sizeof(pages[0])) {
                for (uint32_t i = 0; i < np1; i++)
                    pages[i] = ivars->ih.ring1_iova + (uint64_t)i * RDNA3_GPU_PAGE_SIZE;
                rc = rdna3_gart_map(&ivars->core, &ivars->gmc, pages, np1, &gpu1);
                if (rc == RDNA3_OK) ivars->ih.ring1_gpu = gpu1;
                else LOG("IH: ring1 GART mapping failed: %d (ring1 disabled)", rc);
            }
        }
    }

    // 4. Attach the interrupt source to the workloop.
    if (ivars->workLoop->addEventSource(ivars->irqSource) != kIOReturnSuccess) {
        LOG("IH: failed to add interrupt source to workloop");
        StopIH();
        return false;
    }
    ivars->irqSource->enable();

    // 5. Enable the ring and its interrupt.
    rc = rdna3_ih_enable(&ivars->core, &ivars->ih);
    if (rc) { LOG("IH: enable failed: %d", rc); StopIH(); return false; }
    ivars->ihReady = true;

    uint32_t cntl0 = 0, cntl1 = 0, st0 = 0, st1 = 0;
    (void)rdna3_ih_selftest(&ivars->core, &ivars->ih, &cntl0, &cntl1, &st0, &st1);
    LOG("IH: ring0 %u KB at %s 0x%llx (db=%u%s), ring1 %s %s (db=%u%s), irq=%d cntl0=0x%08x cntl1=0x%08x",
        ivars->ih.ring_size >> 10, ivars->ih.ring_gpu ? "GART" : "bus",
        rdna3_ih_ring_addr(&ivars->ih),
        ivars->ih.doorbell_index, ivars->ih.doorbell_use_mmio ? "/mmio-fallback" : "",
        (ivars->ih.ring1_valid && ivars->ih.ring1_enabled) ? "on" : "off",
        ivars->ih.ring1_gpu ? "GART" : "bus",
        ivars->ih.ring1_doorbell_index, ivars->ih.ring1_doorbell_use_mmio ? "/mmio-fallback" : "",
        index, cntl0, cntl1);
    return true;
}

// Tear the interrupt handler down: hardware first (no more vectors, no more MSI), then the
// interrupt source, then the GART mapping, then the memory. If the IH cannot be disabled the
// GPU may still write to the ring, so everything it can touch is left in place.
void RDNA3Driver::StopIH()
{
    if (!ivars) return;
    rdna3_ih_ring_t* ih = &ivars->ih;
    ivars->ihReady = false;                     // InterruptOccurred() ignores what is still queued

    const bool programmed = ih->valid && ih->programmed;
    bool disableFailed = false;
    if (programmed) {
        if (rdna3_ih_disable(&ivars->core, ih) != RDNA3_OK) {
            LOG("IH: could not disable the ring; keeping its memory mapped");
            disableFailed = true;
        } else {
            ih->programmed = 0;
            ih->ring1_programmed = 0;
        }
    }

    if (ivars->irqSource) {
        ivars->irqSource->disable();
        if (ivars->workLoop)
            ivars->workLoop->removeEventSource(ivars->irqSource);
        OSSafeReleaseNULL(ivars->irqSource);
    }

    /* If disable failed, do not unmap/free memory the GPU may still touch. */
    if (disableFailed) {
        ivars->ihMemoryLeaked = true;
        return;
    }

    if (ih->valid && ih->ring_gpu && ivars->gmc.ready) {
        uint32_t npages = (uint32_t)(RDNA3_IH_TOTAL_SIZE(ih->ring_size) / RDNA3_GPU_PAGE_SIZE);
        if (rdna3_gart_unmap(&ivars->core, &ivars->gmc, ih->ring_gpu, npages))
            LOG("IH: GART unmap failed");
    }
    if (ih->ring1_valid && ih->ring1_gpu && ivars->gmc.ready) {
        uint32_t np1 = (uint32_t)(RDNA3_IH_TOTAL_SIZE(ih->ring1_size) / RDNA3_GPU_PAGE_SIZE);
        if (rdna3_gart_unmap(&ivars->core, &ivars->gmc, ih->ring1_gpu, np1))
            LOG("IH: ring1 GART unmap failed");
    }
    ih->ring_gpu = 0;
    ih->ring1_gpu = 0;
    if (!ih->valid && !ih->ring1_valid) {
        /* Never programmed; keep slot sentinels consistent. */
        ih->ring_slot = 0xFFFFFFFFu;
        ih->dummy_slot = 0xFFFFFFFFu;
        ih->ring1_slot = 0xFFFFFFFFu;
        return;
    }
    LOG("IH: %llu vectors, %llu unhandled, %llu overflows, %llu EOP, %llu CP faults, %llu page faults, %llu SDMA, %llu MES, %llu retry, %llu storms",
        ih->stats.entries, ih->stats.unhandled, ih->stats.overflows,
        ih->stats.cp_eop, ih->stats.cp_faults, ih->stats.vm_faults,
        ih->stats.sdma_irqs, ih->stats.mes_irqs, ih->stats.vm_fault_retries, ih->stats.storms);
    if (rdna3_ih_stop(&ivars->core, ih)) {
        LOG("IH: stop failed; memory kept");
        ivars->ihMemoryLeaked = true;
    }
}

void RDNA3Driver::rdna3_notify_event(RDNA3Driver* self, uint8_t type, uint8_t source,
                                       uint64_t counter, uint64_t* last, bool coalesce)
{
    if (!self || !self->ivars || self->ivars->stopping) return;
    if (coalesce && *last == counter) {
        self->ivars->notifyDropped++;
        return;
    }
    /* Rate limiting during interrupt storms: suppress high-frequency event types
     * (EOP/SDMA/MES) while cooldown is active. Fault/overflow/reset/recovery/storm
     * events are still delivered (coalesced by counter) so diagnostics are not lost. */
    if (self->ivars->notifyCooldown > 0) {
        const bool floody = (type == RDNA3_EVT_EOP || type == RDNA3_EVT_SDMA_IRQ || type == RDNA3_EVT_MES_IRQ);
        if (floody) {
            self->ivars->notifyDropped++;
            /* Do not advance *last: deliver the next change after cooldown expires. */
            return;
        }
    }
    *last = counter;
    self->messageClients(kRDNA3MessageEvent, (void*)rdna3_event_pack(type, source, counter));
}

// MSI handler: drain the IH ring.
void RDNA3Driver::InterruptOccurred(OSObject* owner, IOInterruptEventSource* /*src*/, int /*count*/)
{
    auto* self = OSDynamicCast(RDNA3Driver, owner);
    if (!self || !self->ivars || self->ivars->stopping || self->ivars->recovering || !self->ivars->ihReady) return;

    const rdna3_ih_stats_t before = self->ivars->ih.stats;
    int n = 0;
    for (uint32_t i = 0; i < RDNA3_IH_MAX_DRAIN; i++) {
        n = rdna3_ih_process(&self->ivars->core, &self->ivars->ih);
        if (n != (int)RDNA3_IH_MAX_BATCH) break;    // fewer than a full batch: drained
    }
    if (n < 0) { LOG("IH: process failed: %d", n); return; }

    const rdna3_ih_stats_t& s = self->ivars->ih.stats;
    if (self->ivars->notifyCooldown > 0) self->ivars->notifyCooldown--;

    /* Storm/flood throttling: if we drained at the batch limit repeatedly, back off by
     * disabling the interrupt source briefly and rate-limiting floody notifications. */
    if (s.storms != before.storms && self->ivars->irqSource && !self->ivars->stopping) {
        self->ivars->irqSource->disable();
        /* Re-enable immediately after drain; hardware will re-signal if pending. */
        if (!self->ivars->stopping)
            self->ivars->irqSource->enable();
        self->ivars->notifyCooldown = 32; /* suppress floody EOP/SDMA/MES notifications */
        rdna3_notify_event(self, RDNA3_EVT_STORM, 0, s.storms, &self->ivars->notifyLastStorm, true);
        if (self->ivars->ihLogBudget) {
            self->ivars->ihLogBudget--;
            LOG("IH: interrupt storm throttled (%llu storms)", s.storms);
        }
    }

    /* EOP wakeup: notify user clients that work completed. Coalesced/rate-limited. */
    if (s.cp_eop != before.cp_eop && !self->ivars->stopping) {
        const bool suppress = (self->ivars->notifyCooldown > 0);
        if (!suppress) {
            /* Legacy compat message + generic event. */
            self->messageClients(kRDNA3MessageEop, (void*)(uintptr_t)s.cp_eop);
        } else {
            self->ivars->notifyDropped++;
        }
        rdna3_notify_event(self, RDNA3_EVT_EOP, 0, s.cp_eop, &self->ivars->notifyLastEop, true);
    }

    if (s.vm_faults != before.vm_faults) {
        rdna3_notify_event(self, RDNA3_EVT_VM_FAULT, s.last_vm_fault_hub, s.vm_faults,
                           &self->ivars->notifyLastVmFault, true);
        if (self->ivars->ihLogBudget) {
            self->ivars->ihLogBudget--;
            LOG("IH: %s page fault at 0x%llx (vmid %u, pasid %u) status=0x%08x%s, %llu so far",
                s.last_vm_fault_hub ? "mmhub" : "gfxhub", s.last_vm_fault_addr,
                s.last_vm_fault_vmid, s.last_vm_fault_pasid, s.last_vm_fault_status,
                (s.vm_fault_retries != before.vm_fault_retries) ? " retry" : "",
                s.vm_faults);
        }
    }
    if (s.cp_faults != before.cp_faults) {
        rdna3_notify_event(self, RDNA3_EVT_CP_FAULT, s.last_cp_fault_source, s.cp_faults,
                           &self->ivars->notifyLastCpFault, true);
        /* Source-specific recovery hook: CP fault marks GFX ring hung in core; request
         * targeted GFX reset path is deferred to explicit recovery/reset IOCTL. */
        if (self->ivars->ihLogBudget) {
            self->ivars->ihLogBudget--;
            LOG("IH: CP fault (source %u), %llu so far; graphics ring marked hung",
                s.last_cp_fault_source, s.cp_faults);
        }
    }
    if (s.sdma_irqs != before.sdma_irqs) {
        uint8_t inst = (s.last_sdma_client >= RDNA3_IH_CLIENT_SDMA0 && s.last_sdma_client <= RDNA3_IH_CLIENT_SDMA3)
            ? (uint8_t)(s.last_sdma_client - RDNA3_IH_CLIENT_SDMA0) : 0xFFu;
        rdna3_notify_event(self, RDNA3_EVT_SDMA_IRQ, inst, s.sdma_irqs,
                           &self->ivars->notifyLastSdma, true);
        /* Queue-specific recovery hook (best-effort, workloop context): record source.
         * Full per-queue reset/restart is performed via GPURecovery/reset paths. */
    }
    if (s.mes_irqs != before.mes_irqs) {
        rdna3_notify_event(self, RDNA3_EVT_MES_IRQ, s.last_mes_source, s.mes_irqs,
                           &self->ivars->notifyLastMes, true);
    }
    if (s.overflows != before.overflows) {
        rdna3_notify_event(self, RDNA3_EVT_OVERFLOW, 0, s.overflows, &self->ivars->notifyLastOverflow, true);
        if (self->ivars->ihLogBudget) {
            self->ivars->ihLogBudget--;
            LOG("IH: ring overflow, vectors were lost (%llu so far)", s.overflows);
        }
    }

    /* Publish dropped-notification count for polling clients. */
    if (self->ivars->notifyDropped)
        self->ivars->ih.stats.notify_dropped = self->ivars->notifyDropped;
}

// PSP status probe. Read-only: resolves MP0 from IP discovery and reads the mailbox/sign-of-life
// registers. Returns true when the secure OS is already running. Runs before registerService(),
// so it cannot race with user clients.
bool RDNA3Driver::InitPSP()
{
    int rc = rdna3_psp_probe(&ivars->core);
    if (rc) {
        LOG("PSP probe failed: %d%s", rc,
            (rc == RDNA3_E_NOENT) ? " (IP discovery did not find MP0)" : "");
        return false;
    }

    const RDNA3PSPInfo& p = ivars->core.psp_info;
    LOG("PSP: MP0 at 0x%x (dwords), C2PMSG_35=0x%08x, C2PMSG_81=0x%08x%s",
        p.mp0Base, p.bootloader, p.status,
        (p.flags & kRDNA3PSPFlagSosAlive) ? ", SOS alive" : ", SOS not loaded");
    if (p.flags & kRDNA3PSPFlagSosAlive)
        LOG("PSP: SOS firmware version 0x%08x", p.sosVersion);
    return (p.flags & kRDNA3PSPFlagSosAlive) != 0;
}

// Boot the PSP secure OS from a DMA slot filled by user space. The slot must hold the complete
// .bin file (card-specific PSP SOS blob) and be at least 2 MB so a 1 MB aligned window can be found.
// After a successful boot the GMC and SMU stages that start() deferred are run once.
kern_return_t RDNA3Driver::LoadFirmware(uint32_t slot, uint32_t size)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;

    int rc = rdna3_psp_load_slot(&ivars->core, slot, size);
    if (rc) {
        LOG("PSP firmware load failed: %d (slot %u, %u bytes)", rc, slot, size);
        return K(rc);
    }

    const RDNA3PSPInfo& p = ivars->core.psp_info;
    LOG("PSP: SOS booted from 0x%llx (%u bytes), version 0x%08x",
        p.fwMcAddr, p.fwSize, p.sosVersion);

    CompleteDeferredBringup();
    return kIOReturnSuccess;
}

// Preferred firmware path: the host fills a DMA slot with the complete .bin, the driver copies the
// validated SOS payload into VRAM through BAR0 at `vram_offset`, and boots from the matching MC
// address. Requires the read-only aperture probe done in start() to have succeeded.
kern_return_t RDNA3Driver::LoadFirmwareVram(uint32_t slot, uint32_t size, uint64_t vramOffset)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;

    /* Refresh the firmware-lit display surfaces before writing BAR0. These ranges
     * belong to VBIOS/GOP scanout and must not be overwritten by the PSP image.
     * Fail closed if DCN readback is unavailable: the caller cannot override it. */
    ivars->core.vram_reserved_count = 0;
    rdna3_dcn_info_t dcn = {};
    int dcnRc = rdna3_dcn_probe(&ivars->core, &dcn);
    if (dcnRc) return K(dcnRc);
    for (uint32_t i = 0; i < dcn.npipes && i < 4u; i++) {
        const rdna3_dcn_pipe_t& p = dcn.pipe[i];
        if (!p.hubp_active || !p.in_vram) continue;
        /* An active VRAM surface whose footprint cannot be computed fails closed. */
        uint64_t rows = p.v_active ? p.v_active : p.viewport_h;
        uint64_t bpp = p.bpp / 8u;
        if (!bpp || !rows || !p.pitch_pixels || (uint64_t)p.pitch_pixels > UINT64_MAX / bpp)
            return kIOReturnBadArgument;
        uint64_t row = (uint64_t)p.pitch_pixels * bpp;
        if (rows > UINT64_MAX / row) return kIOReturnBadArgument;
        uint64_t bytes = rows * row;
        if (p.vram_offset >= ivars->core.vram_visible ||
            bytes > ivars->core.vram_visible - p.vram_offset) continue; /* outside the BAR0 window */
        uint32_t n = ivars->core.vram_reserved_count++;
        ivars->core.vram_reserved[n].offset = p.vram_offset;
        ivars->core.vram_reserved[n].size = bytes;
    }

    int rc = rdna3_psp_load_vram(&ivars->core, slot, size, vramOffset);
    if (rc) {
        LOG("PSP VRAM firmware load failed: %d (slot %u, %u bytes, VRAM offset 0x%llx)",
            rc, slot, size, vramOffset);
        return K(rc);
    }

    const RDNA3PSPInfo& p = ivars->core.psp_info;
    LOG("PSP: SOS booted from VRAM 0x%llx (MC 0x%llx, %u bytes), version 0x%08x",
        vramOffset, p.fwMcAddr, p.fwSize, p.sosVersion);

    CompleteDeferredBringup();
    return kIOReturnSuccess;
}

bool RDNA3Driver::PSPLoadRequested()
{
    OSBoolean* b = OSDynamicCast(OSBoolean, getProperty("RDNA3PSPLoad"));
    return ivars && ivars->hardwareEnabled && b == kOSBooleanTrue;
}

// Creates the PSP KM ring and TMR on first use. Needs the GMC (buffers are GART mapped).
int RDNA3Driver::EnsurePSPRing()
{
    int rc = RDNA3_OK;
    if (!ivars->psp_ring.initialized) {
        ivars->psp_ring.mapper.ctx = ivars;
        ivars->psp_ring.mapper.map = MapGfxFw;
        ivars->psp_ring.mapper.unmap = UnmapGfxFw;
        rc = rdna3_psp_ring_init(&ivars->core, &ivars->psp_ring);
        if (rc) {
            LOG("PSP ring init failed: %d", rc);
            memset(&ivars->psp_ring, 0, sizeof(ivars->psp_ring));
            return rc;
        }
    }
    rc = rdna3_psp_tmr_init(&ivars->core, &ivars->psp_ring);
    if (rc) {
        LOG("PSP SETUP_TMR failed: %d (status 0x%x)", rc, ivars->core.psp_info.status);
        (void)rdna3_psp_ring_destroy(&ivars->core, &ivars->psp_ring);
        memset(&ivars->psp_ring, 0, sizeof(ivars->psp_ring));
    }
    return rc;
}

kern_return_t RDNA3Driver::LoadPSPFirmware(uint32_t slot, uint32_t size, uint32_t kind)
{
    if (!ivars->gmc.ready) return kIOReturnNotReady;

    int rc = EnsurePSPRing();
    if (!rc) {
        rc = kind == RDNA3_FW_IMU
                 ? rdna3_psp_load_imu(&ivars->core, &ivars->psp_ring, slot, size)
                 : rdna3_psp_load_rs64(&ivars->core, &ivars->psp_ring, (rdna3_fw_kind_t)kind, slot, size);
        if (rc) LOG("PSP LOAD_IP_FW failed: kind %u rc %d (status 0x%x)", kind, rc, ivars->core.psp_info.status);
        else LOG("PSP accepted firmware kind %u", kind);
    }
    return K(rc);
}

kern_return_t RDNA3Driver::LoadGCFirmware(uint32_t slot, uint32_t size, uint32_t kind)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (kind >= RDNA3_FW_KIND_COUNT) return kIOReturnBadArgument;
    if (ivars->pspOwnsFirmware) return kIOReturnExclusiveAccess;

    rdna3_fw_kind_t fwKind = (rdna3_fw_kind_t)kind;
    int rc;
    if (fwKind == RDNA3_FW_MES || fwKind == RDNA3_FW_MES_KIQ) {
        const uint32_t pipe = fwKind == RDNA3_FW_MES ? RDNA3_MES_PIPE_SCH : RDNA3_MES_PIPE_KIQ;
        /* Reloading a live scheduler: stop it first (this drops both staged images). */
        rc = 0;
        if (ivars->mes.booted || ivars->mes.running)
            rc = rdna3_mes_stop(&ivars->core, &ivars->mes);
        if (!rc) rc = rdna3_mes_load_fw(&ivars->core, &ivars->mes, pipe, slot, size);
        if (rc) {
            LOG("MES: staging pipe %u firmware failed: %d", pipe, rc);
            /* Free any staged MES resources so callers can retry cleanly. */
            (void)rdna3_mes_stop(&ivars->core, &ivars->mes);
            ResetMesState(&ivars->mes);
        } else if (ivars->mes.fw[0].size && ivars->mes.fw[1].size) {
            /* Both images present, in either upload order: start. */
            int db = rdna3_nbio_doorbell_init(&ivars->core);
            if (db) LOG("MES: doorbell routing not programmed: %d", db);
            rdna3_gfx_mapper_t mapper = { ivars, MapGfxFw, UnmapGfxFw };
            rc = rdna3_mes_start(&ivars->core, &ivars->mes, &mapper);
            if (rc) {
                LOG("MES: direct start failed: %d", rc);
                (void)rdna3_mes_stop(&ivars->core, &ivars->mes);
                ResetMesState(&ivars->mes);
            } else {
                LOG("MES: scheduler ready, version 0x%x", ivars->mes.sched_version);
            }
        }
    } else if (PSPLoadRequested() &&
               (fwKind == RDNA3_FW_PFP || fwKind == RDNA3_FW_ME || fwKind == RDNA3_FW_MEC ||
                fwKind == RDNA3_FW_IMU)) {
        /* Experimental: hands the image to the PSP only. It does not advance the
         * direct-load stages of rdna3_gfx, so it cannot start the CP yet. */
        return LoadPSPFirmware(slot, size, kind);
    } else if (fwKind == RDNA3_FW_IMU) {
        rc = rdna3_gfx_load_imu(&ivars->core, &ivars->gfx, slot, size);
        if (rc) LOG("IMU load/start failed: %d", rc);
    } else {
        rc = rdna3_gfx_load_ucode(&ivars->core, &ivars->gfx,
                                  fwKind, slot, size);
        if (rc) {
            rdna3_gfx_status_t st = {};
            (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
            LOG("GFX: load failed (kind=%u stage=%u fail=%u err=%d) "
                "CP_STAT=0x%08x RB_ACTIVE=0x%08x GRBM_SOFT_RESET=0x%08x "
                "RLC_CNTL=0x%08x ME_CNTL=0x%08x MEC_CNTL=0x%08x",
                kind, (unsigned)st.stage, (unsigned)st.fail_stage, rc,
                st.cp_stat, st.rb_active, st.grbm_soft_reset,
                st.rlc_cntl, st.me_cntl, st.mec_cntl);
            /* Do not leave partially staged/started GFX firmware behind. */
            (void)rdna3_gfx_stop(&ivars->core, &ivars->gfx);
            UnmapGfxRing(ivars);
            rdna3_gfx_ring_fini(&ivars->gfx_ring);
            ResetGfxState(&ivars->gfx);
            ivars->gfx_ring_gart = 0;
            ivars->gfx_ring_gart_pages = 0;
        } else {
            LOG("GFX: loaded kind=%u (stage=%u)", kind, (unsigned)ivars->gfx.stage);
        }
    }
    if (!rc && fwKind == RDNA3_FW_MEC) {
        ivars->gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
        MapGfxRing(ivars);
        (void)rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
        rc = rdna3_gfx_start(&ivars->core, &ivars->gfx);
        if (rc) {
            rdna3_gfx_status_t st = {};
            (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
            LOG("GFX: start failed (stage=%u fail=%u err=%d) "
                "CP_STAT=0x%08x RB_ACTIVE=0x%08x RB_CNTL=0x%08x GRBM_SOFT_RESET=0x%08x "
                "RLC_CNTL=0x%08x ME_CNTL=0x%08x MEC_CNTL=0x%08x",
                (unsigned)st.stage, (unsigned)st.fail_stage, rc,
                st.cp_stat, st.rb_active, st.rb_cntl, st.grbm_soft_reset,
                st.rlc_cntl, st.me_cntl, st.mec_cntl);
            /* Do not leave a half-started CP exposed as usable. */
            (void)rdna3_gfx_stop(&ivars->core, &ivars->gfx);
            UnmapGfxRing(ivars);
            rdna3_gfx_ring_fini(&ivars->gfx_ring);
            ResetGfxState(&ivars->gfx);
            ivars->gfx_ring_gart = 0;
            ivars->gfx_ring_gart_pages = 0;
        } else {
            rdna3_gfx_status_t st = {};
            (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
            LOG("GFX: ring started (CP_STAT=0x%08x RB_ACTIVE=0x%08x RLC_CNTL=0x%08x ME_CNTL=0x%08x)",
                st.cp_stat, st.rb_active, st.rlc_cntl, st.me_cntl);
        }
    }
    return rc ? K(rc) : kIOReturnSuccess;
}

// IP discovery. Not fatal: without it the driver still loads, it just cannot look up register bases.
// Runs before registerService(), so no user client can touch MM_INDEX/MM_DATA concurrently.
void RDNA3Driver::DiscoverIPs()
{
    uint8_t* buf = (uint8_t*)IOMallocZero(RDNA3_DISCOVERY_BUF_SIZE);
    if (!buf) { LOG("IP discovery: out of memory"); return; }
    int rc = rdna3_discovery_load(&ivars->core, buf, RDNA3_DISCOVERY_BUF_SIZE);
    IOFree(buf, RDNA3_DISCOVERY_BUF_SIZE);
    if (rc) { LOG("IP discovery failed: %d", rc); return; }

    const RDNA3IPSummary& s = ivars->core.ip_info;
    LOG("IP discovery: %u MB VRAM, table at 0x%llx, binary v%u.%u, table v%u, %u die(s), %u IPs%s",
        s.vramSizeMB, s.tmrOffset, s.binVerMajor, s.binVerMinor, s.tableVersion, s.numDies, s.totalIPs,
        (s.flags & kRDNA3IPFlagTruncated) ? " (truncated)" : "");
    for (uint32_t i = 0; i < s.numIPs; i++) {
        const RDNA3IPEntry& e = ivars->core.ip[i];
        LOG("  %s(%u) #%u v%u.%u.%u base0=0x%x (%u base%s)", rdna3_ip_name(e.hwID), e.hwID, e.instance,
            e.major, e.minor, e.revision, e.numBase ? e.base[0] : 0, e.numBase, e.numBase == 1 ? "" : "s");
    }
}

// Bring-up mode is opt-in through the RDNA3Bringup boolean in the IOKit personality (Info.plist).
bool RDNA3Driver::BringupRequested()
{
    OSBoolean* b = OSDynamicCast(OSBoolean, getProperty("RDNA3Bringup"));
    return ivars && ivars->hardwareEnabled && b == kOSBooleanTrue;
}

// SMU v13 probe (read-only queries over the MP1 mailbox). Not fatal. Needs IP discovery, because the
// MP1 register base comes from it. Runs before registerService(), so it cannot race with user clients.
void RDNA3Driver::ProbeSMU()
{
    int rc = rdna3_smu_probe(&ivars->core);
    if (rc) { LOG("SMU probe failed: %d", rc); return; }

    const RDNA3SMUInfo& s = ivars->core.smu_info;
    LOG("SMU: MP1 v%u.%u.%u at 0x%x, firmware %u.%u.%u (program %u), driver IF 0x%x%s",
        s.mp1Major, s.mp1Minor, s.mp1Revision, s.mp1Base,
        RDNA3_SMU_VER_MAJOR(s.smuVersion), RDNA3_SMU_VER_MINOR(s.smuVersion), RDNA3_SMU_VER_DEBUG(s.smuVersion),
        RDNA3_SMU_VER_PROGRAM(s.smuVersion), s.driverIfVersion,
        (s.flags & kRDNA3SMUFlagTestOK) ? "" : " (TestMessage did not echo)");
    if (s.flags & kRDNA3SMUFlagFeaturesValid)
        LOG("SMU: running features 0x%016llx", s.enabledFeatures);
}

// GMC bring-up: apertures, GART and the VM contexts on both hubs. Not fatal. Writes hardware,
// so it only runs in bring-up mode; before registerService(), so nothing else touches the hubs.
void RDNA3Driver::InitGMC()
{
    if (!ivars || ivars->stopping || ivars->gmc.ready) return;
    int rc = rdna3_gmc_init(&ivars->core, &ivars->gmc, nullptr);
    if (rc) {
        LOG("GMC init failed: %d", rc);
        /* Ensure partially-initialized GMC is not treated as ready. */
        ivars->gmc.ready = 0;
        ivars->core.gart_aperture_valid = 0;
        return;
    }

    const RDNA3GMCInfo& i = ivars->gmc.info;
    ivars->core.gart_aperture_valid = 1;
    ivars->core.gart_start = i.gartStart;
    ivars->core.gart_end = i.gartEnd;
    LOG("GMC: VRAM 0x%llx-0x%llx (%llu MB CPU visible%s), GART 0x%llx-0x%llx",
        i.fbStart, i.fbEnd, i.visibleVramSize >> 20,
        (i.flags & kRDNA3GMCFlagLargeBAR) ? ", large BAR" : "", i.gartStart, i.gartEnd);
}

// ---------- DMUB firmware from the kext bundle ----------

namespace {
struct FwRequest {
    IOLock*  lock;
    uint8_t* data;
    uint32_t len;
    OSReturn result;
    bool     done;
};

void FwCallback(OSKextRequestTag, OSReturn result, const void* data, uint32_t len, void* context)
{
    FwRequest* r = static_cast<FwRequest*>(context);
    IOLockLock(r->lock);
    r->result = result;
    if (result == kOSReturnSuccess && data && len && len <= (4u << 20)) {
        r->data = static_cast<uint8_t*>(IOMalloc(len));
        if (r->data) { memcpy(r->data, data, len); r->len = len; }
    }
    r->done = true;
    IOLockWakeup(r->lock, r, true);
    IOLockUnlock(r->lock);
}

// Reads Contents/Resources/<name>. The caller IOFree()s *data. Waits at most 10 s.
bool RequestKextResource(const char* name, uint8_t** data, uint32_t* len)
{
    FwRequest r = {};
    r.lock = IOLockAlloc();
    if (!r.lock) return false;
    OSKextRequestTag tag = 0;
    if (OSKextRequestResource(OSKextGetCurrentIdentifier(), name, FwCallback, &r, &tag) == kOSReturnSuccess) {
        AbsoluteTime deadline;
        clock_interval_to_deadline(10, kSecondScale, &deadline);
        IOLockLock(r.lock);
        while (!r.done) {
            if (IOLockSleepDeadline(r.lock, &r, deadline, THREAD_UNINT) != THREAD_TIMED_OUT) continue;
            IOLockUnlock(r.lock);
            void* ctx = nullptr;
            bool cancelled = OSKextCancelRequest(tag, &ctx) == kOSReturnSuccess;
            IOLockLock(r.lock);
            if (cancelled) break;          // the callback will not run
            while (!r.done) IOLockSleep(r.lock, &r, THREAD_UNINT);
        }
        IOLockUnlock(r.lock);
    }
    IOLockFree(r.lock);
    *data = r.data;
    *len = r.len;
    return r.data != nullptr;
}
} // namespace

// Finishes bring-up after a user-space SOS upload when Start() deferred it because the
// VBIOS did not leave the secure OS running. Mirrors the SOS-alive sequence in Start():
// GMC, full PSP load (if requested), SMU, DMUB, then rings and engine start.
// Safe to call when Start() already completed these stages; each step is idempotent.
void RDNA3Driver::CompleteDeferredBringup()
{
    if (!ivars || ivars->stopping) return;
    if (!ivars->gmc.ready) {
        InitGMC();
        if (!ivars->gmc.ready) {
            LOG("Deferred bring-up: GMC init failed");
            return;
        }
    }
    if (!ivars->pspOwnsFirmware) {
        LoadAllFirmware();
        if (ivars->pspOwnsFirmware && !ivars->pspFwLoaded) {
            LOG("Deferred bring-up: PSP firmware load failed; rolling back partial state");
            RollbackBringup(false);
            return;
        }
    }
    if (!ivars->core.smu_valid) ProbeSMU();
    LoadDMUB();
    if (!ivars->ringsCreated) {
        InitRings();
        if (!ivars->ringsCreated) {
            LOG("Deferred bring-up: ring init failed; rolling back partial state");
            RollbackBringup(false);
            return;
        }
    }
    StartFirmware();
    if (ivars->pspFwLoaded && !ivars->gfx.gfx_enabled) {
        LOG("Deferred bring-up: engine start failed; rolling back partial state");
        RollbackBringup(false);
        return;
    }
}

// Gated by RDNA3Bringup + RDNA3PSPLoad + RDNA3PSPLoadAll. Images come from Contents/Resources.
// Not fatal. Loads firmware only: CP, MES, SDMA and VCN queues are not started.
void RDNA3Driver::LoadAllFirmware()
{
    if (getProperty("RDNA3PSPLoadAll") != kOSBooleanTrue || !PSPLoadRequested()) return;
    if (!ivars->gmc.ready) { LOG("FW: GMC not ready, not loading"); return; }

    static const struct { uint32_t hwid; const char* fmt; bool required; } files[] = {
        { RDNA3_HWID_MP0,   "psp_%u_%u_%u_sos.bin",   true  },
        { RDNA3_HWID_MP1,   "smu_%u_%u_%u.bin",       false },
        { RDNA3_HWID_SDMA0, "sdma_%u_%u_%u.bin",      true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_pfp.bin",    true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_me.bin",     true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_mec.bin",    true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_mes_2.bin",  true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_mes1.bin",   true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_imu.bin",    true  },
        { RDNA3_HWID_GC,    "gc_%u_%u_%u_rlc.bin",    true  },
        { RDNA3_HWID_VCN,   "vcn_%u_%u_%u.bin",       false },
    };
    rdna3_psp_fw_set_t set = {};
    rdna3_psp_image_t* img[] = { &set.sos, &set.smu, &set.sdma, &set.pfp, &set.me, &set.mec,
                                 &set.mes, &set.mes_kiq, &set.imu, &set.rlc, &set.vcn };
    uint8_t* buf[11] = {};
    uint32_t len[11] = {};
    bool complete = true;
    for (uint32_t i = 0; complete && i < 11; i++) {
        const RDNA3IPEntry* e = nullptr;
        char name[40] = "?";
        bool got = false;
        if (!rdna3_ip_find(&ivars->core, files[i].hwid, 0, &e)) {
            snprintf(name, sizeof(name), files[i].fmt, e->major, e->minor, e->revision);
            got = RequestKextResource(name, &buf[i], &len[i]);
        }
        if (got) { img[i]->data = buf[i]; img[i]->len = len[i]; }
        else if (files[i].required) { LOG("FW: missing %s", name); complete = false; }
        else LOG("FW: optional %s not loaded", name);
    }

    int rc = RDNA3_E_NOENT;
    int infoRc = RDNA3_E_NOENT;
    uint32_t type = 0;
    if (complete) {
        // Not EnsurePSPRing(): the TOC must set the TMR size before the TMR exists.
        ivars->psp_ring.mapper.ctx = ivars;
        ivars->psp_ring.mapper.map = MapGfxFw;
        ivars->psp_ring.mapper.unmap = UnmapGfxFw;
        infoRc = rdna3_psp_boot_info(&set, &ivars->pspBoot);
        if (infoRc) {
            LOG("FW: boot info parse failed: %d", infoRc);
            rc = infoRc;
        } else {
            rc = rdna3_psp_ring_init(&ivars->core, &ivars->psp_ring);
            if (!rc) rc = rdna3_psp_load_all(&ivars->core, &ivars->psp_ring, &set, &type);
            if (rc) {
                LOG("FW: full load failed %d (type %u, status 0x%x)", rc, type, ivars->core.psp_info.status);
                (void)rdna3_psp_ring_destroy(&ivars->core, &ivars->psp_ring);
                memset(&ivars->psp_ring, 0, sizeof(ivars->psp_ring));
                memset(&ivars->pspBoot, 0, sizeof(ivars->pspBoot));
            } else {
                LOG("FW: PSP loaded all firmware, RLC autoload complete");
            }
        }
    }

    for (uint32_t i = 0; i < 11; i++)
        if (buf[i]) IOFree(buf[i], len[i]);

    if (complete && rc == RDNA3_OK && infoRc == RDNA3_OK) {
        ivars->pspOwnsFirmware = true;
        ivars->pspFwLoaded = true;
    } else {
        /* Keep direct-load path available unless a PSP load actually succeeded. */
        ivars->pspFwLoaded = false;
        if (complete) ivars->pspOwnsFirmware = false;
    }
}

// Runs after InitRings() when LoadAllFirmware() succeeded. Not fatal. SDMA0 is started by
// InitRings(); VCN has no driver yet.
void RDNA3Driver::StartFirmware()
{
    if (!ivars->pspFwLoaded) return;
    const rdna3_psp_boot_info_t& b = ivars->pspBoot;

    int rc = rdna3_nbio_doorbell_init(&ivars->core);
    if (rc) LOG("FW: doorbell routing not programmed: %d", rc);

    // amdgpu brings up MES before the graphics ring.
    rc = rdna3_mes_boot_psp(&ivars->core, &ivars->mes, b.mes_start, b.mes_kiq_start);
    if (!rc) {
        rdna3_gfx_mapper_t mapper = { ivars, MapGfxFw, UnmapGfxFw };
        rc = rdna3_mes_hw_init(&ivars->core, &ivars->mes, &mapper);
    }
    if (rc) {
        LOG("FW: MES did not start: %d", rc);
        (void)rdna3_mes_stop(&ivars->core, &ivars->mes);
        ResetMesState(&ivars->mes);
    } else {
        LOG("FW: MES scheduler ready, version 0x%x", ivars->mes.sched_version);
    }

    // SDMA0 was started by InitRings(); check that its firmware executes.
    if (ivars->ringsCreated && ivars->sdma.ring[0].enabled) {
        uint64_t sdmaFence = 0;
        int sRc = rdna3_sdma_smoke_copy(&ivars->core, &ivars->sdma, 0, 100, &sdmaFence);
        if (sRc) LOG("FW: SDMA0 wrote no fence: %d", sRc);
        else LOG("FW: SDMA0 running");
    }

    if (!ivars->ringsCreated) { LOG("FW: no rings, CP not started"); return; }
    rc = rdna3_gfx_adopt_psp(&ivars->core, &ivars->gfx, &b.pfp, &b.me, &b.mec);
    // gfx_v11_0_hw_init: constants (SH_MEM, golden regs) go in before the CP resume.
    if (!rc) rc = rdna3_gfx_init_constants(&ivars->core, &ivars->gfx);
    if (rc) LOG("FW: GFX constants init failed: %d (stage %u)", rc, (unsigned)ivars->gfx.fail_stage);
    if (!rc) rc = rdna3_gfx_start(&ivars->core, &ivars->gfx);
    if (!rc) rc = rdna3_gfx_mec_start(&ivars->core, &ivars->gfx);
    if (rc) {
        LOG("FW: CP start failed: %d (stage %u)", rc, (unsigned)ivars->gfx.fail_stage);
        (void)rdna3_gfx_stop(&ivars->core, &ivars->gfx);
        UnmapGfxRing(ivars);
        rdna3_gfx_ring_fini(&ivars->gfx_ring);
        ResetGfxState(&ivars->gfx);
        (void)rdna3_mes_stop(&ivars->core, &ivars->mes);
        ResetMesState(&ivars->mes);
        return;
    }

    // CP_RB_ACTIVE alone does not show that the CP executes: ask it to write a fence.
    uint64_t fence = 0;
    rc = rdna3_gfx_smoke_submit(&ivars->core, &ivars->gfx, &ivars->gfx_ring, 100, &fence);
    if (rc) {
        LOG("FW: CP started but wrote no fence: %d", rc);
        (void)rdna3_gfx_stop(&ivars->core, &ivars->gfx);
        UnmapGfxRing(ivars);
        rdna3_gfx_ring_fini(&ivars->gfx_ring);
        ResetGfxState(&ivars->gfx);
        (void)rdna3_mes_stop(&ivars->core, &ivars->mes);
        ResetMesState(&ivars->mes);
        return;
    }
    LOG("FW: CP running, fence %llu written by the GPU", (unsigned long long)fence);

    /* Initialize VCN (Video Core Next) encode/decode if firmware was loaded */
    if (ivars->pspFwLoaded && ivars->vcn) {
        rdna3_vcn_config_t vcn_cfg = {
            .dec_ring_size = 64 << 10,
            .enc_ring_size = 64 << 10,
            .jpeg_ring_size = 16 << 10,
            .enable_clock_gating = 1,
        };
        rc = rdna3_vcn_init(&ivars->core, ivars->vcn, &ivars->gmc, &vcn_cfg);
        if (!rc) {
            /* Load VCN firmware via PSP (already done in psp_load_all) */
            /* VCN firmware is loaded as part of psp_load_all() */
            rc = rdna3_vcn_start(&ivars->core, ivars->vcn);
            if (!rc) {
                LOG("FW: VCN encode/decode ready (version 0x%x)", ivars->vcn->vcn_version);
            } else {
                LOG("FW: VCN start failed: %d", rc);
                rdna3_vcn_fini(&ivars->core, ivars->vcn);
            }
        } else {
            LOG("FW: VCN init failed: %d", rc);
        }
    }

    /* Initialize RT (Ray Tracing / Mesh / Tile Shaders) if firmware was loaded */
    if (ivars->pspFwLoaded && ivars->rt) {
        rc = rdna3_rt_init(&ivars->core, ivars->rt, &ivars->gmc, 64 << 20);  /* 64 MB scratch pool */
        if (!rc) {
            rc = rdna3_rt_start(&ivars->core, ivars->rt);
            if (!rc) {
                LOG("FW: RT/Mesh/Tile ready (version 0x%x)", ivars->rt->rt_version);
            } else {
                LOG("FW: RT start failed: %d", rc);
                rdna3_rt_fini(&ivars->core, ivars->rt);
            }
        } else {
            LOG("FW: RT init failed: %d", rc);
        }
    }

    /* Initialize AZALIA (HD Audio) if IP present */
    if (ivars->azalia) {
        rc = rdna3_azalia_init(&ivars->core, ivars->azalia, &ivars->gmc);
        if (!rc) {
            rc = rdna3_azalia_start(&ivars->core, ivars->azalia);
            if (!rc) {
                LOG("FW: AZALIA (HD Audio) ready (version %u.%u)", ivars->azalia->az_major, ivars->azalia->az_minor);
            } else {
                LOG("FW: AZALIA start failed: %d", rc);
                rdna3_azalia_fini(&ivars->core, ivars->azalia);
            }
        } else {
            LOG("FW: AZALIA init failed: %d", rc);
        }
    }

    /* Initialize ACP (Audio Co-Processor) if IP present */
    if (ivars->acp) {
        rc = rdna3_acp_init(&ivars->core, ivars->acp, &ivars->gmc, 64 << 10, 64);
        if (!rc) {
            rc = rdna3_acp_start(&ivars->core, ivars->acp);
            if (!rc) {
                LOG("FW: ACP ready (version 0x%x)", ivars->acp->fw_version);
            } else {
                LOG("FW: ACP start failed: %d", rc);
                rdna3_acp_fini(&ivars->core, ivars->acp);
            }
        } else {
            LOG("FW: ACP init failed: %d", rc);
        }
    }
}

// Gated by RDNA3Bringup + RDNA3DMUBLoad. Restarting DMCUB may drop the boot display.
// Not fatal. Runs before registerService().
void RDNA3Driver::LoadDMUB()
{
    if (getProperty("RDNA3DMUBLoad") != kOSBooleanTrue) return;
    if (ivars->dmubAttempted) return;
    if (!ivars->gmc.ready) { LOG("DMUB: GMC not ready, not loading"); return; }

    const RDNA3IPEntry* e = nullptr;
    if (rdna3_ip_find(&ivars->core, RDNA3_HWID_DMU, 0, &e) || e->major != 3 || e->minor != 2 || e->revision > 1) {
        LOG("DMUB: unsupported or missing DCN");
        return;
    }
    char name[32];
    snprintf(name, sizeof(name), "dcn_3_2_%u_dmcub.bin", e->revision);
    uint8_t* fw = nullptr;
    uint32_t len = 0;
    if (!RequestKextResource(name, &fw, &len)) {
        LOG("DMUB: resource %s not available in the kext bundle", name);
        return;
    }

    ivars->dmubAttempted = true;
    memset(&ivars->dmub, 0, sizeof(ivars->dmub));

    // With RDNA3PSPLoad the PSP must accept the image; there is no backdoor fallback.
    const bool psp = PSPLoadRequested();
    if (psp) {
        int prc = EnsurePSPRing();
        if (!prc) prc = rdna3_psp_load_dmub(&ivars->core, &ivars->psp_ring, fw, len);
        if (prc) {
            LOG("DMUB: PSP load failed %d (status 0x%x), DMCUB not started", prc, ivars->core.psp_info.status);
            IOFree(fw, len);
            memset(&ivars->dmub, 0, sizeof(ivars->dmub));
            ivars->dmubAttempted = false;
            return;
        }
        LOG("DMUB: PSP accepted firmware");
    }
    int rc = RDNA3_E_NOSPC;
    uint64_t off = 16ull << 20;
    // NOSPC is returned before anything is written, so try the next slot.
    for (; off + RDNA3_DCN_DMUB_VRAM_SPAN <= ivars->core.vram_visible; off += RDNA3_DCN_DMUB_VRAM_SPAN) {
        rc = (psp ? rdna3_dcn_dmub_start_psp : rdna3_dcn_dmub_load)(
                 &ivars->core, fw, len, off, &ivars->dmub, RDNA3_DCN_BRINGUP_DMUB);
        if (rc != RDNA3_E_NOSPC) break;
    }
    IOFree(fw, len);
    // After a timeout the DMCUB may still be running from this range: keep it reserved.
    if ((rc == RDNA3_OK || rc == RDNA3_E_TIMEDOUT) && ivars->core.vram_layout)
        (void)rdna3_vram_layout_add(ivars->core.vram_layout, off, RDNA3_DCN_DMUB_VRAM_SPAN,
                                    RDNA3_VRAM_REGION_USER_RESERVED, 0);
    if (rc == RDNA3_OK) {
        LOG("DMUB: running, VRAM 0x%llx", off);
    } else if (rc == RDNA3_E_TIMEDOUT) {
        LOG("DMUB: timed out (reserved VRAM 0x%llx, state uncertain)", off);
    } else {
        LOG("DMUB: load failed %d", rc);
        memset(&ivars->dmub, 0, sizeof(ivars->dmub));
        ivars->dmubAttempted = false;
    }
}



void RDNA3Driver::ResetRuntimeState()
{
    if (!ivars) return;
    ivars->suspended = false;
    ivars->recovering = false;
    ivars->ringsCreated = false;
    ivars->pspOwnsFirmware = false;
    ivars->pspFwLoaded = false;
    ivars->dmubAttempted = false;
    memset(&ivars->pspBoot, 0, sizeof(ivars->pspBoot));
    memset(&ivars->dmub, 0, sizeof(ivars->dmub));

    /* Engine software state. Hardware/DMA ownership was released by TeardownHardware(). */
    ResetGfxState(&ivars->gfx);
    memset(&ivars->gfx_ring, 0, sizeof(ivars->gfx_ring));
    ivars->gfx_ring_gart = 0;
    ivars->gfx_ring_gart_pages = 0;

    ResetSdmaState(&ivars->sdma);
    memset(&ivars->sdma_emit, 0, sizeof(ivars->sdma_emit));
    ivars->sdma_ring_gart = 0;
    ivars->sdma_ring_gart_pages = 0;

    ResetMesState(&ivars->mes);
    if (!ivars->ihMemoryLeaked)
        ResetIhState(&ivars->ih);
    else {
        /* Keep leaked slot IDs for diagnostics; mark invalid/unprogrammed. */
        ivars->ih.valid = 0;
        ivars->ih.programmed = 0;
        ivars->ih.ring1_valid = 0;
        ivars->ih.ring1_programmed = 0;
        ivars->ih.enabled = 0;
        ivars->ih.ring1_enabled = 0;
        ivars->ih.ring_gpu = 0;
        ivars->ih.ring1_gpu = 0;
        ivars->ih.ring_cpu = nullptr;
        ivars->ih.wptr_cpu = nullptr;
        ivars->ih.ring1_cpu = nullptr;
        ivars->ih.ring1_wptr_cpu = nullptr;
    }
    ivars->ihReady = false;

    /* Notify counters */
    ivars->notifyLastEop = 0;
    ivars->notifyLastVmFault = 0;
    ivars->notifyLastCpFault = 0;
    ivars->notifyLastSdma = 0;
    ivars->notifyLastMes = 0;
    ivars->notifyLastOverflow = 0;
    ivars->notifyLastStorm = 0;
    ivars->notifyLastRecovery = 0;
    ivars->notifyDropped = 0;
    ivars->notifyCooldown = 0;
    ivars->ihLogBudget = RDNA3_IH_LOG_BUDGET;
}

void RDNA3Driver::TeardownHardware()
{
    if (!ivars) return;
    if (!ivars->hardwareEnabled) {
        if (ivars->coreReady) rdna3_core_shutdown(&ivars->core);
        ivars->coreReady = false;
        return;
    }

    /* Best-effort: never leave half-stopped state behind on a failing halt. */
    if (ivars->coreReady) {
        int mesRc = rdna3_mes_stop(&ivars->core, &ivars->mes);
        if (mesRc) LOG("MES stop failed during teardown: %d", mesRc);

        int gfxRc = rdna3_gfx_stop(&ivars->core, &ivars->gfx);
        if (gfxRc) LOG("GFX stop failed during teardown: %d", gfxRc);

        for (uint32_t i = 0; i < RDNA3_SDMA_MAX_INSTANCES && i < ivars->sdma.num_instances; i++) {
            int sRc = rdna3_sdma_stop(&ivars->core, &ivars->sdma, i);
            if (sRc) LOG("SDMA%u stop failed during teardown: %d", i, sRc);
        }
        /* Release SDMA DMA/queue state (idempotent; frees only slots still owned). */
        rdna3_sdma_fini(&ivars->core, &ivars->sdma);
    }

    StopIH();

    /* PSP ring/TMR are GART-mapped: destroy before GMC teardown. */
    if (ivars->coreReady) (void)rdna3_psp_ring_destroy(&ivars->core, &ivars->psp_ring);
    /* Clear PSP ring ownership state even if destroy was a no-op. */
    memset(&ivars->psp_ring, 0, sizeof(ivars->psp_ring));

    /* Unmap ring GART windows while GMC tables are still valid. */
    UnmapGfxRing(ivars);
    UnmapSdmaRing(ivars);

    if (ivars->coreReady) {
        int gmcRc = RDNA3_OK;
        if (ivars->gmc.ready) {
            gmcRc = rdna3_gmc_fini(&ivars->core, &ivars->gmc);
            if (gmcRc) LOG("GMC teardown failed: %d (keeping DMA memory)", gmcRc);
        }
        ivars->core.gart_aperture_valid = 0;
        ivars->core.gart_start = 0;
        ivars->core.gart_end = 0;

        if (ivars->ihMemoryLeaked || gmcRc != RDNA3_OK) {
            /* Hardware may still DMA into IH/GMC-owned memory. Keep DMA allocations. */
            if (ivars->ihMemoryLeaked)
                LOG("IH memory was kept after failed disable; leaking IH DMA slots during teardown");
            if (gmcRc != RDNA3_OK)
                LOG("GMC memory was kept after failed teardown; leaking DMA allocations");
            rdna3_ring_destroy_all(&ivars->core);
            for (uint32_t i = 0; i < RDNA3_MAX_DMA; i++) {
                if (!ivars->core.dma[i].used) continue;
                if (ivars->ihMemoryLeaked &&
                    (i == ivars->ih.ring_slot || i == ivars->ih.dummy_slot || i == ivars->ih.ring1_slot))
                    continue;
                /* On GMC fini failure we cannot identify GMC-owned slots here; leak all
                 * remaining DMA to avoid freeing memory the GPU may still access. */
                if (gmcRc != RDNA3_OK) continue;
                ivars->core.dma[i].pins = 0;
                (void)rdna3_dma_free(&ivars->core, i);
            }
        } else {
            rdna3_core_shutdown(&ivars->core);
        }
        ivars->coreReady = false;
    }

    /* Software ring/emit wrappers. */
    rdna3_gfx_ring_fini(&ivars->gfx_ring);
    rdna3_sdma_emit_fini(&ivars->sdma_emit);

    /* Ensure engine structs are not left with stale slots/pointers. */
    if (!ivars->ihMemoryLeaked) {
        /* rdma3_ih_stop() already reset on success; keep safe defaults. */
    }
    /* gfx_stop/gfx_ring_fini cleared most gfx fields; force slot sentinel. */
    ivars->gfx.ring_slot = 0xFFFFFFFFu;
    ivars->gfx.csib_slot = 0xFFFFFFFFu;
    ResetMesState(&ivars->mes);
    ResetSdmaState(&ivars->sdma);

    ivars->gmc.ready = 0;
    ivars->ringsCreated = false;
    ivars->hardwareEnabled = false;
}

void RDNA3Driver::RollbackBringup(bool closeProviderResources)
{
    if (!ivars) return;

    TeardownHardware();
    ResetRuntimeState();

    if (closeProviderResources) {
        if (ivars->pci) {
            for (int i = 0; i < 6; i++) {
                if (ivars->barMap[i]) { ivars->barMap[i]->release(); ivars->barMap[i] = nullptr; }
            }
            ClosePCI(this, ivars);
            OSSafeReleaseNULL(ivars->pci);
        }
        OSSafeReleaseNULL(ivars->workLoop);
        if (ivars->pmInitialized) {
            PMstop();
            ivars->pmInitialized = false;
        }
    }
}

IOReturn RDNA3Driver::setPowerState(unsigned long powerStateOrdinal, IOService* /*whatDevice*/)
{
    if (!ivars) return IOPMAckImplied;

    uint32_t bringup_flags = ivars->bringupFlags;

    DriverLock(ivars);

    if (!ivars->pmInitialized || !ivars->hardwareEnabled || !ivars->coreReady ||
        !ivars->started || ivars->stopping || ivars->recovering || !ivars->gmc.ready ||
        !ivars->ringsCreated || !ivars->pspFwLoaded || !ivars->core.smu_valid) {
        DriverUnlock(ivars);
        return IOPMAckImplied;
    }
    switch (powerStateOrdinal) {
    case 0:  /* Off / Sleep -> BACO (full dGPU power gate) */
        if (ivars->started && !ivars->stopping && !ivars->suspended) {
            ivars->suspended = true;
            LOG("PM: entering sleep (BACO)");

            /* 1. Prepare GFX for sleep (halt CP/ME/MEC, stop RLC) */
            if (ivars->gfx.gfx_enabled) {
                (void)rdna3_gfx_prepare_sleep(&ivars->core, &ivars->gfx);
            }

            /* 2. Prepare DCN for sleep (gate clocks, disable pipes, gate PHYs) */
            if (ivars->dmub.ready) {
                (void)rdna3_dcn_prepare_sleep(&ivars->core, bringup_flags);
            }

            /* 3. Stop MES */
            if (ivars->mes.running || ivars->mes.booted || ivars->mes.kiq_booted) {
                (void)rdna3_mes_stop(&ivars->core, &ivars->mes);
                ivars->mes.running = 0; ivars->mes.booted = 0; ivars->mes.kiq_booted = 0;
            }

            /* 4. Stop SDMA */
            if (ivars->sdma.num_instances > 0 && ivars->sdma.ring[0].enabled) {
                (void)rdna3_sdma_stop(&ivars->core, &ivars->sdma, 0);
            }

            /* 5. Stop IH */
            StopIH();

            /* 6. Request BACO entry via SMU (full dGPU power off) */
            if (ivars->core.smu_valid) {
                (void)rdna3_smu_baco_enter(&ivars->core);
            }

            ivars->dmub.ready = 0;
            LOG("PM: suspended (BACO entered; full reload required on wake)");
        }
        break;

    case 1:  /* GFXOFF (graphics engine power gated, display/memory alive) */
        if (ivars->started && !ivars->stopping) {
            if (!ivars->suspended) {
                /* Transition from Performance/Idle -> GFXOFF */
                LOG("PM: entering GFXOFF");

                if (ivars->coreReady && ivars->core.smu_valid) {
                    (void)rdna3_gfx_enter_gfxoff(&ivars->core, &ivars->gfx);
                }

                /* Keep display alive but reduce clocks */
                if (ivars->dmub.ready) {
                    (void)rdna3_dcn_clocks_gate(&ivars->core, RDNA3_DCN_PM_DISPCLK_GATE | RDNA3_DCN_PM_DPPCLK_GATE, 1);
                }

                ivars->suspended = true;  /* reuse suspended flag for GFXOFF state */
            } else if (ivars->suspended) {
                /* Transition from BACO (0) -> GFXOFF (1): exit BACO, enter GFXOFF */
                LOG("PM: exiting BACO, entering GFXOFF");

                if (ivars->core.smu_valid) {
                    (void)rdna3_smu_baco_exit(&ivars->core);
                }

                if (ivars->coreReady && ivars->core.smu_valid) {
                    (void)rdna3_gfx_enter_gfxoff(&ivars->core, &ivars->gfx);
                }

                ivars->suspended = true;
            }
        }
        break;

    case 2:  /* Idle (clocks gated, engines ready) */
        if (ivars->started && !ivars->stopping) {
            if (ivars->suspended) {
                /* Transition from GFXOFF/BACO -> Idle */
                LOG("PM: exiting GFXOFF/BACO to Idle");

                if (ivars->coreReady && ivars->core.smu_valid) {
                    (void)rdna3_gfx_exit_gfxoff(&ivars->core, &ivars->gfx);
                }

                /* Restore display clocks to minimum */
                if (ivars->dmub.ready) {
                    (void)rdna3_dcn_clocks_gate(&ivars->core, RDNA3_DCN_PM_ALL, 0);
                }

                ivars->suspended = false;
            }
        }
        break;

    case 3:  /* Performance (full clocks, all engines active) */
        if (ivars->started && !ivars->stopping) {
            if (ivars->suspended) {
                /* Transition from Idle/GFXOFF -> Performance */
                LOG("PM: entering Performance state");

                /* Ensure display clocks are at performance levels */
                if (ivars->dmub.ready) {
                    (void)rdna3_dcn_clocks_set_min(&ivars->core, 800000, 800000, 200000, bringup_flags);
                }

                ivars->suspended = false;
            }
        }
        break;

    default:
        break;
    }

    DriverUnlock(ivars);
    return IOPMAckImplied;
}

void RDNA3Driver::stop(IOService* provider)
{
    if (!ivars) {
        IOService::stop(provider);
        return;
    }
    if (ivars->stopping) {
        IOService::stop(provider);
        return;
    }

    ivars->stopping = true;
    ivars->started = false;
    removeProperty("RDNA3AcceleratorReady");
    DriverLock(ivars);

    TeardownHardware();
    ResetRuntimeState();

    if (ivars->pci) {
        for (int i = 0; i < 6; i++) {
            if (ivars->barMap[i]) { ivars->barMap[i]->release(); ivars->barMap[i] = nullptr; }
        }
        ClosePCI(this, ivars);
        OSSafeReleaseNULL(ivars->pci);
    }
    OSSafeReleaseNULL(ivars->workLoop);
    const bool pmInitialized = ivars->pmInitialized;
    ivars->pmInitialized = false;
    DriverUnlock(ivars);
    if (pmInitialized)
        PMstop();
    IOService::stop(provider);
}

