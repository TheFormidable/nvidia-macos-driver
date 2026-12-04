/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// The RM GPU operations for a separate UVM kext (nvrm_uvm_abi.h). Each entry calls NVIDIA's own rm_gpu_ops_<name>
// (arch/nvalloc/unix/src/rm-gpu-ops.c, linked from libnvkernel.a) with no stack, the way NVRM makes its other RM calls,
// inside the sleep gate (an NVRM_UVM_ISR_OP without it). The UVM kext owns its sessions, devices and address spaces.
// Version 2 also keeps what Linux's nvidia.ko keeps for nvidia-uvm.ko: the GPUs it holds for it (register_gpu) and its
// events, which NVRM.cpp's interrupt thread and power paths call through nvrm_uvm_interrupt, nvrm_uvm_suspend and
// nvrm_uvm_resume. With no UVM kext registered each of those is one atomic load and nothing else.

// Not nv-xnu.h: it stands in an empty UvmPmaGpuMemoryType_tag for nv.h's typedef of it, and this file needs the real
// enum of nv_uvm_types.h. That header comes first here, so nv.h's typedef finds the enum already defined.
#include <IOKit/IOLib.h>
#include <IOKit/IOReturn.h>
#include <IOKit/IOLocks.h>
#include <kern/thread_call.h>
#include <pexpert/pexpert.h>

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
#include "nvrm_uvm_fn.h"

extern "C" {
int nvrm_dma_mode_of(const nv_state_t *nv);   // nvrm_dma.h (it needs IOPCIDevice, which this file does not)
unsigned nv_xnu_dma_bits_now(void);           // os-xnu2.cpp
}

#define NVRM_UVM_SP_FIRST(...)   (nvidia_stack_t *, __VA_ARGS__)
#define NVRM_UVM_NULL_FIRST(...) (NULL, __VA_ARGS__)

