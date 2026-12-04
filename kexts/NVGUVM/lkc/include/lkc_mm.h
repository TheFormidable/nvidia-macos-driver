/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// lkc mm: kernel allocations, pages, DMA, the PCI device, scatterlists, and the parts of the Linux process memory
// model (mm_struct, vm_area_struct) that nvidia-uvm names.
//
// Pages: alloc_pages returns lkc pages, each a descriptor of one wired, physically contiguous, always kernel-mapped
// 4 KiB page (an order-n allocation is one contiguous run, as on Linux). page_address, page_to_phys and page_to_pfn
// read the descriptor; pfn_to_page and virt_to_page find only pages lkc allocated (none other has a descriptor).
// DMA: NVGUVM runs only where the GPU's bus addresses are physical addresses (NVRM's DMA mode "none": no IOMMU
// translating the GPU); dma_map_page answers the physical address, and lkc_dma_init refuses any other bus.
// Process memory: there is no mmap of /dev/nvidia-uvm and no CPU fault path on this platform, so no vm_area_struct
// ever exists; an mm_struct is one process's, with the mmap_lock nvidia-uvm takes around its VA-space work.
#pragma once

// --- allocation flags ------------------------------------------------------------------------------------------------
#define __GFP_DMA         0x01u
#define __GFP_HIGHMEM     0x02u
#define __GFP_DMA32       0x04u
#define __GFP_MOVABLE     0x08u
#define __GFP_ZERO        0x100u
#define __GFP_NOWARN      0x200u
#define __GFP_RETRY_MAYFAIL 0x400u
#define __GFP_NORETRY     0x1000u
#define __GFP_NOFAIL      0x800u
#define __GFP_COMP        0x4000u
#define __GFP_NOMEMALLOC  0x10000u
#define __GFP_ACCOUNT     0x400000u
#define __GFP_THISNODE    0x200000u
#define __GFP_RECLAIM     0x3000000u
#define __GFP_DIRECT_RECLAIM 0x1000000u
#define __GFP_KSWAPD_RECLAIM 0x2000000u
#define __GFP_IO          0x40u
#define __GFP_FS          0x80u
#define __GFP_ATOMIC_LKC  0x80000000u   // may not sleep
#define GFP_ATOMIC   (__GFP_ATOMIC_LKC | __GFP_KSWAPD_RECLAIM)
#define GFP_NOWAIT   (__GFP_ATOMIC_LKC | __GFP_KSWAPD_RECLAIM)
#define GFP_KERNEL   (__GFP_RECLAIM | __GFP_IO | __GFP_FS)
#define GFP_NOIO     (__GFP_RECLAIM)
#define GFP_NOFS     (__GFP_RECLAIM | __GFP_IO)
#define GFP_USER     (__GFP_RECLAIM | __GFP_IO | __GFP_FS)
#define GFP_DMA32    __GFP_DMA32
#define GFP_HIGHUSER (GFP_USER | __GFP_HIGHMEM)
#define GFP_HIGHUSER_MOVABLE (GFP_HIGHUSER | __GFP_MOVABLE)
#define GFP_TRANSHUGE_LIGHT 0u
#define gfpflags_allow_blocking(f) (((f) & __GFP_DIRECT_RECLAIM) != 0)
unsigned int memalloc_noreclaim_save(void);
void memalloc_noreclaim_restore(unsigned int f);
unsigned int memalloc_nofs_save(void);
void memalloc_nofs_restore(unsigned int f);

