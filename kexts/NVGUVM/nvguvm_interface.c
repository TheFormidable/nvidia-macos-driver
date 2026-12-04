/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// nvidia-uvm's interface to the RM (kernel-open/common/inc/nv_uvm_interface.h), the part that Linux's nvidia.ko
// implements in nv_uvm_interface.c: here every function calls NVRM's UVM table (kexts/NVRM/nvrm_uvm_abi.h), which
// NVGUVM.cpp obtained and checked before nvidia-uvm starts (nvguvm_ops). Written for NVGUVM after NVIDIA's MIT
// nv_uvm_interface.c, function for function.
//  - An operation that names a user's RM client passes the calling process's pid; NVRM refuses a client the process
//    did not allocate.
//  - An operation NVRM does not offer (confidential computing, SR-IOV paging channels, the access-bits buffer) answers
//    NV_ERR_NOT_SUPPORTED, as the RM itself does where the feature is absent; nvidia-uvm calls them only when the
//    GPU or platform reports the feature (confComputingEnabled, SR-IOV heavy, tests).
//  - The interrupt top half arrives on NVRM's interrupt thread (nvrm_uvm.cpp); it runs here as in Linux's hard
//    interrupt: interrupts off, in_interrupt() true.
#include "nv_uvm_interface.h"
#include "nvrm_uvm_abi.h"
#include "nvguvm_glue.h"

const struct NVRMUvmOps *nvguvm_ops;

#define OPS (nvguvm_ops)
#define PID ((NvU32)current->tgid)

// --- GPUs and sessions -------------------------------------------------------------------------------------------------
NV_STATUS nvUvmInterfaceRegisterGpu(const NvProcessorUuid *gpuUuid, UvmGpuPlatformInfo *gpuInfo)
{
    struct NVRMUvmGpuPlatform p = { 0 };
    NV_STATUS st = OPS->register_gpu(gpuUuid, &p);
    if (st != NV_OK) return st;
    struct pci_dev *pdev = nvguvm_pci_dev();
    if (!pdev || p.dmaMode != 0) {
        OPS->unregister_gpu(gpuUuid);
        return NV_ERR_NOT_SUPPORTED;
    }
    pdev->dev.dma_mask = p.dmaLimit;
    pdev->dev.coherent_dma_mask = p.dmaLimit;
    lkc_dma_init(true);   // NVRM: untranslated DMA (mode 0) on this GPU
    gpuInfo->pci_dev = pdev;
    gpuInfo->dma_addressable_start = p.dmaStart;
    gpuInfo->dma_addressable_limit = p.dmaLimit;
    return NV_OK;
}

void nvUvmInterfaceUnregisterGpu(const NvProcessorUuid *gpuUuid) { OPS->unregister_gpu(gpuUuid); }

NV_STATUS nvUvmInterfaceSessionCreate(uvmGpuSessionHandle *session, UvmPlatformInfo *platformInfo)
{
    memset(platformInfo, 0, sizeof(*platformInfo));
    platformInfo->atsSupported = NV_FALSE;          // no ATS on this platform (no IOMMU SVA)
    platformInfo->nonAtsDevicePresent = NV_TRUE;    // the GPU itself, as Linux's nv-pci.c sets it for a GPU without ATS
    platformInfo->confComputingEnabled = NV_FALSE;  // no SEV-SNP / TDX guest
    platformInfo->cdmmEnabled = NV_FALSE;           // only meaningful on cache-coherent platforms
    NV_STATUS st = OPS->is_tdisp_enabled(&platformInfo->tdispEnabled);
    if (st != NV_OK) return st;
    return OPS->create_session((nvgpuSessionHandle_t *)session);
}

NV_STATUS nvUvmInterfaceSessionDestroy(uvmGpuSessionHandle session)
{ return OPS->destroy_session((nvgpuSessionHandle_t)session); }

