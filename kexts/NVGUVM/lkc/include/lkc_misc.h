/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// lkc misc: red-black and radix trees, the character device nvidia-uvm registers, inodes and address spaces, procfs
// (absent: CONFIG_PROC_FS off), and the module entry points.
#pragma once

// --- red-black trees (lib/rbtree.c semantics; lkc_tree.c) ------------------------------------------------------------
struct rb_node { unsigned long __rb_parent_color; struct rb_node *rb_right, *rb_left; } __attribute__((aligned(sizeof(long))));
struct rb_root { struct rb_node *rb_node; };
struct rb_root_cached { struct rb_root rb_root; struct rb_node *rb_leftmost; };
#define RB_ROOT (struct rb_root){ NULL }
#define RB_ROOT_CACHED (struct rb_root_cached){ { NULL }, NULL }
#define rb_parent(r) ((struct rb_node *)((r)->__rb_parent_color & ~3ul))
#define rb_entry(ptr, type, member) container_of(ptr, type, member)
#define rb_entry_safe(ptr, type, member) ({ __typeof__(ptr) ____p = (ptr); ____p ? rb_entry(____p, type, member) : NULL; })
#define RB_EMPTY_ROOT(root) (READ_ONCE((root)->rb_node) == NULL)
#define RB_EMPTY_NODE(node) ((node)->__rb_parent_color == (unsigned long)(node))
#define RB_CLEAR_NODE(node) ((node)->__rb_parent_color = (unsigned long)(node))
static inline void rb_link_node(struct rb_node *node, struct rb_node *parent, struct rb_node **link)
{ node->__rb_parent_color = (unsigned long)parent; node->rb_left = node->rb_right = NULL; *link = node; }
void rb_insert_color(struct rb_node *node, struct rb_root *root);
void rb_erase(struct rb_node *node, struct rb_root *root);
struct rb_node *rb_first(const struct rb_root *root);
struct rb_node *rb_last(const struct rb_root *root);
struct rb_node *rb_next(const struct rb_node *node);
struct rb_node *rb_prev(const struct rb_node *node);
void rb_replace_node(struct rb_node *victim, struct rb_node *n, struct rb_root *root);

// --- radix tree: a sorted map from unsigned long to pointer (lkc_tree.c) ----------------------------------------------
struct radix_tree_root { struct rb_root lkc_map; gfp_t gfp; };
#define RADIX_TREE_INIT(name, mask) { { NULL }, (mask) }
#define RADIX_TREE(name, mask) struct radix_tree_root name = RADIX_TREE_INIT(name, mask)
#define INIT_RADIX_TREE(root, mask) do { (root)->lkc_map.rb_node = NULL; (root)->gfp = (mask); } while (0)
int radix_tree_insert(struct radix_tree_root *root, unsigned long index, void *item);
void *radix_tree_lookup(const struct radix_tree_root *root, unsigned long index);
void *radix_tree_delete(struct radix_tree_root *root, unsigned long index);
static inline int radix_tree_preload(gfp_t g) { return 0; }
static inline void radix_tree_preload_end(void) { }
static inline bool radix_tree_empty(const struct radix_tree_root *root) { return RB_EMPTY_ROOT(&root->lkc_map); }
struct radix_tree_iter { unsigned long index; const struct radix_tree_root *lkc_root; };
void **lkc_radix_iter_first(const struct radix_tree_root *root, struct radix_tree_iter *iter, unsigned long start);
void **lkc_radix_iter_next(struct radix_tree_iter *iter);
#define radix_tree_for_each_slot(slot, root, iter, start) \
    for ((slot) = lkc_radix_iter_first((root), (iter), (start)); (slot); (slot) = lkc_radix_iter_next(iter))
#define radix_tree_deref_slot(slot) (*(slot))
#define radix_tree_exception(arg) 0
#define radix_tree_deref_retry(arg) 0

// --- character device, inodes, address spaces ------------------------------------------------------------------------
#define MINORBITS 20
#define MINORMASK ((1u << MINORBITS) - 1)
#define MAJOR(dev) ((unsigned int)((dev) >> MINORBITS))
#define MINOR(dev) ((unsigned int)((dev) & MINORMASK))
#define MKDEV(ma, mi) (((ma) << MINORBITS) | (mi))
struct address_space_operations;
struct address_space { struct inode *host; const struct address_space_operations *a_ops; void *private_data; };
struct inode { struct address_space *i_mapping; struct address_space i_data; dev_t i_rdev; };
struct poll_table_struct;
struct file_operations {
    struct module *owner;
    int (*open)(struct inode *, struct file *);
    int (*release)(struct inode *, struct file *);
    long (*unlocked_ioctl)(struct file *, unsigned int, unsigned long);
    long (*compat_ioctl)(struct file *, unsigned int, unsigned long);
    int (*mmap)(struct file *, struct vm_area_struct *);
    unsigned int (*poll)(struct file *, struct poll_table_struct *);
    loff_t (*llseek)(struct file *, loff_t, int);
    ssize_t (*read)(struct file *, char __user *, size_t, loff_t *);
    ssize_t (*write)(struct file *, const char __user *, size_t, loff_t *);
    unsigned long (*get_unmapped_area)(struct file *, unsigned long, unsigned long, unsigned long, unsigned long);
};
struct cdev { const struct file_operations *ops; struct module *owner; dev_t dev; unsigned int count; };
void cdev_init(struct cdev *c, const struct file_operations *fops);
int cdev_add(struct cdev *c, dev_t dev, unsigned int count);
void cdev_del(struct cdev *c);
int alloc_chrdev_region(dev_t *dev, unsigned int baseminor, unsigned int count, const char *name);
void unregister_chrdev_region(dev_t dev, unsigned int count);
// the file operations nvidia-uvm registered (cdev_add) at its minor: what NVGUVM's user client calls
const struct file_operations *lkc_chrdev_fops(unsigned int minor);
static inline void address_space_init_once(struct address_space *m) { memset(m, 0, sizeof(*m)); }
#define noop_llseek NULL
#define nonseekable_open(i, f) 0

