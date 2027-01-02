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

int RDNA3Driver::RecordFence(bool sdma, int rc, uint64_t fence)
{
    const char* key = sdma ? "RDNA3BootSDMAFence" : "RDNA3BootGFXFence";
    if (!rc && !fence) rc = RDNA3_E_IO;
    if (rc) removeProperty(key);
    else setProperty(key, fence, 64);
    LOG("BOOT fence=%s value=%llu rc=%d", sdma ? "sdma" : "gfx",
        (unsigned long long)fence, rc);
    return rc;
}

void RDNA3Driver::BootEvent(const char* stage, const char* state, int rc)
{
    if (!ivars) return;
    ivars->bootStage = stage;
    const uint32_t seq = ++ivars->bootSequence;
    const auto& c = ivars->core;
    // Only cached state: diagnostics must also work in PCI-only mode.
    LOG("BOOT seq=%u device=0x%04x stage=%s state=%s rc=%d ip=%u psp=%u gmc=%u smu=%u ih=%u rings=%u sdma=%u engines=%u",
        seq, (unsigned)c.info.deviceID, stage, state, rc, !!c.ip_valid, !!c.psp_valid,
        !!ivars->gmc.ready, !!c.smu_valid, !!ivars->ihReady, !!ivars->ringsCreated,
        !!ivars->sdmaVerified, !!ivars->enginesReady);
    setProperty("RDNA3BootStage", stage);
    setProperty("RDNA3BootState", state);
    setProperty("RDNA3BootSequence", (uint64_t)seq, 32);
    if (rc && !strcmp(state, "failed") && !ivars->bootError) {
        ivars->bootError = rc;
        setProperty("RDNA3BootFailure", stage);
        setProperty("RDNA3BootError", (uint64_t)(uint32_t)rc, 32);
    }
}

bool RDNA3Driver::FailStart(int rc)
{
    if (!ivars->bootError)
        BootEvent(ivars->bootStage ? ivars->bootStage : "start", "failed", rc);
    RollbackBringup(true);
    return false;
}

bool RDNA3Driver::start(IOService* provider)
{
    if (!IOService::start(provider)) return false;
    if (!ivars || ivars->cleanupFailed || ivars->ihMemoryLeaked || ivars->stopping) return false;
    ivars->bootError = 0;
    removeProperty("RDNA3BootFailure");
    removeProperty("RDNA3BootError");
    BootEvent("pci-probe");

    ivars->pci = OSDynamicCast(IOPCIDevice, provider);
    if (!ivars->pci) return FailStart(RDNA3_E_NODEV);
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
        return FailStart(rc);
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
        BootEvent("pci-only", "ready");
        registerService();
        return true; // started stays false: reject both user-client types.
    }
    BootEvent("pci-open");
    ivars->workLoop = IOWorkLoop::workLoop();
    if (!ivars->workLoop || ivars->pci->isOpen() || !ivars->pci->open(this)) {
        LOG("cannot start discovery: unavailable workloop or PCI provider busy");
        return FailStart(ivars->workLoop ? RDNA3_E_BUSY : RDNA3_E_NOMEM);
    }
    ivars->opened = true;
    const uint16_t command = ivars->pci->configRead16(kIOPCIConfigCommand);
    if (command == 0xffff) return FailStart(RDNA3_E_NODEV);
    BootEvent("pci-memory");
    ivars->enabledMemory = !(command & 2);
    if (ivars->enabledMemory) ivars->pci->setMemoryEnable(true);
    if (!PciCommandReady(ivars->pci, false)) {
        LOG("PCI memory decoding unavailable; skipping MMIO");
        return FailStart(RDNA3_E_IO);
    }
    ivars->coreReady = true;
    setProperty("RDNA3Mode", "Discovery");
    LOG("Discovery: reading IP table before enabling engines");
    BootEvent("ip-discovery");
    rc = DiscoverIPs();
    if (rc == RDNA3_E_NODEV || rc == RDNA3_E_IO || rc == RDNA3_E_NOMEM) {
        return FailStart(rc);
    }
    const int discoveryRc = rc;
    if (rc) BootEvent("ip-discovery", "warning", rc);
    const bool bringup = getProperty("RDNA3Bringup") == kOSBooleanTrue;
    if (bringup) {
        if (!MatchesFirmwareCatalog(&ivars->core)) {
            BootEvent("firmware-catalog");
            LOG("bring-up refused: IP discovery does not match PCI firmware catalog");
            return FailStart(rc ? rc : RDNA3_E_DATA);
        }
    }

    BootEvent("rebar");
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
    if (bringup && rebarGate == kOSBooleanTrue && rebarMB) {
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
                    if (rfr || ivars->core.vram_bar != 0 ||
                        ivars->core.vram_bar_size != (1ULL << (20 + best))) {
                        LOG("BAR0 mapping does not match PCI size; aborting bring-up");
                        return FailStart(rfr ? rfr : RDNA3_E_DATA);
                    }
                    LOG("BAR0 resize: want %llu MB code %u -> rc %d (now %llu MB, refresh rc %d, vram_bar=%u doorbell_bar=%u mmio_bar=%u)",
                        want >> 20, best, rrc, ivars->core.info.barSize[0] >> 20, rfr,
                        ivars->core.vram_bar, ivars->core.doorbell_bar, ivars->core.mmio_bar);
                } else if (rrc == RDNA3_E_IO || rrc == RDNA3_E_NODEV) {
                    LOG("BAR0 configuration could not be verified (%d)", rrc);
                    return FailStart(rrc);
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

    // ReBAR temporarily disables memory decoding. Confirm it was restored.
    if (!PciCommandReady(ivars->pci, false)) {
        return FailStart(RDNA3_E_IO);
    }
    // Read-only: MC base of VRAM and the BAR0-visible size. Needed to stage the SOS through
    // BAR0 before the GMC is programmed (see LoadFirmwareVram()). Runs in every mode.
    BootEvent("mmhub");
    rc = rdna3_gmc_probe_aperture(&ivars->core);
    if (rc == RDNA3_E_NODEV || rc == RDNA3_E_IO) {
        LOG("MMHUB unavailable during aperture probe (%d); aborting before DMA", rc);
        return FailStart(rc);
    }
    if (rc == RDNA3_OK) {
        LOG("VRAM aperture: fb_start 0x%llx, %llu MB BAR0 visible",
            ivars->core.vram_fb_start, ivars->core.vram_visible >> 20);
    } else {
        LOG("VRAM aperture probe failed; firmware can only use the system DMA slot");
    }

    if (bringup) {
        BootEvent("psp");
        const bool sosAlive = InitPSP();
        if (!ivars->core.psp_valid) {
            return FailStart(RDNA3_E_IO);
        }
        BootEvent("pci-master");
        ivars->enabledMaster = !(command & 4);
        if (ivars->enabledMaster) ivars->pci->setBusMasterEnable(true);
        if (!PciCommandReady(ivars->pci, true)) {
            LOG("PCI command verification failed; skipping DMA");
            return FailStart(RDNA3_E_IO);
        }
        ivars->hardwareEnabled = true;
        setProperty("RDNA3Mode", "Bringup");
        ivars->bringupFlags = RDNA3_DCN_BRINGUP_MODESET;
        if (PSPLoadRequested())
            ivars->bringupFlags |= RDNA3_DCN_BRINGUP_DCCG | RDNA3_DCN_BRINGUP_LINK;
        if (getProperty("RDNA3DMUBLoad") == kOSBooleanTrue)
            ivars->bringupFlags |= RDNA3_DCN_BRINGUP_DMUB | RDNA3_DCN_BRINGUP_ALL;
        if (sosAlive) {
            rc = CompleteDeferredBringup();
            if (rc) return FailStart(rc);
        } else {
            LOG("PSP SOS not running; deferring engines until firmware upload");
            BootEvent("psp-sos", "waiting");
        }
    } else {
        LOG("PSP, SMU and GMC skipped (discovery mode)");
        BootEvent("discovery", rc || discoveryRc ? "degraded" : "ready", discoveryRc ? discoveryRc : rc);
    }

    ivars->started = true;
    PublishReadyServices();
    if (!ivars->acceleratorPublished) registerService();
    return true;
}