NV_STATUS nvUvmInterfaceDeviceCreate(uvmGpuSessionHandle session, const UvmGpuInfo *pGpuInfo,
                                     const NvProcessorUuid *gpuUuid, uvmGpuDeviceHandle *device, NvBool bCreateSmcPartition)
{
    return OPS->device_create((nvgpuSessionHandle_t)session, (const nvgpuInfo_t *)pGpuInfo, gpuUuid,
                              (nvgpuDeviceHandle_t *)device, bCreateSmcPartition);
}

void nvUvmInterfaceDeviceDestroy(uvmGpuDeviceHandle device) { (void)OPS->device_destroy((nvgpuDeviceHandle_t)device); }

NV_STATUS nvUvmInterfaceGetGpuInfo(const NvProcessorUuid *gpuUuid, const UvmGpuClientInfo *pGpuClientInfo,
                                   UvmGpuInfo *pGpuInfo)
{
    return OPS->get_gpu_info(PID, gpuUuid, (const nvgpuClientInfo_t *)pGpuClientInfo, (nvgpuInfo_t *)pGpuInfo);
}

NV_STATUS nvUvmInterfaceQueryCaps(uvmGpuDeviceHandle device, UvmGpuCaps *caps)
{ return OPS->query_caps((nvgpuDeviceHandle_t)device, caps); }

NV_STATUS nvUvmInterfaceQueryCopyEnginesCaps(uvmGpuDeviceHandle device, UvmGpuCopyEnginesCaps *caps)
{ return OPS->query_ces_caps((nvgpuDeviceHandle_t)device, caps); }

NV_STATUS nvUvmInterfaceGetFbInfo(uvmGpuDeviceHandle device, UvmGpuFbInfo *fbInfo)
{ return OPS->get_fb_info((nvgpuDeviceHandle_t)device, fbInfo); }

NV_STATUS nvUvmInterfaceGetEccInfo(uvmGpuDeviceHandle device, UvmGpuEccInfo *eccInfo)
{ return OPS->get_ecc_info((nvgpuDeviceHandle_t)device, eccInfo); }

NV_STATUS nvUvmInterfaceGetNvlinkInfo(uvmGpuDeviceHandle device, UvmGpuNvlinkInfo *nvlinkInfo)
{ return OPS->get_nvlink_info((nvgpuDeviceHandle_t)device, nvlinkInfo); }

NV_STATUS nvUvmInterfaceGetP2PCaps(uvmGpuDeviceHandle device1, uvmGpuDeviceHandle device2,
                                   UvmGpuP2PCapsParams *p2pCapsParams)
{ return OPS->get_p2p_caps((nvgpuDeviceHandle_t)device1, (nvgpuDeviceHandle_t)device2, p2pCapsParams); }

NV_STATUS nvUvmInterfaceP2pObjectCreate(uvmGpuDeviceHandle device1, uvmGpuDeviceHandle device2, NvHandle *hP2pObject)
{ return OPS->p2p_object_create((nvgpuDeviceHandle_t)device1, (nvgpuDeviceHandle_t)device2, hP2pObject); }

void nvUvmInterfaceP2pObjectDestroy(uvmGpuSessionHandle session, NvHandle hP2pObject)
{ OPS->p2p_object_destroy((nvgpuSessionHandle_t)session, hP2pObject); }

NV_STATUS nvUvmInterfaceServiceDeviceInterruptsRM(uvmGpuDeviceHandle device)
{ return OPS->service_device_interrupts_rm((nvgpuDeviceHandle_t)device); }

void nvUvmInterfaceReportFatalError(NV_STATUS error) { OPS->report_fatal_error(error); }

// --- address spaces and memory -----------------------------------------------------------------------------------------
NV_STATUS nvUvmInterfaceAddressSpaceCreate(uvmGpuDeviceHandle device, unsigned long long vaBase, unsigned long long vaSize,
                                           NvBool enableAts, uvmGpuAddressSpaceHandle *vaSpace,
                                           UvmGpuAddressSpaceInfo *vaSpaceInfo)
{
    return OPS->address_space_create((nvgpuDeviceHandle_t)device, vaBase, vaSize, enableAts,
                                     (nvgpuAddressSpaceHandle_t *)vaSpace, vaSpaceInfo);
}

