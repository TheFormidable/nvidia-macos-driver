/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// lkc mm (lkc_mm.h): kernel allocations, pages, kernel mappings, DMA, user copies, mm_structs and files.
// Every allocation may sleep (the macOS allocators do): one asked for while interrupts are off (under an lkc spin
// lock, or with GFP_ATOMIC in such a section) fails, as an atomic allocation may on Linux, and is logged.
#include "lkc.h"
#include "lkc_iokit.h"

static bool lkc_cannot_sleep(const char *what, size_t size)
{
    if (!irqs_disabled() && !lkc_in_interrupt()) return false;
    static int said;
    if (said++ < 8) printk(KERN_ERR "lkc: %s of %zu bytes with interrupts off: refused (no atomic allocator)\n", what, size);
    return true;
}

// --- kmalloc: IOMalloc with a header in front of the object -----------------------------------------------------------
#define LKC_KM_MAGIC 0x6c6b632d6b6d616cull   // "lkc-kmal"
struct lkc_km_hdr { u64 magic; void *base; size_t total; size_t size; };   // 32 bytes, just below the object

static void *lkc_alloc(size_t size, size_t align, gfp_t gfp)
{
    if (!size) return ZERO_SIZE_PTR;
    if (lkc_cannot_sleep("kmalloc", size)) return NULL;
    if (align < sizeof(struct lkc_km_hdr)) align = sizeof(struct lkc_km_hdr);
    if (size > SIZE_MAX - sizeof(struct lkc_km_hdr) - align) return NULL;
    size_t total = size + sizeof(struct lkc_km_hdr) + align - 1;
    void *base = IOMalloc(total);
    if (!base) {
        if (!(gfp & __GFP_NOWARN)) printk(KERN_WARNING "lkc: kmalloc of %zu bytes failed\n", size);
        return NULL;
    }
    uintptr_t p = ALIGN((uintptr_t)base + sizeof(struct lkc_km_hdr), align);
    struct lkc_km_hdr *h = (struct lkc_km_hdr *)p - 1;
    h->magic = LKC_KM_MAGIC;
    h->base = base;
    h->total = total;
    h->size = size;
    if (gfp & __GFP_ZERO) memset((void *)p, 0, size);
    return (void *)p;
}

static struct lkc_km_hdr *lkc_km_hdr_of(const void *p)
{
    struct lkc_km_hdr *h = (struct lkc_km_hdr *)p - 1;
    if (h->magic != LKC_KM_MAGIC) {
        // not an lkc allocation, or a freed one: Linux would corrupt its heap here; lkc leaks it and says so
        printk(KERN_ERR "lkc: free of %p, which kmalloc did not return (or already freed); left alone\n", p);
        dump_stack();
        return NULL;
    }
    return h;
}

// Linux aligns a power-of-two kmalloc to its size (up to a page); nvidia-uvm's structures may count on it.
void *kmalloc(size_t size, gfp_t flags)
{
    size_t align = is_power_of_2(size) ? min_t(size_t, size, PAGE_SIZE) : 16;
    return lkc_alloc(size, align, flags);
}

void kfree(const void *p)
{
    if (ZERO_OR_NULL_PTR(p)) return;
    struct lkc_km_hdr *h = lkc_km_hdr_of(p);
    if (!h) return;
    void *base = h->base;
    size_t total = h->total;
    h->magic = 0;
    IOFree(base, total);
}

size_t ksize(const void *p)
{
    if (ZERO_OR_NULL_PTR(p)) return 0;
    struct lkc_km_hdr *h = lkc_km_hdr_of(p);
    return h ? h->size : 0;
}

void *krealloc(const void *p, size_t size, gfp_t flags)
{
    if (ZERO_OR_NULL_PTR(p)) return kmalloc(size, flags);
    if (!size) { kfree(p); return ZERO_SIZE_PTR; }
    size_t old = ksize(p);
    if (size <= old) return (void *)p;
    void *n = kmalloc(size, flags & ~__GFP_ZERO);
    if (!n) return NULL;   // Linux keeps p on failure
    memcpy(n, p, old);
    if (flags & __GFP_ZERO) memset((char *)n + old, 0, size - old);
    kfree(p);
    return n;
}