// Called outside the user-client lock: PM registration and matching can call
// back into this provider. Claim each registration once under the driver lock.
void RDNA3Driver::PublishReadyServices()
{
    DriverLock(ivars);
    if (!DriverBringupReady(ivars) || !BringupRequested() || !ivars->enginesReady ||
        !ivars->gmc.ready || !ivars->ringsCreated || !ivars->gfx.gfx_enabled) {
        DriverUnlock(ivars);
        return;
    }
    const bool pm = !ivars->pmInitialized && ivars->core.smu_valid && ivars->pspFwLoaded &&
                    getProperty("RDNA3EnablePM") == kOSBooleanTrue;
    const bool accel = !ivars->acceleratorPublished &&
                       getProperty("RDNA3EnableAccelerator") == kOSBooleanTrue;
    if (pm) ivars->pmInitialized = true;
    if (accel) ivars->acceleratorPublished = true;
    IOPCIDevice* provider = ivars->pci;
    if (pm) provider->retain();
    DriverUnlock(ivars);
    if (pm) {
        PMinit();
        provider->joinPMtree(this);
        provider->release();

        static IOPMPowerState kPowerStates[] = {
            { kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },                                    // 0: Off/Sleep (BACO)
            { kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },   // 1: GFXOFF
            { kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },   // 2: Idle
            { kIOPMPowerStateVersion1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 }    // 3: Performance
        };
        registerPowerDriver(this, kPowerStates, 4);
    }
    if (accel) {
        setProperty("MetalPluginName", "Navi3MetalPlugin");
        setProperty("MetalPluginClassName", "Navi3MetalDevice");
        setProperty("MetalPlugin", "Navi3MetalPlugin");
        setProperty("IOAcceleratorFamily", true);
        setProperty("IOAcceleratorClassName", "RDNA3Accelerator");
        setProperty("RDNA3AcceleratorReady", kOSBooleanTrue);
        registerService();
    }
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
                grc = rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
                if (grc) { BootEvent("gfx-ring", "failed", grc); return; }
                gfxReady = true;
            }
        } else {
            LOG("GFX ring init failed: %d", grc);
        }
    } else {
        LOG("GFX probe failed; GFX ring not initialized");
    }

    if (!gfxReady) { BootEvent("gfx-ring", "failed", RDNA3_E_NOTREADY); return; }
    BootEvent("sdma-ring");
    if (rdna3_sdma_probe(&ivars->core, &ivars->sdma) == RDNA3_OK) {
        int src = rdna3_sdma_ring_init(&ivars->core, &ivars->sdma, 0, RDNA3_SDMA_RING_SIZE);
        if (src == RDNA3_OK) {
            MapSdmaRing(ivars);
            if (ivars->sdma_ring_gart == 0) {
                LOG("SDMA ring GART map failed");
                rdna3_sdma_fini(&ivars->core, &ivars->sdma);
            } else {
                src = rdna3_sdma_emit_init(&ivars->sdma_emit, &ivars->core, &ivars->sdma, 0);
                if (src) { BootEvent("sdma-ring", "failed", src); return; }
                /* Boot path: optional direct FW load (none here) + start + status/error checks.
                 * Firmware may be PSP-loaded later; failure is non-fatal for ring allocation,
                 * but we must not mark SDMA as started. */
                int brc = rdna3_sdma_boot(&ivars->core, &ivars->sdma, 0, nullptr, 0);
                if (brc) {
                    LOG("SDMA0 boot/start skipped/failed: %d (firmware/hw bring-up may be required)", brc);
                    // Boot may have programmed the queue before verification failed.
                    if (rdna3_sdma_stop(&ivars->core, &ivars->sdma, 0)) {
                        LOG("SDMA0: cannot confirm halt after boot failure; retaining DMA");
                        ivars->cleanupFailed = true;
                        return;
                    }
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

    // IH can dispatch MES callbacks immediately once enabled.
    BootEvent("mes-probe");
    int mesRc = rdna3_mes_probe(&ivars->core, &ivars->mes);
    if (mesRc) { BootEvent("mes-probe", "failed", mesRc); return; }
    /* IH is optional: without it rings stay polled. */
    BootEvent("interrupts");
    if (!InitIH()) BootEvent("interrupts", "polling", RDNA3_E_NOTREADY);
    if (ivars->ihMemoryLeaked) {
        LOG("IH: unsafe shutdown; refusing to start engines");
        return;
    }
    BootEvent("queues");

    if (rdna3_ring_create_all(&ivars->core, RDNA3_RING_DEFAULT_SLOTS) != RDNA3_OK) {
        LOG("ring setup failed; rolling back ring/IH/GFX/SDMA bring-up");
        rdna3_ring_destroy_all(&ivars->core);
        StopIH();
        if (sdmaReady) {
            if (sdmaStarted && rdna3_sdma_stop(&ivars->core, &ivars->sdma, 0)) {
                ivars->cleanupFailed = true;
                return;
            }
            UnmapSdmaRing(ivars);
            if (ivars->cleanupFailed) return;
            rdna3_sdma_fini(&ivars->core, &ivars->sdma);
            rdna3_sdma_emit_fini(&ivars->sdma_emit);
            ResetSdmaState(&ivars->sdma);
        }
        if (gfxReady) {
            if (StopMappedGfx(ivars)) return;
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
    if (!ivars || !ivars->workLoop || ivars->ihMemoryLeaked) return false;
    if (ivars->ihReady) return true;
    if (ivars->ih.valid || ivars->irqSource) {
        /* Clean up a stale partial state before reinitializing. */
        StopIH();
        if (ivars->ihMemoryLeaked) return false;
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
            } else {
                rc = RDNA3_E_NOSPC;
            }
            if (rc || !gpu1) {
                LOG("IH: ring1 GART mapping unavailable (%d); using polling", rc);
                StopIH();
                return false;
            }
            ivars->ih.ring1_gpu = gpu1;
        }
    }

    // 4. Attach the interrupt source to the workloop.
    if (ivars->workLoop->addEventSource(ivars->irqSource) != kIOReturnSuccess) {
        LOG("IH: failed to add interrupt source to workloop");
        StopIH();
        return false;
    }
    ivars->irqAttached = true;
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

// Drain callbacks, halt the rings, then unmap and release their DMA memory.
void RDNA3Driver::StopIH()
{
    if (!ivars) return;
    rdna3_ih_ring_t* ih = &ivars->ih;
    ivars->ihReady = false;                     // InterruptOccurred() ignores what is still queued

    // Drain callbacks before changing registers or releasing MES log memory.
    if (ivars->irqSource) {
        ivars->irqSource->disable();
        if (ivars->irqAttached && ivars->workLoop)
            ivars->workLoop->removeEventSource(ivars->irqSource);
        ivars->irqAttached = false;
        OSSafeReleaseNULL(ivars->irqSource);
    }
    const bool programmed = ih->programmed || ih->ring1_programmed;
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

    /* If disable failed, do not unmap/free memory the GPU may still touch. */
    if (disableFailed) {
        ivars->ihMemoryLeaked = true;
        return;
    }

    if ((ih->ring_gpu || ih->ring1_gpu) && !ivars->gmc.ready) {
        ivars->ihMemoryLeaked = true;
        return;
    }
    if (ih->valid && ih->ring_gpu && ivars->gmc.ready) {
        uint32_t npages = (uint32_t)(RDNA3_IH_TOTAL_SIZE(ih->ring_size) / RDNA3_GPU_PAGE_SIZE);
        if (rdna3_gart_unmap(&ivars->core, &ivars->gmc, ih->ring_gpu, npages)) {
            LOG("IH: GART unmap failed");
            ivars->ihMemoryLeaked = true;
            return;
        }
        ih->ring_gpu = 0;
    }
    if (ih->ring1_valid && ih->ring1_gpu && ivars->gmc.ready) {
        uint32_t np1 = (uint32_t)(RDNA3_IH_TOTAL_SIZE(ih->ring1_size) / RDNA3_GPU_PAGE_SIZE);
        if (rdna3_gart_unmap(&ivars->core, &ivars->gmc, ih->ring1_gpu, np1)) {
            LOG("IH: ring1 GART unmap failed");
            ivars->ihMemoryLeaked = true;
            return;
        }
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
    if (!self || !self->ivars || self->ivars->stopping || self->ivars->recovering ||
        !self->ivars->ihReady || !RDNA3PowerActive(self->ivars->power)) return;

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
        BootEvent("psp", "failed", rc);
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

    if (ivars->enginesReady) return kIOReturnBusy;
    BootEvent("sos-dma");
    int rc = rdna3_psp_load_slot(&ivars->core, slot, size);
    if (rc) {
        BootEvent("sos-dma", ivars->core.sos_pending ? "waiting" : "failed", rc);
        LOG("PSP firmware load failed: %d (slot %u, %u bytes)", rc, slot, size);
        return K(rc);
    }

    const RDNA3PSPInfo& p = ivars->core.psp_info;
    LOG("PSP: SOS booted from 0x%llx (%u bytes), version 0x%08x",
        p.fwMcAddr, p.fwSize, p.sosVersion);

    rc = CompleteDeferredBringup();
    if (rc) RollbackBringup(false);
    return K(rc);
}

// Preferred firmware path: the host fills a DMA slot with the complete .bin, the driver copies the
// validated SOS payload into VRAM through BAR0 at `vram_offset`, and boots from the matching MC
// address. Requires the read-only aperture probe done in start() to have succeeded.
kern_return_t RDNA3Driver::LoadFirmwareVram(uint32_t slot, uint32_t size, uint64_t vramOffset)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;

    if (ivars->enginesReady) return kIOReturnBusy;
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

    BootEvent("sos-vram");
    int rc = rdna3_psp_load_vram(&ivars->core, slot, size, vramOffset);
    if (rc) {
        BootEvent("sos-vram", ivars->core.sos_pending_addr ? "waiting" : "failed", rc);
        LOG("PSP VRAM firmware load failed: %d (slot %u, %u bytes, VRAM offset 0x%llx)",
            rc, slot, size, vramOffset);
        return K(rc);
    }

    const RDNA3PSPInfo& p = ivars->core.psp_info;
    LOG("PSP: SOS booted from VRAM 0x%llx (MC 0x%llx, %u bytes), version 0x%08x",
        vramOffset, p.fwMcAddr, p.fwSize, p.sosVersion);

    rc = CompleteDeferredBringup();
    if (rc) RollbackBringup(false);
    return K(rc);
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
            return rc;
        }
    }
    rc = rdna3_psp_tmr_init(&ivars->core, &ivars->psp_ring);
    if (rc) {
        LOG("PSP SETUP_TMR failed: %d (status 0x%x)", rc, ivars->core.psp_info.status);
        if (rdna3_psp_ring_destroy(&ivars->core, &ivars->psp_ring))
            LOG("PSP ring stop pending; retaining DMA mappings");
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
    if (ivars->enginesReady && fwKind != RDNA3_FW_MES && fwKind != RDNA3_FW_MES_KIQ)
        return kIOReturnBusy;
    int rc;
    if (fwKind == RDNA3_FW_MES || fwKind == RDNA3_FW_MES_KIQ) {
        const uint32_t pipe = fwKind == RDNA3_FW_MES ? RDNA3_MES_PIPE_SCH : RDNA3_MES_PIPE_KIQ;
        /* Reloading a live scheduler: stop it first (this drops both staged images). */
        rc = 0;
        if (ivars->mes.booted || ivars->mes.running) {
            rc = StopScheduler();
            if (rc) return K(rc);
            rc = rdna3_mes_probe(&ivars->core, &ivars->mes);
            if (rc) return K(rc);
        }
        if (!rc) rc = rdna3_mes_load_fw(&ivars->core, &ivars->mes, pipe, slot, size);
        if (rc) {
            LOG("MES: staging pipe %u firmware failed: %d", pipe, rc);
            /* Free any staged MES resources so callers can retry cleanly. */
            if (StopScheduler()) return kIOReturnIOError;
        } else if (ivars->mes.fw[0].size && ivars->mes.fw[1].size) {
            /* Both images present, in either upload order: start. */
            int db = rdna3_nbio_doorbell_init(&ivars->core);
            if (db) { BootEvent("doorbells", "failed", db); return K(db); }
            rdna3_gfx_mapper_t mapper = { ivars, MapGfxFw, UnmapGfxFw };
            rc = rdna3_mes_start(&ivars->core, &ivars->mes, &mapper);
            if (rc) {
                LOG("MES: direct start failed: %d", rc);
                if (StopScheduler()) return kIOReturnIOError;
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
            if (StopMappedGfx(ivars)) return kIOReturnIOError;
            rdna3_gfx_ring_fini(&ivars->gfx_ring);
            ResetGfxState(&ivars->gfx);
            ivars->gfx_ring_gart = 0;
            ivars->gfx_ring_gart_pages = 0;
        } else {
            LOG("GFX: loaded kind=%u (stage=%u)", kind, (unsigned)ivars->gfx.stage);
        }
    }
    if (!rc && fwKind == RDNA3_FW_MEC) {
        BootEvent("direct-gfx");
        ivars->gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
        MapGfxRing(ivars);
        rc = ivars->gfx_ring_gart ? rdna3_nbio_doorbell_init(&ivars->core) : RDNA3_E_NOTREADY;
        if (!rc) rc = rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
        if (!rc) rc = rdna3_gfx_start(&ivars->core, &ivars->gfx);
        if (!rc) rc = rdna3_gfx_mec_start(&ivars->core, &ivars->gfx);
        uint64_t fence = 0;
        if (!rc) rc = rdna3_gfx_smoke_submit(&ivars->core, &ivars->gfx, &ivars->gfx_ring, 100, &fence);
        rc = RecordFence(false, rc, fence);
        ivars->enginesReady = !rc;
        BootEvent("direct-gfx", rc ? "failed" : "ready", rc);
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
            if (StopMappedGfx(ivars)) return kIOReturnIOError;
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
int RDNA3Driver::DiscoverIPs()
{
    ivars->core.ip_valid = 0;
    uint8_t* buf = (uint8_t*)IOMallocZero(RDNA3_DISCOVERY_BUF_SIZE);
    if (!buf) { LOG("IP discovery: out of memory"); return RDNA3_E_NOMEM; }
    int rc = rdna3_discovery_load(&ivars->core, buf, RDNA3_DISCOVERY_BUF_SIZE);
    IOFree(buf, RDNA3_DISCOVERY_BUF_SIZE);
    if (rc) { LOG("IP discovery failed: %d", rc); return rc; }

    const RDNA3IPSummary& s = ivars->core.ip_info;
    LOG("IP discovery: %u MB VRAM, table at 0x%llx, binary v%u.%u, table v%u, %u die(s), %u IPs%s",
        s.vramSizeMB, s.tmrOffset, s.binVerMajor, s.binVerMinor, s.tableVersion, s.numDies, s.totalIPs,
        (s.flags & kRDNA3IPFlagTruncated) ? " (truncated)" : "");
    for (uint32_t i = 0; i < s.numIPs; i++) {
        const RDNA3IPEntry& e = ivars->core.ip[i];
        LOG("  %s(%u) #%u v%u.%u.%u base0=0x%x (%u base%s)", rdna3_ip_name(e.hwID), e.hwID, e.instance,
            e.major, e.minor, e.revision, e.numBase ? e.base[0] : 0, e.numBase, e.numBase == 1 ? "" : "s");
    }
    return RDNA3_OK;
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
        BootEvent("gmc", "failed", rc);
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

// Shared by boot, user-space SOS upload and cold resume. Caller serializes
// engine work and publishes services only after releasing the driver lock.
int RDNA3Driver::CompleteDeferredBringup()
{
    if (!ivars || ivars->stopping || !BringupRequested()) return RDNA3_E_NOTREADY;
    if (ivars->enginesReady) return RDNA3_OK;
    if (ivars->cleanupFailed || ivars->ihMemoryLeaked) return RDNA3_E_NOTREADY;
    ivars->bootError = 0;
    removeProperty("RDNA3BootError");
    removeProperty("RDNA3BootFailure");
    BootEvent("gmc");
    InitGMC();
    if (!ivars->gmc.ready) return ivars->bootError ? ivars->bootError : RDNA3_E_IO;
    BootEvent("firmware");
    if (!ivars->pspOwnsFirmware) LoadAllFirmware();
    if (PSPLoadRequested() && getProperty("RDNA3PSPLoadAll") == kOSBooleanTrue &&
        !ivars->pspFwLoaded) {
        if (!ivars->bootError) BootEvent("firmware", "failed", RDNA3_E_IO);
        return ivars->bootError;
    }
    BootEvent("smu");
    if (!ivars->core.smu_valid) ProbeSMU();
    BootEvent("dmub");
    LoadDMUB();
    BootEvent("gfx-ring");
    if (!ivars->ringsCreated) InitRings();
    if (!ivars->ringsCreated) {
        if (!ivars->bootError) BootEvent(ivars->bootStage, "failed", RDNA3_E_IO);
        return ivars->bootError;
    }
    if (!ivars->pspFwLoaded) {
        BootEvent("direct-firmware", "waiting");
        return RDNA3_OK;
    }
    StartFirmware();
    if (!ivars->enginesReady) {
        if (!ivars->bootError) BootEvent(ivars->bootStage, "failed", RDNA3_E_IO);
        return ivars->bootError;
    }
    BootEvent("engines", "ready");
    return RDNA3_OK;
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
                if (rdna3_psp_ring_destroy(&ivars->core, &ivars->psp_ring))
                    LOG("PSP ring stop pending; retaining DMA mappings");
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
        ivars->vcnFirmware = set.vcn.len != 0;
    } else {
        /* Keep direct-load path available unless a PSP load actually succeeded. */
        BootEvent("firmware", "failed", rc ? rc : RDNA3_E_DATA);
        ivars->pspFwLoaded = false;
        if (complete) ivars->pspOwnsFirmware = false;
    }
}

// Optional engine state can be large. Keep it off the kernel stack and
// expose it only after probe, allocation of DMA resources and start succeed.
template<class T>
static void ReleaseEngine(RDNA3Driver::IVars* iv, T*& engine, int (*fini)(rdna3_core_t*, T*))
{
    if (!engine) return;
    int rc = fini(&iv->core, engine);
    if (rc) {
        LOG("optional engine teardown failed: %d; retaining DMA", rc);
        iv->cleanupFailed = true;
    }
    IOFree(engine, sizeof(T));
    engine = nullptr;
}

template<class T, class Init>
static void StartEngine(RDNA3Driver::IVars* iv, const char* name, T*& engine,
                        int (*probe)(rdna3_core_t*, T*), Init init,
                        int (*start)(rdna3_core_t*, T*), int (*fini)(rdna3_core_t*, T*))
{
    if (engine || iv->cleanupFailed) return;
    T* state = (T*)IOMallocZero(sizeof(T));
    if (!state) { LOG("%s: out of memory", name); return; }
    int rc = probe(&iv->core, state);
    if (rc) {
        LOG("%s: probe skipped (%d)", name, rc);
        IOFree(state, sizeof(T));
        return;
    }
    rc = init(state);
    if (!rc) rc = start(&iv->core, state);
    if (rc) {
        LOG("%s: initialization failed (%d)", name, rc);
        ReleaseEngine(iv, state, fini);
        return;
    }
    engine = state;
    LOG("%s: started", name);
}

void RDNA3Driver::StopOptionalEngines()
{
    ReleaseEngine(ivars, ivars->acp, rdna3_acp_fini);
    ReleaseEngine(ivars, ivars->azalia, rdna3_azalia_fini);
    ReleaseEngine(ivars, ivars->rt, rdna3_rt_fini);
    ReleaseEngine(ivars, ivars->vcn, rdna3_vcn_fini);
}

int RDNA3Driver::StopScheduler()
{
    int rc = rdna3_mes_stop(&ivars->core, &ivars->mes);
    if (rc) {
        ivars->cleanupFailed = true;
        ivars->enginesReady = false;
        removeProperty("RDNA3AcceleratorReady");
        BootEvent("mes-stop", "failed", rc);
        return rc;
    }
    ResetMesState(&ivars->mes);
    return RDNA3_OK;
}

void RDNA3Driver::StartFirmware()
{
    if (!ivars->pspFwLoaded || ivars->enginesReady) return;
    const rdna3_psp_boot_info_t& b = ivars->pspBoot;

    BootEvent("doorbells");
    int rc = rdna3_nbio_doorbell_init(&ivars->core);
    if (rc) { BootEvent("doorbells", "failed", rc); return; }

    // amdgpu brings up MES before the graphics ring.
    BootEvent("mes");
    rc = rdna3_mes_boot_psp(&ivars->core, &ivars->mes, b.mes_start, b.mes_kiq_start);
    if (!rc) {
        rdna3_gfx_mapper_t mapper = { ivars, MapGfxFw, UnmapGfxFw };
        rc = rdna3_mes_hw_init(&ivars->core, &ivars->mes, &mapper);
    }
    if (rc) {
        LOG("FW: MES did not start: %d", rc);
        BootEvent("mes", "failed", rc);
        StopIH();
        StopScheduler();
        return;
    } else {
        LOG("FW: MES scheduler ready, version 0x%x", ivars->mes.sched_version);
    }

    // SDMA0 was started by InitRings(); check that its firmware executes.
    if (ivars->ringsCreated && ivars->sdma.ring[0].enabled) {
        BootEvent("sdma-fence");
        uint64_t sdmaFence = 0;
        int sRc = rdna3_sdma_smoke_copy(&ivars->core, &ivars->sdma, 0, 100, &sdmaFence);
        sRc = RecordFence(true, sRc, sdmaFence);
        ivars->sdmaVerified = !sRc;
        if (sRc) { BootEvent("sdma-fence", "failed", sRc); return; }
        else LOG("FW: SDMA0 running");
    }

    if (!ivars->ringsCreated) { LOG("FW: no rings, CP not started"); return; }
    BootEvent("gfx-start");
    rc = rdna3_gfx_adopt_psp(&ivars->core, &ivars->gfx, &b.pfp, &b.me, &b.mec);
    // gfx_v11_0_hw_init: constants (SH_MEM, golden regs) go in before the CP resume.
    if (!rc) rc = rdna3_gfx_init_constants(&ivars->core, &ivars->gfx);
    if (rc) LOG("FW: GFX constants init failed: %d (stage %u)", rc, (unsigned)ivars->gfx.fail_stage);
    if (!rc) rc = rdna3_gfx_start(&ivars->core, &ivars->gfx);
    if (!rc) rc = rdna3_gfx_mec_start(&ivars->core, &ivars->gfx);
    if (rc) {
        LOG("FW: CP start failed: %d (stage %u)", rc, (unsigned)ivars->gfx.fail_stage);
        BootEvent("gfx-start", "failed", rc);
        StopIH();
        if (StopMappedGfx(ivars)) return;
        rdna3_gfx_ring_fini(&ivars->gfx_ring);
        ResetGfxState(&ivars->gfx);
        StopScheduler();
        return;
    }

    // CP_RB_ACTIVE alone does not show that the CP executes: ask it to write a fence.
    uint64_t fence = 0;
    BootEvent("gfx-fence");
    rc = rdna3_gfx_smoke_submit(&ivars->core, &ivars->gfx, &ivars->gfx_ring, 100, &fence);
    rc = RecordFence(false, rc, fence);
    if (rc) {
        LOG("FW: CP started but wrote no fence: %d", rc);
        BootEvent("gfx-fence", "failed", rc);
        StopIH();
        if (StopMappedGfx(ivars)) return;
        rdna3_gfx_ring_fini(&ivars->gfx_ring);
        ResetGfxState(&ivars->gfx);
        StopScheduler();
        return;
    }
    LOG("FW: CP running, fence %llu written by the GPU", (unsigned long long)fence);

    ivars->enginesReady = true;
    BootEvent("optional-engines");
    if (ivars->vcnFirmware && getProperty("RDNA3EnableVCN") == kOSBooleanTrue)
        StartEngine(ivars, "VCN", ivars->vcn, rdna3_vcn_probe, [this](rdna3_vcn_t* v) {
            v->enc_fw_loaded = v->dec_fw_loaded = 1;
            return rdna3_vcn_init(&ivars->core, v, &ivars->gmc, nullptr);
        }, rdna3_vcn_start, rdna3_vcn_fini);
    if (getProperty("RDNA3EnableRT") == kOSBooleanTrue)
        StartEngine(ivars, "RT", ivars->rt, rdna3_rt_probe, [this](rdna3_rt_device_t* rt) {
            return rdna3_rt_init(&ivars->core, rt, &ivars->gmc, 64 << 20);
        }, rdna3_rt_start, rdna3_rt_fini);
    if (getProperty("RDNA3EnableAzalia") == kOSBooleanTrue)
        StartEngine(ivars, "AZALIA", ivars->azalia, rdna3_azalia_probe, [this](rdna3_azalia_t* az) {
            return rdna3_azalia_init(&ivars->core, az, &ivars->gmc);
        }, rdna3_azalia_start, rdna3_azalia_fini);
    if (getProperty("RDNA3EnableACP") == kOSBooleanTrue)
        StartEngine(ivars, "ACP", ivars->acp, rdna3_acp_probe, [this](rdna3_acp_t* acp) {
            return rdna3_acp_init(&ivars->core, acp, &ivars->gmc, 64 << 10, 64);
        }, rdna3_acp_start, rdna3_acp_fini);
    if (ivars->cleanupFailed) ivars->enginesReady = false;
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
    ivars->enginesReady = false;
    ivars->vcnFirmware = false;
    ivars->sdmaVerified = false;
    removeProperty("RDNA3BootSDMAFence");
    removeProperty("RDNA3BootGFXFence");
    ivars->recovering = false;
    ivars->ringsCreated = false;
    if (ivars->cleanupFailed || ivars->ihMemoryLeaked) {
        LOG("BOOT cleanup=retained failed=%u ih=%u", !!ivars->cleanupFailed, !!ivars->ihMemoryLeaked);
        setProperty("RDNA3CleanupIncomplete", kOSBooleanTrue);
        return; // preserve ownership records for DMA that may still be in use
    }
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

    StopIH();
    StopOptionalEngines();
    ivars->enginesReady = false;
    /* Best-effort: never leave half-stopped state behind on a failing halt. */
    if (ivars->coreReady) {
        int mesRc = rdna3_mes_stop(&ivars->core, &ivars->mes);
        if (mesRc) { ivars->cleanupFailed = true; LOG("MES stop failed during teardown: %d", mesRc); }

        int gfxRc = StopMappedGfx(ivars);
        if (gfxRc) { ivars->cleanupFailed = true; LOG("GFX stop failed during teardown: %d", gfxRc); }

        for (uint32_t i = 0; i < RDNA3_SDMA_MAX_INSTANCES && i < ivars->sdma.num_instances; i++) {
            if (!ivars->sdma.ring[i].enabled) continue;
            int sRc = rdna3_sdma_stop(&ivars->core, &ivars->sdma, i);
            if (sRc) { ivars->cleanupFailed = true; LOG("SDMA%u stop failed during teardown: %d", i, sRc); }
        }
    }

    /* PSP ring/TMR are GART-mapped: destroy before GMC teardown. */
    if (ivars->coreReady && rdna3_psp_ring_destroy(&ivars->core, &ivars->psp_ring))
        ivars->cleanupFailed = true;
    if (ivars->cleanupFailed || ivars->ihMemoryLeaked) {
        LOG("teardown incomplete; keeping GPU mappings and blocking restart");
        ivars->coreReady = ivars->hardwareEnabled = false;
        return;
    }
    /* Clear PSP ring ownership state even if destroy was a no-op. */
    memset(&ivars->psp_ring, 0, sizeof(ivars->psp_ring));

    /* Unmap ring GART windows while GMC tables are still valid. */
    UnmapSdmaRing(ivars);
    if (ivars->cleanupFailed) {
        ivars->coreReady = ivars->hardwareEnabled = false;
        return;
    }
    if (ivars->coreReady) rdna3_sdma_fini(&ivars->core, &ivars->sdma);

    if (ivars->coreReady) {
        int gmcRc = RDNA3_OK;
        if (ivars->gmc.ready) {
            gmcRc = rdna3_gmc_fini(&ivars->core, &ivars->gmc);
            if (gmcRc) { ivars->cleanupFailed = true; LOG("GMC teardown failed: %d (keeping DMA memory)", gmcRc); }
        }
        ivars->core.gart_aperture_valid = 0;
        ivars->core.gart_start = 0;
        ivars->core.gart_end = 0;

        // Failed shutdown can leave any DMA page reachable by the device.
        if (!ivars->cleanupFailed) rdna3_core_shutdown(&ivars->core);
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

struct RDNA3PowerHardware {
    RDNA3Driver* driver;
    RDNA3Driver::IVars* iv;

    uint32_t runningEngines() const {
        return (iv->ihReady ? 1u : 0u) | (iv->mes.running ? 2u : 0u) |
               (iv->sdmaVerified ? 4u : 0u) | (iv->vcn ? 8u : 0u) |
               (iv->rt ? 16u : 0u) | (iv->azalia ? 32u : 0u) | (iv->acp ? 64u : 0u);
    }

    bool canPowerOff() const {
        // Cold resume reconstructs every DMA object. Do not invalidate client
        // handles or take down a display for which we cannot restore scanout.
        if (driver->getProperty("RDNA3EnableBACO") != kOSBooleanTrue ||
            iv->clientsExposed || iv->acceleratorPublished || iv->dmub.ready ||
            iv->ihMemoryLeaked || iv->cleanupFailed || !iv->pspOwnsFirmware ||
            !driver->PSPLoadRequested() || driver->getProperty("RDNA3PSPLoadAll") != kOSBooleanTrue)
            return false;
        rdna3_dcn_info_t dcn = {};
        if (rdna3_dcn_probe(&iv->core, &dcn) || !dcn.npipes || dcn.npipes > 4) return false;
        for (uint32_t i = 0; i < dcn.npipes; ++i)
            if (dcn.pipe[i].hubp_active) return false;
        return true;
    }

    int enterGfxOff() {
        int rc = rdna3_gfx_enter_gfxoff(&iv->core, &iv->gfx);
        if (!rc && iv->dmub.ready)
            rc = rdna3_dcn_clocks_gate(&iv->core,
                RDNA3_DCN_PM_DISPCLK_GATE | RDNA3_DCN_PM_DPPCLK_GATE, 1);
        return rc;
    }

    int exitGfxOff() {
        int rc = rdna3_gfx_exit_gfxoff(&iv->core, &iv->gfx);
        if (!rc && iv->dmub.ready)
            rc = rdna3_dcn_clocks_gate(&iv->core, RDNA3_DCN_PM_ALL, 0);
        uint64_t fence = 0;
        if (!rc) rc = rdna3_gfx_smoke_submit(&iv->core, &iv->gfx, &iv->gfx_ring, 100, &fence);
        return rc;
    }

    int clocks(bool performance) {
        if (!iv->dmub.ready) return RDNA3_OK;
        if (!performance) return rdna3_dcn_clocks_gate(&iv->core, RDNA3_DCN_PM_ALL, 0);
        return rdna3_dcn_clocks_set_min(&iv->core, 800000, 800000, 200000, iv->bringupFlags);
    }

    int powerOff() {
        iv->resumeMask = runningEngines();
        // Stop engines and release mappings while registers are accessible.
        driver->TeardownHardware();
        if (iv->cleanupFailed || iv->ihMemoryLeaked) return RDNA3_E_IO;
        driver->ResetRuntimeState();
        int rc = rdna3_smu_enter_gfxoff(&iv->core);
        if (!rc) rc = rdna3_smu_baco_enter(&iv->core);
        return rc;
    }

    int coldWake() {
        uint16_t command = iv->pci->configRead16(kIOPCIConfigCommand);
        if (command == 0xffff) return RDNA3_E_NODEV;
        if (!(command & 2)) iv->pci->setMemoryEnable(true);
        if (!PciCommandReady(iv->pci, false)) return RDNA3_E_NODEV;
        int rc = rdna3_smu_baco_exit(&iv->core);
        if (!rc) rc = rdna3_smu_exit_gfxoff(&iv->core);
        if (rc) return rc;
        const rdna3_hal_t hal = iv->core.hal;
        const uint16_t device = iv->core.info.deviceID;
        rc = rdna3_core_init(&iv->core, &hal);
        if (!rc) rc = rdna3_core_probe_passive(&iv->core);
        if (rc || iv->core.info.deviceID != device) return RDNA3_E_NODEV;
        iv->coreReady = true;
        rc = driver->DiscoverIPs();
        if (rc) return rc;
        if (!MatchesFirmwareCatalog(&iv->core)) return RDNA3_E_DATA;
        rc = rdna3_gmc_probe_aperture(&iv->core);
        if (rc) return rc;
        if (!driver->InitPSP()) return RDNA3_E_NOTREADY;
        if (!(command & 4)) iv->pci->setBusMasterEnable(true);
        if (!PciCommandReady(iv->pci, true)) return RDNA3_E_NODEV;
        iv->hardwareEnabled = true;
        rc = driver->CompleteDeferredBringup();
        if (rc) return rc;
        if (!iv->enginesReady || !iv->core.smu_valid ||
            (runningEngines() & iv->resumeMask) != iv->resumeMask) return RDNA3_E_NOTREADY;
        return RDNA3_OK;
    }
};

IOReturn RDNA3Driver::setPowerState(unsigned long ordinal, IOService* /*whatDevice*/)
{
    if (!ivars || ordinal > 3) return IOPMAckImplied;
    DriverLock(ivars);
    const bool awake = ivars->hardwareEnabled && ivars->coreReady && ivars->gmc.ready &&
                       ivars->ringsCreated && ivars->enginesReady && ivars->core.smu_valid;
    if (ivars->pmInitialized && ivars->started && !ivars->stopping && !ivars->recovering &&
        (awake || ivars->power == RDNA3Power::Baco) && ivars->power != RDNA3Power::Failed) {
        RDNA3PowerHardware hw = { this, ivars };
        const auto previous = ivars->power;
        int rc = RDNA3Transition(ivars->power, ordinal, hw);
        if (rc) {
            LOG("PM: state %u -> ordinal %lu failed (%d); blocking submissions",
                (unsigned)previous, ordinal, rc);
            removeProperty("RDNA3AcceleratorReady");
            setProperty("RDNA3PowerError", (uint64_t)(uint32_t)rc, 32);
        }
    }
    DriverUnlock(ivars);
    // IOKit acknowledgement signals completion of the callback. Hardware
    // failures are reported in IORegistry and DriverReady remains false.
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

    DriverLock(ivars);
    ivars->stopping = true;
    ivars->started = false;
    removeProperty("RDNA3AcceleratorReady");
    if (ivars->power == RDNA3Power::Baco) {
        int rc = rdna3_smu_baco_exit(&ivars->core);
        if (!rc) rc = rdna3_smu_exit_gfxoff(&ivars->core);
        if (rc) LOG("PM: exit from BACO during unload failed (%d)", rc);
    } else if (ivars->power == RDNA3Power::Sleep || ivars->power == RDNA3Power::GfxOff) {
        RDNA3PowerHardware hw = {this, ivars};
        if (hw.exitGfxOff()) ivars->cleanupFailed = true;
    }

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