NV_STATUS nvUvmInterfaceDupAddressSpace(uvmGpuDeviceHandle device, NvHandle hUserClient, NvHandle hUserVASpace,
                                        uvmGpuAddressSpaceHandle *vaSpace, UvmGpuAddressSpaceInfo *vaSpaceInfo)
{
    return OPS->dup_address_space(PID, (nvgpuDeviceHandle_t)device, hUserClient, hUserVASpace,
                                  (nvgpuAddressSpaceHandle_t *)vaSpace, vaSpaceInfo);
}

void nvUvmInterfaceAddressSpaceDestroy(uvmGpuAddressSpaceHandle vaSpace)
{ (void)OPS->address_space_destroy((nvgpuAddressSpaceHandle_t)vaSpace); }

NV_STATUS nvUvmInterfaceMemoryAllocFB(uvmGpuAddressSpaceHandle vaSpace, NvLength length, UvmGpuPointer *gpuPointer,
                                      UvmGpuAllocInfo *allocInfo)
{ return OPS->memory_alloc_fb((nvgpuAddressSpaceHandle_t)vaSpace, length, gpuPointer, allocInfo); }

NV_STATUS nvUvmInterfaceMemoryAllocSys(uvmGpuAddressSpaceHandle vaSpace, NvLength length, UvmGpuPointer *gpuPointer,
                                       UvmGpuAllocInfo *allocInfo)
{ return OPS->memory_alloc_sys((nvgpuAddressSpaceHandle_t)vaSpace, length, gpuPointer, allocInfo); }

void nvUvmInterfaceMemoryFree(uvmGpuAddressSpaceHandle vaSpace, UvmGpuPointer gpuPointer)
{ (void)OPS->memory_free((nvgpuAddressSpaceHandle_t)vaSpace, gpuPointer); }

NV_STATUS nvUvmInterfaceMemoryCpuMap(uvmGpuAddressSpaceHandle vaSpace, UvmGpuPointer gpuPointer, NvLength length,
                                     void **cpuPtr, NvU64 pageSize)
{ return OPS->memory_cpu_map((nvgpuAddressSpaceHandle_t)vaSpace, gpuPointer, length, cpuPtr, (NvU32)pageSize); }

void nvUvmInterfaceMemoryCpuUnMap(uvmGpuAddressSpaceHandle vaSpace, void *cpuPtr)
{ (void)OPS->memory_cpu_ummap((nvgpuAddressSpaceHandle_t)vaSpace, cpuPtr); }

NV_STATUS nvUvmInterfaceDupAllocation(uvmGpuAddressSpaceHandle srcVaSpace, NvU64 srcAddress,
                                      uvmGpuAddressSpaceHandle dstVaSpace, NvU64 dstVaAlignment, NvU64 *dstAddress)
{
    return OPS->dup_allocation((nvgpuAddressSpaceHandle_t)srcVaSpace, srcAddress, (nvgpuAddressSpaceHandle_t)dstVaSpace,
                               dstVaAlignment, dstAddress);
}

NV_STATUS nvUvmInterfaceDupMemory(uvmGpuDeviceHandle device, NvHandle hClient, NvHandle hPhysMemory,
                                  NvHandle *hDupMemory, UvmGpuMemoryInfo *pGpuMemoryInfo)
{ return OPS->dup_memory(PID, (nvgpuDeviceHandle_t)device, hClient, hPhysMemory, hDupMemory, pGpuMemoryInfo); }

NV_STATUS nvUvmInterfaceFreeDupedHandle(uvmGpuDeviceHandle device, NvHandle hPhysHandle)
{ return OPS->free_duped_handle((nvgpuDeviceHandle_t)device, hPhysHandle); }

NV_STATUS nvUvmInterfaceSetPageDirectory(uvmGpuAddressSpaceHandle vaSpace, NvU64 physAddress, unsigned numEntries,
                                         NvBool bVidMemAperture, NvU32 pasid, NvU64 *dmaAddress)
{
    return OPS->set_page_directory((nvgpuAddressSpaceHandle_t)vaSpace, physAddress, numEntries, bVidMemAperture, pasid,
                                   dmaAddress);
}

