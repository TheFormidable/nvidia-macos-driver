/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Written by tools/gen_nvrm_uvm_ops.py from NVIDIA's kernel-open/common/inc/rm-gpu-ops.h (MIT) of 620.70.06; do not edit.
 * NVRM_UVM_OP(name, return type, (parameters), (arguments)): the RM GPU operation rm_gpu_ops_<name> without its stack
 * argument. NVRM_UVM_USER_OP is the same for an operation that names a user's RM client; its table entry takes the
 * calling process's pid first (nvrm_uvm_abi.h). NVRM_UVM_ISR_OP is an operation UVM calls with interrupts off: its
 * entry does not take NVRM's sleep gate.
 * No include guard: the list is meant to be included once for each NVRM_UVM_OP definition.
 */


NVRM_UVM_OP(create_session, NV_STATUS, (nvgpuSessionHandle_t *a0), (a0))
NVRM_UVM_OP(destroy_session, NV_STATUS, (nvgpuSessionHandle_t a0), (a0))
NVRM_UVM_OP(device_create, NV_STATUS, (nvgpuSessionHandle_t a0, const nvgpuInfo_t *a1, const NvProcessorUuid *a2, nvgpuDeviceHandle_t *a3, NvBool a4), (a0, a1, a2, a3, a4))
NVRM_UVM_OP(device_destroy, NV_STATUS, (nvgpuDeviceHandle_t a0), (a0))
NVRM_UVM_OP(is_tdisp_enabled, NV_STATUS, (NvBool *a0), (a0))
NVRM_UVM_OP(address_space_create, NV_STATUS, (nvgpuDeviceHandle_t a0, unsigned long long a1, unsigned long long a2, NvBool a3, nvgpuAddressSpaceHandle_t *a4, nvgpuAddressSpaceInfo_t a5), (a0, a1, a2, a3, a4, a5))
NVRM_UVM_USER_OP(dup_address_space, NV_STATUS, (nvgpuDeviceHandle_t a0, NvHandle a1, NvHandle a2, nvgpuAddressSpaceHandle_t *a3, nvgpuAddressSpaceInfo_t a4), (a0, a1, a2, a3, a4))
NVRM_UVM_OP(address_space_destroy, NV_STATUS, (nvgpuAddressSpaceHandle_t a0), (a0))
NVRM_UVM_OP(memory_alloc_fb, NV_STATUS, (nvgpuAddressSpaceHandle_t a0, NvLength a1, NvU64 *a2, nvgpuAllocInfo_t a3), (a0, a1, a2, a3))
NVRM_UVM_OP(memory_alloc_sys, NV_STATUS, (nvgpuAddressSpaceHandle_t a0, NvLength a1, NvU64 *a2, nvgpuAllocInfo_t a3), (a0, a1, a2, a3))
NVRM_UVM_OP(memory_free, NV_STATUS, (nvgpuAddressSpaceHandle_t a0, NvU64 a1), (a0, a1))
NVRM_UVM_OP(memory_cpu_map, NV_STATUS, (nvgpuAddressSpaceHandle_t a0, NvU64 a1, NvLength a2, void **a3, NvU32 a4), (a0, a1, a2, a3, a4))
NVRM_UVM_OP(memory_cpu_ummap, NV_STATUS, (nvgpuAddressSpaceHandle_t a0, void*a1), (a0, a1))
NVRM_UVM_OP(pma_alloc_pages, NV_STATUS, (void *a0, NvLength a1, NvU32 a2, nvgpuPmaAllocationOptions_t a3, NvU64 *a4), (a0, a1, a2, a3, a4))
NVRM_UVM_OP(pma_free_pages, NV_STATUS, (void *a0, NvU64 *a1, NvLength a2, NvU32 a3, NvU32 a4), (a0, a1, a2, a3, a4))
NVRM_UVM_OP(pma_pin_pages, NV_STATUS, (void *a0, NvU64 *a1, NvLength a2, NvU32 a3, NvU32 a4), (a0, a1, a2, a3, a4))
NVRM_UVM_OP(get_pma_object, NV_STATUS, (nvgpuDeviceHandle_t a0, void **a1, const nvgpuPmaStatistics_t *a2), (a0, a1, a2))
NVRM_UVM_OP(get_p2p_caps, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuDeviceHandle_t a1, nvgpuP2PCapsParams_t a2), (a0, a1, a2))
NVRM_UVM_OP(tsg_allocate, NV_STATUS, (nvgpuAddressSpaceHandle_t a0, const nvgpuTsgAllocParams_t *a1, nvgpuTsgHandle_t *a2), (a0, a1, a2))
NVRM_UVM_OP(tsg_destroy, NV_STATUS, (nvgpuTsgHandle_t a0), (a0))
NVRM_UVM_OP(channel_allocate, NV_STATUS, (const nvgpuTsgHandle_t a0, const nvgpuChannelAllocParams_t *a1, nvgpuChannelHandle_t *a2, nvgpuChannelInfo_t a3), (a0, a1, a2, a3))
NVRM_UVM_OP(channel_destroy, NV_STATUS, (nvgpuChannelHandle_t a0), (a0))
NVRM_UVM_OP(query_caps, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuCaps_t a1), (a0, a1))
NVRM_UVM_OP(query_ces_caps, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuCesCaps_t a1), (a0, a1))
NVRM_UVM_USER_OP(get_gpu_info, NV_STATUS, (const NvProcessorUuid *a0, const nvgpuClientInfo_t *a1, nvgpuInfo_t *a2), (a0, a1, a2))
NVRM_UVM_OP(dup_allocation, NV_STATUS, (nvgpuAddressSpaceHandle_t a0, NvU64 a1, nvgpuAddressSpaceHandle_t a2, NvU64 a3, NvU64 *a4), (a0, a1, a2, a3, a4))
NVRM_UVM_USER_OP(dup_memory, NV_STATUS, (nvgpuDeviceHandle_t a0, NvHandle a1, NvHandle a2, NvHandle *a3, nvgpuMemoryInfo_t a4), (a0, a1, a2, a3, a4))
NVRM_UVM_OP(free_duped_handle, NV_STATUS, (nvgpuDeviceHandle_t a0, NvHandle a1), (a0, a1))
NVRM_UVM_OP(get_fb_info, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuFbInfo_t a1), (a0, a1))
NVRM_UVM_OP(get_ecc_info, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuEccInfo_t a1), (a0, a1))
NVRM_UVM_OP(set_page_directory, NV_STATUS, (nvgpuAddressSpaceHandle_t a0, NvU64 a1, unsigned a2, NvBool a3, NvU32 a4, NvU64 *a5), (a0, a1, a2, a3, a4, a5))
NVRM_UVM_OP(unset_page_directory, NV_STATUS, (nvgpuAddressSpaceHandle_t a0), (a0))
NVRM_UVM_OP(get_external_alloc_ptes, NV_STATUS, (nvgpuAddressSpaceHandle_t a0, NvHandle a1, NvU64 a2, NvU64 a3, nvgpuExternalMappingInfo_t a4), (a0, a1, a2, a3, a4))
NVRM_UVM_OP(get_external_alloc_phys_addrs, NV_STATUS, (nvgpuAddressSpaceHandle_t a0, NvHandle a1, NvU64 a2, NvU64 a3, nvgpuExternalPhysAddrInfo_t a4), (a0, a1, a2, a3, a4))
NVRM_UVM_USER_OP(retain_channel, NV_STATUS, (nvgpuAddressSpaceHandle_t a0, NvHandle a1, NvHandle a2, void **a3, nvgpuChannelInstanceInfo_t a4), (a0, a1, a2, a3, a4))
NVRM_UVM_OP(bind_channel_resources, NV_STATUS, (void *a0, nvgpuChannelResourceBindParams_t a1), (a0, a1))
NVRM_UVM_OP(release_channel, void, (void *a0), (a0))
NVRM_UVM_OP(stop_channel, void, (void *a0, NvBool a1), (a0, a1))
NVRM_UVM_OP(get_channel_resource_ptes, NV_STATUS, (nvgpuAddressSpaceHandle_t a0, NvP64 a1, NvU64 a2, NvU64 a3, nvgpuExternalMappingInfo_t a4), (a0, a1, a2, a3, a4))
NVRM_UVM_OP(pma_register_callbacks, NV_STATUS, (void *a0, nvPmaEvictPagesCallback a1, nvPmaEvictRangeCallback a2, void *a3), (a0, a1, a2, a3))
NVRM_UVM_OP(pma_unregister_callbacks, void, (void *a0), (a0))
NVRM_UVM_OP(service_device_interrupts_rm, NV_STATUS, (nvgpuDeviceHandle_t a0), (a0))
NVRM_UVM_OP(own_page_fault_intr, NV_STATUS, (nvgpuDeviceHandle_t a0, NvBool a1), (a0, a1))
NVRM_UVM_OP(init_fault_info, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuFaultInfo_t a1), (a0, a1))
NVRM_UVM_OP(destroy_fault_info, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuFaultInfo_t a1), (a0, a1))
NVRM_UVM_OP(get_non_replayable_faults, NV_STATUS, (nvgpuFaultInfo_t a0, void *a1, NvU32 *a2), (a0, a1, a2))
NVRM_UVM_OP(flush_replayable_fault_buffer, NV_STATUS, (nvgpuFaultInfo_t a0, NvBool a1), (a0, a1))
NVRM_UVM_OP(toggle_prefetch_faults, NV_STATUS, (nvgpuFaultInfo_t a0, NvBool a1), (a0, a1))
NVRM_UVM_ISR_OP(has_pending_non_replayable_faults, NV_STATUS, (nvgpuFaultInfo_t a0, NvBool *a1), (a0, a1))
NVRM_UVM_OP(init_access_cntr_info, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuAccessCntrInfo_t a1, NvU32 a2), (a0, a1, a2))
NVRM_UVM_OP(destroy_access_cntr_info, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuAccessCntrInfo_t a1), (a0, a1))
NVRM_UVM_OP(enable_access_cntr, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuAccessCntrInfo_t a1, const nvgpuAccessCntrConfig_t *a2), (a0, a1, a2))
NVRM_UVM_OP(disable_access_cntr, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuAccessCntrInfo_t a1), (a0, a1))
NVRM_UVM_OP(get_nvlink_info, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuNvlinkInfo_t a1), (a0, a1))
NVRM_UVM_OP(p2p_object_create, NV_STATUS, (nvgpuDeviceHandle_t a0, nvgpuDeviceHandle_t a1, NvHandle *a2), (a0, a1, a2))
NVRM_UVM_OP(p2p_object_destroy, void, (nvgpuSessionHandle_t a0, NvHandle a1), (a0, a1))
NVRM_UVM_OP(report_non_replayable_fault, NV_STATUS, (nvgpuDeviceHandle_t a0, const void *a1), (a0, a1))
NVRM_UVM_OP(report_fatal_error, void, (NV_STATUS a0), (a0))
