/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// Included before every nvidia-uvm source (build/uvm_port_check.sh, build_nvguvm.sh): the kernel configuration the
// sources are built for. NVGUVM is a Linux kernel for nvidia-uvm only in the parts listed in lkc.h; every CONFIG_ that
// is not defined here is a Linux feature this platform does not have (no HMM, no ATS/SVA, no MMU notifiers, no NUMA,
// no device-private pages, no dma-buf), and nvidia-uvm builds without it exactly as on a Linux kernel
// configured without it.
#pragma once

#define CONFIG_X86_64 1
#define CONFIG_X86 1
#define CONFIG_64BIT 1
#define CONFIG_SMP 1
#define CONFIG_MMU 1
#define CONFIG_PCI 1
#define CONFIG_PROC_FS 1   // lkc keeps the entries nvidia-uvm creates in its own table (lkc_misc.h)
#define BITS_PER_LONG 64
#define NR_CPUS 256
#define MAX_NUMNODES 1
#define NV_UVM_XNU 1
