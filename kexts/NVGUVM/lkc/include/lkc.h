/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// lkc: the part of the Linux kernel API that NVIDIA's nvidia-uvm (kernel-open/nvidia-uvm, MIT) uses, written for the
// macOS kernel, so that NVGUVM compiles those sources unmodified. Every linux/*.h and asm/*.h that nvidia-uvm includes
// is a one-line file that includes this header.
//
// Rules of this layer:
//  - Each function does what the Linux function does, or the platform has no such feature and the function answers as
//    a Linux kernel without it does (CONFIG_ off: the conftest.h of this directory says which). Nothing answers that an
//    operation succeeded when it did not.
//  - Locks, waits and threads are the macOS kernel's own (lck_mtx, lck_rw, interrupt-disabled spin locks, assert_wait,
//    kernel_thread_start); memory is kalloc/IOMalloc and wired IOBufferMemoryDescriptor pages (lkc_mm.c).
#pragma once
#ifndef NV_UVM_XNU
#include "../lkc_prelude.h"
#endif

#include "lkc_base.h"
#include "lkc_sync.h"
#include "lkc_mm.h"
#include "lkc_misc.h"

// nvidia-uvm names locals __block; the macOS compiler predefines it for blocks, which the kernel headers above use.
#undef __block