NV_STATUS nvUvmInterfaceUnsetPageDirectory(uvmGpuAddressSpaceHandle vaSpace)
{ return OPS->unset_page_directory((nvgpuAddressSpaceHandle_t)vaSpace); }

NV_STATUS nvUvmInterfaceGetExternalAllocPtes(uvmGpuAddressSpaceHandle vaSpace, NvHandle hMemory, NvU64 offset,
                                             NvU64 size, UvmGpuExternalMappingInfo *gpuExternalMappingInfo)
{
    return OPS->get_external_alloc_ptes((nvgpuAddressSpaceHandle_t)vaSpace, hMemory, offset, size,
                                        gpuExternalMappingInfo);
}

NV_STATUS nvUvmInterfaceGetExternalAllocPhysAddrs(uvmGpuAddressSpaceHandle vaSpace, NvHandle hMemory, NvU64 offset,
                                                  NvU64 size, UvmGpuExternalPhysAddrInfo *gpuExternalPhysAddrsInfo)
{
    return OPS->get_external_alloc_phys_addrs((nvgpuAddressSpaceHandle_t)vaSpace, hMemory, offset, size,
                                              gpuExternalPhysAddrsInfo);
}

// --- PMA -----------------------------------------------------------------------------------------------------------------
NV_STATUS nvUvmInterfaceGetPmaObject(uvmGpuDeviceHandle device, void **pPma, const UvmPmaStatistics **pPmaPubStats)
{ return OPS->get_pma_object((nvgpuDeviceHandle_t)device, pPma, (const nvgpuPmaStatistics_t *)pPmaPubStats); }

NV_STATUS nvUvmInterfacePmaRegisterEvictionCallbacks(void *pPma, uvmPmaEvictPagesCallback evictPages,
                                                     uvmPmaEvictRangeCallback evictRange, void *callbackData)
{
    return OPS->pma_register_callbacks(pPma, (nvPmaEvictPagesCallback)evictPages, (nvPmaEvictRangeCallback)evictRange,
                                       callbackData);
}

void nvUvmInterfacePmaUnregisterEvictionCallbacks(void *pPma) { OPS->pma_unregister_callbacks(pPma); }

NV_STATUS nvUvmInterfacePmaAllocPages(void *pPma, NvLength pageCount, NvU64 pageSize,
                                      UvmPmaAllocationOptions *pPmaAllocOptions, NvU64 *pPages)
{ return OPS->pma_alloc_pages(pPma, pageCount, (NvU32)pageSize, pPmaAllocOptions, pPages); }

NV_STATUS nvUvmInterfacePmaPinPages(void *pPma, NvU64 *pPages, NvLength pageCount, NvU64 pageSize, NvU32 flags)
{ return OPS->pma_pin_pages(pPma, pPages, pageCount, (NvU32)pageSize, flags); }

void nvUvmInterfacePmaFreePages(void *pPma, NvU64 *pPages, NvLength pageCount, NvU64 pageSize, NvU32 flags)
{ (void)OPS->pma_free_pages(pPma, pPages, pageCount, (NvU32)pageSize, flags); }

// --- TSGs and channels ---------------------------------------------------------------------------------------------------
NV_STATUS nvUvmInterfaceTsgAllocate(uvmGpuAddressSpaceHandle vaSpace, const UvmGpuTsgAllocParams *allocParams,
                                    uvmGpuTsgHandle *tsg)
{ return OPS->tsg_allocate((nvgpuAddressSpaceHandle_t)vaSpace, allocParams, (nvgpuTsgHandle_t *)tsg); }

void nvUvmInterfaceTsgDestroy(uvmGpuTsgHandle tsg) { (void)OPS->tsg_destroy((nvgpuTsgHandle_t)tsg); }

NV_STATUS nvUvmInterfaceChannelAllocate(const uvmGpuTsgHandle tsg, const UvmGpuChannelAllocParams *allocParams,
                                        uvmGpuChannelHandle *channel, UvmGpuChannelInfo *channelInfo)
{
    return OPS->channel_allocate((const nvgpuTsgHandle_t)tsg, allocParams, (nvgpuChannelHandle_t *)channel,
                                 channelInfo);
}

