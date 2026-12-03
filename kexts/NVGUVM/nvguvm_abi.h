/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

#pragma once

// The user-client interface of NVGUVM.kext: NVIDIA's /dev/nvidia-uvm for a process that runs the Linux CUDA driver
// (libcuda.so) through a translation layer. Open the "NVGUVM" service with IOServiceOpen, type 0: one connection is
// one open of /dev/nvidia-uvm. Each ioctl is IOConnectCallStructMethod with the ioctl's command as the selector and its
// parameter structure (NVIDIA's uvm_ioctl.h / uvm_linux_ioctl.h, x86_64 layout) as both input and output, at exactly
// its size. The answer follows the Linux driver:
//   kIOReturnSuccess      the ioctl returned 0; its status is the structure's rmStatus
//   kIOReturnUnsupported  an ioctl this version does not route (Linux: -EINVAL)
//   kIOReturnBadArgument  the structure is not the ioctl's size (Linux reads exactly that size: -EFAULT)
//   kIOReturnNotPermitted the connection is used by a task other than the one that opened it
// UVM_DEINITIALIZE (0x30000002) has no structure.

#define NVGUVM_SERVICE        "NVGUVM"
#define NVGUVM_ABI_VERSION    1u   // property "NVGUVMABI" of the service

#define NVGUVM_IOCTL_INITIALIZE          0x30000001u
#define NVGUVM_IOCTL_DEINITIALIZE        0x30000002u
#define NVGUVM_IOCTL_PAGEABLE_MEM_ACCESS 39u
#define NVGUVM_IOCTL_MM_INITIALIZE       75u

// UVM_INITIALIZE_PARAMS {NvU64 flags; NV_STATUS rmStatus;}: 16 bytes with the tail padding of its 8-byte alignment.
#define NVGUVM_SIZE_INITIALIZE          16u
// UVM_PAGEABLE_MEM_ACCESS_PARAMS {NvBool pageableMemAccess; NV_STATUS rmStatus;}
#define NVGUVM_SIZE_PAGEABLE_MEM_ACCESS 8u
// UVM_MM_INITIALIZE_PARAMS {NvS32 uvmFd; NV_STATUS rmStatus;}. The caller resolves uvmFd: it sends this ioctl on the
// connection that uvmFd names, and refuses a uvmFd that is not an open of /dev/nvidia-uvm itself (Linux:
// NV_ERR_INVALID_ARGUMENT, answered without the kext).
#define NVGUVM_SIZE_MM_INITIALIZE       8u

#define NVGUVM_INIT_FLAGS_MASK 0x7ull   // UVM_INIT_FLAGS_MASK of uvm_types.h
