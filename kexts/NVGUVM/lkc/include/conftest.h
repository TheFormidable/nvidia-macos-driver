/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// conftest.h for nvidia-uvm on lkc: what NVIDIA's conftest.sh would find in this kernel. Linux 6.x interfaces that lkc
// writes are PRESENT; every feature lkc does not have is absent (no NV_*_PRESENT macro, and the
// NV_IS_EXPORT_SYMBOL_* of an absent symbol is 0), which is how conftest.sh describes a kernel built without it.
#pragma once
#include "lkc.h"

#define NV_SG_DMA_PAGE_ITER_PRESENT_LKC 0
#define NV_PAGE_PGMAP_PRESENT 1
#define NV_LIST_IS_FIRST_PRESENT 1
#define NV_HANDLE_MM_FAULT_HAS_PT_REGS_ARG 1
#define NV_VM_FAULT_T_IS_PRESENT 1
#define NV_PIN_USER_PAGES_PRESENT 1
#define NV_PIN_USER_PAGES_REMOTE_PRESENT 1
#define NV_MM_HAS_MMAP_LOCK 1
#define NV_VM_FLAGS_SET_PRESENT 1
#define NV_PROC_OPS_PRESENT 1
#define NV_PDE_DATA_LOWER_CASE_PRESENT 1

#define NV_IS_EXPORT_SYMBOL_PRESENT_int_active_memcg 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_migrate_vma_setup 0
#define NV_IS_EXPORT_SYMBOL_PRESENT___iowrite64_lo_hi 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_make_device_exclusive 0
#define NV_IS_EXPORT_SYMBOL_GPL_dma_iova_try_alloc 0