void nvUvmInterfaceChannelDestroy(uvmGpuChannelHandle channel) { (void)OPS->channel_destroy((nvgpuChannelHandle_t)channel); }

NV_STATUS nvUvmInterfaceRetainChannel(uvmGpuAddressSpaceHandle vaSpace, NvHandle hClient, NvHandle hChannel,
                                      void **retainedChannel, UvmGpuChannelInstanceInfo *channelInstanceInfo)
{
    return OPS->retain_channel(PID, (nvgpuAddressSpaceHandle_t)vaSpace, hClient, hChannel, retainedChannel,
                               channelInstanceInfo);
}

NV_STATUS nvUvmInterfaceBindChannelResources(void *retainedChannel,
                                             UvmGpuChannelResourceBindParams *channelResourceBindParams)
{ return OPS->bind_channel_resources(retainedChannel, channelResourceBindParams); }

void nvUvmInterfaceReleaseChannel(void *retainedChannel) { OPS->release_channel(retainedChannel); }
void nvUvmInterfaceStopChannel(void *retainedChannel, NvBool bImmediate) { OPS->stop_channel(retainedChannel, bImmediate); }

NV_STATUS nvUvmInterfaceGetChannelResourcePtes(uvmGpuAddressSpaceHandle vaSpace, NvP64 resourceDescriptor, NvU64 offset,
                                               NvU64 size, UvmGpuExternalMappingInfo *externalMappingInfo)
{
    return OPS->get_channel_resource_ptes((nvgpuAddressSpaceHandle_t)vaSpace, resourceDescriptor, offset, size,
                                          externalMappingInfo);
}

// --- faults and access counters ------------------------------------------------------------------------------------------
NV_STATUS nvUvmInterfaceOwnPageFaultIntr(uvmGpuDeviceHandle device, NvBool bOwnInterrupts)
{ return OPS->own_page_fault_intr((nvgpuDeviceHandle_t)device, bOwnInterrupts); }

// Linux also preallocates the ISR stacks here; the RM on this platform runs on the caller's stack.
NV_STATUS nvUvmInterfaceInitFaultInfo(uvmGpuDeviceHandle device, UvmGpuFaultInfo *pFaultInfo)
{
    NV_STATUS st = OPS->init_fault_info((nvgpuDeviceHandle_t)device, pFaultInfo);
    if (st == NV_OK) {
        pFaultInfo->nonReplayable.isr_sp = NULL;
        pFaultInfo->nonReplayable.isr_bh_sp = NULL;
        pFaultInfo->replayable.cslCtx.nvidia_stack = NULL;
    }
    return st;
}

NV_STATUS nvUvmInterfaceDestroyFaultInfo(uvmGpuDeviceHandle device, UvmGpuFaultInfo *pFaultInfo)
{ return OPS->destroy_fault_info((nvgpuDeviceHandle_t)device, pFaultInfo); }

NV_STATUS nvUvmInterfaceHasPendingNonReplayableFaults(UvmGpuFaultInfo *pFaultInfo, NvBool *hasPendingFaults)
{ return OPS->has_pending_non_replayable_faults(pFaultInfo, hasPendingFaults); }

NV_STATUS nvUvmInterfaceGetNonReplayableFaults(UvmGpuFaultInfo *pFaultInfo, void *pFaultBuffer, NvU32 *numFaults)
{ return OPS->get_non_replayable_faults(pFaultInfo, pFaultBuffer, numFaults); }

NV_STATUS nvUvmInterfaceFlushReplayableFaultBuffer(UvmGpuFaultInfo *pFaultInfo, NvBool bCopyAndFlush)
{ return OPS->flush_replayable_fault_buffer(pFaultInfo, bCopyAndFlush); }

NV_STATUS nvUvmInterfaceTogglePrefetchFaults(UvmGpuFaultInfo *pFaultInfo, NvBool bEnable)
{ return OPS->toggle_prefetch_faults(pFaultInfo, bEnable); }