// --- kernel allocations ----------------------------------------------------------------------------------------------
void *kmalloc(size_t size, gfp_t flags);
void *krealloc(const void *p, size_t size, gfp_t flags);
void kfree(const void *p);
size_t ksize(const void *p);
static inline void *kzalloc(size_t size, gfp_t flags) { return kmalloc(size, flags | __GFP_ZERO); }
static inline void *kcalloc(size_t n, size_t s, gfp_t f) { return n && s > SIZE_MAX / n ? NULL : kzalloc(n * s, f); }
static inline void *kmalloc_array(size_t n, size_t s, gfp_t f) { return n && s > SIZE_MAX / n ? NULL : kmalloc(n * s, f); }
#define kmalloc_node(s, f, n) kmalloc((s), (f))
#define kzalloc_node(s, f, n) kzalloc((s), (f))
#define kvmalloc(s, f) kmalloc((s), (f))
#define kvzalloc(s, f) kzalloc((s), (f))
#define kvmalloc_array(n, s, f) kmalloc_array((n), (s), (f))
#define kvcalloc(n, s, f) kcalloc((n), (s), (f))
#define kvfree(p) kfree(p)
#define vmalloc(s) kmalloc((s), GFP_KERNEL)
#define vzalloc(s) kzalloc((s), GFP_KERNEL)
#define vmalloc_node(s, n) kmalloc((s), GFP_KERNEL)
#define vfree(p) kfree(p)
static inline bool is_vmalloc_addr(const void *p) { return false; }
#define ZERO_SIZE_PTR ((void *)16)
#define ZERO_OR_NULL_PTR(x) ((unsigned long)(x) <= (unsigned long)ZERO_SIZE_PTR)
struct kmem_cache;
#define SLAB_HWCACHE_ALIGN 0x2000u
#define SLAB_PANIC 0x40000u
#define SLAB_ACCOUNT 0x4000000u
struct kmem_cache *kmem_cache_create(const char *name, unsigned int size, unsigned int align, unsigned long flags,
                                     void (*ctor)(void *));
#define kmem_cache_create_usercopy(n, s, a, f, uo, us, c) kmem_cache_create((n), (s), (a), (f), (c))
void kmem_cache_destroy(struct kmem_cache *c);
void *kmem_cache_alloc(struct kmem_cache *c, gfp_t flags);
#define kmem_cache_alloc_node(c, f, n) kmem_cache_alloc((c), (f))
static inline void *kmem_cache_zalloc(struct kmem_cache *c, gfp_t f) { return kmem_cache_alloc(c, f | __GFP_ZERO); }
void kmem_cache_free(struct kmem_cache *c, void *p);

