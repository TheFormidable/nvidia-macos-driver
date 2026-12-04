/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// nv-linux.h for nvidia-uvm on lkc: the few definitions of NVIDIA's kernel-open/common/inc/nv-linux.h that nvidia-uvm
// uses (it includes NVIDIA's nv-mm.h, nv-time.h and nv-kthread-q.h as the original does; NV_KMEM_CACHE_CREATE, nv_kmem_cache_zalloc, NV_MAY_SLEEP, the PCI accessors, nv_ioremap_cache), with the same
// meaning. The rest of that header is the nvidia.ko core's, which NVGUVM does not build.
#pragma once
#include "conftest.h"
#include "nvtypes.h"
#include "nvmisc.h"
#include "nv-time.h"
#include "nv-mm.h"
#include "nv-kthread-q.h"

#define NV_KMEM_CACHE_CREATE(name, type) kmem_cache_create((name), sizeof(type), 0, 0, NULL)
#define NV_KMEM_CACHE_CREATE_FULL(name, size, align, flags, ctor) kmem_cache_create((name), (size), (align), (flags), (ctor))
static inline struct kmem_cache *nv_kmem_cache_create(const char *name, unsigned int size, unsigned int align)
{ return kmem_cache_create(name, size, align, 0, NULL); }
static inline void *nv_kmem_cache_zalloc(struct kmem_cache *c, gfp_t flags) { return kmem_cache_zalloc(c, flags); }
#define NV_MAY_SLEEP() (!irqs_disabled() && !in_interrupt())
#define NV_PCI_DOMAIN_NUMBER(dev) ((NvU32)(dev)->lkc_domain)
#define NV_PCI_BUS_NUMBER(dev) ((dev)->bus->number)
#define NV_PCI_DEVFN(dev) ((dev)->devfn)
#define NV_GET_DOMAIN_BUS_AND_SLOT(domain, bus, devfn) ((struct pci_dev *)NULL)
#define NV_GET_DEV_PAGEMAP(pfn) ((struct dev_pagemap *)NULL)
static inline void *nv_ioremap_cache(NvU64 phys, NvU64 size) { return ioremap_cache(phys, size); }
static inline void nv_iounmap(void *ptr, NvU64 size) { iounmap(ptr); }

#define NV_GPU_BAR_INDEX_FB 1
// nv_bar_index_to_os_bar_index, as nv-linux.h counts it: each GPU BAR before nv_bar_index takes one PCI BAR, or two
// when it is 64-bit (BAR0, the registers, is 32-bit on these GPUs: the framebuffer, GPU BAR 1, is PCI BAR 1).
static inline NvU32 nv_bar_index_to_os_bar_index(struct pci_dev *dev, NvU32 nv_bar_index)
{
    NvU32 bar = 0;
    for (NvU32 i = 0; i < nv_bar_index && bar < 6; i++)
        bar += (pci_resource_flags(dev, bar) & PCI_BASE_ADDRESS_MEM_TYPE_64) ? 2 : 1;
    return bar;
}
static inline NvBool nv_numa_node_has_memory(int node_id) { return node_id == 0; }
static inline int nv_down_read_interruptible(struct rw_semaphore *lock) { down_read(lock); return 0; }