NV_STATUS nvUvmInterfaceReportNonReplayableFault(uvmGpuDeviceHandle device, const void *pFaultPacket)
{ return OPS->report_non_replayable_fault((nvgpuDeviceHandle_t)device, pFaultPacket); }

NV_STATUS nvUvmInterfaceInitAccessCntrInfo(uvmGpuDeviceHandle device, UvmGpuAccessCntrInfo *pAccessCntrInfo,
                                           NvU32 accessCntrIndex)
{ return OPS->init_access_cntr_info((nvgpuDeviceHandle_t)device, pAccessCntrInfo, accessCntrIndex); }

NV_STATUS nvUvmInterfaceDestroyAccessCntrInfo(uvmGpuDeviceHandle device, UvmGpuAccessCntrInfo *pAccessCntrInfo)
{ return OPS->destroy_access_cntr_info((nvgpuDeviceHandle_t)device, pAccessCntrInfo); }

NV_STATUS nvUvmInterfaceEnableAccessCntr(uvmGpuDeviceHandle device, UvmGpuAccessCntrInfo *pAccessCntrInfo,
                                         const UvmGpuAccessCntrConfig *pAccessCntrConfig)
{ return OPS->enable_access_cntr((nvgpuDeviceHandle_t)device, pAccessCntrInfo, pAccessCntrConfig); }

NV_STATUS nvUvmInterfaceDisableAccessCntr(uvmGpuDeviceHandle device, UvmGpuAccessCntrInfo *pAccessCntrInfo)
{ return OPS->disable_access_cntr((nvgpuDeviceHandle_t)device, pAccessCntrInfo); }

// --- events ----------------------------------------------------------------------------------------------------------------
static struct UvmEventsLinux *nvguvm_events;

static NV_STATUS nvguvm_isr_top_half(const NvProcessorUuid *uuid)
{
    struct UvmEventsLinux *ev = READ_ONCE(nvguvm_events);
    if (!ev || !ev->isrTopHalf) return NV_ERR_NO_INTR_PENDING;
    lkc_hardirq_enter();
    NV_STATUS st = ev->isrTopHalf(uuid);
    lkc_hardirq_exit();
    return st;
}

static NV_STATUS nvguvm_suspend(void)
{
    struct UvmEventsLinux *ev = READ_ONCE(nvguvm_events);
    return ev && ev->suspend ? ev->suspend() : NV_OK;
}

static NV_STATUS nvguvm_resume(void)
{
    struct UvmEventsLinux *ev = READ_ONCE(nvguvm_events);
    return ev && ev->resume ? ev->resume() : NV_OK;
}

static const struct NVRMUvmEvents nvguvm_rm_events = {
    .isrTopHalf = nvguvm_isr_top_half,
    .suspend = nvguvm_suspend,
    .resume = nvguvm_resume,
};

// drainP2P / resumeP2P are not routed: NVRM has no P2P (its nv_schedule_uvm_drain_p2p answers NV_ERR_NOT_SUPPORTED).
NV_STATUS nvUvmInterfaceRegisterUvmEvents(struct UvmEventsLinux *importedEvents)
{
    if (!importedEvents) return NV_ERR_INVALID_ARGUMENT;
    if (READ_ONCE(nvguvm_events)) return NV_ERR_IN_USE;
    WRITE_ONCE(nvguvm_events, importedEvents);
    NV_STATUS st = OPS->register_events(&nvguvm_rm_events);
    if (st != NV_OK) WRITE_ONCE(nvguvm_events, NULL);
    return st;
}

// NVRM's deregister_events returns once no event call runs and none will start.
void nvUvmInterfaceDeRegisterUvmEvents(void)
{
    OPS->deregister_events();
    WRITE_ONCE(nvguvm_events, NULL);
}