// --- pages -----------------------------------------------------------------------------------------------------------
#define PAGE_ALIGNED(a) IS_ALIGNED((unsigned long)(a), PAGE_SIZE)
#define PAGE_ALIGN(a) ALIGN((a), PAGE_SIZE)
#define offset_in_page(p) ((unsigned long)(p) & ~PAGE_MASK)
#define MAX_ORDER 10
#define MAX_PAGE_ORDER MAX_ORDER
#define HPAGE_SIZE SZ_2M
#define HPAGE_PMD_ORDER 9
struct dev_pagemap;
struct address_space;
struct page {
    unsigned long flags;
    atomic_t _refcount;
    atomic_t _mapcount;
    unsigned long private;
    pgoff_t index;
    struct address_space *mapping;
    struct dev_pagemap *pgmap;
    void *zone_device_data;
    // lkc
    struct lkc_page_run *lkc_run;
    unsigned int lkc_index;
};
struct folio { struct page page; };
#define page_folio(p) ((struct folio *)(p))
#define folio_page(f, n) (&(f)->page + (n))
void *page_address(const struct page *p);
phys_addr_t page_to_phys(const struct page *p);
#define page_to_pfn(p) ((unsigned long)(page_to_phys(p) >> PAGE_SHIFT))
struct page *pfn_to_page(unsigned long pfn);
struct page *virt_to_page(const void *kva);
phys_addr_t virt_to_phys(const void *kva);
void *phys_to_virt(phys_addr_t pa);
#define __phys_to_pfn(pa) ((unsigned long)((pa) >> PAGE_SHIFT))
#define __pfn_to_phys(pfn) ((phys_addr_t)(pfn) << PAGE_SHIFT)
#define PHYS_PFN(pa) __phys_to_pfn(pa)
#define vmalloc_to_page(p) virt_to_page(p)
#define pfn_valid(pfn) (pfn_to_page(pfn) != NULL)
struct page *alloc_pages(gfp_t gfp, unsigned int order);
#define alloc_page(gfp) alloc_pages((gfp), 0)
#define alloc_pages_node(nid, gfp, order) alloc_pages((gfp), (order))
#define __alloc_pages_node(nid, gfp, order) alloc_pages((gfp), (order))
void __free_pages(struct page *p, unsigned int order);
#define __free_page(p) __free_pages((p), 0)
unsigned long __get_free_pages(gfp_t gfp, unsigned int order);
#define __get_free_page(gfp) __get_free_pages((gfp), 0)
void free_pages(unsigned long addr, unsigned int order);
#define free_page(a) free_pages((a), 0)
void get_page(struct page *p);
void put_page(struct page *p);
static inline int page_count(const struct page *p) { return atomic_read(&p->_refcount); }
static inline int page_ref_count(const struct page *p) { return atomic_read(&p->_refcount); }
static inline int page_mapcount(struct page *p) { return atomic_read(&p->_mapcount) + 1; }
static inline int page_to_nid(const struct page *p) { return 0; }
static inline bool PageHighMem(const struct page *p) { return false; }
static inline bool PageCompound(const struct page *p) { return false; }
static inline bool PageReserved(const struct page *p) { return false; }
static inline bool PageLRU(const struct page *p) { return false; }
static inline bool PageAnon(const struct page *p) { return false; }
static inline bool PageSwapCache(const struct page *p) { return false; }
static inline bool PageDirty(const struct page *p) { return false; }
static inline void SetPageDirty(struct page *p) { }
static inline void set_page_dirty(struct page *p) { }
static inline void set_page_dirty_lock(struct page *p) { }
static inline void lock_page(struct page *p) { }
static inline void unlock_page(struct page *p) { }
static inline bool trylock_page(struct page *p) { return true; }
static inline bool is_zone_device_page(const struct page *p) { return false; }
static inline bool is_device_private_page(const struct page *p) { return false; }
static inline bool is_device_coherent_page(const struct page *p) { return false; }
static inline unsigned long compound_order(struct page *p) { return 0; }
static inline unsigned long compound_nr(struct page *p) { return 1; }
static inline struct page *compound_head(struct page *p) { return p; }
#define nth_page(p, n) ((p) + (n))
static inline void set_page_count(struct page *p, int v) { atomic_set(&p->_refcount, v); }
static inline int get_order(unsigned long size) { return size <= PAGE_SIZE ? 0 : fls64((size - 1) >> PAGE_SHIFT); }
bool virt_addr_valid(const void *kva);
#define node_start_pfn(nid) 0ul
#define node_end_pfn(nid) (~0ul >> PAGE_SHIFT)
#define page_private(p) ((p)->private)
#define set_page_private(p, v) ((p)->private = (v))
static inline int folio_nid(const struct folio *f) { return 0; }
static inline long folio_nr_pages(const struct folio *f) { return 1; }
static inline void folio_get(struct folio *f) { get_page(&f->page); }
static inline void folio_put(struct folio *f) { put_page(&f->page); }
static inline void folio_lock(struct folio *f) { }
static inline void folio_unlock(struct folio *f) { }
static inline bool folio_test_swapcache(struct folio *f) { return false; }
static inline bool folio_test_anon(struct folio *f) { return false; }
static inline bool folio_test_lru(struct folio *f) { return false; }
static inline bool folio_test_large(struct folio *f) { return false; }
static inline void folio_mark_dirty(struct folio *f) { }
#define page_mapping(p) ((struct address_space *)NULL)
void *vmap(struct page **pages, unsigned int count, unsigned long flags, pgprot_t prot);
void vunmap(const void *addr);
#define VM_MAP 0x4ul
void clear_page(void *p);
void copy_page(void *to, const void *from);
static inline void *kmap(struct page *p) { return page_address(p); }
static inline void kunmap(struct page *p) { }
static inline void *kmap_atomic(struct page *p) { return page_address(p); }
static inline void kunmap_atomic(void *a) { }
#define kmap_local_page(p) kmap(p)
#define kunmap_local(a) do { (void)(a); } while (0)
static inline void flush_dcache_page(struct page *p) { }

