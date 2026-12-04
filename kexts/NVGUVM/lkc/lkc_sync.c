/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// lkc sync (lkc_sync.h): CPUs and interrupts, spin locks, sleeping locks, waits, kernel threads, tasks and time, on the
// macOS kernel's own primitives. Written for lkc; no Linux code.
#include <sys/proc.h>
// sys/proc.h brings sys/param.h and sys/queue.h, whose macros lkc names the Linux way
#undef roundup
#undef ALIGN
#undef LIST_HEAD
#include "lkc.h"

extern unsigned int real_ncpus;
extern int cpu_number(void);
extern boolean_t ml_at_interrupt_context(void);

// --- CPUs and interrupts ---------------------------------------------------------------------------------------------
// Depth of lkc interrupt-off sections on each CPU and the interrupt state to restore when the outermost one ends. Only
// the CPU itself touches its entry, with interrupts off.
static int       lkc_irq_depth[NR_CPUS];
static boolean_t lkc_irq_saved[NR_CPUS];
static int       lkc_hardirq_depth[NR_CPUS];
static struct cpumask lkc_possible;
nodemask_t lkc_node_possible_map = { { 1 } };

int lkc_cpu(void) { return cpu_number(); }
unsigned int lkc_possible_cpus(void) { return real_ncpus ? real_ncpus : 1; }

const struct cpumask *lkc_cpu_possible_mask(void)
{
    if (cpumask_empty(&lkc_possible))
        for (unsigned int c = 0; c < lkc_possible_cpus() && c < NR_CPUS; c++) cpumask_set_cpu(c, &lkc_possible);
    return &lkc_possible;
}

void lkc_irq_off(void)
{
    const boolean_t was = ml_set_interrupts_enabled(FALSE);
    const int c = cpu_number();
    if (lkc_irq_depth[c]++ == 0) lkc_irq_saved[c] = was;
}

void lkc_irq_on(void)
{
    const int c = cpu_number();
    if (lkc_irq_depth[c] <= 0) panic("lkc: interrupts enabled more often than disabled on CPU %d", c);
    if (--lkc_irq_depth[c] == 0) ml_set_interrupts_enabled(lkc_irq_saved[c]);
}

bool irqs_disabled(void) { return !ml_get_interrupts_enabled(); }

bool lkc_in_interrupt(void)
{
    if (ml_at_interrupt_context()) return true;
    if (ml_get_interrupts_enabled()) return false;   // a hard-interrupt section always has them off
    return lkc_hardirq_depth[cpu_number()] > 0;
}

void lkc_hardirq_enter(void) { lkc_irq_off(); lkc_hardirq_depth[cpu_number()]++; }
void lkc_hardirq_exit(void) { lkc_hardirq_depth[cpu_number()]--; lkc_irq_on(); }

// --- spin locks ------------------------------------------------------------------------------------------------------
void lkc_spin_lock(spinlock_t *l)
{
    lkc_irq_off();
    while (__atomic_exchange_n(&l->locked, 1u, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&l->locked, __ATOMIC_RELAXED)) cpu_relax();
}

void lkc_spin_unlock(spinlock_t *l)
{
    __atomic_store_n(&l->locked, 0u, __ATOMIC_RELEASE);
    lkc_irq_on();
}

bool lkc_spin_trylock(spinlock_t *l)
{
    lkc_irq_off();
    if (!__atomic_exchange_n(&l->locked, 1u, __ATOMIC_ACQUIRE)) return true;
    lkc_irq_on();
    return false;
}

