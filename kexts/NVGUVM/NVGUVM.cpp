/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// NVGUVM: NVIDIA's Unified Virtual Memory device (/dev/nvidia-uvm of the Linux driver) for the Linux CUDA driver run
// through a translation layer. It is a separate kext on NVRM: it attaches to NVRM as its provider and reaches the RM's
// GPU operations only through NVRM's versioned table (nvrm_uvm_abi.h), never by linking against NVRM.
//
// Version 1 routes the ioctls of the opening handshake, answered as NVIDIA's uvm.c answers them on a platform with no
// HMM, no ATS and no MMU notifiers: UVM_INITIALIZE, UVM_DEINITIALIZE, UVM_PAGEABLE_MEM_ACCESS and UVM_MM_INITIALIZE. A
// UVM VA space, GPU registration, channels and external mappings are not ported yet; their ioctls are refused like an
// ioctl the driver does not route (kIOReturnUnsupported, -EINVAL on Linux), so no caller is told that a GPU was
// registered or memory mapped when it was not. Nothing here touches the GPU: opening the device and the handshake make
// no RM call, so a process that never opens /dev/nvidia-uvm (Metal, Vulkan, OpenGL) gets no CUDA state at all.

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLocks.h>
#include <libkern/OSAtomic.h>
#include <sys/proc.h>

// The RM's interface types only; NVGUVM does not include the RM's nv.h (nvrm_uvm_abi.h names its typedefs).
extern "C" {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wsign-conversion"
#pragma clang diagnostic ignored "-Wimplicit-int-conversion"
#pragma clang diagnostic ignored "-Wshorten-64-to-32"
#include "nvtypes.h"
#include "nvstatus.h"
#include "nv_uvm_types.h"
#pragma clang diagnostic pop
}

#include "nvrm_uvm_abi.h"
#include "nvguvm_abi.h"

// The kext's kmod_info, as Xcode's generated info file gives every kext: OpenCore refuses to inject a kext without it
// ("Invalid Parameter"), and the kernel needs it to start the kext from any collection.
extern "C" {
#include <mach/kmod.h>
kern_return_t _start(kmod_info_t *ki, void *data);
kern_return_t _stop(kmod_info_t *ki, void *data);
KMOD_EXPLICIT_DECL(com.nullmoth.NVGUVM, "0.1.0", _start, _stop)
__private_extern__ kmod_start_func_t *_realmain = NULL;
__private_extern__ kmod_stop_func_t  *_antimain = NULL;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
}

#define UVMLOG(fmt, ...) IOLog("NVGUVM: " fmt "\n", ##__VA_ARGS__)

static_assert(NVGUVM_SIZE_INITIALIZE == 16, "UVM_INITIALIZE_PARAMS is 16 bytes on x86_64");

class NVGUVM : public IOService {
    OSDeclareDefaultStructors(NVGUVM)
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) override;
    const struct NVRMUvmOps *ops() const { return &fOps; }
private:
    struct NVRMUvmOps fOps;
};

OSDefineMetaClassAndStructors(NVGUVM, IOService)

class NVGUVMUserClient : public IOUserClient {
    OSDeclareDefaultStructors(NVGUVMUserClient)
public:
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type) override;
    bool start(IOService *provider) override;
    void free() override;
    IOReturn clientClose() override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch,
                            OSObject *target, void *reference) override;
private:
    enum FdType { kUninitialized, kInitializing, kVaSpace };
    NVGUVM *fOwner;
    task_t  fTask;
    IOLock *fLock;
    FdType  fType;
    NvU64   fInitFlags;

    NV_STATUS initialize(NvU64 flags);
    NV_STATUS mmInitialize();
};

OSDefineMetaClassAndStructors(NVGUVMUserClient, IOUserClient)

// ---------------------------------------------------------------------------------------------------------------------