// --- page protection and I/O mappings ---------------------------------------------------------------------------------
#define pgprot_val(p) ((p).pgprot)
#define __pgprot(v) ((pgprot_t){ (v) })
#define PAGE_KERNEL ((pgprot_t){ 0 })
#define PAGE_KERNEL_NC ((pgprot_t){ 1 })
#define PAGE_KERNEL_IO ((pgprot_t){ 1 })
#define pgprot_noncached(p) ((pgprot_t){ 1 })
#define pgprot_writecombine(p) ((pgprot_t){ 2 })
#define pgprot_decrypted(p) (p)
#define pgprot_encrypted(p) (p)
void __iomem *ioremap(phys_addr_t pa, size_t size);
void __iomem *ioremap_cache(phys_addr_t pa, size_t size);
void __iomem *ioremap_wc(phys_addr_t pa, size_t size);
void iounmap(volatile void __iomem *addr);
static inline u32 readl(const volatile void __iomem *a) { return *(const volatile u32 *)a; }
static inline u64 readq(const volatile void __iomem *a) { return *(const volatile u64 *)a; }
static inline void writel(u32 v, volatile void __iomem *a) { *(volatile u32 *)a = v; }
static inline void writeq(u64 v, volatile void __iomem *a) { *(volatile u64 *)a = v; }
#define ioread32(a) readl(a)
#define iowrite32(v, a) writel((v), (a))
static inline void memcpy_toio(volatile void __iomem *d, const void *s, size_t n) { memcpy((void *)d, s, n); }
static inline void memcpy_fromio(void *d, const volatile void __iomem *s, size_t n) { memcpy(d, (const void *)s, n); }
static inline void memset_io(volatile void __iomem *d, int c, size_t n) { memset((void *)d, c, n); }

// --- devices, PCI and DMA --------------------------------------------------------------------------------------------
struct device { void *lkc_service; u64 dma_mask; u64 coherent_dma_mask; int numa_node; };
struct resource { resource_size_t start, end; unsigned long flags; };
struct pci_bus { unsigned char number; };
struct pci_dev {
    struct device dev;
    struct pci_bus *bus;
    unsigned int devfn;
    unsigned short vendor, device;
    struct resource resource[6];
    struct pci_bus lkc_bus;
    unsigned int lkc_domain;
};
#define to_pci_dev(d) container_of((d), struct pci_dev, dev)
#define pci_resource_start(p, b) ((p)->resource[(b)].start)
#define pci_resource_end(p, b) ((p)->resource[(b)].end)
// flags: IORESOURCE_MEM and the BAR's own type bits (PCI_BASE_ADDRESS_MEM_TYPE_64 for a 64-bit one), as Linux keeps them
#define IORESOURCE_MEM 0x00000200
#define PCI_BASE_ADDRESS_MEM_TYPE_64 0x04
#define PCI_BASE_ADDRESS_MEM_PREFETCH 0x08
#define pci_resource_flags(p, b) ((p)->resource[(b)].flags)
#define pci_resource_len(p, b) ((p)->resource[(b)].end ? (p)->resource[(b)].end - (p)->resource[(b)].start + 1 : 0)
#define pci_domain_nr(b) 0
#define PCI_SLOT(devfn) (((devfn) >> 3) & 0x1f)
#define PCI_FUNC(devfn) ((devfn) & 0x07)
#define PCI_DEVFN(s, f) ((((s) & 0x1f) << 3) | ((f) & 0x07))
#define dev_name(d) "nvidia-gpu"
#define dev_err(d, fmt, ...) pr_err(fmt, ##__VA_ARGS__)
#define dev_warn(d, fmt, ...) pr_warn(fmt, ##__VA_ARGS__)
#define dev_info(d, fmt, ...) pr_info(fmt, ##__VA_ARGS__)
#define dev_dbg(d, fmt, ...) pr_debug(fmt, ##__VA_ARGS__)
static inline struct pci_dev *pci_dev_get(struct pci_dev *p) { return p; }
static inline void pci_dev_put(struct pci_dev *p) { }
enum dma_data_direction { DMA_BIDIRECTIONAL = 0, DMA_TO_DEVICE = 1, DMA_FROM_DEVICE = 2, DMA_NONE = 3 };
#define DMA_MAPPING_ERROR (~(dma_addr_t)0)
#define DMA_BIT_MASK(n) (((n) == 64) ? ~0ULL : ((1ULL << (n)) - 1))
#define DMA_ATTR_SKIP_CPU_SYNC (1UL << 5)
dma_addr_t dma_map_page(struct device *d, struct page *p, size_t off, size_t size, enum dma_data_direction dir);
#define dma_map_page_attrs(d, p, o, s, dir, a) dma_map_page((d), (p), (o), (s), (dir))
void dma_unmap_page(struct device *d, dma_addr_t a, size_t size, enum dma_data_direction dir);
#define dma_unmap_page_attrs(d, a, s, dir, at) dma_unmap_page((d), (a), (s), (dir))
dma_addr_t dma_map_resource(struct device *d, phys_addr_t pa, size_t size, enum dma_data_direction dir, unsigned long a);
void dma_unmap_resource(struct device *d, dma_addr_t a, size_t size, enum dma_data_direction dir, unsigned long attrs);
static inline int dma_mapping_error(struct device *d, dma_addr_t a) { return a == DMA_MAPPING_ERROR ? -ENOMEM : 0; }
void *dma_alloc_coherent(struct device *d, size_t size, dma_addr_t *handle, gfp_t gfp);
void dma_free_coherent(struct device *d, size_t size, void *kva, dma_addr_t handle);
static inline phys_addr_t dma_to_phys(struct device *d, dma_addr_t a) { return a; }
static inline u64 dma_get_mask(struct device *d) { return d->dma_mask; }
static inline void dma_sync_single_for_cpu(struct device *d, dma_addr_t a, size_t s, enum dma_data_direction dir) { }
static inline void dma_sync_single_for_device(struct device *d, dma_addr_t a, size_t s, enum dma_data_direction dir) { }
// NVGUVM tells lkc, before nvidia-uvm starts, whether the GPU's bus addresses are physical addresses (NVRM's DMA
// mode "none"). Only then does any DMA mapping succeed; otherwise each answers DMA_MAPPING_ERROR / NULL.
void lkc_dma_init(bool direct);

