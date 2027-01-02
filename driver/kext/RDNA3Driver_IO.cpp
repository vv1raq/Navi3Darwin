#include "RDNA3Driver_Internal.h"

IOReturn RDNA3Driver::newUserClient(task_t owningTask, void* securityID, UInt32 type,
                                    OSDictionary* properties, IOUserClient** handler)
{
    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;
    // A cold restart invalidates all client DMA handles. Never allow one
    // after exposing a client, even if it later detaches.
    Lock();
    const bool ready = DriverReady(ivars);
    if (ready) ivars->clientsExposed = true;
    Unlock();
    if (!ready) return kIOReturnNotReady;
    if (type == N48N_UC_TYPE && !BringupRequested()) return kIOReturnNotReady;

    IOUserClient* client = nullptr;
    if (type == N48N_UC_TYPE)
        client = OSTypeAlloc(RDNA3NativeClient);
    else
        client = OSTypeAlloc(RDNA3UserClient);
    if (!client) return kIOReturnNoMemory;

    if (!client->initWithTask(owningTask, securityID, type, properties)) {
        client->release();
        return kIOReturnBadArgument;
    }
    if (!client->attach(this)) {
        client->release();
        return kIOReturnError;
    }
    if (!client->start(this)) {
        client->detach(this);
        client->release();
        return kIOReturnError;
    }
    *handler = client;
    return kIOReturnSuccess;
}
// ---------- LOCALONLY API for RDNA3UserClient ----------
kern_return_t RDNA3Driver::GetInfo(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    *(RDNA3Info*)out = ivars->core.info;
    return kIOReturnSuccess;
}
kern_return_t RDNA3Driver::ReadReg(uint32_t o, uint32_t* v)
{
    if (!DriverReady(ivars) || !v) return kIOReturnNotReady;
    return K(rdna3_reg_read(&ivars->core, o, v));
}
kern_return_t RDNA3Driver::AllocDMA(uint64_t size, uint32_t* slot, uint64_t* iova)
{
    if (!DriverReady(ivars) || !BringupRequested() || !slot || !iova) return kIOReturnNotReady;
    return K(rdna3_dma_alloc(&ivars->core, size, slot, iova));
}
kern_return_t RDNA3Driver::FreeDMA(uint32_t slot)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    return K(rdna3_dma_free(&ivars->core, slot));
}

// RADV's client. The submission ring is wired when GFX bring-up has a mapped ring;
// emit() refuses while CP is not enabled, so firmware can be loaded after open.
kern_return_t RDNA3Driver::OpenNative(void* server)
{
    if (!DriverReady(ivars) || !server) return kIOReturnNotReady;
    if (!ivars->gmc.ready) return kIOReturnNotReady;
    if (ivars->gfx.ring_slot != 0xFFFFFFFFu) {
        int initRc = rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
        if (initRc) return K(initRc);
    }
    rdna3_n48n_ring_t ring = {};
    ring.ctx = &ivars->gfx_ring;
    ring.emit = rdna3_gfx_ring_emit;
    int rc = rdna3_n48n_open((rdna3_n48n_t*)server, &ivars->core, &ivars->gmc, &ring);
    if (rc) return K(rc);
    if (ivars->sdma.num_instances > 0 && ivars->sdma.ring[0].ring_slot != 0xFFFFFFFFu) {
        (void)rdna3_sdma_emit_init(&ivars->sdma_emit, &ivars->core, &ivars->sdma, 0);
        rdna3_n48n_ring_t sdma = {};
        sdma.ctx = &ivars->sdma_emit;
        sdma.emit = rdna3_sdma_ring_emit;
        (void)rdna3_n48n_set_queue((rdna3_n48n_t*)server, N48N_HW_IP_SDMA, 0, 0, &sdma);
    }
    // Do not advertise a native queue until its submission callback exists.
    return K(RDNA3_OK);
}