bool NVGUVM::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    bzero(&fOps, sizeof(fOps));
    fOps.version = NVRM_UVM_ABI_VERSION;
    fOps.size = sizeof(fOps);
    const OSSymbol *fn = OSSymbol::withCString(NVRM_UVM_FN_OPS);
    IOReturn r = fn ? provider->callPlatformFunction(fn, false, &fOps, NULL, NULL, NULL) : kIOReturnNoMemory;
    if (fn) fn->release();
    if (r != kIOReturnSuccess) {
        // An NVRM without the table (older than ABI 1) answers kIOReturnUnsupported from IOService.
        UVMLOG("NVRM offers no UVM operations (0x%x); /dev/nvidia-uvm stays absent", r);
        IOService::stop(provider);
        return false;
    }
    const char want[] = NVRM_UVM_RM_VERSION;
    if (strncmp(fOps.rmVersion, want, sizeof(fOps.rmVersion)) != 0) {
        UVMLOG("NVRM was built from RM %.16s, this kext from %s; not starting", fOps.rmVersion, want);
        IOService::stop(provider);
        return false;
    }
    const unsigned int mine[NVRM_UVM_SZ_COUNT] = NVRM_UVM_TYPE_SIZES;
    for (unsigned i = 0; i < NVRM_UVM_SZ_COUNT; i++) {
        if (fOps.typeSizes[i] != mine[i]) {
            UVMLOG("RM structure %u is %u bytes in NVRM and %u here; not starting", i, fOps.typeSizes[i], mine[i]);
            IOService::stop(provider);
            return false;
        }
    }
    setProperty("NVGUVMABI", (unsigned long long)NVGUVM_ABI_VERSION, 32);
    setProperty("NVGUVMRm", want);
    registerService();
    UVMLOG("started on NVRM (RM %s, UVM table ABI %u)", want, fOps.version);
    return true;
}

void NVGUVM::stop(IOService *provider)
{
    // Version 1 keeps no RM object; a later version releases every session, device and address space here, before
    // NVRM (its provider) can stop.
    bzero(&fOps, sizeof(fOps));
    IOService::stop(provider);
}

IOReturn NVGUVM::newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler)
{
    if (type != 0) return kIOReturnBadArgument;
    NVGUVMUserClient *uc = OSTypeAlloc(NVGUVMUserClient);
    if (!uc) return kIOReturnNoMemory;
    if (!uc->initWithTask(owningTask, securityID, type) || !uc->attach(this)) { uc->release(); return kIOReturnError; }
    if (!uc->start(this)) { uc->detach(this); uc->release(); return kIOReturnError; }
    *handler = uc;
    return kIOReturnSuccess;
}

// ---------------------------------------------------------------------------------------------------------------------

bool NVGUVMUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type)
{
    if (!IOUserClient::initWithTask(owningTask, securityID, type)) return false;
    fTask = owningTask;
    fOwner = NULL;
    fType = kUninitialized;
    fInitFlags = 0;
    fLock = IOLockAlloc();
    return fLock != NULL;
}

bool NVGUVMUserClient::start(IOService *provider)
{
    fOwner = OSDynamicCast(NVGUVM, provider);
    return fOwner && IOUserClient::start(provider);
}

void NVGUVMUserClient::free()
{
    if (fLock) { IOLockFree(fLock); fLock = NULL; }
    IOUserClient::free();
}

IOReturn NVGUVMUserClient::clientClose()
{
    // The close of the file: a VA space of a later version is destroyed here.
    terminate();
    return kIOReturnSuccess;
}

// uvm_api_initialize of uvm.c: the first caller creates the VA space; a later one succeeds only with the same flags.
NV_STATUS NVGUVMUserClient::initialize(NvU64 flags)
{
    if (flags & ~NVGUVM_INIT_FLAGS_MASK) return NV_ERR_INVALID_ARGUMENT;   // uvm_va_space_create
    IOLockLock(fLock);
    NV_STATUS st;
    switch (fType) {
    case kUninitialized:
        // Version 1 has no VA space object to build; the state that the handshake answers from is the flags.
        fInitFlags = flags;
        fType = kVaSpace;
        st = NV_OK;
        break;
    case kVaSpace:
        st = flags == fInitFlags ? NV_OK : NV_ERR_INVALID_ARGUMENT;
        break;
    default:
        st = NV_ERR_BUSY_RETRY;
        break;
    }
    IOLockUnlock(fLock);
    return st;
}