// --- kmem caches: each object its own kmalloc, aligned as the cache asks ----------------------------------------------
struct kmem_cache { char name[48]; unsigned int size, align; void (*ctor)(void *); };

struct kmem_cache *kmem_cache_create(const char *name, unsigned int size, unsigned int align, unsigned long flags,
                                     void (*ctor)(void *))
{
    struct kmem_cache *c = kzalloc(sizeof(*c), GFP_KERNEL);
    if (!c) {
        if (flags & SLAB_PANIC) panic("lkc: kmem_cache_create %s", name);
        return NULL;
    }
    strscpy(c->name, name, sizeof(c->name));
    c->size = size;
    c->align = max_t(unsigned int, align, (flags & SLAB_HWCACHE_ALIGN) ? 64u : 16u);
    c->ctor = ctor;
    return c;
}

void kmem_cache_destroy(struct kmem_cache *c) { kfree(c); }

void *kmem_cache_alloc(struct kmem_cache *c, gfp_t flags)
{
    void *p = lkc_alloc(c->size, c->align, flags);
    if (p && c->ctor) c->ctor(p);
    return p;
}

void kmem_cache_free(struct kmem_cache *c, void *p) { kfree(p); }

// --- pages: runs of wired, contiguous, kernel-mapped memory -----------------------------------------------------------
struct lkc_page_run {
    struct rb_node by_pa, by_kva;
    void *handle;          // lkc_iokit's
    u8 *kva;
    phys_addr_t pa;
    unsigned int npages, order;
    bool compound;
    struct page pages[];
};

static spinlock_t lkc_runs_lock;
static struct rb_root lkc_runs_pa = RB_ROOT, lkc_runs_kva = RB_ROOT;

static void lkc_run_link(struct lkc_page_run *r)
{
    struct rb_node **l, *parent;
    lkc_spin_lock(&lkc_runs_lock);
    for (l = &lkc_runs_pa.rb_node, parent = NULL; *l; ) {
        parent = *l;
        l = r->pa < rb_entry(parent, struct lkc_page_run, by_pa)->pa ? &parent->rb_left : &parent->rb_right;
    }
    rb_link_node(&r->by_pa, parent, l);
    rb_insert_color(&r->by_pa, &lkc_runs_pa);
    for (l = &lkc_runs_kva.rb_node, parent = NULL; *l; ) {
        parent = *l;
        l = r->kva < rb_entry(parent, struct lkc_page_run, by_kva)->kva ? &parent->rb_left : &parent->rb_right;
    }
    rb_link_node(&r->by_kva, parent, l);
    rb_insert_color(&r->by_kva, &lkc_runs_kva);
    lkc_spin_unlock(&lkc_runs_lock);
}

// The run holding physical address pa (by_pa) or kernel address kva (by_kva), or NULL.
static struct lkc_page_run *lkc_run_find(u64 a, bool by_pa)
{
    struct lkc_page_run *found = NULL;
    lkc_spin_lock(&lkc_runs_lock);
    struct rb_node *n = by_pa ? lkc_runs_pa.rb_node : lkc_runs_kva.rb_node;
    while (n) {
        struct lkc_page_run *r = by_pa ? rb_entry(n, struct lkc_page_run, by_pa) : rb_entry(n, struct lkc_page_run, by_kva);
        u64 start = by_pa ? (u64)r->pa : (u64)(uintptr_t)r->kva;
        if (a < start) n = n->rb_left;
        else if (a >= start + ((u64)r->npages << PAGE_SHIFT)) n = n->rb_right;
        else { found = r; break; }
    }
    lkc_spin_unlock(&lkc_runs_lock);
    return found;
}

