/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// lkc misc (lkc_misc.h): the character device registry NVGUVM's user client reads, procfs entries and seq_file, poll,
// and delayed work. Written for lkc; no Linux code.
#include "lkc.h"

// --- character devices -----------------------------------------------------------------------------------------------
// nvidia-uvm registers one device (major allocated here, minor 0) and NVGUVM opens it through lkc_chrdev_fops.
#define LKC_CHRDEV_MAJOR 240u   // the first of Linux's "local/experimental" majors
#define LKC_MAX_CDEVS 4
static DEFINE_MUTEX(lkc_cdev_lock);
static struct cdev *lkc_cdevs[LKC_MAX_CDEVS];
static bool lkc_major_used;

int alloc_chrdev_region(dev_t *dev, unsigned int baseminor, unsigned int count, const char *name)
{
    mutex_lock(&lkc_cdev_lock);
    const bool busy = lkc_major_used;
    lkc_major_used = true;
    mutex_unlock(&lkc_cdev_lock);
    if (busy) return -EBUSY;
    *dev = (dev_t)MKDEV(LKC_CHRDEV_MAJOR, baseminor);
    return 0;
}

void unregister_chrdev_region(dev_t dev, unsigned int count)
{
    mutex_lock(&lkc_cdev_lock);
    lkc_major_used = false;
    mutex_unlock(&lkc_cdev_lock);
}

void cdev_init(struct cdev *c, const struct file_operations *fops) { memset(c, 0, sizeof(*c)); c->ops = fops; }

int cdev_add(struct cdev *c, dev_t dev, unsigned int count)
{
    int r = -ENOSPC;
    c->dev = dev;
    c->count = count;
    mutex_lock(&lkc_cdev_lock);
    for (int i = 0; i < LKC_MAX_CDEVS; i++)
        if (!lkc_cdevs[i]) { lkc_cdevs[i] = c; r = 0; break; }
    mutex_unlock(&lkc_cdev_lock);
    return r;
}

void cdev_del(struct cdev *c)
{
    mutex_lock(&lkc_cdev_lock);
    for (int i = 0; i < LKC_MAX_CDEVS; i++)
        if (lkc_cdevs[i] == c) lkc_cdevs[i] = NULL;
    mutex_unlock(&lkc_cdev_lock);
}

const struct file_operations *lkc_chrdev_fops(unsigned int minor)
{
    const struct file_operations *f = NULL;
    mutex_lock(&lkc_cdev_lock);
    for (int i = 0; i < LKC_MAX_CDEVS && !f; i++) {
        struct cdev *c = lkc_cdevs[i];
        if (c && (unsigned int)MINOR(c->dev) <= minor && minor < (unsigned int)MINOR(c->dev) + c->count) f = c->ops;
    }
    mutex_unlock(&lkc_cdev_lock);
    return f;
}

// --- procfs ----------------------------------------------------------------------------------------------------------
struct proc_dir_entry {
    char name[64];
    umode_t mode;
    struct proc_dir_entry *parent, *children, *sibling;
    const struct proc_ops *ops;
    void *data;
    char *link;
};

static DEFINE_MUTEX(lkc_proc_lock);
static struct proc_dir_entry lkc_proc_root = { .name = "/proc", .mode = S_IFDIR };

static struct proc_dir_entry *proc_new(const char *name, umode_t mode, struct proc_dir_entry *parent)
{
    struct proc_dir_entry *e = kzalloc(sizeof(*e), GFP_KERNEL);
    if (!e) return NULL;
    strlcpy(e->name, name, sizeof(e->name));
    e->mode = mode;
    e->parent = parent ? parent : &lkc_proc_root;
    mutex_lock(&lkc_proc_lock);
    e->sibling = e->parent->children;
    e->parent->children = e;
    mutex_unlock(&lkc_proc_lock);
    return e;
}

struct proc_dir_entry *proc_mkdir_mode(const char *name, umode_t mode, struct proc_dir_entry *parent)
{ return proc_new(name, (umode_t)(mode | S_IFDIR), parent); }

struct proc_dir_entry *proc_create_data(const char *name, umode_t mode, struct proc_dir_entry *parent,
                                        const struct proc_ops *ops, void *data)
{
    struct proc_dir_entry *e = proc_new(name, (umode_t)(mode ? mode : S_IFREG | S_IRUGO), parent);
    if (e) { e->ops = ops; e->data = data; }
    return e;
}