kern_return_t RDNA3Driver::CopyNativeMemory(void* dmaHandle, IOMemoryDescriptor** mem)
{
    if (!DriverReady(ivars) || !dmaHandle || !mem) return kIOReturnNotReady;
    IOBufferMemoryDescriptor* m = ((DmaObj*)dmaHandle)->mem;
    if (!m) return kIOReturnNotReady;
    m->retain();
    *mem = m;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::CopyDMAMemory(uint32_t slot, IOMemoryDescriptor** mem)
{
    if (!DriverReady(ivars) || !mem) return kIOReturnNotReady;
    void* op = nullptr;
    int rc = rdna3_dma_get(&ivars->core, slot, &op);
    if (rc) return K(rc);
    if (!op) return kIOReturnNotReady;
    IOBufferMemoryDescriptor* m = ((DmaObj*)op)->mem;
    if (!m) return kIOReturnNotReady;
    m->retain();
    *mem = m;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetIPSummary(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    if (!ivars->core.ip_valid) return kIOReturnNotReady;
    *(RDNA3IPSummary*)out = ivars->core.ip_info;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetIPEntry(uint32_t index, void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    const RDNA3IPEntry* e = nullptr;
    int rc = rdna3_ip_get(&ivars->core, index, &e);
    if (rc) return K(rc);
    *(RDNA3IPEntry*)out = *e;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetSMUInfo(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    if (!ivars->core.smu_valid) return kIOReturnNotReady;
    *(RDNA3SMUInfo*)out = ivars->core.smu_info;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetGMCInfo(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    if (!ivars->gmc.ready) return kIOReturnNotReady;
    *(RDNA3GMCInfo*)out = ivars->gmc.info;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetPSPInfo(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    if (!ivars->core.psp_valid) return kIOReturnNotReady;
    *(RDNA3PSPInfo*)out = ivars->core.psp_info;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetRingInfo(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    RDNA3RingSummary sum = {};
    for (uint32_t i = 0; i < ivars->core.nrings && sum.count < RDNA3_MAX_RINGS; i++) {
        RDNA3Ring r;
        if (rdna3_ring_get(&ivars->core, i, &r) != RDNA3_OK) continue;
        sum.rings[sum.count++] = r;
    }
    *(RDNA3RingSummary*)out = sum;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::AllocRing(uint32_t nslots, uint32_t* index)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!index || nslots == 0 || nslots > 0xFFFF) return kIOReturnBadArgument;
    return K(rdna3_ring_create(&ivars->core, -1, nslots, index));
}

kern_return_t RDNA3Driver::FreeRing(uint32_t index)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    rdna3_ring_destroy(&ivars->core, index);
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::BindRingVmid(uint32_t index, uint32_t vmid)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    /* VMID isolation: only kernel VMID 0 or a registered GMC VMID (1..7) may be bound. */
    if (ivars->gmc.ready) {
        if (vmid != 0) {
            if (vmid < RDNA3_VMID_FIRST || vmid >= RDNA3_VMID_FIRST + RDNA3_VMID_COUNT)
                return kIOReturnBadArgument;
            const rdna3_vm_t* vm = &ivars->gmc.vm[vmid - RDNA3_VMID_FIRST];
            if (!vm->used || !vm->tables[0].cpu) return kIOReturnBadArgument;
        }
    } else if (vmid > 15u) {
        return kIOReturnBadArgument;
    }
    int rc = rdna3_ring_bind_vmid(&ivars->core, index, vmid);
    return rc ? K(rc) : kIOReturnSuccess;
}

// Submit PM4 dwords held in a DMA slot to a ring: enqueues {slot, dwordCount}, advances the
// write pointer and rings the doorbell (a hardware write, so bring-up mode only).
// kIOReturnNotReady if the ring has no VMID bound yet.
kern_return_t RDNA3Driver::Submit(uint32_t ringIndex, uint32_t slot, uint32_t dwordCount)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_ring_submit(&ivars->core, ringIndex, slot, dwordCount);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetRingHead(uint32_t ringIndex, uint32_t* wptr)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!wptr) return kIOReturnBadArgument;
    int rc = rdna3_ring_head(&ivars->core, ringIndex, wptr);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesMapQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                       uint32_t doorbell, uint64_t mqd,
                                       uint64_t wptr, uint64_t pt, uint32_t vmid,
                                       uint64_t owner)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (owner == 0) return kIOReturnBadArgument;
    rdna3_mes_queue_t q = {};
    q.queue_type = (rdna3_mes_queue_type_t)type;
    q.pipe_id = pipe;
    q.queue_id = queue;
    q.doorbell_index = doorbell;
    q.mqd_iova = mqd;
    q.wptr_iova = wptr;
    q.page_table_iova = pt;
    q.vmid = vmid;
    q.pasid = (uint32_t)owner;
    int rc = rdna3_mes_queue_map(&ivars->core, &ivars->mes, &ivars->gmc, &q, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesRemoveQueue(uint32_t type, uint32_t pipe, uint32_t queue, uint64_t owner)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (owner == 0) return kIOReturnBadArgument;
    int rc = rdna3_mes_queue_unmap(&ivars->core, &ivars->mes,
                                   (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    if (!rc)
        (void)rdna3_mes_queue_destroy(&ivars->core, &ivars->mes,
                                      (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesCreateQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                          uint32_t vmid, uint64_t owner)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_mes_queue_create(&ivars->mes, (rdna3_mes_queue_type_t)type,
                                    pipe, queue, vmid, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesDestroyQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                           uint64_t owner)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_mes_queue_destroy(&ivars->core, &ivars->mes,
                                     (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesSuspendQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                           uint64_t owner)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_mes_queue_suspend(&ivars->core, &ivars->mes,
                                     (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesResumeQueue(uint32_t type, uint32_t pipe, uint32_t queue,
                                          uint64_t owner)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_mes_queue_resume(&ivars->core, &ivars->mes,
                                    (rdna3_mes_queue_type_t)type, pipe, queue, owner);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::MesRemoveQueuesForOwner(uint64_t owner)
{
    if (!ivars || owner == 0) return kIOReturnBadArgument;
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    int rc = rdna3_mes_remove_queues_for_owner(&ivars->core, &ivars->mes, owner);
    if (rc == RDNA3_E_NOENT) return kIOReturnSuccess;
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetDCNInfo(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    rdna3_dcn_info_t info;
    int rc = rdna3_dcn_probe(&ivars->core, &info);
    if (rc) return K(rc);
    RDNA3DCNInfo shared = {};
    shared.major = info.major;
    shared.minor = info.minor;
    shared.revision = info.revision;
    shared.npipes = info.npipes;
    shared.activePipes = info.active_pipes;
    shared.base = info.base;
    for (uint32_t i = 0; i < sizeof(shared.pipe) / sizeof(shared.pipe[0]); i++) {
        const rdna3_dcn_pipe_t& p = info.pipe[i];
        RDNA3DCNPipe& o = shared.pipe[i];
        o.pipe = p.pipe;
        o.otgEnabled = p.otg_enabled;
        o.hubpActive = p.hubp_active;
        o.bpp = p.bpp;
        o.pixelFormat = p.pixel_format;
        o.hTotal = p.h_total; o.vTotal = p.v_total;
        o.hActive = p.h_active; o.vActive = p.v_active;
        o.pitchPixels = p.pitch_pixels;
        o.viewportW = p.viewport_w; o.viewportH = p.viewport_h;
        o.surfaceMc = p.surface_mc;
        o.vramOffset = p.vram_offset;
        o.inVram = p.in_vram;
        o.cpuVisible = p.cpu_visible;
        o.swMode = p.sw_mode;
        o.pipeAligned = p.pipe_aligned;
        o.numPipes = p.num_pipes;
        o.pipeInterleave = p.pipe_interleave;
        o.dccEnable = p.dcc_enable;
        o.dccIndBlk = p.dcc_ind_blk;
        o._padLayout = 0;
        o.metaSurfaceMc = p.meta_surface_mc;
    }
    *(RDNA3DCNInfo*)out = shared;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNSetScanout(uint32_t pipe, uint64_t mcAddr)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (pipe >= RDNA3_DCN_MAX_PIPES) return kIOReturnBadArgument;
    /* If the target lies in GART, require every page of the full current
     * scanout footprint to be mapped; mere aperture membership is insufficient. */
    if (ivars->core.gart_aperture_valid && mcAddr >= ivars->core.gart_start &&
        mcAddr <= ivars->core.gart_end) {
        rdna3_dcn_info_t info = {};
        int prc = rdna3_dcn_probe(&ivars->core, &info);
        if (prc) return K(prc);
        const rdna3_dcn_pipe_t& p = info.pipe[pipe];
        uint64_t rows = p.v_active ? p.v_active : p.viewport_h;
        uint64_t bpp = p.bpp / 8u;
        if (!p.hubp_active || !rows || !p.pitch_pixels || !bpp ||
            (uint64_t)p.pitch_pixels > UINT64_MAX / bpp) return kIOReturnBadArgument;
        uint64_t row = (uint64_t)p.pitch_pixels * bpp;
        if (rows > UINT64_MAX / row) return kIOReturnBadArgument;
        int grc = rdna3_gart_validate_range(&ivars->gmc, mcAddr, row * rows);
        if (grc) return K(grc);
    }
    int rc = rdna3_dcn_set_scanout(&ivars->core, pipe, mcAddr, nullptr);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNPageFlip(uint32_t pipe, uint64_t mcAddr, uint32_t waitVblank, void* out)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (pipe >= RDNA3_DCN_MAX_PIPES || !out) return kIOReturnBadArgument;
    rdna3_dcn_flip_status_t st = {};
    int rc = rdna3_dcn_page_flip(&ivars->core, pipe, mcAddr, waitVblank, &st);
    if (rc) return K(rc);
    RDNA3DCNFlipStatus shared = {};
    shared.pipe = st.pipe; shared.pending = st.pending; shared.locked = st.locked;
    shared.currentMc = st.current_mc; shared.requestedMc = st.requested_mc; shared.flipCount = st.flip_count;
    *(RDNA3DCNFlipStatus*)out = shared;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNGetFlipStatus(uint32_t pipe, void* out)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!out || pipe >= RDNA3_DCN_MAX_PIPES) return kIOReturnBadArgument;
    rdna3_dcn_flip_status_t st = {};
    int rc = rdna3_dcn_get_flip_status(&ivars->core, pipe, &st);
    if (rc) return K(rc);
    RDNA3DCNFlipStatus shared = {};
    shared.pipe = st.pipe; shared.pending = st.pending; shared.locked = st.locked;
    shared.currentMc = st.current_mc; shared.requestedMc = st.requested_mc; shared.flipCount = st.flip_count;
    *(RDNA3DCNFlipStatus*)out = shared;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNGetVblank(uint32_t pipe, void* out)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!out || pipe >= RDNA3_DCN_MAX_PIPES) return kIOReturnBadArgument;
    rdna3_dcn_vblank_t v = {};
    int rc = rdna3_dcn_get_vblank(&ivars->core, pipe, &v);
    if (rc) return K(rc);
    RDNA3DCNVblank shared = {};
    shared.pipe = v.pipe; shared.inVblank = v.in_vblank; shared.inActive = v.in_active;
    shared.vUpdatePending = v.v_update_pending; shared.vCount = v.v_count; shared.hCount = v.h_count;
    shared.vblankCount = v.vblank_count;
    *(RDNA3DCNVblank*)out = shared;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNWaitVblank(uint32_t pipe, uint32_t timeoutMs, void* out)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!out || pipe >= RDNA3_DCN_MAX_PIPES) return kIOReturnBadArgument;
    rdna3_dcn_vblank_t v = {};
    int rc = rdna3_dcn_wait_vblank(&ivars->core, pipe, timeoutMs, &v);
    RDNA3DCNVblank shared = {};
    shared.pipe = v.pipe; shared.inVblank = v.in_vblank; shared.inActive = v.in_active;
    shared.vUpdatePending = v.v_update_pending; shared.vCount = v.v_count; shared.hCount = v.h_count;
    shared.vblankCount = v.vblank_count;
    *(RDNA3DCNVblank*)out = shared;
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNSetMode(const void* in, void* outInfo)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (!in || !outInfo) return kIOReturnBadArgument;
    const RDNA3DCNModeSet& m = *(const RDNA3DCNModeSet*)in;
    rdna3_dcn_timing_t tm = {};
    tm.h_active = m.hActive; tm.v_active = m.vActive;
    tm.h_total = m.hTotal; tm.v_total = m.vTotal;
    tm.h_sync_start = m.hSyncStart; tm.h_sync_end = m.hSyncEnd;
    tm.v_sync_start = m.vSyncStart; tm.v_sync_end = m.vSyncEnd;
    tm.pixel_format = m.pixelFormat; tm.pitch_pixels = m.pitchPixels;
    rdna3_dcn_pipe_t p = {};
    int rc = rdna3_dcn_set_mode(&ivars->core, m.pipe, &tm, m.mcAddr, m.flags, &p);
    if (rc) return K(rc);
    /* Return refreshed full DCN info for convenience. */
    return GetDCNInfo(outInfo);
}

kern_return_t RDNA3Driver::DCNDisablePipe(uint32_t pipe, uint32_t flags)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    int rc = rdna3_dcn_disable_pipe(&ivars->core, pipe, flags);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNHpdRead(uint32_t hpd, void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    rdna3_dcn_hpd_t h = {};
    int rc = rdna3_dcn_hpd_read(&ivars->core, hpd, &h);
    if (rc) return K(rc);
    RDNA3DCNHpd shared = {};
    shared.hpd = h.hpd; shared.connected = h.connected; shared.rxInt = h.rx_int; shared.enabled = h.enabled;
    shared.rawStatus = h.raw_status; shared.rawControl = h.raw_control;
    *(RDNA3DCNHpd*)out = shared;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNListOutputs(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    rdna3_dcn_outputs_t o = {};
    int rc = rdna3_dcn_list_outputs(&ivars->core, &o);
    if (rc) return K(rc);
    RDNA3DCNOutputs shared = {};
    shared.count = o.count;
    for (uint8_t i = 0; i < o.count && i < RDNA3_DCN_MAX_OUTPUTS; i++) {
        shared.out[i].id = o.out[i].id;
        shared.out[i].type = o.out[i].type;
        shared.out[i].auxInst = o.out[i].aux_inst;
        shared.out[i].hpdInst = o.out[i].hpd_inst;
        shared.out[i].pipe = o.out[i].pipe;
        shared.out[i].connected = o.out[i].connected;
    }
    *(RDNA3DCNOutputs*)out = shared;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::DCNReadEdid(uint32_t auxInst, void* out128)
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (!out128) return kIOReturnBadArgument;
    int rc = rdna3_dcn_edid_read(&ivars->core, auxInst, (uint8_t*)out128, RDNA3_DCN_BRINGUP_LINK);
    return rc ? K(rc) : kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetIHStats(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    if (!ivars->ih.valid) return kIOReturnNotReady;
    const rdna3_ih_stats_t& s = ivars->ih.stats;
    RDNA3IHStats shared = {};
    shared.batches = s.batches;
    shared.entries = s.entries;
    shared.unhandled = s.unhandled;
    shared.overflows = s.overflows;
    shared.cpEop = s.cp_eop;
    shared.cpFaults = s.cp_faults;
    shared.vmFaults = s.vm_faults;
    shared.lastVmFaultAddr = s.last_vm_fault_addr;
    shared.lastVmFaultPasid = s.last_vm_fault_pasid;
    shared.lastVmFaultVmid = s.last_vm_fault_vmid;
    shared.lastVmFaultHub = s.last_vm_fault_hub;
    shared.lastCpFaultSource = s.last_cp_fault_source;
    shared.sdmaIrqs = s.sdma_irqs;
    shared.mesIrqs = s.mes_irqs;
    shared.vmFaultRetries = s.vm_fault_retries;
    shared.storms = s.storms;
    shared.lastVmFaultStatus = s.last_vm_fault_status;
    shared.notifyDropped = s.notify_dropped ? s.notify_dropped : ivars->notifyDropped;
    shared.ring1Entries = s.ring1_entries;
    shared.ring1Overflows = s.ring1_overflows;
    shared.lastGfxhubFaultStatus = s.last_gfxhub_fault_status;
    shared.lastMmhubFaultStatus = s.last_mmhub_fault_status;
    shared.doorbellMode = s.doorbell_mode;
    shared.doorbellFallback = s.doorbell_fallback;
    shared.ring1DoorbellMode = s.ring1_doorbell_mode;
    shared.ring1DoorbellFallback = s.ring1_doorbell_fallback;
    shared.retryCamPending = s.retry_cam_pending;
    shared.retryCamServiced = s.retry_cam_serviced;
    shared.lastTimestamp = s.last_timestamp;
    *(RDNA3IHStats*)out = shared;
    return kIOReturnSuccess;
}

static void DumpEngineState(RDNA3Driver::IVars* ivars, const char* why);

kern_return_t RDNA3Driver::GfxSmoke(uint32_t timeoutMs, uint64_t* fenceOut)
{
    if (!fenceOut) return kIOReturnBadArgument;
    *fenceOut = 0;
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;

    /* Ensure ring backend is bound to current gfx state. */
    int initRc = rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
    if (initRc) return K(initRc);

    uint32_t timeout = timeoutMs ? timeoutMs : 2000u;
    uint64_t fence = 0;
    int rc = rdna3_gfx_smoke_submit(&ivars->core, &ivars->gfx, &ivars->gfx_ring, timeout, &fence);
    if (rc) {
        rdna3_gfx_status_t st = {};
        (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
        LOG("GFX smoke failed: rc=%d stage=%u fail=%u cp_stat=0x%x rb_active=0x%x rb_cntl=0x%x",
            rc, (unsigned)st.stage, (unsigned)st.fail_stage, st.cp_stat, st.rb_active, st.rb_cntl);
        DumpEngineState(ivars, "gfx.smoke.fail");
        return K(rc);
    }
    *fenceOut = fence;
    LOG("GFX smoke OK: fence=%llu", (unsigned long long)fence);
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetGfxStatus(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    rdna3_gfx_status_t st = {};
    (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
    RDNA3GfxStatus gs = {};
    gs.stage = (uint32_t)st.stage; gs.failStage = (uint32_t)st.fail_stage; gs.error = st.error;
    gs.cpStat = st.cp_stat; gs.rbActive = st.rb_active; gs.grbmSoftReset = st.grbm_soft_reset;
    gs.rlcCntl = st.rlc_cntl; gs.meCntl = st.me_cntl; gs.mecCntl = st.mec_cntl; gs.rbCntl = st.rb_cntl;
    gs.gfxEnabled = ivars->gfx.gfx_enabled; gs.rlcLoaded = ivars->gfx.rlc_loaded; gs.pfpLoaded = ivars->gfx.pfp_loaded;
    gs.meLoaded = ivars->gfx.me_loaded; gs.mecLoaded = ivars->gfx.mec_loaded; gs.ringSize = ivars->gfx.ring_size;
    gs.ringGpu = rdna3_gfx_ring_addr(&ivars->gfx); gs.wbGpu = rdna3_gfx_wb_addr(&ivars->gfx);
    *(RDNA3GfxStatus*)out = gs;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GfxReset()
{
    if (!BringupRequested()) return kIOReturnUnsupported;
    return GPUReset();
}

kern_return_t RDNA3Driver::SdmaSmoke(uint32_t instance, uint32_t timeoutMs, uint64_t* fenceOut)
{
    if (!fenceOut) return kIOReturnBadArgument;
    *fenceOut = 0;
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (ivars->sdma.num_instances == 0 || instance >= ivars->sdma.num_instances) return kIOReturnNotFound;
    uint32_t timeout = timeoutMs ? timeoutMs : 2000u;
    uint64_t fence = 0;
    int rc = rdna3_sdma_smoke_copy(&ivars->core, &ivars->sdma, instance, timeout, &fence);
    if (rc) {
        if (rc == RDNA3_E_TIMEDOUT || rc == RDNA3_E_IO) { (void)rdna3_sdma_recover(&ivars->core, &ivars->sdma, instance); }
        return K(rc);
    }
    *fenceOut = fence;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetMesStatus(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    RDNA3MesStatus ms = {};
    ms.ready = ivars->mes.ready; ms.booted = ivars->mes.booted; ms.running = ivars->mes.running; ms.hwResourcesSet = ivars->mes.hw_resources_set;
    ms.kiqReady = (ivars->mes.fw[RDNA3_MES_PIPE_KIQ].size != 0); ms.kiqBooted = ivars->mes.kiq_booted; ms.kiqRunning = ivars->mes.running;
    (void)rdna3_mes_queue_count(&ivars->mes, &ms.queueCount);
    ms.ucodeVersion = ivars->mes.fw[RDNA3_MES_PIPE_SCH].version; ms.dataVersion = ivars->mes.fw[RDNA3_MES_PIPE_SCH].data_version;
    ms.ringSize = ivars->mes.mes_ring_size; ms.ringIova = ivars->mes.mes_ring_iova; ms.wptr = ivars->mes.mes_wptr; ms.nextFence = ivars->mes.next_fence;
    ms.hwResources1Set = ivars->mes.hw_resources_1_set; ms.schedulingConfigSet = ivars->mes.scheduling_config_set;
    ms.logEnabled = ivars->mes.log_enabled; ms.logSize = ivars->mes.log_size;
    ms.kiqHwResourcesSet = 0; /* the KIQ takes PM4 only */ ms.schqInitialized = ivars->mes.schq_initialized;
    *(RDNA3MesStatus*)out = ms;
    return kIOReturnSuccess;
}

kern_return_t RDNA3Driver::GetSdmaStatus(void* out)
{
    if (!DriverReady(ivars) || !out) return kIOReturnNotReady;
    RDNA3SdmaStatus st = {};
    st.numInstances = ivars->sdma.num_instances;
    st.error = ivars->sdma.last_error;
    for (uint32_t i = 0; i < ivars->sdma.num_instances && i < 2; i++) {
        st.enabled[i] = ivars->sdma.ring[i].enabled;
        st.ringSize[i] = ivars->sdma.ring[i].ring_size;
        st.ringGpu[i] = rdna3_sdma_ring_addr(&ivars->sdma, i);
        st.wbGpu[i] = rdna3_sdma_wb_addr(&ivars->sdma, i);
        st.wptr[i] = ivars->sdma.ring[i].wptr;
    }
    rdna3_sdma_status_t hw = {};
    if (rdna3_sdma_get_status(&ivars->core, &ivars->sdma, &hw) == RDNA3_OK) {
        for (uint32_t i = 0; i < hw.num_instances && i < 2; i++) {
            st.statusReg[i] = hw.status[i];
            st.rbCntl[i] = hw.rb_cntl[i];
            st.f32Cntl[i] = hw.f32_cntl[i];
        }
    }
    *(RDNA3SdmaStatus*)out = st;
    return kIOReturnSuccess;
}

// Engine reset of the GFX/CP block using GRBM_SOFT_RESET (same path as rdna3_gfx_soft_reset).
// This is a last-resort CP/GFX reset, not a full PSP/GMC reset; CP firmware must be reloaded.
kern_return_t RDNA3Driver::GPUReset()
{
    if (!DriverBringupReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (!ivars->gfx.gc_base) {
        int prc = rdna3_gfx_probe(&ivars->core, &ivars->gfx);
        if (prc) return K(prc);
        SetGfxMapper(ivars);
    }
    int rc = rdna3_gfx_soft_reset(&ivars->core, &ivars->gfx);
    if (rc) {
        rdna3_gfx_status_t st = {};
        (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
        LOG("GFX: soft reset failed (err=%d) CP_STAT=0x%08x RB_ACTIVE=0x%08x GRBM_SOFT_RESET=0x%08x",
            rc, st.cp_stat, st.rb_active, st.grbm_soft_reset);
        messageClients(kRDNA3MessageEvent,
                       (void*)rdna3_event_pack(RDNA3_EVT_RESET, 1u, (uint64_t)ivars->ih.stats.cp_faults + 1));
        return K(rc);
    }
    LOG("GFX: soft reset complete (GRBM_SOFT_RESET=0x%08x)", ivars->gfx.last_grbm_soft_reset);
    messageClients(kRDNA3MessageEvent,
                   (void*)rdna3_event_pack(RDNA3_EVT_RESET, 0u, (uint64_t)ivars->ih.stats.cp_faults + 1));
    return kIOReturnSuccess;
}

// Source-specific recovery (best-effort). kind: 1=CP/GFX, 2=SDMA, 3=MES.
// Selects the faulting source, stops/resets only that path, and notifies interested clients.
kern_return_t RDNA3Driver::RecoverSource(uint32_t kind, uint32_t instance)
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (ivars->recovering) return kIOReturnBusy;
    switch (kind) {
    case 1: {
        /* CP/GFX fault: targeted GFX soft reset only (no SDMA/MES/GMC reset). */
        LOG("RECOVERY: CP/GFX source recovery requested");
        kern_return_t r = GPUReset();
        messageClients(kRDNA3MessageEvent,
                       (void*)rdna3_event_pack(RDNA3_EVT_RECOVERY, r == kIOReturnSuccess ? 0u : 1u,
                                               (uint64_t)RDNA3_EVT_CP_FAULT));
        return r;
    }
    case 2: {
        /* SDMA instance reset/restart (engine-scoped). */
        if (instance >= RDNA3_SDMA_MAX_INSTANCES) return kIOReturnBadArgument;
        if (ivars->sdma.num_instances <= instance) return kIOReturnNotReady;
        LOG("RECOVERY: SDMA%u source recovery requested", instance);
        if (ivars->sdma.ring[instance].ring_slot >= RDNA3_MAX_DMA) return kIOReturnNotReady;
        int rc = rdna3_sdma_stop(&ivars->core, &ivars->sdma, instance);
        if (!rc) rc = rdna3_sdma_soft_reset(&ivars->core, &ivars->sdma, instance);
        if (!rc) rc = rdna3_sdma_start(&ivars->core, &ivars->sdma, instance);
        if (rc) {
            if (rdna3_sdma_stop(&ivars->core, &ivars->sdma, instance)) {
                ivars->cleanupFailed = true;
                ivars->enginesReady = false;
                removeProperty("RDNA3AcceleratorReady");
            }
            LOG("SDMA%u: restart failed during source recovery: %d", instance, rc);
            messageClients(kRDNA3MessageEvent,
                           (void*)rdna3_event_pack(RDNA3_EVT_RECOVERY, 2u, (uint64_t)instance + 1));
            return K(rc);
        }
        LOG("SDMA%u: source-specific recovery complete", instance);
        messageClients(kRDNA3MessageEvent,
                       (void*)rdna3_event_pack(RDNA3_EVT_RECOVERY, 0u, (uint64_t)instance + 1));
        return kIOReturnSuccess;
    }
    case 3: {
        /* MES: targeted stop/reset of MES scheduler path only (no GFX/SDMA/GMC reset). */
        LOG("RECOVERY: MES source recovery requested (instance=%u)", instance);
        int rc = rdna3_mes_stop(&ivars->core, &ivars->mes);
        if (rc) LOG("MES: stop failed during source recovery: %d", rc);
        ivars->mes.running = 0;
        ivars->mes.booted = 0;
        ivars->mes.kiq_booted = 0;
        ivars->mes.hw_resources_set = 0;
        ivars->mes.hw_resources_1_set = 0;
        ivars->mes.schq_initialized = 0;
        int restartRc = RDNA3_OK;
        if (ivars->pspFwLoaded) {
            const rdna3_psp_boot_info_t& b = ivars->pspBoot;
            restartRc = rdna3_mes_boot_psp(&ivars->core, &ivars->mes, b.mes_start, b.mes_kiq_start);
            if (!restartRc) {
                rdna3_gfx_mapper_t mapper = { ivars, MapGfxFw, UnmapGfxFw };
                restartRc = rdna3_mes_hw_init(&ivars->core, &ivars->mes, &mapper);
            }
            if (restartRc) LOG("MES: restart failed during source recovery: %d", restartRc);
            else LOG("MES: source-specific recovery complete (restarted)");
        } else {
            LOG("MES: stopped; PSP firmware not loaded so restart requires firmware reload");
        }
        uint8_t src = (restartRc == RDNA3_OK) ? 0u : 3u;
        messageClients(kRDNA3MessageEvent,
                       (void*)rdna3_event_pack(RDNA3_EVT_RECOVERY, src,
                                               (uint64_t)RDNA3_EVT_MES_IRQ));
        return restartRc ? K(restartRc) : kIOReturnSuccess;
    }
    default:
        return kIOReturnBadArgument;
    }
}

static void DumpEngineState(RDNA3Driver::IVars* ivars, const char* why)
{
    if (!ivars || !ivars->coreReady) return;
    rdna3_gfx_status_t st = {};
    (void)rdna3_gfx_get_status(&ivars->core, &ivars->gfx, &st);
    LOG("DIAG(%s): CP_STAT=0x%08x RB_ACTIVE=0x%08x RB_CNTL=0x%08x GRBM_SOFT_RESET=0x%08x RLC_CNTL=0x%08x ME_CNTL=0x%08x MEC_CNTL=0x%08x",
        why ? why : "?", st.cp_stat, st.rb_active, st.rb_cntl, st.grbm_soft_reset, st.rlc_cntl, st.me_cntl, st.mec_cntl);
    if (ivars->ih.valid) {
        const rdna3_ih_stats_t& s = ivars->ih.stats;
        LOG("DIAG(%s): IH storms=%llu faults=%llu vm=%llu ovf=%llu eop=%llu last_vm=0x%llx vmid=%u pasid=%u hub=%u last_cp_src=%u",
            why ? why : "?", s.storms, s.cp_faults, s.vm_faults, s.overflows, s.cp_eop,
            s.last_vm_fault_addr, s.last_vm_fault_vmid, s.last_vm_fault_pasid, s.last_vm_fault_hub, s.last_cp_fault_source);
    }
}

// GPU recovery: after a reset the GMC and the rings must be rebuilt.
kern_return_t RDNA3Driver::GPURecovery()
{
    if (!DriverReady(ivars)) return kIOReturnNotReady;
    if (!BringupRequested()) return kIOReturnUnsupported;
    if (ivars->recovering) return kIOReturnBusy;
    if (ivars->ihMemoryLeaked) return kIOReturnNotPermitted;

    ivars->recovering = true;
    ivars->enginesReady = false;
    ivars->sdmaVerified = false;
    removeProperty("RDNA3BootSDMAFence");
    removeProperty("RDNA3BootGFXFence");
    removeProperty("RDNA3AcceleratorReady");
    BootEvent("recovery-stop");
    auto abortRecovery = [this](int rc) {
        BootEvent(ivars->bootStage, "failed", rc);
        ivars->cleanupFailed = true;
        ivars->sdmaVerified = false;
        setProperty("RDNA3CleanupIncomplete", kOSBooleanTrue);
        removeProperty("RDNA3BootSDMAFence");
        removeProperty("RDNA3BootGFXFence");
        ivars->enginesReady = false;
        ivars->recovering = false;
        removeProperty("RDNA3AcceleratorReady");
        return K(rc);
    };
    DumpEngineState(ivars, "recovery.begin");

    StopIH();
    if (ivars->ihMemoryLeaked) return abortRecovery(RDNA3_E_IO);
    int firstErr = RDNA3_OK;
    int mesRc = rdna3_mes_stop(&ivars->core, &ivars->mes);
    if (mesRc) {
        LOG("MES stop failed during recovery: %d", mesRc);
        return abortRecovery(mesRc);
    }
    /* MES state is not rebuilt here; user space must reload MES firmware. */
    ivars->mes.running = 0;
    ivars->mes.booted = 0;
    ivars->mes.kiq_booted = 0;
    int gfxRc = StopMappedGfx(ivars);
    if (gfxRc) {
        LOG("GFX stop failed during recovery: %d", gfxRc);
        return abortRecovery(gfxRc);
    }
    /* Best-effort hard reset of hung CP/GFX block before rebuilding rings. */
    if (!ivars->gfx.gc_base) (void)rdna3_gfx_probe(&ivars->core, &ivars->gfx);
    if (ivars->gfx.gc_base) {
        SetGfxMapper(ivars);
        int rst = rdna3_gfx_soft_reset(&ivars->core, &ivars->gfx);
        if (rst) return abortRecovery(rst);
    }
    for (uint32_t i = 0; i < ivars->sdma.num_instances && i < RDNA3_SDMA_MAX_INSTANCES; ++i) {
        if (ivars->sdma.ring[i].ring_slot >= RDNA3_MAX_DMA) continue;
        int sRc = rdna3_sdma_stop(&ivars->core, &ivars->sdma, i);
        if (sRc) return abortRecovery(sRc);
        sRc = rdna3_sdma_soft_reset(&ivars->core, &ivars->sdma, i);
        if (sRc) return abortRecovery(sRc);
    }

    UnmapSdmaRing(ivars);
    if (ivars->cleanupFailed) return abortRecovery(RDNA3_E_IO);
    rdna3_sdma_fini(&ivars->core, &ivars->sdma);

    /* Drop stale ring objects before rebuilding. core_shutdown is not used here because
     * the core/GMC may remain valid; destroy rings explicitly. */
    if (ivars->ringsCreated) {
        rdna3_ring_destroy_all(&ivars->core);
        ivars->ringsCreated = false;
    }

    /* Rebuild GMC only if it is not ready. If fini previously failed, keep memory as-is. */
    if (!ivars->gmc.ready) {
        int rc = rdna3_gmc_init(&ivars->core, &ivars->gmc, nullptr);
        if (rc) {
            LOG("GMC init failed during recovery: %d", rc);
            return abortRecovery(rc);
        }
        ivars->core.gart_aperture_valid = 1;
        ivars->core.gart_start = ivars->gmc.info.gartStart;
        ivars->core.gart_end = ivars->gmc.info.gartEnd;
    }

    BootEvent("recovery-rings");
    if (rdna3_gfx_probe(&ivars->core, &ivars->gfx) == RDNA3_OK) {
        SetGfxMapper(ivars);
        if (rdna3_gfx_init_ring(&ivars->core, &ivars->gfx, RDNA3_GFX_RING_SIZE) == RDNA3_OK) {
            ivars->gfx.doorbell_index = RDNA3_GFX_DOORBELL_INDEX;
            MapGfxRing(ivars);
            if (!ivars->gfx_ring_gart) return abortRecovery(RDNA3_E_IO);
            int initRc = rdna3_gfx_ring_init(&ivars->gfx_ring, &ivars->core, &ivars->gfx);
            if (initRc) return abortRecovery(initRc);
        } else {
            LOG("GFX ring reinit failed during recovery");
            if (!firstErr) firstErr = RDNA3_E_IO;
        }
    } else {
        LOG("GFX probe failed during recovery");
        if (!firstErr) firstErr = RDNA3_E_IO;
    }

    if (firstErr) return abortRecovery(firstErr);
    if (ivars->pspFwLoaded) {
        BootEvent("recovery-doorbells");
        int rc = rdna3_nbio_doorbell_init(&ivars->core);
        if (rc) return abortRecovery(rc);
    }
    BootEvent("recovery-sdma");
    if (rdna3_sdma_probe(&ivars->core, &ivars->sdma) == RDNA3_OK) {
        if (rdna3_sdma_ring_init(&ivars->core, &ivars->sdma, 0, RDNA3_SDMA_RING_SIZE) == RDNA3_OK) {
            MapSdmaRing(ivars);
            if (!ivars->sdma_ring_gart) return abortRecovery(RDNA3_E_IO);
            int initRc = rdna3_sdma_emit_init(&ivars->sdma_emit, &ivars->core, &ivars->sdma, 0);
            if (initRc) return abortRecovery(initRc);
            int src = rdna3_sdma_start(&ivars->core, &ivars->sdma, 0);
            if (src) {
                if (rdna3_sdma_stop(&ivars->core, &ivars->sdma, 0)) return abortRecovery(src);
                return abortRecovery(src);
            }
        } else {
            LOG("SDMA ring reinit failed during recovery");
        }
    } else {
        LOG("SDMA probe failed during recovery");
    }

    if (ivars->pspFwLoaded && ivars->sdma.ring[0].enabled) {
        uint64_t fence = 0;
        int rc = rdna3_sdma_smoke_copy(&ivars->core, &ivars->sdma, 0, 100, &fence);
        rc = RecordFence(true, rc, fence);
        if (rc) return abortRecovery(rc);
        ivars->sdmaVerified = true;
    }
    BootEvent("recovery-queues");
    int ringRc = rdna3_ring_create_all(&ivars->core, RDNA3_RING_DEFAULT_SLOTS);
    if (ringRc != RDNA3_OK) {
        LOG("ring recreate failed during recovery: %d", ringRc);
        return abortRecovery(ringRc);
    }
    ivars->ringsCreated = true;

    ivars->ihLogBudget = RDNA3_IH_LOG_BUDGET;
    if (InitIH()) {                                   /* optional: rings stay polled without it */
        for (uint32_t i = 0; i < ivars->core.nrings; i++)
            rdna3_ring_irq_attach(&ivars->core, i);
    }

    if (ivars->ihMemoryLeaked) return abortRecovery(RDNA3_E_IO);
    /* Reload firmware and restart engines after reset (PSP path). */
    if (!firstErr && ivars->pspFwLoaded) {
        const rdna3_psp_boot_info_t& b = ivars->pspBoot;
        BootEvent("recovery-mes");
        int rc = RDNA3_OK;

        if (!firstErr) {
            rc = rdna3_mes_boot_psp(&ivars->core, &ivars->mes, b.mes_start, b.mes_kiq_start);
            if (!rc) {
                rdna3_gfx_mapper_t mapper = { ivars, MapGfxFw, UnmapGfxFw };
                rc = rdna3_mes_hw_init(&ivars->core, &ivars->mes, &mapper);
            }
            if (rc) { LOG("RECOVERY: MES restart failed: %d", rc); firstErr = rc; }
            else LOG("RECOVERY: MES restarted, version 0x%x", ivars->mes.sched_version);
        }

        if (!firstErr && ivars->gfx.ring_slot < RDNA3_MAX_DMA) {
            BootEvent("recovery-gfx");
            rc = rdna3_gfx_adopt_psp(&ivars->core, &ivars->gfx, &b.pfp, &b.me, &b.mec);
            if (!rc) rc = rdna3_gfx_init_constants(&ivars->core, &ivars->gfx);
            if (!rc) rc = rdna3_gfx_start(&ivars->core, &ivars->gfx);
            if (!rc) rc = rdna3_gfx_mec_start(&ivars->core, &ivars->gfx);
            if (rc) { LOG("RECOVERY: GFX/MEC restart failed: %d (stage %u)", rc, (unsigned)ivars->gfx.fail_stage); firstErr = rc; }
            else LOG("RECOVERY: GFX/MEC restarted");
        } else if (!firstErr) {
            LOG("RECOVERY: GFX ring not ready after rebuild");
            firstErr = RDNA3_E_NOTREADY;
        }

        if (!firstErr) {
            BootEvent("recovery-fence");
            uint64_t fence = 0;
            firstErr = rdna3_gfx_smoke_submit(&ivars->core, &ivars->gfx, &ivars->gfx_ring, 100, &fence);
            firstErr = RecordFence(false, firstErr, fence);
            if (!firstErr) {
                ivars->enginesReady = true;
                if (ivars->acceleratorPublished) setProperty("RDNA3AcceleratorReady", kOSBooleanTrue);
                BootEvent("recovery", "ready");
            }
        }
    } else if (!firstErr && !ivars->pspFwLoaded) {
        /* Direct-load path: firmware must be reloaded by user space. */
        LOG("RECOVERY: direct-load firmware not auto-reloaded (reload required)");
        BootEvent("direct-firmware", "waiting");
    }

    DumpEngineState(ivars, firstErr ? "recovery.end.error" : "recovery.end.ok");
    if (firstErr) abortRecovery(firstErr);
    ivars->recovering = false;
    {
        uint8_t src = firstErr ? 1u : 0u;
        messageClients(kRDNA3MessageEvent,
                       (void*)rdna3_event_pack(RDNA3_EVT_RECOVERY, src,
                                               (uint64_t)(ivars->ih.stats.batches + 1)));
    }
    if (firstErr) return K(firstErr);
    return kIOReturnSuccess;
}






kern_return_t RDNA3Driver::WaitFenceSlot(uint32_t slot, uint32_t offsetBytes, uint32_t want, uint32_t timeoutMs)
{
    if (!ivars || !ivars->coreReady) return kIOReturnNotReady;
    void* opaque = nullptr;
    if (rdna3_dma_get(&ivars->core, slot, &opaque) != RDNA3_OK) return kIOReturnBadArgument;
    if (!ivars->core.hal.dma_cpu) return kIOReturnUnsupported;
    uint8_t* cpu = (uint8_t*)ivars->core.hal.dma_cpu(ivars->core.hal.ctx, opaque);
    if (!cpu) return kIOReturnBadArgument;
    volatile uint32_t* p = (volatile uint32_t*)(cpu + (offsetBytes & ~3u));
    uint32_t loops = (timeoutMs == 0) ? 1 : timeoutMs;
    for (uint32_t i = 0; i < loops; i++) {
        if (*p == want) return kIOReturnSuccess;
        IOSleep(1);
    }
    return (*p == want) ? kIOReturnSuccess : kIOReturnTimeout;
}

kern_return_t RDNA3Driver::SignalFenceSlot(uint32_t slot, uint32_t offsetBytes, uint32_t value)
{
    if (!ivars || !ivars->coreReady) return kIOReturnNotReady;
    void* opaque = nullptr;
    if (rdna3_dma_get(&ivars->core, slot, &opaque) != RDNA3_OK) return kIOReturnBadArgument;
    if (!ivars->core.hal.dma_cpu) return kIOReturnUnsupported;
    uint8_t* cpu = (uint8_t*)ivars->core.hal.dma_cpu(ivars->core.hal.ctx, opaque);
    if (!cpu) return kIOReturnBadArgument;
    volatile uint32_t* p = (volatile uint32_t*)(cpu + (offsetBytes & ~3u));
    *p = value;
    return kIOReturnSuccess;
}