// uvm_api_mm_initialize, sent on the connection that uvmFd names: without MMU notifiers no VA space has an mm, so a
// valid UVM descriptor gets NV_WARN_NOTHING_TO_DO (the caller may close the second descriptor) and an uninitialized one
// NV_ERR_INVALID_ARGUMENT.
NV_STATUS NVGUVMUserClient::mmInitialize()
{
    IOLockLock(fLock);
    const bool vaSpace = fType == kVaSpace;
    IOLockUnlock(fLock);
    return vaSpace ? NV_WARN_NOTHING_TO_DO : NV_ERR_INVALID_ARGUMENT;
}

IOReturn NVGUVMUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                                          IOExternalMethodDispatch *, OSObject *, void *)
{
    // One open file is one process's: a descriptor passed to another task (multi-process sharing mode) is not
    // supported in version 1.
    if (current_task() != fTask) return kIOReturnNotPermitted;
    if (args->scalarInputCount || args->scalarOutputCount || args->structureInputDescriptor ||
        args->structureOutputDescriptor)
        return kIOReturnBadArgument;
    const void *in = args->structureInput;
    void *out = args->structureOutput;
    const uint32_t inSize = args->structureInputSize, outSize = args->structureOutputSize;

    switch (selector) {
    case NVGUVM_IOCTL_DEINITIALIZE:   // uvm_ioctl: "case UVM_DEINITIALIZE: return 0;"
        if (inSize || outSize) return kIOReturnBadArgument;
        return kIOReturnSuccess;
    case NVGUVM_IOCTL_INITIALIZE: {
        if (inSize != NVGUVM_SIZE_INITIALIZE || outSize != NVGUVM_SIZE_INITIALIZE) return kIOReturnBadArgument;
        struct { NvU64 flags; NV_STATUS rmStatus; NvU32 pad; } p;
        memcpy(&p, in, sizeof(p));
        p.rmStatus = initialize(p.flags);
        memcpy(out, &p, sizeof(p));
        return kIOReturnSuccess;
    }
    case NVGUVM_IOCTL_PAGEABLE_MEM_ACCESS: {
        if (inSize != NVGUVM_SIZE_PAGEABLE_MEM_ACCESS || outSize != NVGUVM_SIZE_PAGEABLE_MEM_ACCESS)
            return kIOReturnBadArgument;
        struct { NvBool pageableMemAccess; NvU8 pad[3]; NV_STATUS rmStatus; } p;
        memcpy(&p, in, sizeof(p));
        IOLockLock(fLock);
        const bool vaSpace = fType == kVaSpace;
        IOLockUnlock(fLock);
        // UVM_ROUTE_CMD_STACK_INIT_CHECK: NV_ERR_ILLEGAL_ACTION before UVM_INITIALIZE. After it the real answer of a
        // platform without HMM or ATS: pageable memory is not GPU-accessible.
        if (!vaSpace) p.rmStatus = NV_ERR_ILLEGAL_ACTION;
        else { p.pageableMemAccess = NV_FALSE; p.rmStatus = NV_OK; }
        memcpy(out, &p, sizeof(p));
        return kIOReturnSuccess;
    }
    case NVGUVM_IOCTL_MM_INITIALIZE: {
        if (inSize != NVGUVM_SIZE_MM_INITIALIZE || outSize != NVGUVM_SIZE_MM_INITIALIZE) return kIOReturnBadArgument;
        struct { NvS32 uvmFd; NV_STATUS rmStatus; } p;
        memcpy(&p, in, sizeof(p));
        p.rmStatus = mmInitialize();
        memcpy(out, &p, sizeof(p));
        return kIOReturnSuccess;
    }
    default:
        return kIOReturnUnsupported;
    }
}
