/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// The IOKit side of lkc's memory (lkc_iokit.cpp), for lkc_mm.c. Plain C types only.
#pragma once
#include <stdint.h>

#define LKC_IO_CACHE_DEFAULT  0
#define LKC_IO_CACHE_UNCACHED 1
#define LKC_IO_CACHE_WC       2

// size: a power of two, at least one page. Returns the run's handle, or NULL with nothing allocated.
void *lkc_io_contig_alloc(uint64_t size, int below_4g, void **kva, uint64_t *pa);
void lkc_io_contig_free(void *handle);
// Maps n physical ranges one after another into the kernel. Returns the mapping's handle, or NULL.
void *lkc_io_map_phys(const uint64_t *pa, const uint64_t *len, unsigned n, int cache, void **kva);
void lkc_io_unmap(void *handle);