static void lkc_run_free(struct lkc_page_run *r)
{
    lkc_spin_lock(&lkc_runs_lock);
    rb_erase(&r->by_pa, &lkc_runs_pa);
    rb_erase(&r->by_kva, &lkc_runs_kva);
    lkc_spin_unlock(&lkc_runs_lock);
    lkc_io_contig_free(r->handle);
    kfree(r);
}

struct page *alloc_pages(gfp_t gfp, unsigned int order)
{
    if (order > MAX_ORDER) return NULL;
    const unsigned int n = 1u << order;
    if (lkc_cannot_sleep("alloc_pages", (size_t)n << PAGE_SHIFT)) return NULL;
    struct lkc_page_run *r = kzalloc(sizeof(*r) + n * sizeof(struct page), gfp & ~__GFP_ZERO);
    if (!r) return NULL;
    void *kva;
    u64 pa;
    r->handle = lkc_io_contig_alloc((u64)n << PAGE_SHIFT, (gfp & (__GFP_DMA | __GFP_DMA32)) != 0, &kva, &pa);
    if (!r->handle) {
        if (!(gfp & __GFP_NOWARN)) printk(KERN_WARNING "lkc: alloc_pages order %u failed\n", order);
        kfree(r);
        return NULL;
    }
    r->kva = kva;
    r->pa = pa;
    r->npages = n;
    r->order = order;
    r->compound = (gfp & __GFP_COMP) != 0;
    for (unsigned int i = 0; i < n; i++) {
        struct page *p = &r->pages[i];
        atomic_set(&p->_refcount, i == 0 ? 1 : 0);   // as Linux: the head holds the allocation's reference
        atomic_set(&p->_mapcount, -1);
        p->lkc_run = r;
        p->lkc_index = i;
    }
    if (gfp & __GFP_ZERO) memset(kva, 0, (size_t)n << PAGE_SHIFT);
    lkc_run_link(r);
    return &r->pages[0];
}

// The page whose count governs p: the head of a compound run, else p itself.
static struct page *lkc_ref_page(struct page *p)
{
    return p->lkc_run->compound ? &p->lkc_run->pages[0] : p;
}

static void lkc_page_ref_drop(struct page *p)
{
    struct page *h = lkc_ref_page(p);
    int c = atomic_dec_return(&h->_refcount);
    if (c > 0) return;
    if (c < 0 || h != &h->lkc_run->pages[0]) {
        // a count below zero, or a lone tail page of a non-compound run (only part of a run cannot be returned)
        printk(KERN_ERR "lkc: page %u of a run dropped to %d references; run kept\n", h->lkc_index, c);
        dump_stack();
        return;
    }
    lkc_run_free(h->lkc_run);
}

void __free_pages(struct page *p, unsigned int order)
{
    if (!p) return;
    if (p != &p->lkc_run->pages[0] || order != p->lkc_run->order)
        printk(KERN_ERR "lkc: __free_pages(page %u, order %u) of an order-%u run\n", p->lkc_index, order,
               p->lkc_run->order);
    lkc_page_ref_drop(p);
}

unsigned long __get_free_pages(gfp_t gfp, unsigned int order)
{
    struct page *p = alloc_pages(gfp, order);
    return p ? (unsigned long)page_address(p) : 0;
}

void free_pages(unsigned long addr, unsigned int order)
{
    if (addr) __free_pages(virt_to_page((void *)addr), order);
}

void get_page(struct page *p) { atomic_inc(&lkc_ref_page(p)->_refcount); }
void put_page(struct page *p) { lkc_page_ref_drop(p); }
void unpin_user_page(struct page *p) { put_page(p); }

void *page_address(const struct page *p) { return p->lkc_run->kva + ((size_t)p->lkc_index << PAGE_SHIFT); }
phys_addr_t page_to_phys(const struct page *p) { return p->lkc_run->pa + ((phys_addr_t)p->lkc_index << PAGE_SHIFT); }

