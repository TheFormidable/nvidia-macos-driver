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