// --- the access-bits buffer (table version 3): nvidia-uvm allocates it when it adds an Ada-or-later GPU ----------------
NV_STATUS nvUvmInterfaceAccessBitsBufAlloc(uvmGpuDeviceHandle device, UvmGpuAccessBitsBufferAlloc *p)
{ return OPS->access_bits_buffer_alloc((nvgpuDeviceHandle_t)device, p); }
NV_STATUS nvUvmInterfaceAccessBitsBufFree(uvmGpuDeviceHandle device, UvmGpuAccessBitsBufferAlloc *p)
{ return OPS->access_bits_buffer_free((nvgpuDeviceHandle_t)device, p); }
NV_STATUS nvUvmInterfaceAccessBitsDump(uvmGpuDeviceHandle device, UvmGpuAccessBitsBufferAlloc *p, UVM_ACCESS_BITS_DUMP_MODE m)
{ return OPS->access_bits_dump((nvgpuDeviceHandle_t)device, p, m); }

// --- not offered by NVRM -------------------------------------------------------------------------------------------------

NV_STATUS nvUvmInterfacePagingChannelAllocate(uvmGpuDeviceHandle device, const UvmGpuPagingChannelAllocParams *allocParams,
                                              UvmGpuPagingChannelHandle *channel, UvmGpuPagingChannelInfo *channelInfo)
{ return NV_ERR_NOT_SUPPORTED; }
void nvUvmInterfacePagingChannelDestroy(UvmGpuPagingChannelHandle channel) { }
NV_STATUS nvUvmInterfacePagingChannelsMap(uvmGpuAddressSpaceHandle srcVaSpace, UvmGpuPointer srcAddress,
                                          uvmGpuDeviceHandle device, NvU64 *dstAddress)
{ return NV_ERR_NOT_SUPPORTED; }
void nvUvmInterfacePagingChannelsUnmap(uvmGpuAddressSpaceHandle srcVaSpace, UvmGpuPointer srcAddress,
                                       uvmGpuDeviceHandle device) { }
NV_STATUS nvUvmInterfacePagingChannelPushStream(UvmGpuPagingChannelHandle channel, char *methodStream,
                                                NvU32 methodStreamSize)
{ return NV_ERR_NOT_SUPPORTED; }

NV_STATUS nvUvmInterfaceCslInitContext(UvmCslContext *ctx, uvmGpuChannelHandle channel) { return NV_ERR_NOT_SUPPORTED; }
void nvUvmInterfaceDeinitCslContext(UvmCslContext *ctx) { }
NV_STATUS nvUvmInterfaceCslRotateKey(UvmCslContext *contextList[], NvU32 contextListCount) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS nvUvmInterfaceCslRotateIv(UvmCslContext *ctx, UvmCslOperation operation) { return NV_ERR_NOT_SUPPORTED; }
NV_STATUS nvUvmInterfaceCslEncrypt(UvmCslContext *ctx, NvU32 bufferSize, NvU8 const *inputBuffer, UvmCslIv *encryptIv,
                                   NvU8 *outputBuffer, NvU8 *authTagBuffer)
{ return NV_ERR_NOT_SUPPORTED; }
NV_STATUS nvUvmInterfaceCslDecrypt(UvmCslContext *ctx, NvU32 bufferSize, NvU8 const *inputBuffer, UvmCslIv const *decryptIv,
                                   NvU32 keyRotationId, NvU8 *outputBuffer, NvU8 const *addAuthData,
                                   NvU32 addAuthDataSize, NvU8 const *authTagBuffer)
{ return NV_ERR_NOT_SUPPORTED; }
NV_STATUS nvUvmInterfaceCslSign(UvmCslContext *ctx, NvU32 bufferSize, NvU8 const *inputBuffer, NvU8 *authTagBuffer)
{ return NV_ERR_NOT_SUPPORTED; }
NV_STATUS nvUvmInterfaceCslQueryMessagePool(UvmCslContext *ctx, UvmCslOperation operation, NvU64 *messageNum)
{ return NV_ERR_NOT_SUPPORTED; }
NV_STATUS nvUvmInterfaceCslIncrementIv(UvmCslContext *ctx, UvmCslOperation operation, NvU64 increment, UvmCslIv *iv)
{ return NV_ERR_NOT_SUPPORTED; }
NV_STATUS nvUvmInterfaceCslLogEncryption(UvmCslContext *ctx, UvmCslOperation operation, NvU32 bufferSize)
{ return NV_ERR_NOT_SUPPORTED; }