// scatterlists
struct scatterlist { unsigned long page_link; unsigned int offset, length; dma_addr_t dma_address; unsigned int dma_length; };
struct sg_table { struct scatterlist *sgl; unsigned int nents, orig_nents; };
struct sg_page_iter { struct scatterlist *sg; unsigned int sg_pgoffset; unsigned int __nents; int __pg_advance; };
#define sg_dma_address(sg) ((sg)->dma_address)
#define sg_dma_len(sg) ((sg)->dma_length)
static inline struct page *sg_page(struct scatterlist *sg) { return (struct page *)(sg->page_link & ~3ul); }
static inline bool sg_is_last(struct scatterlist *sg) { return (sg->page_link & 2) != 0; }
static inline struct scatterlist *sg_next(struct scatterlist *sg) { return sg_is_last(sg) ? NULL : sg + 1; }
#define for_each_sg(sglist, sg, nr, i) for ((i) = 0, (sg) = (sglist); (i) < (nr); (i)++, (sg) = sg_next(sg))
#define for_each_sgtable_sg(sgt, sg, i) for_each_sg((sgt)->sgl, sg, (sgt)->orig_nents, i)
int sg_alloc_table_from_pages(struct sg_table *t, struct page **pages, unsigned int n, unsigned int off,
                              unsigned long size, gfp_t gfp);
void sg_free_table(struct sg_table *t);
int dma_map_sgtable(struct device *d, struct sg_table *t, enum dma_data_direction dir, unsigned long attrs);
void dma_unmap_sgtable(struct device *d, struct sg_table *t, enum dma_data_direction dir, unsigned long attrs);
void __sg_page_iter_start(struct sg_page_iter *it, struct scatterlist *sgl, unsigned int nents, unsigned long pgoffset);
bool __sg_page_iter_next(struct sg_page_iter *it);
dma_addr_t sg_page_iter_dma_address(struct sg_page_iter *it);

