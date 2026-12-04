/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// The C side of NVGUVM's user client (nvguvm_glue.h): nvidia-uvm's module start and stop, and its character device's
// file operations, each entered as an lkc task of the calling thread. Built with the lkc prelude like nvidia-uvm.
#include "uvm_linux.h"
#include "nvguvm_glue.h"

int lkc_module_init(void);
void lkc_module_exit(void);

// --- the GPU's pci_dev -----------------------------------------------------------------------------------------------
static struct pci_dev g_pdev;
static bool g_pdev_set;

void nvguvm_pci_set(const struct nvguvm_pci_info *info)
{
    memset(&g_pdev, 0, sizeof(g_pdev));
    g_pdev.lkc_domain = info->domain;
    g_pdev.lkc_bus.number = (unsigned char)info->bus;
    g_pdev.bus = &g_pdev.lkc_bus;
    g_pdev.devfn = info->devfn;
    g_pdev.vendor = info->vendor;
    g_pdev.device = info->device;
    g_pdev.dev.numa_node = NUMA_NO_NODE;
    for (int i = 0; i < 6; i++) {
        if (!info->len[i]) continue;
        g_pdev.resource[i].start = info->start[i];
        g_pdev.resource[i].end = info->start[i] + info->len[i] - 1;
        g_pdev.resource[i].flags = IORESOURCE_MEM | (info->flags[i] & 0xf);
    }
    g_pdev_set = true;
}

struct pci_dev *nvguvm_pci_dev(void) { return g_pdev_set ? &g_pdev : NULL; }

// --- nvidia-uvm --------------------------------------------------------------------------------------------------------
static DEFINE_MUTEX(g_module_lock);
static int g_module;   // 0 not started, 1 running, < 0 the errno its start failed with
static atomic_t g_conns;   // connections not yet released (nvguvm_conn_open to conn_free)

int nvguvm_module_up(void)
{
    mutex_lock(&g_module_lock);
    if (g_module == 0) {
        if (!nvguvm_pci_dev()) {
            g_module = -ENODEV;
        } else {
            struct task_struct t;
            lkc_task_enter(&t, NULL);
            lkc_params_apply();
            int r = lkc_module_init();
            lkc_task_leave(&t);
            g_module = r == 0 ? 1 : (r < 0 ? r : -EIO);
            printk(KERN_INFO "NVGUVM: nvidia-uvm %s (%d)\n", r == 0 ? "started" : "did not start", r);
        }
    }
    const int r = g_module > 0 ? 0 : g_module;
    mutex_unlock(&g_module_lock);
    return r;
}

void nvguvm_module_down(void)
{
    // IOKit closes every connection before the kext stops; a release still waiting on an ioctl that has not returned
    // runs when it does, and nvidia-uvm stops only after it.
    for (unsigned int ms = 0; atomic_read(&g_conns); ms += 10) {
        if (ms == 1000) printk(KERN_WARNING "NVGUVM: waiting for %d connection(s) to be released\n", atomic_read(&g_conns));
        msleep(10);
    }
    mutex_lock(&g_module_lock);
    if (g_module == 1) {
        struct task_struct t;
        lkc_task_enter(&t, NULL);
        lkc_module_exit();
        lkc_task_leave(&t);
        printk(KERN_INFO "NVGUVM: nvidia-uvm stopped\n");
    }
    g_module = 0;
    mutex_unlock(&g_module_lock);
}

// --- connections -------------------------------------------------------------------------------------------------------
struct nvguvm_conn {
    struct kref ref;          // the connection's, and one per ioctl in progress
    struct file *file;
    struct mm_struct *mm;     // the opener's (lkc_mm_get), held while the file is
    pid_t pid;
    int fd;                   // -1 until nvguvm_conn_set_fd
    struct mutex fd_lock;
};

struct nvguvm_conn *nvguvm_conn_open(unsigned int minor, int *err)
{
    int r = nvguvm_module_up();
    if (r) { *err = r; return NULL; }
    struct nvguvm_conn *c = kzalloc(sizeof(*c), GFP_KERNEL);
    if (!c) { *err = -ENOMEM; return NULL; }
    kref_init(&c->ref);
    mutex_init(&c->fd_lock);
    c->fd = -1;

    struct task_struct t;
    lkc_task_enter(&t, NULL);
    c->pid = t.tgid;
    c->mm = lkc_mm_get(c->pid);
    if (!c->mm) {
        lkc_task_leave(&t);
        kfree(c);
        *err = -ENOMEM;
        return NULL;
    }
    t.mm = c->mm;
    c->file = lkc_file_open(minor, err);
    lkc_task_leave(&t);
    if (!c->file) {
        lkc_mm_put(c->mm);
        kfree(c);
        return NULL;
    }
    atomic_inc(&g_conns);
    return c;
}

int nvguvm_conn_set_fd(struct nvguvm_conn *c, int fd)
{
    if (fd < 0) return -EBADF;
    mutex_lock(&c->fd_lock);
    int r = c->fd >= 0 ? -EBUSY : lkc_fd_install(c->pid, fd, c->file);
    if (r == 0) c->fd = fd;
    mutex_unlock(&c->fd_lock);
    return r;
}

// The last reference: the file's release (uvm_release), then the opener's mm. On the thread that drops it, which is
// the closing thread or the last ioctl's.
static void conn_free(struct kref *ref)
{
    struct nvguvm_conn *c = container_of(ref, struct nvguvm_conn, ref);
    struct task_struct t;
    lkc_task_enter(&t, c->mm);
    fput(c->file);
    lkc_task_leave(&t);
    lkc_mm_put(c->mm);
    kfree(c);
    atomic_dec(&g_conns);
}

void nvguvm_conn_get(struct nvguvm_conn *c) { kref_get(&c->ref); }
void nvguvm_conn_put(struct nvguvm_conn *c) { kref_put(&c->ref, conn_free); }

long nvguvm_conn_ioctl(struct nvguvm_conn *c, unsigned int cmd, unsigned long long arg)
{
    const struct file_operations *fops = c->file->f_op;
    if (!fops->unlocked_ioctl) return -ENOTTY;
    struct task_struct t;
    lkc_task_enter(&t, c->mm);
    const long r = fops->unlocked_ioctl(c->file, cmd, (unsigned long)arg);
    lkc_task_leave(&t);
    return r;
}

void nvguvm_conn_close(struct nvguvm_conn *c)
{
    mutex_lock(&c->fd_lock);
    // the descriptor's own reference to the file (lkc_fd_install); an ioctl that resolved it with fget keeps its own
    if (c->fd >= 0) lkc_fd_remove(c->pid, c->fd);
    c->fd = -1;
    mutex_unlock(&c->fd_lock);
    kref_put(&c->ref, conn_free);
}
