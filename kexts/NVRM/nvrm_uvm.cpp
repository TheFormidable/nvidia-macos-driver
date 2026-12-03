/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// The RM GPU operations for a separate UVM kext (nvrm_uvm_abi.h). Each entry calls NVIDIA's own rm_gpu_ops_<name>
// (arch/nvalloc/unix/src/rm-gpu-ops.c, linked from libnvkernel.a) with no stack, the way NVRM makes its other RM calls,
// inside the sleep gate. Nothing here keeps state: the UVM kext owns its sessions, devices and address spaces.

// Not nv-xnu.h: it stands in an empty UvmPmaGpuMemoryType_tag for nv.h's typedef of it, and this file needs the real
// enum of nv_uvm_types.h. That header comes first here, so nv.h's typedef finds the enum already defined.
#include <IOKit/IOLib.h>
#include <IOKit/IOReturn.h>

extern "C" {
#define NVRM 1
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wsign-conversion"
#pragma clang diagnostic ignored "-Wimplicit-int-conversion"
#pragma clang diagnostic ignored "-Wshorten-64-to-32"
#pragma clang diagnostic ignored "-Wc99-designator"
#include "nvtypes.h"
#include "nvstatus.h"
#include "nv_uvm_types.h"
#include "cpuopsys.h"
#include "nv.h"
#pragma clang diagnostic pop
#undef NVRM
// The sleep gate (NVRM.cpp); nv-xnu.h's NvXnuPmUse, restated because this file cannot include nv-xnu.h.
int  nv_xnu_pm_enter(void);
void nv_xnu_pm_exit(int counted);
}
struct NvXnuPmUse {
    int counted;
    NvXnuPmUse() : counted(nv_xnu_pm_enter()) {}
    ~NvXnuPmUse() { nv_xnu_pm_exit(counted); }
};

#include "nvrm_uvm_abi.h"

#define NVRM_UVM_SP_FIRST(...)   (nvidia_stack_t *, __VA_ARGS__)
#define NVRM_UVM_NULL_FIRST(...) (NULL, __VA_ARGS__)

extern "C" {
NV_STATUS NV_API_CALL rm_uvm_client_owned_by(nvidia_stack_t *, NvHandle, NvU32);   // patches/621-uvm-client-owner.patch
#define NVRM_UVM_OP(name, ret, params, args)      ret NV_API_CALL rm_gpu_ops_##name NVRM_UVM_SP_FIRST params;
#define NVRM_UVM_USER_OP(name, ret, params, args) ret NV_API_CALL rm_gpu_ops_##name NVRM_UVM_SP_FIRST params;
#include "nvrm_uvm_ops_list.h"
#undef NVRM_UVM_OP
#undef NVRM_UVM_USER_OP
}

// The user's client handle in each operation that names one (NVRM_UVM_USER_OP in nvrm_uvm_ops_list.h).
static NvHandle nvrm_uvm_client_of_get_gpu_info(const NvProcessorUuid *, const nvgpuClientInfo_t *c, nvgpuInfo_t *)
{ return c ? c->hClient : 0; }
static NvHandle nvrm_uvm_client_of_dup_address_space(nvgpuDeviceHandle_t, NvHandle h, NvHandle, nvgpuAddressSpaceHandle_t *,
                                                     nvgpuAddressSpaceInfo_t)
{ return h; }
static NvHandle nvrm_uvm_client_of_dup_memory(nvgpuDeviceHandle_t, NvHandle h, NvHandle, NvHandle *, nvgpuMemoryInfo_t)
{ return h; }
static NvHandle nvrm_uvm_client_of_retain_channel(nvgpuAddressSpaceHandle_t, NvHandle h, NvHandle, void **,
                                                  nvgpuChannelInstanceInfo_t)
{ return h; }

static NV_STATUS nvrm_uvm_client_owned_by(NvU32 pid, NvHandle hClient)
{
    if (!hClient) return NV_ERR_INVALID_CLIENT;
    NvXnuPmUse pmUse;
    return rm_uvm_client_owned_by(NULL, hClient, pid);
}

#define NVRM_UVM_OP(name, ret, params, args)                                                                            \
    static ret nvrm_uvm_##name params                                                                                  \
    {                                                                                                                  \
        NvXnuPmUse pmUse;                                                                                              \
        return rm_gpu_ops_##name NVRM_UVM_NULL_FIRST args;                                                             \
    }
#define NVRM_UVM_USER_OP(name, ret, params, args)                                                                       \
    static ret nvrm_uvm_##name NVRM_UVM_PID_FIRST params                                                               \
    {                                                                                                                  \
        NvXnuPmUse pmUse;                                                                                              \
        const NvHandle hClient = nvrm_uvm_client_of_##name args;                                                       \
        if (!hClient) return NV_ERR_INVALID_CLIENT;                                                                    \
        const NV_STATUS owned = rm_uvm_client_owned_by(NULL, hClient, pid);                                            \
        if (owned != NV_OK) return owned;                                                                              \
        return rm_gpu_ops_##name NVRM_UVM_NULL_FIRST args;                                                             \
    }
#include "nvrm_uvm_ops_list.h"
#undef NVRM_UVM_OP
#undef NVRM_UVM_USER_OP

// callPlatformFunction(NVRM_UVM_FN_OPS): fills the table. Touches no hardware, so it is answered outside the sleep gate.
extern "C" IOReturn nvrm_uvm_ops(struct NVRMUvmOps *t)
{
    if (!t || t->version != NVRM_UVM_ABI_VERSION || t->size != sizeof(*t)) return kIOReturnBadArgument;
    static const char rm[] = NVRM_UVM_RM_VERSION;
    static_assert(sizeof(rm) <= sizeof(t->rmVersion), "rmVersion is too short");
    for (unsigned i = 0; i < sizeof(t->rmVersion); i++) t->rmVersion[i] = i < sizeof(rm) ? rm[i] : 0;
    const unsigned int sizes[NVRM_UVM_SZ_COUNT] = NVRM_UVM_TYPE_SIZES;
    for (unsigned i = 0; i < NVRM_UVM_SZ_COUNT; i++) t->typeSizes[i] = sizes[i];
    t->client_owned_by = nvrm_uvm_client_owned_by;
#define NVRM_UVM_OP(name, ret, params, args)      t->name = nvrm_uvm_##name;
#define NVRM_UVM_USER_OP(name, ret, params, args) t->name = nvrm_uvm_##name;
#include "nvrm_uvm_ops_list.h"
#undef NVRM_UVM_OP
#undef NVRM_UVM_USER_OP
    return kIOReturnSuccess;
}
