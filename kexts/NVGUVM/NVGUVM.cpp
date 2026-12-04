/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// NVGUVM: NVIDIA's Unified Virtual Memory device (/dev/nvidia-uvm of the Linux driver) for the Linux CUDA driver run
// through a translation layer. It is a separate kext on NVRM: it attaches to NVRM as its provider and reaches the RM's
// GPU operations only through NVRM's versioned table (nvrm_uvm_abi.h), never by linking against NVRM.
//
// Version 2 runs NVIDIA's nvidia-uvm (kernel-open/nvidia-uvm, MIT, unmodified) over lkc, a Linux kernel layer for it
// (lkc/), with nvUvmInterface answered from NVRM's table (nvguvm_interface.c). This file is the IOKit side: it checks
// the table, gives nvidia-uvm the GPU's PCI device, and turns each user-client connection into one open file of
// nvidia-uvm's character device, whose ioctls it passes through (nvguvm_abi.h). nvidia-uvm starts on the first open,
// so a process that never opens NVGUVM (Metal, Vulkan, OpenGL) starts nothing, and stops with the kext.

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLocks.h>
// IOPCIDevice is marked deprecated in favour of PCIDriverKit, which runs in user space and cannot give a kernel
// extension its provider's identity; that deprecation, and the SDK header's own missing overrides, are ignored here.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winconsistent-missing-override"
#include <IOKit/pci/IOPCIDevice.h>
#pragma clang diagnostic pop
#include <libkern/OSAtomic.h>
#include <sys/proc.h>
#include <sys/errno.h>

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
#include "nvguvm_glue.h"
}

#include "nvrm_uvm_abi.h"
#include "nvguvm_abi.h"

// The kext's kmod_info, as Xcode's generated info file gives every kext: OpenCore refuses to inject a kext without it
// ("Invalid Parameter"), and the kernel needs it to start the kext from any collection.
extern "C" {
#include <mach/kmod.h>
kern_return_t _start(kmod_info_t *ki, void *data);
kern_return_t _stop(kmod_info_t *ki, void *data);
KMOD_EXPLICIT_DECL(com.nullmoth.NVGUVM, "0.2.0", _start, _stop)
__private_extern__ kmod_start_func_t *_realmain = NULL;
__private_extern__ kmod_stop_func_t  *_antimain = NULL;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
}

#define UVMLOG(fmt, ...) IOLog("NVGUVM: " fmt "\n", ##__VA_ARGS__)

class NVGUVM : public IOService {
    OSDeclareDefaultStructors(NVGUVM)
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) override;
private:
    struct NVRMUvmOps fOps;
    bool readPci(IOService *nvrm);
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
    task_t  fTask;
    UInt32  fType;
    IOLock *fLock;
    struct nvguvm_conn *fConn;   // NULL once closed
    struct nvguvm_conn *take();
};

OSDefineMetaClassAndStructors(NVGUVMUserClient, IOUserClient)

// nvidia-uvm is one module with one GPU table: one NVGUVM runs at a time.
static volatile SInt32 gRunning;

// ---------------------------------------------------------------------------------------------------------------------

// The GPU's identity and BARs from NVRM's provider, read only (config reads and the device's memory ranges).
bool NVGUVM::readPci(IOService *nvrm)
{
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, nvrm->getProvider());
    if (!pci) return false;
    struct nvguvm_pci_info info;
    bzero(&info, sizeof(info));
    info.domain = 0;
    info.bus = pci->getBusNumber();
    info.devfn = (unsigned)((pci->getDeviceNumber() & 0x1f) << 3) | (pci->getFunctionNumber() & 7);
    info.vendor = pci->configRead16(kIOPCIConfigVendorID);
    info.device = pci->configRead16(kIOPCIConfigDeviceID);
    for (unsigned i = 0; i < 6; i++) {
        const UInt8 reg = (UInt8)(kIOPCIConfigBaseAddress0 + 4 * i);
        const UInt32 bar = pci->configRead32(reg);
        if (bar & 1) continue;   // an I/O BAR: nvidia-uvm uses memory BARs only
        IODeviceMemory *mem = pci->getDeviceMemoryWithRegister(reg);
        if (mem) {
            info.start[i] = mem->getPhysicalAddress();
            info.len[i] = mem->getLength();
            info.flags[i] = bar & 0xf;
        }
        if ((bar & 6) == 4) i++;   // a 64-bit BAR takes the next register as its upper half
    }
    nvguvm_pci_set(&info);
    UVMLOG("GPU %04x:%04x at %02x:%02x.%x, BAR1 0x%llx (%llu MiB)", info.vendor, info.device, info.bus,
           info.devfn >> 3, info.devfn & 7, info.start[1], info.len[1] >> 20);
    return info.vendor == 0x10de;
}