// --- process memory --------------------------------------------------------------------------------------------------
typedef unsigned long vm_flags_t;
typedef unsigned int vm_fault_t;
#define VM_READ 0x1ul
#define VM_WRITE 0x2ul
#define VM_EXEC 0x4ul
#define VM_SHARED 0x8ul
#define VM_MAYREAD 0x10ul
#define VM_MAYWRITE 0x20ul
#define VM_MAYEXEC 0x40ul
#define VM_MAYSHARE 0x80ul
#define VM_PFNMAP 0x400ul
#define VM_IO 0x4000ul
#define VM_DONTCOPY 0x20000ul
#define VM_DONTEXPAND 0x40000ul
#define VM_MIXEDMAP 0x10000000ul
#define VM_DONTDUMP 0x4000000ul
#define VM_HUGEPAGE 0x20000000ul
#define VM_FAULT_MAJOR 0x4u
#define VM_FAULT_OOM 0x1u
#define VM_FAULT_SIGBUS 0x2u
#define VM_FAULT_NOPAGE 0x100u
#define VM_FAULT_LOCKED 0x200u
#define VM_FAULT_RETRY 0x400u
#define VM_FAULT_SIGSEGV 0x40u
#define VM_FAULT_HWPOISON 0x10u
#define VM_FAULT_ERROR (VM_FAULT_OOM | VM_FAULT_SIGBUS | VM_FAULT_SIGSEGV | VM_FAULT_HWPOISON)
#define FAULT_FLAG_WRITE 0x1u
#define FAULT_FLAG_REMOTE 0x80u
#define FAULT_FLAG_ALLOW_RETRY 0x4u
#define FOLL_WRITE 0x1u
#define FOLL_FORCE 0x10u
#define FOLL_LONGTERM 0x100u
struct file;
struct vm_area_struct;
struct mm_struct {
    struct rw_semaphore mmap_lock;
    atomic_t mm_users;
    atomic_t mm_count;
    struct task_struct *owner;
    unsigned long mmap_base, task_size;
    // lkc: one per process (lkc_mm_get), found by pid while anything holds a user reference
    pid_t lkc_pid;
    struct list_head lkc_link;
};
// The mm of process pid, with a user reference (mm_users) for the caller: the one some holder keeps alive, or a new one.
// NVGUVM holds one per open connection; the mm stays found by pid while nvidia-uvm or a connection holds it. NULL
// without memory.
struct mm_struct *lkc_mm_get(pid_t pid);
void lkc_mm_put(struct mm_struct *mm);
struct vm_operations_struct;
struct vm_area_struct {
    unsigned long vm_start, vm_end;
    struct mm_struct *vm_mm;
    pgprot_t vm_page_prot;
    vm_flags_t vm_flags;
    unsigned long vm_pgoff;
    struct file *vm_file;
    void *vm_private_data;
    const struct vm_operations_struct *vm_ops;
};
struct vm_fault {
    struct vm_area_struct *vma;
    unsigned int flags;
    pgoff_t pgoff;
    unsigned long address;
    struct page *page;
};
struct vm_operations_struct {
    void (*open)(struct vm_area_struct *);
    void (*close)(struct vm_area_struct *);
    vm_fault_t (*fault)(struct vm_fault *);
    vm_fault_t (*page_mkwrite)(struct vm_fault *);
    int (*access)(struct vm_area_struct *, unsigned long, void *, int, int);
    int (*mremap)(struct vm_area_struct *);
};
static inline int vm_fault_to_errno(vm_fault_t f, int foll)
{ return (f & VM_FAULT_OOM) ? -ENOMEM : (f & (VM_FAULT_HWPOISON | VM_FAULT_SIGBUS)) ? -EFAULT : (f & VM_FAULT_SIGSEGV) ? -EFAULT : 0; }
static inline pgprot_t vm_get_page_prot(vm_flags_t f) { return PAGE_KERNEL; }
int remap_pfn_range(struct vm_area_struct *v, unsigned long addr, unsigned long pfn, unsigned long size, pgprot_t prot);
static inline unsigned long vma_pages(struct vm_area_struct *v) { return (v->vm_end - v->vm_start) >> PAGE_SHIFT; }
static inline bool vma_is_anonymous(struct vm_area_struct *v) { return !v->vm_ops; }
// No VMA exists on this platform (see the top of this file): every lookup finds none.
static inline struct vm_area_struct *find_vma(struct mm_struct *mm, unsigned long a) { return NULL; }
static inline struct vm_area_struct *find_vma_intersection(struct mm_struct *mm, unsigned long s, unsigned long e) { return NULL; }
static inline struct vm_area_struct *vma_lookup(struct mm_struct *mm, unsigned long a) { return NULL; }
#define vm_flags_set(v, f) ((v)->vm_flags |= (f))
#define vm_flags_clear(v, f) ((v)->vm_flags &= ~(f))
int vm_insert_page(struct vm_area_struct *v, unsigned long addr, struct page *p);
vm_fault_t vmf_insert_pfn(struct vm_area_struct *v, unsigned long addr, unsigned long pfn);
void zap_vma_ptes(struct vm_area_struct *v, unsigned long addr, unsigned long size);
void unmap_mapping_range(struct address_space *m, loff_t start, loff_t len, int even_cows);
static inline void mmap_read_lock(struct mm_struct *mm) { down_read(&mm->mmap_lock); }
static inline int mmap_read_trylock(struct mm_struct *mm) { return down_read_trylock(&mm->mmap_lock); }
static inline void mmap_read_unlock(struct mm_struct *mm) { up_read(&mm->mmap_lock); }
static inline void mmap_write_lock(struct mm_struct *mm) { down_write(&mm->mmap_lock); }
static inline void mmap_write_unlock(struct mm_struct *mm) { up_write(&mm->mmap_lock); }
static inline void mmap_assert_locked(struct mm_struct *mm) { }
static inline void mmap_assert_write_locked(struct mm_struct *mm) { }
void mmget(struct mm_struct *mm);
bool mmget_not_zero(struct mm_struct *mm);
void mmput(struct mm_struct *mm);
#define mmput_async(mm) mmput(mm)
void mmgrab(struct mm_struct *mm);
void mmdrop(struct mm_struct *mm);
struct mm_struct *get_task_mm(struct task_struct *t);
// pinning user pages: no user memory is pinned by nvidia-uvm here (no HMM/ATS, no pageable access): -EFAULT, as Linux
// answers for an address with no mapping.
long pin_user_pages(unsigned long start, unsigned long n, unsigned int gup, struct page **pages);
long get_user_pages(unsigned long start, unsigned long n, unsigned int gup, struct page **pages);
long get_user_pages_remote(struct mm_struct *mm, unsigned long start, unsigned long n, unsigned int gup,
                           struct page **pages, int *locked);