struct page *pfn_to_page(unsigned long pfn)
{
    struct lkc_page_run *r = lkc_run_find((u64)pfn << PAGE_SHIFT, true);
    return r ? &r->pages[pfn - (r->pa >> PAGE_SHIFT)] : NULL;
}

struct page *virt_to_page(const void *kva)
{
    struct lkc_page_run *r = lkc_run_find((u64)(uintptr_t)kva, false);
    return r ? &r->pages[((const u8 *)kva - r->kva) >> PAGE_SHIFT] : NULL;
}

bool virt_addr_valid(const void *kva) { return lkc_run_find((u64)(uintptr_t)kva, false) != NULL; }

phys_addr_t virt_to_phys(const void *kva)
{
    struct lkc_page_run *r = lkc_run_find((u64)(uintptr_t)kva, false);
    if (!r) {
        printk(KERN_ERR "lkc: virt_to_phys(%p): not lkc page memory\n", kva);
        return 0;
    }
    return r->pa + (phys_addr_t)((const u8 *)kva - r->kva);
}

void *phys_to_virt(phys_addr_t pa)
{
    struct lkc_page_run *r = lkc_run_find(pa, true);
    return r ? r->kva + (pa - r->pa) : NULL;
}

void clear_page(void *p) { memset(p, 0, PAGE_SIZE); }
void copy_page(void *to, const void *from) { memcpy(to, from, PAGE_SIZE); }

// --- kernel mappings: vmap and ioremap --------------------------------------------------------------------------------
struct lkc_kmap { struct list_head link; void *handle; u8 *kva; size_t size; };
static spinlock_t lkc_kmaps_lock;
static LIST_HEAD(lkc_kmaps);

static void *lkc_kmap_add(const u64 *pa, const u64 *len, unsigned int n, int cache, size_t size)
{
    struct lkc_kmap *m = kzalloc(sizeof(*m), GFP_KERNEL);
    if (!m) return NULL;
    void *kva;
    m->handle = lkc_io_map_phys(pa, len, n, cache, &kva);
    if (!m->handle) { kfree(m); return NULL; }
    m->kva = kva;
    m->size = size;
    lkc_spin_lock(&lkc_kmaps_lock);
    list_add(&m->link, &lkc_kmaps);
    lkc_spin_unlock(&lkc_kmaps_lock);
    return kva;
}

static void lkc_kmap_remove(const void *addr, const char *what)
{
    struct lkc_kmap *m, *found = NULL;
    lkc_spin_lock(&lkc_kmaps_lock);
    list_for_each_entry(m, &lkc_kmaps, link) {
        if ((const u8 *)addr >= m->kva && (const u8 *)addr < m->kva + m->size) { found = m; list_del(&m->link); break; }
    }
    lkc_spin_unlock(&lkc_kmaps_lock);
    if (!found) { printk(KERN_ERR "lkc: %s(%p): no such mapping\n", what, addr); return; }
    lkc_io_unmap(found->handle);
    kfree(found);
}

static int lkc_cache_of(pgprot_t prot)
{
    return pgprot_val(prot) == 1 ? LKC_IO_CACHE_UNCACHED : pgprot_val(prot) == 2 ? LKC_IO_CACHE_WC : LKC_IO_CACHE_DEFAULT;
}

void *vmap(struct page **pages, unsigned int count, unsigned long flags, pgprot_t prot)
{
    if (!count || lkc_cannot_sleep("vmap", (size_t)count << PAGE_SHIFT)) return NULL;
    u64 *pa = kmalloc_array(count, sizeof(u64), GFP_KERNEL), *len = kmalloc_array(count, sizeof(u64), GFP_KERNEL);
    void *kva = NULL;
    if (!pa || !len) goto out;
    unsigned int n = 0;
    for (unsigned int i = 0; i < count; i++) {   // physically adjacent pages make one range
        u64 a = page_to_phys(pages[i]);
        if (n && pa[n - 1] + len[n - 1] == a) len[n - 1] += PAGE_SIZE;
        else { pa[n] = a; len[n] = PAGE_SIZE; n++; }
    }
    kva = lkc_kmap_add(pa, len, n, lkc_cache_of(prot), (size_t)count << PAGE_SHIFT);
out:
    kfree(pa);
    kfree(len);
    return kva;
}