struct proc_dir_entry *proc_symlink(const char *name, struct proc_dir_entry *parent, const char *dest)
{
    struct proc_dir_entry *e = proc_new(name, S_IFLNK | S_IRUGO | S_IWUGO | S_IXUGO, parent);
    if (e) e->link = kstrdup(dest, GFP_KERNEL);
    return e;
}

static void proc_free_tree(struct proc_dir_entry *e)
{
    while (e->children) {
        struct proc_dir_entry *c = e->children;
        e->children = c->sibling;
        proc_free_tree(c);
    }
    kfree(e->link);
    kfree(e);
}

void proc_remove(struct proc_dir_entry *e)
{
    if (!e) return;
    mutex_lock(&lkc_proc_lock);
    for (struct proc_dir_entry **pp = &e->parent->children; *pp; pp = &(*pp)->sibling)
        if (*pp == e) { *pp = e->sibling; break; }
    proc_free_tree(e);
    mutex_unlock(&lkc_proc_lock);
}

// An inode of a proc entry carries the entry in i_data.private_data (lkc opens entries itself; none reaches a user).
void *pde_data(const struct inode *inode)
{
    const struct proc_dir_entry *e = inode ? inode->i_data.private_data : NULL;
    return e ? e->data : NULL;
}

// --- seq_file --------------------------------------------------------------------------------------------------------
struct lkc_single { struct seq_file m; int (*show)(struct seq_file *, void *); };

int single_open(struct file *f, int (*show)(struct seq_file *, void *), void *data)
{
    struct lkc_single *s = kzalloc(sizeof(*s), GFP_KERNEL);
    if (!s) return -ENOMEM;
    s->m.private = data;
    s->show = show;
    f->private_data = &s->m;
    return 0;
}

int single_release(struct inode *inode, struct file *f)
{
    struct seq_file *m = f->private_data;
    if (m) { kfree(m->buf); kfree(container_of(m, struct lkc_single, m)); }
    f->private_data = NULL;
    return 0;
}

static void seq_vprintf(struct seq_file *m, const char *fmt, va_list ap)
{
    if (m->count >= m->size) return;   // full: the read grows the buffer and runs show again
    va_list aq;
    va_copy(aq, ap);
    const int n = vsnprintf(m->buf + m->count, m->size - m->count, fmt, aq);
    va_end(aq);
    m->count = (n < 0) ? m->count : min(m->count + (size_t)n, m->size);
}

void seq_printf(struct seq_file *m, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    seq_vprintf(m, fmt, ap);
    va_end(ap);
}

void seq_puts(struct seq_file *m, const char *s) { seq_printf(m, "%s", s); }

ssize_t seq_read(struct file *f, char __user *buf, size_t size, loff_t *ppos)
{
    struct seq_file *m = f->private_data;
    struct lkc_single *s = container_of(m, struct lkc_single, m);
    if (!m->buf) {
        for (size_t cap = PAGE_SIZE; cap <= 64 * PAGE_SIZE; cap *= 2) {
            kfree(m->buf);
            m->buf = kmalloc(cap, GFP_KERNEL);
            if (!m->buf) return -ENOMEM;
            m->size = cap;
            m->count = 0;
            const int r = s->show(m, NULL);
            if (r < 0) return r;
            if (m->count < m->size) break;
        }
    }
    if (*ppos >= (loff_t)m->count) return 0;
    const size_t n = min(size, m->count - (size_t)*ppos);
    if (copy_to_user(buf, m->buf + *ppos, n)) return -EFAULT;
    *ppos += (loff_t)n;
    return (ssize_t)n;
}

loff_t seq_lseek(struct file *f, loff_t off, int whence)
{
    if (whence != 0 || off < 0) return -EINVAL;   // SEEK_SET only
    return off;
}

// --- poll: NVGUVM's user client has no poll; nothing ever waits on a poll table ---------------------------------------
void poll_wait(struct file *f, wait_queue_head_t *q, poll_table *p) { }

// --- delayed work: one lkc thread runs every item at its time, in time order -------------------------------------------
static DEFINE_SPINLOCK(lkc_work_lock);
static LIST_HEAD(lkc_work_list);   // pending items, by due time
static DECLARE_WAIT_QUEUE_HEAD(lkc_work_wq);
static struct task_struct *lkc_work_thread;
static struct work_struct *lkc_work_running;
static DEFINE_MUTEX(lkc_work_start_lock);
static volatile bool lkc_work_stopping;

static u64 work_due(struct work_struct *w) { return to_delayed_work(w)->timer.expires; }