long pin_user_pages_remote(struct mm_struct *mm, unsigned long start, unsigned long n, unsigned int gup,
                           struct page **pages, int *locked);
void unpin_user_page(struct page *p);
vm_fault_t handle_mm_fault(struct vm_area_struct *v, unsigned long addr, unsigned int flags, void *regs);
unsigned long copy_from_user(void *to, const void __user *from, unsigned long n);
unsigned long copy_to_user(void __user *to, const void *from, unsigned long n);
#define access_ok(p, n) 1
#define untagged_addr(a) (a)
#define TASK_SIZE (1ul << 47)

// files: nvidia-uvm only compares the struct file of /dev/nvidia-uvm and reads its private data.
struct inode;
struct file { void *private_data; const struct file_operations *f_op; struct address_space *f_mapping; atomic_long_t f_count; };
struct file_operations;
struct file *fget(unsigned int fd);
void fput(struct file *f);
static inline struct file *get_file(struct file *f) { atomic_long_inc(&f->f_count); return f; }
// NVGUVM's side: a struct file opened on a registered minor (its fops->open called; NULL and *err on failure; the
// caller holds the one reference), and the per-process table that fget reads: fd is the number the process uses for
// that file. The table holds its own reference; the last fput calls fops->release and frees the file.
struct file *lkc_file_open(unsigned int minor, int *err);
int lkc_fd_install(pid_t pid, int fd, struct file *f);
void lkc_fd_remove(pid_t pid, int fd);
#define file_inode(f) ((struct inode *)NULL)

// memory cgroups, policies and migration: none on this platform
struct mem_cgroup;
struct mempolicy { unsigned short mode; nodemask_t nodes; int home_node; };
#define MPOL_DEFAULT 0
#define MPOL_PREFERRED 1
#define MPOL_BIND 2
#define MPOL_INTERLEAVE 3
#define MPOL_LOCAL 4
#define MPOL_PREFERRED_MANY 5
static inline struct mempolicy *get_vma_policy_lkc(void) { return NULL; }