void vunmap(const void *addr) { if (addr) lkc_kmap_remove(addr, "vunmap"); }

static void __iomem *lkc_ioremap(phys_addr_t pa, size_t size, int cache)
{
    if (!size || lkc_cannot_sleep("ioremap", size)) return NULL;
    u64 base = pa & ~(u64)(PAGE_SIZE - 1), len = PAGE_ALIGN(pa + size) - base;
    u8 *kva = lkc_kmap_add(&base, &len, 1, cache, len);
    return kva ? (void __iomem *)(kva + (pa - base)) : NULL;
}

void __iomem *ioremap(phys_addr_t pa, size_t size) { return lkc_ioremap(pa, size, LKC_IO_CACHE_UNCACHED); }
void __iomem *ioremap_cache(phys_addr_t pa, size_t size) { return lkc_ioremap(pa, size, LKC_IO_CACHE_DEFAULT); }
void __iomem *ioremap_wc(phys_addr_t pa, size_t size) { return lkc_ioremap(pa, size, LKC_IO_CACHE_WC); }
void iounmap(volatile void __iomem *addr) { if (addr) lkc_kmap_remove((const void *)addr, "iounmap"); }

// --- DMA: direct only -------------------------------------------------------------------------------------------------
static bool lkc_dma_direct;

void lkc_dma_init(bool direct) { lkc_dma_direct = direct; }

static dma_addr_t lkc_dma_addr(struct device *d, u64 pa, size_t size)
{
    if (!lkc_dma_direct) return DMA_MAPPING_ERROR;
    const u64 mask = d && d->dma_mask ? d->dma_mask : ~0ull;
    if (pa + size - 1 > mask) {
        printk(KERN_ERR "lkc: DMA to 0x%llx+%zu outside the device mask 0x%llx\n", pa, size, mask);
        return DMA_MAPPING_ERROR;
    }
    return pa;
}

dma_addr_t dma_map_page(struct device *d, struct page *p, size_t off, size_t size, enum dma_data_direction dir)
{
    return lkc_dma_addr(d, page_to_phys(p) + off, size);
}

void dma_unmap_page(struct device *d, dma_addr_t a, size_t size, enum dma_data_direction dir) { }

dma_addr_t dma_map_resource(struct device *d, phys_addr_t pa, size_t size, enum dma_data_direction dir, unsigned long a)
{
    return lkc_dma_addr(d, pa, size);
}

void dma_unmap_resource(struct device *d, dma_addr_t a, size_t size, enum dma_data_direction dir, unsigned long attrs) { }

void *dma_alloc_coherent(struct device *d, size_t size, dma_addr_t *handle, gfp_t gfp)
{
    if (!lkc_dma_direct) return NULL;
    if (d && d->coherent_dma_mask && d->coherent_dma_mask <= 0xFFFFFFFFull) gfp |= __GFP_DMA32;
    struct page *p = alloc_pages(gfp | __GFP_ZERO, (unsigned int)get_order(size));   // Linux zeroes coherent memory
    if (!p) return NULL;
    const u64 mask = d && d->coherent_dma_mask ? d->coherent_dma_mask : ~0ull;
    if (page_to_phys(p) + size - 1 > mask) {
        __free_pages(p, (unsigned int)get_order(size));
        return NULL;
    }
    *handle = page_to_phys(p);
    return page_address(p);
}

void dma_free_coherent(struct device *d, size_t size, void *kva, dma_addr_t handle)
{
    struct page *p = virt_to_page(kva);
    if (!p || page_to_phys(p) != handle) {
        printk(KERN_ERR "lkc: dma_free_coherent(%p, 0x%llx): not a coherent allocation\n", kva, (u64)handle);
        return;
    }
    __free_pages(p, (unsigned int)get_order(size));
}

