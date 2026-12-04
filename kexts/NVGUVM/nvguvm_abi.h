/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

#pragma once

// The user-client interface of NVGUVM.kext: NVIDIA's /dev/nvidia-uvm (and /dev/nvidia-uvm-tools) for a process that
// runs the Linux CUDA driver (libcuda.so) through a translation layer. Open the "NVGUVM" service with IOServiceOpen:
// type 0 is one open of /dev/nvidia-uvm, type 1 one open of /dev/nvidia-uvm-tools. The kext runs NVIDIA's own
// nvidia-uvm (kernel-open/nvidia-uvm, unmodified), which starts on the first open of any connection.
//
// An ioctl is IOConnectCallScalarMethod with the ioctl's command (_IOC_NR as nvidia-uvm numbers it, e.g. 0x30000001
// for UVM_INITIALIZE) as the selector, one scalar input, the address of the ioctl's parameter structure in the
// caller's own address space (nvidia-uvm copies it in and out itself, at the size its command defines, x86_64
// layout), and one scalar output: the value the Linux ioctl returned (0, or a negative errno; the structure's
// rmStatus says the rest). The call itself answers:
//   kIOReturnSuccess       the ioctl ran; its return value is the scalar output
//   kIOReturnBadArgument   not one scalar in and one out
//   kIOReturnNotPermitted  the connection is used by a task other than the one that opened it
//   kIOReturnNotOpen       the connection is closed
//
// NVGUVM_SELECTOR_SET_FD (one scalar in, the descriptor number the caller's translation layer gave this open; no
// output) registers that number for the calling process once, so that an ioctl naming a UVM descriptor (UVM_MM_
// INITIALIZE's uvmFd, the tools' uvmFd) finds this connection's file. Its result is in the IOReturn: kIOReturnSuccess,
// kIOReturnBusy (already set or the number is taken), kIOReturnBadArgument.
//
// Not offered: mmap of the device (this platform has no Linux VMAs, so nvidia-uvm's managed ranges cannot be mapped
// into the process), and every feature nvidia-uvm builds without here (HMM, ATS, MMU notifiers, NUMA).

#define NVGUVM_SERVICE        "NVGUVM"
#define NVGUVM_ABI_VERSION    2u   // property "NVGUVMABI" of the service

#define NVGUVM_TYPE_UVM       0u
#define NVGUVM_TYPE_TOOLS     1u

#define NVGUVM_SELECTOR_SET_FD 0xFFFF0001u

// Commands the translation layer sends; the rest follow nvidia-uvm's uvm_ioctl.h.
#define NVGUVM_IOCTL_INITIALIZE          0x30000001u
#define NVGUVM_IOCTL_DEINITIALIZE        0x30000002u
#define NVGUVM_IOCTL_PAGEABLE_MEM_ACCESS 39u
#define NVGUVM_IOCTL_MM_INITIALIZE       75u