void lkc_read_lock(rwlock_t *l)
{
    lkc_irq_off();
    for (;;) {
        s32 c = __atomic_load_n(&l->count, __ATOMIC_RELAXED);
        if (c >= 0 && __atomic_compare_exchange_n(&l->count, &c, c + 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        cpu_relax();
    }
}

void lkc_read_unlock(rwlock_t *l) { __atomic_fetch_sub(&l->count, 1, __ATOMIC_RELEASE); lkc_irq_on(); }

void lkc_write_lock(rwlock_t *l)
{
    lkc_irq_off();
    for (;;) {
        s32 z = 0;
        if (__atomic_compare_exchange_n(&l->count, &z, -1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        cpu_relax();
    }
}

void lkc_write_unlock(rwlock_t *l) { __atomic_store_n(&l->count, 0, __ATOMIC_RELEASE); lkc_irq_on(); }

// --- sleeping on an event --------------------------------------------------------------------------------------------
// A waiter asserts the wait while it holds the object's spin lock and blocks after releasing it; a waker changes the
// state and wakes under the same lock. assert_wait before the release means no wakeup between them is lost.
#define LKC_EVENT(p) ((event_t)(p))
static inline void lkc_block(void) { (void)thread_block(THREAD_CONTINUE_NULL); }
static inline void lkc_wake_all(const void *p) { (void)thread_wakeup_prim(LKC_EVENT(p), FALSE, THREAD_AWAKENED); }
static inline void lkc_wake_one(const void *p) { (void)thread_wakeup_prim(LKC_EVENT(p), TRUE, THREAD_AWAKENED); }

void mutex_lock(struct mutex *m)
{
    thread_t self = current_thread();
    for (;;) {
        lkc_spin_lock(&m->wait_lock);
        if (!m->owner) {
            m->owner = self;
            lkc_spin_unlock(&m->wait_lock);
            return;
        }
        if (m->owner == self) panic("lkc: mutex %p locked twice by one thread", m);
        m->waiters++;
        assert_wait(LKC_EVENT(m), THREAD_UNINT);
        lkc_spin_unlock(&m->wait_lock);
        lkc_block();
        lkc_spin_lock(&m->wait_lock);
        m->waiters--;
        lkc_spin_unlock(&m->wait_lock);
    }
}

int mutex_lock_interruptible(struct mutex *m) { mutex_lock(m); return 0; }
int mutex_lock_killable(struct mutex *m) { mutex_lock(m); return 0; }

int mutex_trylock(struct mutex *m)
{
    lkc_spin_lock(&m->wait_lock);
    const bool got = m->owner == NULL;
    if (got) m->owner = current_thread();
    lkc_spin_unlock(&m->wait_lock);
    return got;
}

void mutex_unlock(struct mutex *m)
{
    lkc_spin_lock(&m->wait_lock);
    if (m->owner != current_thread()) panic("lkc: mutex %p unlocked by a thread that does not hold it", m);
    m->owner = NULL;
    if (m->waiters) lkc_wake_one(m);
    lkc_spin_unlock(&m->wait_lock);
}

// rw_semaphore: count > 0 readers, -1 one writer. Readers enter whenever no writer holds it (a reader that holds it
// may take it again, as nvidia-uvm's lock order allows); a writer waits for count 0.
static void rwsem_wait(struct rw_semaphore *s)
{
    s->waiters++;
    assert_wait(LKC_EVENT(s), THREAD_UNINT);
    lkc_spin_unlock(&s->wait_lock);
    lkc_block();
    lkc_spin_lock(&s->wait_lock);
    s->waiters--;
}

void down_read(struct rw_semaphore *s)
{
    lkc_spin_lock(&s->wait_lock);
    while (s->count < 0) rwsem_wait(s);
    s->count++;
    lkc_spin_unlock(&s->wait_lock);
}

int down_read_trylock(struct rw_semaphore *s)
{
    lkc_spin_lock(&s->wait_lock);
    const bool got = s->count >= 0;
    if (got) s->count++;
    lkc_spin_unlock(&s->wait_lock);
    return got;
}

int down_read_killable(struct rw_semaphore *s) { down_read(s); return 0; }

void up_read(struct rw_semaphore *s)
{
    lkc_spin_lock(&s->wait_lock);
    if (s->count <= 0) panic("lkc: up_read of rw_semaphore %p not held for reading", s);
    if (--s->count == 0 && s->waiters) lkc_wake_all(s);
    lkc_spin_unlock(&s->wait_lock);
}

void down_write(struct rw_semaphore *s)
{
    lkc_spin_lock(&s->wait_lock);
    while (s->count != 0) rwsem_wait(s);
    s->count = -1;
    s->owner = current_thread();
    lkc_spin_unlock(&s->wait_lock);
}

int down_write_trylock(struct rw_semaphore *s)
{
    lkc_spin_lock(&s->wait_lock);
    const bool got = s->count == 0;
    if (got) { s->count = -1; s->owner = current_thread(); }
    lkc_spin_unlock(&s->wait_lock);
    return got;
}

int down_write_killable(struct rw_semaphore *s) { down_write(s); return 0; }

void up_write(struct rw_semaphore *s)
{
    lkc_spin_lock(&s->wait_lock);
    if (s->count != -1) panic("lkc: up_write of rw_semaphore %p not held for writing", s);
    s->count = 0;
    s->owner = NULL;
    if (s->waiters) lkc_wake_all(s);
    lkc_spin_unlock(&s->wait_lock);
}

void downgrade_write(struct rw_semaphore *s)
{
    lkc_spin_lock(&s->wait_lock);
    if (s->count != -1) panic("lkc: downgrade_write of rw_semaphore %p not held for writing", s);
    s->count = 1;
    s->owner = NULL;
    if (s->waiters) lkc_wake_all(s);
    lkc_spin_unlock(&s->wait_lock);
}

void down(struct semaphore *s)
{
    lkc_spin_lock(&s->lock);
    while (s->count <= 0) {
        s->waiters++;
        assert_wait(LKC_EVENT(s), THREAD_UNINT);
        lkc_spin_unlock(&s->lock);
        lkc_block();
        lkc_spin_lock(&s->lock);
        s->waiters--;
    }
    s->count--;
    lkc_spin_unlock(&s->lock);
}

int down_interruptible(struct semaphore *s) { down(s); return 0; }
int down_killable(struct semaphore *s) { down(s); return 0; }

int down_trylock(struct semaphore *s)
{
    lkc_spin_lock(&s->lock);
    const bool got = s->count > 0;
    if (got) s->count--;
    lkc_spin_unlock(&s->lock);
    return got ? 0 : 1;   // Linux: 0 when acquired
}

void up(struct semaphore *s)
{
    lkc_spin_lock(&s->lock);
    s->count++;
    if (s->waiters) lkc_wake_one(s);
    lkc_spin_unlock(&s->lock);
}

// --- wait queues, bits and completions -------------------------------------------------------------------------------
void lkc_wait_prepare(wait_queue_head_t *q, u64 deadline_abs)
{
    if (deadline_abs) assert_wait_deadline(LKC_EVENT(q), THREAD_UNINT, deadline_abs);
    else assert_wait(LKC_EVENT(q), THREAD_UNINT);
}

// The macOS kernel exports no way to withdraw an asserted wait: wake the queue (every waiter rechecks its condition)
// and let the block return at once.
void lkc_wait_cancel(wait_queue_head_t *q) { lkc_wake_all(q); lkc_block(); }

bool lkc_wait_block(wait_queue_head_t *q) { return thread_block(THREAD_CONTINUE_NULL) == THREAD_TIMED_OUT; }

void wake_up(wait_queue_head_t *q) { lkc_wake_all(q); }

u64 lkc_deadline_after_jiffies(long timeout)
{
    if (timeout <= 0 || timeout == MAX_SCHEDULE_TIMEOUT) return 0;
    uint64_t dl;
    clock_interval_to_deadline((uint32_t)min_t(long, timeout, UINT32_MAX), NSEC_PER_MSEC, &dl);   // HZ is 1000
    return dl;
}

static inline const void *lkc_bit_event(const void *word, int bit) { return (const char *)word + (bit & 63); }

void wake_up_bit(void *word, int bit) { lkc_wake_all(lkc_bit_event(word, bit)); }

int wait_on_bit_lock(unsigned long *word, int bit, unsigned int mode)
{
    while (test_and_set_bit(bit, word)) {
        assert_wait(LKC_EVENT(lkc_bit_event(word, bit)), THREAD_UNINT);
        if (!test_bit(bit, word)) { lkc_wake_all(lkc_bit_event(word, bit)); lkc_block(); continue; }
        lkc_block();
    }
    return 0;
}

#define LKC_DONE_ALL (UINT_MAX / 2)

void complete(struct completion *c)
{
    lkc_spin_lock(&c->wait.lock);
    if (c->done != LKC_DONE_ALL) c->done++;
    lkc_wake_one(c);
    lkc_spin_unlock(&c->wait.lock);
}

void complete_all(struct completion *c)
{
    lkc_spin_lock(&c->wait.lock);
    c->done = LKC_DONE_ALL;
    lkc_wake_all(c);
    lkc_spin_unlock(&c->wait.lock);
}

static bool completion_wait(struct completion *c, u64 deadline)
{
    lkc_spin_lock(&c->wait.lock);
    while (!c->done) {
        if (deadline) assert_wait_deadline(LKC_EVENT(c), THREAD_UNINT, deadline);
        else assert_wait(LKC_EVENT(c), THREAD_UNINT);
        lkc_spin_unlock(&c->wait.lock);
        const wait_result_t r = thread_block(THREAD_CONTINUE_NULL);
        lkc_spin_lock(&c->wait.lock);
        if (r == THREAD_TIMED_OUT && !c->done) { lkc_spin_unlock(&c->wait.lock); return false; }
    }
    if (c->done != LKC_DONE_ALL) c->done--;
    lkc_spin_unlock(&c->wait.lock);
    return true;
}

void wait_for_completion(struct completion *c) { (void)completion_wait(c, 0); }

unsigned long wait_for_completion_timeout(struct completion *c, unsigned long timeout)
{
    return completion_wait(c, lkc_deadline_after_jiffies((long)timeout)) ? max(timeout, 1ul) : 0;
}

bool try_wait_for_completion(struct completion *c)
{
    lkc_spin_lock(&c->wait.lock);
    const bool got = c->done != 0;
    if (got && c->done != LKC_DONE_ALL) c->done--;
    lkc_spin_unlock(&c->wait.lock);
    return got;
}

bool completion_done(struct completion *c) { return READ_ONCE(c->done) != 0; }

// --- tasks -----------------------------------------------------------------------------------------------------------
// The tasks of threads now running nvidia-uvm code, by thread. A short list: one entry per thread inside an ioctl or
// open/close, one per lkc kernel thread.
static spinlock_t lkc_tasks_lock;
static struct task_struct *lkc_tasks;
static struct task_struct lkc_orphan = { .pid = 0, .tgid = 0, .flags = PF_KTHREAD, .comm = "lkc-unregistered" };

static void task_insert(struct task_struct *t)
{
    lkc_spin_lock(&lkc_tasks_lock);
    t->lkc_next = lkc_tasks;
    lkc_tasks = t;
    lkc_spin_unlock(&lkc_tasks_lock);
}

static void task_remove(struct task_struct *t)
{
    lkc_spin_lock(&lkc_tasks_lock);
    for (struct task_struct **pp = &lkc_tasks; *pp; pp = &(*pp)->lkc_next)
        if (*pp == t) { *pp = t->lkc_next; break; }
    lkc_spin_unlock(&lkc_tasks_lock);
}

struct task_struct *lkc_current(void)
{
    thread_t self = current_thread();
    struct task_struct *t;
    lkc_spin_lock(&lkc_tasks_lock);
    for (t = lkc_tasks; t; t = t->lkc_next)
        if (t->thread == self) break;
    lkc_spin_unlock(&lkc_tasks_lock);
    if (t) return t;
    // nvidia-uvm entered without lkc_task_enter: a bug of NVGUVM. Say so once; the orphan task has no mm.
    static bool said;
    if (!said) { said = true; printk(KERN_ERR "lkc: nvidia-uvm runs on a thread NVGUVM did not register\n"); }
    return &lkc_orphan;
}

void lkc_task_enter(struct task_struct *t, struct mm_struct *mm)
{
    memset(t, 0, sizeof(*t));
    t->thread = current_thread();
    t->proc = proc_self();   // released by lkc_task_leave
    t->pid = t->tgid = proc_selfpid();
    t->mm = mm;
    proc_selfname(t->comm, sizeof(t->comm));
    task_insert(t);
}

void lkc_task_leave(struct task_struct *t)
{
    task_remove(t);
    if (t->proc) { proc_rele(t->proc); t->proc = NULL; }
}

bool fatal_signal_pending(struct task_struct *t) { return t->proc && proc_exiting(t->proc); }

void schedule(void) { lkc_block(); }   // no wait asserted: a yield, as Linux's schedule() in TASK_RUNNING

long schedule_timeout(long timeout)
{
    if (timeout <= 0) return 0;
    if (timeout != MAX_SCHEDULE_TIMEOUT) { IOSleep((unsigned)min_t(long, timeout, UINT32_MAX)); return 0; }
    lkc_block();
    return timeout;
}

void lkc_cond_resched(void)
{
    if (ml_get_interrupts_enabled() && !ml_at_interrupt_context()) lkc_block();
}

// --- kernel threads --------------------------------------------------------------------------------------------------
struct lkc_kthread {
    struct task_struct task;
    int (*fn)(void *);
    void *data;
    thread_t thread;
    volatile bool should_stop;
    bool woken;
    int ret;
    struct completion start, exited;
};

static void lkc_kthread_main(void *arg, wait_result_t wr)
{
    struct lkc_kthread *k = arg;
    k->task.thread = current_thread();
    task_insert(&k->task);
    wait_for_completion(&k->start);
    k->ret = k->should_stop ? -EINTR : k->fn(k->data);
    task_remove(&k->task);
    complete(&k->exited);   // the last touch of k: kthread_stop frees it
    thread_terminate(current_thread());
}

struct task_struct *kthread_create_on_node(int (*fn)(void *), void *data, int node, const char *namefmt, ...)
{
    struct lkc_kthread *k = kzalloc(sizeof(*k), GFP_KERNEL);
    if (!k) return ERR_PTR(-ENOMEM);
    va_list ap;
    va_start(ap, namefmt);
    vsnprintf(k->task.comm, sizeof(k->task.comm), namefmt, ap);
    va_end(ap);
    k->task.flags = PF_KTHREAD;
    k->task.kthread = k;
    k->fn = fn;
    k->data = data;
    init_completion(&k->start);
    init_completion(&k->exited);
    if (kernel_thread_start(lkc_kthread_main, k, &k->thread) != KERN_SUCCESS) { kfree(k); return ERR_PTR(-ENOMEM); }
    thread_set_thread_name(k->thread, k->task.comm);
    return &k->task;
}

int wake_up_process(struct task_struct *t)
{
    if (!t->kthread || __atomic_exchange_n(&t->kthread->woken, true, __ATOMIC_ACQ_REL)) return 0;
    complete(&t->kthread->start);
    return 1;
}

bool kthread_should_stop(void)
{
    struct task_struct *t = lkc_current();
    return t->kthread && t->kthread->should_stop;
}

int kthread_stop(struct task_struct *t)
{
    struct lkc_kthread *k = t->kthread;
    if (!k) panic("lkc: kthread_stop of a task that is not an lkc kernel thread");
    k->should_stop = true;
    complete_all(&k->start);   // a thread never woken returns -EINTR without running its function
    wait_for_completion(&k->exited);
    const int ret = k->ret;
    thread_deallocate(k->thread);
    kfree(k);
    return ret;
}

// --- time ------------------------------------------------------------------------------------------------------------
u64 ktime_get_raw_ns(void)
{
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

u64 ktime_get_ns(void) { return ktime_get_raw_ns(); }
u64 lkc_jiffies(void) { return ktime_get_raw_ns() / NSEC_PER_MSEC; }

void ktime_get_raw_ts64(struct timespec64 *ts)
{
    const u64 ns = ktime_get_raw_ns();
    ts->tv_sec = (s64)(ns / NSEC_PER_SEC);
    ts->tv_nsec = (long)(ns % NSEC_PER_SEC);
}

void ktime_get_real_ts64(struct timespec64 *ts)
{
    clock_sec_t s;
    clock_nsec_t n;
    clock_get_calendar_nanotime(&s, &n);
    ts->tv_sec = (s64)s;
    ts->tv_nsec = (long)n;
}

void udelay(unsigned long us) { IODelay((unsigned)us); }
void ndelay(unsigned long ns) { IODelay((unsigned)DIV_ROUND_UP(ns, 1000)); }
void mdelay(unsigned long ms) { while (ms--) IODelay(1000); }
void lkc_msleep(unsigned int ms) { IOSleep(ms); }

void usleep_range(unsigned long min_us, unsigned long max_us)
{
    // sleep for at least min_us: a scheduler sleep once it is a millisecond or more, a busy wait below that
    if (min_us >= USEC_PER_MSEC) IOSleep((unsigned)DIV_ROUND_UP(min_us, USEC_PER_MSEC));
    else IODelay((unsigned)min_us);
}