// --- user memory -------------------------------------------------------------------------------------------------------
// The calling process's memory, as Linux: the number of bytes not copied (a failed copy_from_user zeroes the rest).
unsigned long copy_from_user(void *to, const void __user *from, unsigned long n)
{
    if (!n) return 0;
    if (copyin((user_addr_t)(uintptr_t)from, to, n) == 0) return 0;
    memset(to, 0, n);
    return n;
}

unsigned long copy_to_user(void __user *to, const void *from, unsigned long n)
{
    if (!n) return 0;
    return copyout(from, (user_addr_t)(uintptr_t)to, n) == 0 ? 0 : n;
}

// No VMA exists here (lkc_mm.h), so no user page can be found, faulted, pinned or mapped.
long pin_user_pages(unsigned long start, unsigned long n, unsigned int gup, struct page **pages) { return -EFAULT; }
long get_user_pages(unsigned long start, unsigned long n, unsigned int gup, struct page **pages) { return -EFAULT; }
long get_user_pages_remote(struct mm_struct *mm, unsigned long start, unsigned long n, unsigned int gup,
                           struct page **pages, int *locked) { return -EFAULT; }
long pin_user_pages_remote(struct mm_struct *mm, unsigned long start, unsigned long n, unsigned int gup,
                           struct page **pages, int *locked) { return -EFAULT; }
vm_fault_t handle_mm_fault(struct vm_area_struct *v, unsigned long addr, unsigned int flags, void *regs)
{ return VM_FAULT_SIGSEGV; }
int vm_insert_page(struct vm_area_struct *v, unsigned long addr, struct page *p) { return -EFAULT; }
int remap_pfn_range(struct vm_area_struct *v, unsigned long addr, unsigned long pfn, unsigned long size, pgprot_t prot)
{ return -EFAULT; }
vm_fault_t vmf_insert_pfn(struct vm_area_struct *v, unsigned long addr, unsigned long pfn) { return VM_FAULT_SIGBUS; }
void zap_vma_ptes(struct vm_area_struct *v, unsigned long addr, unsigned long size) { }
// No CPU mapping of the file exists, so there is nothing to unmap.
void unmap_mapping_range(struct address_space *m, loff_t start, loff_t len, int even_cows) { }

// --- mm_structs: one per process ---------------------------------------------------------------------------------------
static DEFINE_MUTEX(lkc_mms_lock);
static LIST_HEAD(lkc_mms);

struct mm_struct *lkc_mm_get(pid_t pid)
{
    struct mm_struct *mm;
    mutex_lock(&lkc_mms_lock);
    list_for_each_entry(mm, &lkc_mms, lkc_link) {
        // one whose last user is leaving (mm_users 0, mmput about to unlink it) is not handed out again
        if (mm->lkc_pid == pid && mmget_not_zero(mm)) { mutex_unlock(&lkc_mms_lock); return mm; }
    }
    mm = kzalloc(sizeof(*mm), GFP_KERNEL);
    if (mm) {
        init_rwsem(&mm->mmap_lock);
        atomic_set(&mm->mm_users, 1);   // the caller's
        atomic_set(&mm->mm_count, 1);   // held by the users together
        mm->lkc_pid = pid;
        mm->task_size = TASK_SIZE;
        list_add(&mm->lkc_link, &lkc_mms);
    }
    mutex_unlock(&lkc_mms_lock);
    return mm;
}

void mmgrab(struct mm_struct *mm) { atomic_inc(&mm->mm_count); }
void mmdrop(struct mm_struct *mm) { if (atomic_dec_and_test(&mm->mm_count)) kfree(mm); }
void mmget(struct mm_struct *mm) { atomic_inc(&mm->mm_users); }
bool mmget_not_zero(struct mm_struct *mm) { return atomic_inc_not_zero(&mm->mm_users); }