// --- procfs: lkc keeps every entry nvidia-uvm creates (name, parent, operations, data) in its own table, so creating
// one succeeds as on Linux; no entry is reachable from user space -------------------------------------------------------
#define S_IFMT  0170000
#define S_IFDIR 0040000
#define S_IFREG 0100000
#define S_IFLNK 0120000
#define S_IRUSR 00400
#define S_IWUSR 00200
#define S_IXUSR 00100
#define S_IRUGO 00444
#define S_IWUGO 00222
#define S_IXUGO 00111
struct proc_dir_entry;
struct seq_file { char *buf; size_t size, count; loff_t index; void *private; const struct seq_operations *op; };
struct seq_operations { void *(*start)(struct seq_file *, loff_t *); void (*stop)(struct seq_file *, void *);
                        void *(*next)(struct seq_file *, void *, loff_t *); int (*show)(struct seq_file *, void *); };
struct proc_ops {
    int (*proc_open)(struct inode *, struct file *);
    ssize_t (*proc_read)(struct file *, char __user *, size_t, loff_t *);
    ssize_t (*proc_write)(struct file *, const char __user *, size_t, loff_t *);
    loff_t (*proc_lseek)(struct file *, loff_t, int);
    int (*proc_release)(struct inode *, struct file *);
};
struct proc_dir_entry *proc_mkdir_mode(const char *name, umode_t mode, struct proc_dir_entry *parent);
#define proc_mkdir(name, parent) proc_mkdir_mode((name), S_IFDIR | S_IRUGO | S_IXUGO, (parent))
struct proc_dir_entry *proc_create_data(const char *name, umode_t mode, struct proc_dir_entry *parent,
                                        const struct proc_ops *ops, void *data);
struct proc_dir_entry *proc_symlink(const char *name, struct proc_dir_entry *parent, const char *dest);
void proc_remove(struct proc_dir_entry *e);
void *pde_data(const struct inode *inode);
int single_open(struct file *f, int (*show)(struct seq_file *, void *), void *data);
int single_release(struct inode *inode, struct file *f);
ssize_t seq_read(struct file *f, char __user *buf, size_t size, loff_t *ppos);
loff_t seq_lseek(struct file *f, loff_t off, int whence);
void seq_printf(struct seq_file *m, const char *fmt, ...) __printf(2, 3);
void seq_puts(struct seq_file *m, const char *s);

// --- poll: nvidia-uvm's poll is for the tools event queue (uvm_tools.c) ------------------------------------------------
typedef struct poll_table_struct { int unused; } poll_table;
#define POLLIN 0x0001
#define POLLPRI 0x0002
#define POLLOUT 0x0004
#define POLLERR 0x0008
#define POLLHUP 0x0010
#define POLLRDNORM 0x0040
void poll_wait(struct file *f, wait_queue_head_t *q, poll_table *p);

// --- module entry points: module_init / module_exit become lkc_module_init / lkc_module_exit, which NVGUVM calls from
// its start and stop -------------------------------------------------------------------------------------------------
#undef module_init
#undef module_exit
#define module_init(fn) int lkc_module_init(void); int lkc_module_init(void) { return fn(); }
#define module_exit(fn) void lkc_module_exit(void); void lkc_module_exit(void) { fn(); }

// --- kref (include/linux/kref.h) -------------------------------------------------------------------------------------
struct kref { atomic_t refcount; };
static inline void kref_init(struct kref *k) { atomic_set(&k->refcount, 1); }
static inline void kref_get(struct kref *k) { atomic_inc(&k->refcount); }
static inline int kref_put(struct kref *k, void (*release)(struct kref *))
{ if (atomic_dec_and_test(&k->refcount)) { release(k); return 1; } return 0; }
static inline unsigned int kref_read(const struct kref *k) { return (unsigned int)atomic_read(&k->refcount); }

// --- work queues: nvidia-uvm defers with nv_kthread_q (lkc kernel threads); delayed work items run on one lkc thread --
struct work_struct;
typedef void (*work_func_t)(struct work_struct *);
struct work_struct { struct list_head entry; work_func_t func; unsigned long lkc_pending; };
struct timer_list { u64 expires; void (*function)(struct timer_list *); void *lkc_call; };
struct delayed_work { struct work_struct work; struct timer_list timer; };
#define INIT_WORK(w, f) do { INIT_LIST_HEAD(&(w)->entry); (w)->func = (f); (w)->lkc_pending = 0; } while (0)
#define INIT_DELAYED_WORK(dw, f) do { INIT_WORK(&(dw)->work, (f)); (dw)->timer.lkc_call = NULL; } while (0)
#define to_delayed_work(w) container_of((w), struct delayed_work, work)
bool schedule_work(struct work_struct *w);
bool schedule_delayed_work(struct delayed_work *dw, unsigned long delay);
bool cancel_delayed_work_sync(struct delayed_work *dw);
bool cancel_delayed_work(struct delayed_work *dw);
bool cancel_work_sync(struct work_struct *w);
bool flush_work(struct work_struct *w);
void flush_scheduled_work(void);
void lkc_work_stop(void);   // NVGUVM's stop, after nvidia-uvm's exit