extern "C" {
NV_STATUS NV_API_CALL rm_uvm_client_owned_by(nvidia_stack_t *, NvHandle, NvU32);   // patches/621-uvm-client-owner.patch
#define NVRM_UVM_OP(name, ret, params, args)      ret NV_API_CALL rm_gpu_ops_##name NVRM_UVM_SP_FIRST params;
#define NVRM_UVM_ISR_OP(name, ret, params, args)  ret NV_API_CALL rm_gpu_ops_##name NVRM_UVM_SP_FIRST params;
#define NVRM_UVM_USER_OP(name, ret, params, args) ret NV_API_CALL rm_gpu_ops_##name NVRM_UVM_SP_FIRST params;
#include "nvrm_uvm_ops_list.h"
#undef NVRM_UVM_OP
#undef NVRM_UVM_ISR_OP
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
// Called by UVM with interrupts off (nvrm_uvm_ops_list.h): no sleep gate. UVM stops calling it before NVRM suspends
// (nvrm_uvm_suspend runs its suspend event first) and starts again only after its resume event.
#define NVRM_UVM_ISR_OP(name, ret, params, args)                                                                        \
    static ret nvrm_uvm_##name params                                                                                  \
    {                                                                                                                  \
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
#undef NVRM_UVM_ISR_OP
#undef NVRM_UVM_USER_OP

// ---- the GPUs, as Linux's nvidia.ko keeps them for nvidia-uvm.ko ----------------------------------------------------
// Each NVRM that answers NVRM_UVM_FN_OPS adds its GPU; its stop removes it (nvrm_uvm_gpu_stop) after IOKit has
// terminated the UVM kext above it. held: register_gpu's count (the RM's external kernel client count, as Linux's
// nvidia_dev_get_uuid takes it). The unlocked bottom half is Linux's bottom_half_q item (nvidia_isr_bh_unlocked).
#define NVRM_UVM_MAX_GPUS 4
struct NvrmUvmGpu {
    nv_state_t   *nv;
    unsigned      held;
    thread_call_t bh;          // rm_isr_bh_unlocked, asked for by nvrm_uvm_interrupt's fault count
    IOLock       *bhLock;      // serializes the runs, as Linux's isr_bh_unlocked_mutex
    volatile SInt32 bhBusy;    // queued or running; nvrm_uvm_gpu_stop waits for 0
    volatile SInt32 stopping;
};
static NvrmUvmGpu gUvmGpus[NVRM_UVM_MAX_GPUS];
static IOLock *gUvmLock;       // gUvmGpus and the events registration
static volatile SInt64 gUvmBhRuns, gUvmIsrCalls, gUvmIsrHandled;

static bool nvrm_uvm_lock_init(void)
{
    if (gUvmLock) return true;
    IOLock *l = IOLockAlloc();
    if (!l) return false;
    if (!OSCompareAndSwapPtr(NULL, l, (void * volatile *)&gUvmLock)) IOLockFree(l);
    return true;
}

static void nvrm_uvm_bh(thread_call_param_t p0, thread_call_param_t)
{
    NvrmUvmGpu *g = (NvrmUvmGpu *)p0;
    IOLockLock(g->bhLock);
    if (!g->stopping) {
        NvXnuPmUse pmUse;
        rm_isr_bh_unlocked(NULL, g->nv);
        OSIncrementAtomic64(&gUvmBhRuns);
    }
    IOLockUnlock(g->bhLock);
    OSDecrementAtomic(&g->bhBusy);
}

// The GPU whose RM matches nv, or NULL. Caller holds gUvmLock.
static NvrmUvmGpu *nvrm_uvm_gpu_of(const nv_state_t *nv)
{
    for (unsigned i = 0; i < NVRM_UVM_MAX_GPUS; i++) if (gUvmGpus[i].nv == nv) return &gUvmGpus[i];
    return NULL;
}

static bool nvrm_uvm_gpu_add(nv_state_t *nv)
{
    if (!nvrm_uvm_lock_init()) return false;
    IOLockLock(gUvmLock);
    NvrmUvmGpu *g = nvrm_uvm_gpu_of(nv);
    if (!g) {
        for (unsigned i = 0; i < NVRM_UVM_MAX_GPUS && !g; i++) if (!gUvmGpus[i].nv) g = &gUvmGpus[i];
        if (g) {
            g->bhLock = IOLockAlloc();
            g->bh = g->bhLock ? thread_call_allocate(nvrm_uvm_bh, g) : NULL;
            if (!g->bh) { if (g->bhLock) IOLockFree(g->bhLock); g->bhLock = NULL; g = NULL; }
            else { g->held = 0; g->bhBusy = 0; g->stopping = 0; g->nv = nv; }
        }
    }
    IOLockUnlock(gUvmLock);
    return g != NULL;
}

extern "C" void nvrm_uvm_gpu_stop(nv_state_t *nv)
{
    if (!gUvmLock) return;
    IOLockLock(gUvmLock);
    NvrmUvmGpu *g = nvrm_uvm_gpu_of(nv);
    if (g) g->nv = NULL;   // no new register_gpu or interrupt finds it
    IOLockUnlock(gUvmLock);
    if (!g) return;
    OSCompareAndSwap(0, 1, &g->stopping);
    if (thread_call_cancel(g->bh)) OSDecrementAtomic(&g->bhBusy);   // was queued, will not run
    for (unsigned ms = 0; OSAddAtomic(0, &g->bhBusy) > 0; ms++) {   // a run in progress (thread_call_cancel_wait is not exported)
        if (ms == 5000) IOLog("NVRM-xnu: UVM: unlocked bottom half still running after 5 s at stop\n");
        IOSleep(1);
    }
    if (g->held) IOLog("NVRM-xnu: UVM: GPU stops with %u UVM registration(s) left\n", g->held);
    thread_call_free(g->bh);
    IOLockFree(g->bhLock);
    IOLockLock(gUvmLock);
    g->bh = NULL; g->bhLock = NULL; g->held = 0;
    IOLockUnlock(gUvmLock);
}

static nv_state_t *nvrm_uvm_find_uuid(const NvProcessorUuid *uuid, NvrmUvmGpu **out)
{
    for (unsigned i = 0; i < NVRM_UVM_MAX_GPUS; i++) {
        nv_state_t *nv = gUvmGpus[i].nv;
        if (!nv) continue;
        const NvU8 *u = rm_get_gpu_uuid_raw(NULL, nv);
        if (u && memcmp(u, uuid->uuid, sizeof(uuid->uuid)) == 0) { *out = &gUvmGpus[i]; return nv; }
    }
    return NULL;
}

static NV_STATUS nvrm_uvm_register_gpu(const NvProcessorUuid *uuid, struct NVRMUvmGpuPlatform *out)
{
    if (!uuid || !out || !gUvmLock) return NV_ERR_INVALID_ARGUMENT;
    NvXnuPmUse pmUse;
    IOLockLock(gUvmLock);
    NvrmUvmGpu *g = NULL;
    nv_state_t *nv = nvrm_uvm_find_uuid(uuid, &g);
    NV_STATUS st = NV_OK;
    uint32_t rtd3 = 0;
    if (!nv) st = NV_ERR_GPU_UUID_NOT_FOUND;
    else if (nvrm_dma_mode_of(nv) != 0) st = NV_ERR_NOT_SUPPORTED;   // the UVM kext maps sysmem untranslated only
    else if (PE_parse_boot_argn("nvrtd3", &rtd3, sizeof rtd3) && rtd3 == 1) st = NV_ERR_NOT_SUPPORTED;
    else st = rm_set_external_kernel_client_count(NULL, nv, NV_TRUE);
    if (st == NV_OK) {
        g->held++;
        const unsigned bits = nv_xnu_dma_bits_now();
        out->dmaStart = 0;   // x86: the GPU's sysmem window starts at bus address 0 (Linux nv_get_dma_start_address)
        out->dmaLimit = bits >= 64 ? ~0ULL : (1ULL << bits) - 1;
        out->dmaMode = 0;
        out->reserved = 0;
    }
    IOLockUnlock(gUvmLock);
    IOLog("NVRM-xnu: UVM: register_gpu -> 0x%x\n", (unsigned)st);
    return st;
}

static void nvrm_uvm_unregister_gpu(const NvProcessorUuid *uuid)
{
    if (!uuid || !gUvmLock) return;
    NvXnuPmUse pmUse;
    IOLockLock(gUvmLock);
    NvrmUvmGpu *g = NULL;
    nv_state_t *nv = nvrm_uvm_find_uuid(uuid, &g);
    if (nv && g->held) {
        g->held--;
        (void)rm_set_external_kernel_client_count(NULL, nv, NV_FALSE);
    } else IOLog("NVRM-xnu: UVM: unregister_gpu of a GPU not registered\n");
    IOLockUnlock(gUvmLock);
}

// ---- events -----------------------------------------------------------------------------------------------------------
// gEvents is read once per call by whoever calls an event, inside gEvInFlight; deregister_events clears it and waits
// for gEvInFlight to reach 0 (Linux waits for a context switch on every CPU instead).
static const struct NVRMUvmEvents *volatile gEvents;
static struct NVRMUvmEvents gEventsCopy;
static volatile SInt32 gEvInFlight;

static NV_STATUS nvrm_uvm_register_events(const struct NVRMUvmEvents *ev)
{
    if (!ev || !gUvmLock) return NV_ERR_INVALID_ARGUMENT;
    IOLockLock(gUvmLock);
    NV_STATUS st = NV_OK;
    if (gEvents) st = NV_ERR_IN_USE;
    else {
        gEventsCopy = *ev;
        __atomic_store_n(&gEvents, &gEventsCopy, __ATOMIC_RELEASE);   // interrupts may call it from here on
    }
    IOLockUnlock(gUvmLock);
    return st;
}

static void nvrm_uvm_deregister_events(void)
{
    if (!gUvmLock) return;
    IOLockLock(gUvmLock);
    __atomic_store_n(&gEvents, (const struct NVRMUvmEvents *)NULL, __ATOMIC_RELEASE);
    IOLockUnlock(gUvmLock);
    while (OSAddAtomic(0, &gEvInFlight) > 0) IOSleep(1);
}

static const struct NVRMUvmEvents *nvrm_uvm_events_enter(void)
{
    if (!__atomic_load_n(&gEvents, __ATOMIC_ACQUIRE)) return NULL;
    OSIncrementAtomic(&gEvInFlight);
    const struct NVRMUvmEvents *ev = __atomic_load_n(&gEvents, __ATOMIC_ACQUIRE);
    if (!ev) OSDecrementAtomic(&gEvInFlight);
    return ev;
}
static void nvrm_uvm_events_leave(void) { OSDecrementAtomic(&gEvInFlight); }

static void nvrm_uvm_top_half(const struct NVRMUvmEvents *ev, nv_state_t *nv)
{
    const NvU8 *uuid = nv_get_cached_uuid(nv);
    if (!uuid || !ev->isrTopHalf) return;
    OSIncrementAtomic64(&gUvmIsrCalls);
    if (ev->isrTopHalf((const NvProcessorUuid *)uuid) == NV_OK) OSIncrementAtomic64(&gUvmIsrHandled);
}

// NVRM's interrupt thread, before rm_isr, as Linux's nvidia_isr: the RM copies the MMU faults it services into its
// shadow buffers (rm_gpu_handle_mmu_faults), then UVM's top half runs. Answers the RM's count of faults it services
// itself: when rm_isr then asks for no bottom half, the caller hands a non-zero count to nvrm_uvm_bh_unlocked.
extern "C" unsigned int nvrm_uvm_interrupt(nv_state_t *nv)
{
    const struct NVRMUvmEvents *ev = nvrm_uvm_events_enter();
    if (!ev) return 0;
    NvU32 faults = 0;
    rm_gpu_handle_mmu_faults(NULL, nv, &faults);
    nvrm_uvm_top_half(ev, nv);
    nvrm_uvm_events_leave();
    return faults;
}

extern "C" void nvrm_uvm_bh_unlocked(nv_state_t *nv)
{
    if (!gUvmLock) return;
    IOLockLock(gUvmLock);
    NvrmUvmGpu *g = nvrm_uvm_gpu_of(nv);
    if (g && !g->stopping) {
        OSIncrementAtomic(&g->bhBusy);
        if (thread_call_enter(g->bh)) OSDecrementAtomic(&g->bhBusy);   // already queued: that run serves this one too
    }
    IOLockUnlock(gUvmLock);
}

// The RM asks for UVM's top half itself (Linux's nv_schedule_uvm_isr); replaces the weak stub of nv_xnu_stubs.cpp.
extern "C" void NV_API_CALL nv_schedule_uvm_isr(nv_state_t *nv)
{
    const struct NVRMUvmEvents *ev = nvrm_uvm_events_enter();
    if (!ev) return;
    nvrm_uvm_top_half(ev, nv);
    nvrm_uvm_events_leave();
}

// Linux's nv_uvm_suspend / nv_uvm_resume. Suspend runs while RM calls still work (before NVRM closes its sleep gate).
extern "C" void nvrm_uvm_suspend(void)
{
    const struct NVRMUvmEvents *ev = nvrm_uvm_events_enter();
    if (!ev) return;
    const NV_STATUS st = ev->suspend ? ev->suspend() : NV_OK;
    nvrm_uvm_events_leave();
    IOLog("NVRM-xnu: UVM: suspend -> 0x%x\n", (unsigned)st);
}

extern "C" void nvrm_uvm_resume(void)
{
    const struct NVRMUvmEvents *ev = nvrm_uvm_events_enter();
    if (!ev) return;
    const NV_STATUS st = ev->resume ? ev->resume() : NV_OK;
    nvrm_uvm_events_leave();
    IOLog("NVRM-xnu: UVM: resume -> 0x%x\n", (unsigned)st);
}

// callPlatformFunction(NVRM_UVM_FN_OPS) on the NVRM of GPU nv: fills the table. Touches no hardware, so it is answered
// outside the sleep gate.
extern "C" IOReturn nvrm_uvm_ops(struct NVRMUvmOps *t, nv_state_t *nv)
{
    if (!t || t->version != NVRM_UVM_ABI_VERSION || t->size != sizeof(*t)) return kIOReturnBadArgument;
    if (!nv || !nvrm_uvm_gpu_add(nv)) return kIOReturnNoMemory;
    static const char rm[] = NVRM_UVM_RM_VERSION;
    static_assert(sizeof(rm) <= sizeof(t->rmVersion), "rmVersion is too short");
    for (unsigned i = 0; i < sizeof(t->rmVersion); i++) t->rmVersion[i] = i < sizeof(rm) ? rm[i] : 0;
    const unsigned int sizes[NVRM_UVM_SZ_COUNT] = NVRM_UVM_TYPE_SIZES;
    for (unsigned i = 0; i < NVRM_UVM_SZ_COUNT; i++) t->typeSizes[i] = sizes[i];
    t->client_owned_by = nvrm_uvm_client_owned_by;
    t->register_gpu = nvrm_uvm_register_gpu;
    t->unregister_gpu = nvrm_uvm_unregister_gpu;
    t->register_events = nvrm_uvm_register_events;
    t->deregister_events = nvrm_uvm_deregister_events;
#define NVRM_UVM_OP(name, ret, params, args)      t->name = nvrm_uvm_##name;
#define NVRM_UVM_ISR_OP(name, ret, params, args)  t->name = nvrm_uvm_##name;
#define NVRM_UVM_USER_OP(name, ret, params, args) t->name = nvrm_uvm_##name;
#include "nvrm_uvm_ops_list.h"
#undef NVRM_UVM_OP
#undef NVRM_UVM_ISR_OP
#undef NVRM_UVM_USER_OP
    return kIOReturnSuccess;
}