void mmput(struct mm_struct *mm)
{
    if (!atomic_dec_and_test(&mm->mm_users)) return;
    mutex_lock(&lkc_mms_lock);
    list_del(&mm->lkc_link);
    mutex_unlock(&lkc_mms_lock);
    mmdrop(mm);
}

void lkc_mm_put(struct mm_struct *mm) { mmput(mm); }

struct mm_struct *get_task_mm(struct task_struct *t)
{
    struct mm_struct *mm = t->mm;
    return mm && mmget_not_zero(mm) ? mm : NULL;
}

// --- files and the per-process fd table -------------------------------------------------------------------------------
#define LKC_MAX_MINORS 4
static struct inode lkc_inodes[LKC_MAX_MINORS];

struct file *lkc_file_open(unsigned int minor, int *err)
{
    const struct file_operations *fops = minor < LKC_MAX_MINORS ? lkc_chrdev_fops(minor) : NULL;
    if (!fops) { *err = -ENODEV; return NULL; }
    struct inode *ino = &lkc_inodes[minor];
    ino->i_mapping = &ino->i_data;
    ino->i_rdev = MKDEV(0, (int)minor);
    struct file *f = kzalloc(sizeof(*f), GFP_KERNEL);
    if (!f) { *err = -ENOMEM; return NULL; }
    f->f_op = fops;
    f->f_mapping = ino->i_mapping;
    atomic_long_set(&f->f_count, 1);
    int r = fops->open ? fops->open(ino, f) : 0;
    if (r) { kfree(f); *err = r; return NULL; }
    *err = 0;
    return f;
}

void fput(struct file *f)
{
    if (!f || !atomic_long_dec_and_test(&f->f_count)) return;
    if (f->f_op->release) {
        unsigned int minor = 0;
        for (unsigned int i = 0; i < LKC_MAX_MINORS; i++) if (lkc_chrdev_fops(i) == f->f_op) { minor = i; break; }
        f->f_op->release(&lkc_inodes[minor], f);
    }
    kfree(f);
}

struct lkc_fd { struct list_head link; pid_t pid; int fd; struct file *file; };
static DEFINE_MUTEX(lkc_fds_lock);
static LIST_HEAD(lkc_fds);

int lkc_fd_install(pid_t pid, int fd, struct file *f)
{
    struct lkc_fd *e;
    mutex_lock(&lkc_fds_lock);
    list_for_each_entry(e, &lkc_fds, link) {
        if (e->pid == pid && e->fd == fd) { mutex_unlock(&lkc_fds_lock); return -EBUSY; }
    }
    e = kzalloc(sizeof(*e), GFP_KERNEL);
    if (!e) { mutex_unlock(&lkc_fds_lock); return -ENOMEM; }
    e->pid = pid;
    e->fd = fd;
    e->file = get_file(f);
    list_add(&e->link, &lkc_fds);
    mutex_unlock(&lkc_fds_lock);
    return 0;
}

void lkc_fd_remove(pid_t pid, int fd)
{
    struct lkc_fd *e, *found = NULL;
    mutex_lock(&lkc_fds_lock);
    list_for_each_entry(e, &lkc_fds, link) {
        if (e->pid == pid && e->fd == fd) { found = e; list_del(&e->link); break; }
    }
    mutex_unlock(&lkc_fds_lock);
    if (found) { fput(found->file); kfree(found); }
}

// The file the calling process registered under fd, with a new reference; NULL if none (as for a closed fd).
struct file *fget(unsigned int fd)
{
    struct lkc_fd *e;
    struct file *f = NULL;
    const pid_t pid = current->tgid;
    mutex_lock(&lkc_fds_lock);
    list_for_each_entry(e, &lkc_fds, link) {
        if (e->pid == pid && e->fd == (int)fd) { f = get_file(e->file); break; }
    }
    mutex_unlock(&lkc_fds_lock);
    return f;
}
