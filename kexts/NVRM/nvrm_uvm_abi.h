/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

#pragma once

// The RM GPU operations that a separate UVM kext (the /dev/nvidia-uvm of NVIDIA's Linux driver) needs. NVRM declares no
// OSBundleCompatibleVersion, so no kext links against it; like the other NVRM services this one is asked for with
// callPlatformFunction(NVRM_UVM_FN_OPS, false, struct NVRMUvmOps *, NULL, NULL, NULL), and NVRM fills the table.
//
// Each entry is rm_gpu_ops_<name> of NVIDIA's RM without the stack argument (nvrm_uvm_ops_list.h, generated from
// rm-gpu-ops.h). NVRM runs it inside its sleep gate (NvXnuPmUse), so a call waits for a standby to end instead of
// reaching a GPU that is not powered. An entry that names a user's RM client (NVRM_UVM_USER_OP) takes the asking
// process's pid first: NVRM answers NV_ERR_INSUFFICIENT_PERMISSIONS unless that client was allocated by that process.
// Upstream UVM leaves its rmCtrlFd unchecked (NVIDIA bug 1624521); here a process cannot name another one's objects.
//
// Not offered: replayable and non-replayable faults, access counters, confidential computing, NVLink and the SR-IOV
// paging channels (see OFFERED in tools/gen_nvrm_uvm_ops.py). They need interrupt routing that NVRM does not have; a
// UVM kext built on version 1 must leave those features off.
//
// The caller fills version and size; NVRM refuses any other version, a size that is not its own, and an RM other than
// the one it was built from (rmVersion). typeSizes lets the caller compare the RM structures it was compiled with
// against NVRM's, entry by entry: both must be built from the same open-gpu-kernel-modules tree.
//
// Lifetime: the table points into NVRM. A client attaches to NVRM as its provider (IOProviderClass NVRM), so IOKit
// terminates it before NVRM, and it must release every RM object it made before its stop returns.

// The table needs nvtypes.h, nvstatus.h and nv_uvm_types.h, and the nvgpu* names of the RM's nv.h. A kext that does not
// include nv.h (NVGUVM) gets those names here, as nv.h writes them.
#ifndef _NV_H_
typedef struct gpuSession                           *nvgpuSessionHandle_t;
typedef struct gpuDevice                            *nvgpuDeviceHandle_t;
typedef struct gpuAddressSpace                      *nvgpuAddressSpaceHandle_t;
typedef struct gpuTsg                               *nvgpuTsgHandle_t;
typedef struct UvmGpuTsgAllocParams_tag              nvgpuTsgAllocParams_t;
typedef struct gpuChannel                           *nvgpuChannelHandle_t;
typedef struct UvmGpuChannelInfo_tag                *nvgpuChannelInfo_t;
typedef struct UvmGpuChannelAllocParams_tag          nvgpuChannelAllocParams_t;
typedef struct UvmGpuCaps_tag                       *nvgpuCaps_t;
typedef struct UvmGpuCopyEnginesCaps_tag            *nvgpuCesCaps_t;
typedef struct UvmGpuAddressSpaceInfo_tag           *nvgpuAddressSpaceInfo_t;
typedef struct UvmGpuAllocInfo_tag                  *nvgpuAllocInfo_t;
typedef struct UvmGpuP2PCapsParams_tag              *nvgpuP2PCapsParams_t;
typedef struct UvmGpuFbInfo_tag                     *nvgpuFbInfo_t;
typedef struct UvmGpuEccInfo_tag                    *nvgpuEccInfo_t;
typedef struct UvmGpuInfo_tag                        nvgpuInfo_t;
typedef struct UvmGpuClientInfo_tag                  nvgpuClientInfo_t;
typedef struct UvmPmaAllocationOptions_tag          *nvgpuPmaAllocationOptions_t;
typedef struct UvmPmaStatistics_tag                 *nvgpuPmaStatistics_t;
typedef struct UvmGpuMemoryInfo_tag                 *nvgpuMemoryInfo_t;
typedef struct UvmGpuExternalMappingInfo_tag        *nvgpuExternalMappingInfo_t;
typedef struct UvmGpuExternalPhysAddrInfo_tag       *nvgpuExternalPhysAddrInfo_t;
typedef struct UvmGpuChannelInstanceInfo_tag        *nvgpuChannelInstanceInfo_t;
typedef struct UvmGpuChannelResourceBindParams_tag  *nvgpuChannelResourceBindParams_t;
#endif

