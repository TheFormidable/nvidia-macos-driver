/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// lkc's memory, as the macOS kernel gives it (IOKit memory descriptors), behind a C interface for lkc_mm.c. This file
// includes no lkc header: the Linux names lkc defines would collide with IOKit's C++ headers.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>

extern "C" {
#include "lkc_iokit.h"
}

// A run of physically contiguous, wired, kernel-mapped memory, aligned to its own size (as Linux's order-n pages are).
// Nothing is answered unless all of it was obtained.
extern "C" void *lkc_io_contig_alloc(uint64_t size, int below_4g, void **kva, uint64_t *pa)
{
    uint64_t mask = (below_4g ? 0xFFFFFFFFull : ~0ull) & ~(size - 1);
    IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous, size, mask);
    if (!md) return nullptr;
    if (md->prepare() != kIOReturnSuccess) { md->release(); return nullptr; }
    IOByteCount seg = 0;
    addr64_t phys = md->getPhysicalSegment(0, &seg, kIOMemoryMapperNone);
    void *va = md->getBytesNoCopy();
    if (!va || !phys || seg < size || (phys & (size - 1)) || (below_4g && phys + size > 0x100000000ull)) {
        IOLog("lkc: contiguous run of %llu bytes: descriptor gave pa 0x%llx seg %llu va %p; refused\n",
              (unsigned long long)size, (unsigned long long)phys, (unsigned long long)seg, va);
        md->complete();
        md->release();
        return nullptr;
    }
    *kva = va;
    *pa = phys;
    return md;
}

extern "C" void lkc_io_contig_free(void *handle)
{
    IOBufferMemoryDescriptor *md = (IOBufferMemoryDescriptor *)handle;
    md->complete();
    md->release();
}

// One kernel mapping of the given physical ranges, in order, virtually contiguous. cache: LKC_IO_CACHE_*.
struct lkc_io_map { IOMemoryDescriptor *md; IOMemoryMap *map; };

extern "C" void *lkc_io_map_phys(const uint64_t *pa, const uint64_t *len, unsigned n, int cache, void **kva)
{
    if (!n) return nullptr;
    IOAddressRange *r = (IOAddressRange *)IOMallocData(sizeof(*r) * n);
    if (!r) return nullptr;
    for (unsigned i = 0; i < n; i++) { r[i].address = pa[i]; r[i].length = len[i]; }
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRanges(r, n, kIODirectionInOut | kIOMemoryTypePhysical64,
                                                                   TASK_NULL);
    IOFreeData(r, sizeof(*r) * n);
    if (!md) return nullptr;
    IOOptionBits opt = kIOMapAnywhere;
    switch (cache) {
        case LKC_IO_CACHE_UNCACHED: opt |= kIOMapInhibitCache; break;
        case LKC_IO_CACHE_WC:       opt |= kIOMapWriteCombineCache; break;
        default:                    opt |= kIOMapDefaultCache; break;
    }
    IOMemoryMap *map = md->createMappingInTask(kernel_task, 0, opt);
    if (!map) { md->release(); return nullptr; }
    lkc_io_map *h = (lkc_io_map *)IOMalloc(sizeof(*h));
    if (!h) { map->release(); md->release(); return nullptr; }
    h->md = md;
    h->map = map;
    *kva = (void *)map->getVirtualAddress();
    return h;
}

extern "C" void lkc_io_unmap(void *handle)
{
    lkc_io_map *h = (lkc_io_map *)handle;
    h->map->release();
    h->md->release();
    IOFree(h, sizeof(*h));
}