bool NVGUVM::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    if (!OSCompareAndSwap(0, 1, &gRunning)) {
        UVMLOG("another NVGUVM runs already; not starting on this NVRM");
        IOService::stop(provider);
        return false;
    }
    bzero(&fOps, sizeof(fOps));
    fOps.version = NVRM_UVM_ABI_VERSION;
    fOps.size = sizeof(fOps);
    const OSSymbol *fn = OSSymbol::withCString(NVRM_UVM_FN_OPS);
    IOReturn r = fn ? provider->callPlatformFunction(fn, false, &fOps, NULL, NULL, NULL) : kIOReturnNoMemory;
    if (fn) fn->release();
    const char want[] = NVRM_UVM_RM_VERSION;
    const unsigned int mine[NVRM_UVM_SZ_COUNT] = NVRM_UVM_TYPE_SIZES;
    bool ok = r == kIOReturnSuccess;
    if (!ok) {
        // An NVRM without the table, or with another version of it, answers an error from callPlatformFunction.
        UVMLOG("NVRM offers no UVM operations of ABI %u (0x%x); /dev/nvidia-uvm stays absent", NVRM_UVM_ABI_VERSION, r);
    } else if (strncmp(fOps.rmVersion, want, sizeof(fOps.rmVersion)) != 0) {
        UVMLOG("NVRM was built from RM %.16s, this kext from %s; not starting", fOps.rmVersion, want);
        ok = false;
    } else {
        for (unsigned i = 0; i < NVRM_UVM_SZ_COUNT && ok; i++) {
            if (fOps.typeSizes[i] != mine[i]) {
                UVMLOG("RM structure %u is %u bytes in NVRM and %u here; not starting", i, fOps.typeSizes[i], mine[i]);
                ok = false;
            }
        }
    }
    if (ok && !readPci(provider)) {
        UVMLOG("NVRM's provider is not an NVIDIA PCI device; not starting");
        ok = false;
    }
    if (!ok) {
        bzero(&fOps, sizeof(fOps));
        OSCompareAndSwap(1, 0, &gRunning);
        IOService::stop(provider);
        return false;
    }
    nvguvm_ops = &fOps;
    setProperty("NVGUVMABI", (unsigned long long)NVGUVM_ABI_VERSION, 32);
    setProperty("NVGUVMRm", want);
    registerService();
    UVMLOG("started on NVRM (RM %s, UVM table ABI %u); nvidia-uvm starts on the first open", want, fOps.version);
    return true;
}

void NVGUVM::stop(IOService *provider)
{
    // Every connection is closed before the provider stops; nvidia-uvm stops after the last release, and only then is
    // NVRM's table let go (nvidia-uvm unregisters its GPUs and events through it while it stops).
    nvguvm_module_down();
    nvguvm_ops = NULL;
    bzero(&fOps, sizeof(fOps));
    OSCompareAndSwap(1, 0, &gRunning);
    IOService::stop(provider);
}

IOReturn NVGUVM::newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler)
{
    if (type != NVGUVM_TYPE_UVM && type != NVGUVM_TYPE_TOOLS) return kIOReturnBadArgument;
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
    fType = type;
    fConn = NULL;
    fLock = IOLockAlloc();
    return fLock != NULL;
}

// The open of the device file, on the opening thread (IOServiceOpen runs newUserClient on it): the file belongs to
// the opening process, with its mm.
bool NVGUVMUserClient::start(IOService *provider)
{
    if (!OSDynamicCast(NVGUVM, provider) || current_task() != fTask) return false;
    int err = 0;
    fConn = nvguvm_conn_open(fType, &err);
    if (!fConn) {
        UVMLOG("open of minor %u by pid %d failed (%d)", (unsigned)fType, proc_selfpid(), err);
        return false;
    }
    if (!IOUserClient::start(provider)) {
        nvguvm_conn_close(fConn);
        fConn = NULL;
        return false;
    }
    return true;
}

void NVGUVMUserClient::free()
{
    if (fConn) { nvguvm_conn_close(fConn); fConn = NULL; }
    if (fLock) { IOLockFree(fLock); fLock = NULL; }
    IOUserClient::free();
}

struct nvguvm_conn *NVGUVMUserClient::take()
{
    IOLockLock(fLock);
    struct nvguvm_conn *c = fConn;
    fConn = NULL;
    IOLockUnlock(fLock);
    return c;
}

IOReturn NVGUVMUserClient::clientClose()
{
    // The close of the file. nvidia-uvm's release runs now, or when the last ioctl in progress returns.
    if (struct nvguvm_conn *c = take()) nvguvm_conn_close(c);
    terminate();
    return kIOReturnSuccess;
}

IOReturn NVGUVMUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                                          IOExternalMethodDispatch *, OSObject *, void *)
{
    // One open file is one process's: a descriptor passed to another task is not supported.
    if (current_task() != fTask) return kIOReturnNotPermitted;
    if (args->structureInputSize || args->structureOutputSize || args->structureInputDescriptor ||
        args->structureOutputDescriptor)
        return kIOReturnBadArgument;
    const bool setFd = selector == NVGUVM_SELECTOR_SET_FD;
    if (args->scalarInputCount != 1 || args->scalarOutputCount != (setFd ? 0u : 1u)) return kIOReturnBadArgument;

    IOLockLock(fLock);
    struct nvguvm_conn *c = fConn;
    if (c) nvguvm_conn_get(c);
    IOLockUnlock(fLock);
    if (!c) return kIOReturnNotOpen;

    IOReturn ret = kIOReturnSuccess;
    if (setFd) {
        const uint64_t fd = args->scalarInput[0];
        const int r = fd > 0x7fffffffull ? -EBADF : nvguvm_conn_set_fd(c, (int)fd);
        ret = r == 0 ? kIOReturnSuccess : r == -EBADF ? kIOReturnBadArgument : r == -ENOMEM ? kIOReturnNoMemory
                                                                                              : kIOReturnBusy;
    } else {
        const long r = nvguvm_conn_ioctl(c, selector, args->scalarInput[0]);
        args->scalarOutput[0] = (uint64_t)(int64_t)r;
    }
    nvguvm_conn_put(c);
    return ret;
}