#define NVRM_UVM_ABI_VERSION 1u
#ifndef NVRM_UVM_FN_OPS
#define NVRM_UVM_FN_OPS      "nvUvmOps"
#endif
#define NVRM_UVM_RM_VERSION  "620.70.06"

enum {
    NVRM_UVM_SZ_GPU_INFO, NVRM_UVM_SZ_CLIENT_INFO, NVRM_UVM_SZ_CAPS, NVRM_UVM_SZ_CES_CAPS, NVRM_UVM_SZ_FB_INFO,
    NVRM_UVM_SZ_ECC_INFO, NVRM_UVM_SZ_ADDRESS_SPACE_INFO, NVRM_UVM_SZ_ALLOC_INFO, NVRM_UVM_SZ_TSG_ALLOC_PARAMS,
    NVRM_UVM_SZ_CHANNEL_ALLOC_PARAMS, NVRM_UVM_SZ_CHANNEL_INFO, NVRM_UVM_SZ_MEMORY_INFO,
    NVRM_UVM_SZ_EXTERNAL_MAPPING_INFO, NVRM_UVM_SZ_EXTERNAL_PHYS_ADDR_INFO, NVRM_UVM_SZ_CHANNEL_INSTANCE_INFO,
    NVRM_UVM_SZ_CHANNEL_RESOURCE_BIND_PARAMS, NVRM_UVM_SZ_P2P_CAPS_PARAMS, NVRM_UVM_SZ_PMA_ALLOCATION_OPTIONS,
    NVRM_UVM_SZ_PMA_STATISTICS,
    NVRM_UVM_SZ_COUNT
};

// sizeof of each RM structure in the order above; the same macro fills NVRM's answer and the caller's own check.
#define NVRM_UVM_TYPE_SIZES {                                                                                          \
    sizeof(struct UvmGpuInfo_tag), sizeof(struct UvmGpuClientInfo_tag), sizeof(struct UvmGpuCaps_tag),               \
    sizeof(struct UvmGpuCopyEnginesCaps_tag), sizeof(struct UvmGpuFbInfo_tag), sizeof(struct UvmGpuEccInfo_tag),      \
    sizeof(struct UvmGpuAddressSpaceInfo_tag), sizeof(struct UvmGpuAllocInfo_tag),                                    \
    sizeof(struct UvmGpuTsgAllocParams_tag), sizeof(struct UvmGpuChannelAllocParams_tag),                             \
    sizeof(struct UvmGpuChannelInfo_tag), sizeof(struct UvmGpuMemoryInfo_tag),                                        \
    sizeof(struct UvmGpuExternalMappingInfo_tag), sizeof(struct UvmGpuExternalPhysAddrInfo_tag),                      \
    sizeof(struct UvmGpuChannelInstanceInfo_tag), sizeof(struct UvmGpuChannelResourceBindParams_tag),                 \
    sizeof(struct UvmGpuP2PCapsParams_tag), sizeof(struct UvmPmaAllocationOptions_tag),                               \
    sizeof(struct UvmPmaStatistics_tag) }

#define NVRM_UVM_PID_FIRST(...) (NvU32 pid, __VA_ARGS__)

struct NVRMUvmOps {
    unsigned int version;                       // in: NVRM_UVM_ABI_VERSION
    unsigned int size;                          // in: sizeof(struct NVRMUvmOps) as the caller was built
    char         rmVersion[16];                 // out: the RM NVRM was built from
    unsigned int typeSizes[NVRM_UVM_SZ_COUNT];  // out: NVRM_UVM_TYPE_SIZES as NVRM was built
    // out: does hClient name an RM client that the process pid allocated? NV_OK, NV_ERR_INVALID_CLIENT or
    // NV_ERR_INSUFFICIENT_PERMISSIONS.
    NV_STATUS (*client_owned_by)(NvU32 pid, NvHandle hClient);
#define NVRM_UVM_OP(name, ret, params, args)      ret (*name) params;
#define NVRM_UVM_USER_OP(name, ret, params, args) ret (*name) NVRM_UVM_PID_FIRST params;
#include "nvrm_uvm_ops_list.h"
#undef NVRM_UVM_OP
#undef NVRM_UVM_USER_OP
};