static int lkc_work_main(void *arg)
{
    while (!READ_ONCE(lkc_work_stopping)) {
        unsigned long fl;
        struct work_struct *w = NULL;
        u64 next = 0;
        spin_lock_irqsave(&lkc_work_lock, fl);
        if (!list_empty(&lkc_work_list)) {
            struct work_struct *f = list_first_entry(&lkc_work_list, struct work_struct, entry);
            if (work_due(f) <= mach_absolute_time()) {
                list_del_init(&f->entry);
                f->lkc_pending = 0;
                lkc_work_running = w = f;
            } else next = work_due(f);
        }
        spin_unlock_irqrestore(&lkc_work_lock, fl);
        if (w) {
            w->func(w);
            spin_lock_irqsave(&lkc_work_lock, fl);
            lkc_work_running = NULL;
            spin_unlock_irqrestore(&lkc_work_lock, fl);
            wake_up(&lkc_work_wq);
            continue;
        }
        lkc_wait_prepare(&lkc_work_wq, next);
        spin_lock_irqsave(&lkc_work_lock, fl);
        const bool ready = READ_ONCE(lkc_work_stopping) ||
            (!list_empty(&lkc_work_list) && work_due(list_first_entry(&lkc_work_list, struct work_struct, entry)) != next);
        spin_unlock_irqrestore(&lkc_work_lock, fl);
        if (ready) lkc_wait_cancel(&lkc_work_wq);
        else (void)lkc_wait_block(&lkc_work_wq);
    }
    return 0;
}

static bool lkc_work_ensure_thread(void)
{
    mutex_lock(&lkc_work_start_lock);
    if (!lkc_work_thread) {
        struct task_struct *t = kthread_run(lkc_work_main, NULL, "lkc-work");
        if (!IS_ERR(t)) lkc_work_thread = t;
    }
    mutex_unlock(&lkc_work_start_lock);
    return lkc_work_thread != NULL;
}

bool schedule_delayed_work(struct delayed_work *dw, unsigned long delay)
{
    if (!lkc_work_ensure_thread()) { printk(KERN_ERR "lkc: no work thread; delayed work not scheduled\n"); return false; }
    unsigned long fl;
    bool queued = false;
    spin_lock_irqsave(&lkc_work_lock, fl);
    if (!dw->work.lkc_pending) {
        uint64_t due;
        clock_interval_to_deadline((uint32_t)min_t(unsigned long, delay, UINT32_MAX), NSEC_PER_MSEC, &due);
        dw->timer.expires = due;
        struct list_head *pos = &lkc_work_list;
        struct work_struct *it;
        list_for_each_entry(it, &lkc_work_list, entry)
            if (work_due(it) > due) { pos = &it->entry; break; }
        list_add_tail(&dw->work.entry, pos);
        dw->work.lkc_pending = 1;
        queued = true;
    }
    spin_unlock_irqrestore(&lkc_work_lock, fl);
    if (queued) wake_up(&lkc_work_wq);
    return queued;
}

bool schedule_work(struct work_struct *w)
{
    // a plain work item is a delayed one due now; it must be embedded in a delayed_work for its due time
    return schedule_delayed_work(to_delayed_work(w), 0);
}

bool cancel_delayed_work(struct delayed_work *dw)
{
    unsigned long fl;
    spin_lock_irqsave(&lkc_work_lock, fl);
    const bool was = dw->work.lkc_pending != 0;
    if (was) { list_del_init(&dw->work.entry); dw->work.lkc_pending = 0; }
    spin_unlock_irqrestore(&lkc_work_lock, fl);
    return was;
}

bool cancel_delayed_work_sync(struct delayed_work *dw)
{
    const bool was = cancel_delayed_work(dw);
    wait_event(lkc_work_wq, READ_ONCE(lkc_work_running) != &dw->work);
    return was;
}

bool cancel_work_sync(struct work_struct *w) { return cancel_delayed_work_sync(to_delayed_work(w)); }
bool flush_work(struct work_struct *w)
{
    wait_event(lkc_work_wq, !READ_ONCE(w->lkc_pending) && READ_ONCE(lkc_work_running) != w);
    return true;
}

void lkc_work_stop(void)
{
    if (!lkc_work_thread) return;
    WRITE_ONCE(lkc_work_stopping, true);
    wake_up(&lkc_work_wq);
    kthread_stop(lkc_work_thread);
    lkc_work_thread = NULL;
    lkc_work_stopping = false;
}
