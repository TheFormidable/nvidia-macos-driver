/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// Between NVGUVM.cpp (the IOKit kext) and its C side (nvguvm_interface.c and the lkc runtime under nvidia-uvm).
// Plain C declarations; the C++ side includes this inside extern "C".
#pragma once

struct NVRMUvmOps;
struct pci_dev;

// NVRM's UVM table, checked by NVGUVM.cpp (ABI, RM version, structure sizes) before nvidia-uvm starts.
extern const struct NVRMUvmOps *nvguvm_ops;

// The GPU's PCI device as nvidia-uvm sees it (lkc's struct pci_dev), filled by NVGUVM.cpp from NVRM's IOPCIDevice
// before nvidia-uvm starts. NULL if it could not be read.
struct pci_dev *nvguvm_pci_dev(void);

// The GPU's PCI identity and BARs, read by NVGUVM.cpp from NVRM's IOPCIDevice (read only: config reads and the
// device's memory ranges). flags[i]: the BAR's low type bits as in its config register (bit 2: 64-bit, bit 3:
// prefetchable); len[i] 0 for an absent BAR or the upper half of a 64-bit one.
struct nvguvm_pci_info {
    unsigned int domain, bus, devfn;
    unsigned short vendor, device;
    unsigned long long start[6], len[6];
    unsigned int flags[6];
};
// Before the first connection; the pci_dev keeps this until the kext stops.
void nvguvm_pci_set(const struct nvguvm_pci_info *info);

// nvidia-uvm itself. It starts on the first open of a connection (so a process that never opens NVGUVM, a Metal app,
// starts nothing) and stops with the kext. A failed start is not retried: every later open answers its error.
// Return values are Linux's (0 or a negative errno).
int nvguvm_module_up(void);
void nvguvm_module_down(void);

// One open of /dev/nvidia-uvm (minor 0) or /dev/nvidia-uvm-tools (minor 1) by the calling process. NULL with *err.
struct nvguvm_conn;
struct nvguvm_conn *nvguvm_conn_open(unsigned int minor, int *err);
// The process's own number for this open (the descriptor its translation layer gave it), so that an ioctl naming
// that descriptor (UVM_MM_INITIALIZE's uvmFd, the tools' uvmFd) finds this file. Once; -EBUSY if already set.
int nvguvm_conn_set_fd(struct nvguvm_conn *c, int fd);
// A reference held across an ioctl, taken while the caller knows the connection is open (under its own lock), so that a
// close during the ioctl leaves the file's release to the ioctl's put.
void nvguvm_conn_get(struct nvguvm_conn *c);
void nvguvm_conn_put(struct nvguvm_conn *c);
// file_operations.unlocked_ioctl of the file, on the calling thread, with a reference held (nvguvm_conn_get): arg is
// the address of the parameters in the caller's address space, copied in and out by nvidia-uvm (copy_from_user /
// copy_to_user).
long nvguvm_conn_ioctl(struct nvguvm_conn *c, unsigned int cmd, unsigned long long arg);
// The close of the file: the release of nvidia-uvm runs when no ioctl holds it any more.
void nvguvm_conn_close(struct nvguvm_conn *c);
