/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// lkc sync: tasks, CPUs, interrupts, spin locks, sleeping locks, wait queues, completions, kernel threads and time.
//
// Spin locks hold interrupts off on the CPU for as long as any lkc spin lock is held there (a per-CPU depth, so locks
// may be released in any order), which also keeps the holder from being preempted: what Linux's spin_lock_irqsave
// guarantees, and more than spin_lock. Sleeping locks (mutex, rw_semaphore, semaphore), wait queues and completions
// are built on one internal spin lock each and the Mach wait primitives (assert_wait / thread_block / thread_wakeup);
// they need no allocation, as Linux's need none, so every nvidia-uvm object keeps its locks embedded.
#pragma once

// --- CPUs and interrupts ---------------------------------------------------------------------------------------------
int lkc_cpu(void);
unsigned int lkc_possible_cpus(void);
#define smp_processor_id() lkc_cpu()
#define raw_smp_processor_id() lkc_cpu()
#define get_cpu() ({ preempt_disable(); lkc_cpu(); })
#define put_cpu() preempt_enable()
#define num_possible_cpus() lkc_possible_cpus()
#define num_online_cpus() lkc_possible_cpus()
#define nr_cpu_ids ((unsigned int)NR_CPUS)
void lkc_irq_off(void);
void lkc_irq_on(void);
bool lkc_in_interrupt(void);
#define preempt_disable() lkc_irq_off()
#define preempt_enable() lkc_irq_on()
#define preempt_enable_no_resched() lkc_irq_on()
#define local_irq_save(f) do { (f) = 0; lkc_irq_off(); } while (0)
#define local_irq_restore(f) do { (void)(f); lkc_irq_on(); } while (0)
#define local_irq_disable() lkc_irq_off()
#define local_irq_enable() lkc_irq_on()
bool irqs_disabled(void);
#define in_interrupt() lkc_in_interrupt()
#define in_irq() lkc_in_interrupt()
#define in_hardirq() lkc_in_interrupt()
#define in_task() (!lkc_in_interrupt())
#define in_atomic() (lkc_in_interrupt() || irqs_disabled())

// cpumask: one word covers NR_CPUS bits
struct cpumask { DECLARE_BITMAP(bits, NR_CPUS); };
typedef struct cpumask cpumask_t;
typedef struct cpumask cpumask_var_t[1];
#define cpumask_bits(m) ((m)->bits)
static inline void cpumask_set_cpu(unsigned int c, struct cpumask *m) { set_bit(c, m->bits); }
static inline void cpumask_clear_cpu(unsigned int c, struct cpumask *m) { clear_bit(c, m->bits); }
static inline bool cpumask_test_cpu(int c, const struct cpumask *m) { return test_bit(c, m->bits); }
static inline void cpumask_clear(struct cpumask *m) { bitmap_zero(m->bits, NR_CPUS); }
static inline bool cpumask_empty(const struct cpumask *m) { return bitmap_empty(m->bits, NR_CPUS); }
static inline unsigned int cpumask_weight(const struct cpumask *m) { return bitmap_weight(m->bits, NR_CPUS); }
static inline void cpumask_copy(struct cpumask *d, const struct cpumask *s) { bitmap_copy(d->bits, s->bits, NR_CPUS); }
static inline bool cpumask_subset(const struct cpumask *a, const struct cpumask *b) { return bitmap_subset(a->bits, b->bits, NR_CPUS); }
static inline bool cpumask_and(struct cpumask *d, const struct cpumask *a, const struct cpumask *b) { return bitmap_and(d->bits, a->bits, b->bits, NR_CPUS); }
static inline unsigned int cpumask_first(const struct cpumask *m) { return (unsigned int)find_first_bit(m->bits, NR_CPUS); }
static inline unsigned int cpumask_next(int n, const struct cpumask *m) { return (unsigned int)find_next_bit(m->bits, NR_CPUS, (unsigned long)(n + 1)); }
const struct cpumask *lkc_cpu_possible_mask(void);
#define cpu_possible_mask lkc_cpu_possible_mask()
#define cpu_online_mask lkc_cpu_possible_mask()
#define cpu_present_mask lkc_cpu_possible_mask()
#define for_each_cpu(cpu, mask) for ((cpu) = -1; (cpu) = (int)cpumask_next((cpu), (mask)), (cpu) < (int)nr_cpu_ids;)
#define for_each_possible_cpu(cpu) for_each_cpu((cpu), cpu_possible_mask)
#define for_each_online_cpu(cpu) for_each_cpu((cpu), cpu_online_mask)
static inline bool zalloc_cpumask_var(cpumask_var_t *m, gfp_t f) { cpumask_clear(*m); return true; }
static inline bool alloc_cpumask_var(cpumask_var_t *m, gfp_t f) { return true; }
static inline void free_cpumask_var(cpumask_var_t m) { }

// per-CPU variables: an array indexed by CPU
#define DEFINE_PER_CPU(type, name) __typeof__(type) name[NR_CPUS]
#define DECLARE_PER_CPU(type, name) extern __typeof__(type) name[NR_CPUS]
#define per_cpu(var, cpu) ((var)[(cpu)])
#define per_cpu_ptr(var, cpu) (&(var)[(cpu)])
#define this_cpu_ptr(var) (&(var)[lkc_cpu()])
#define get_cpu_var(var) (*({ preempt_disable(); &(var)[lkc_cpu()]; }))
#define put_cpu_var(var) preempt_enable()
#define this_cpu_read(var) ((var)[lkc_cpu()])
#define this_cpu_write(var, v) ((var)[lkc_cpu()] = (v))
#define this_cpu_inc(var) ((var)[lkc_cpu()]++)

// --- NUMA: one node --------------------------------------------------------------------------------------------------
#define NUMA_NO_NODE (-1)
#define MAX_NUMNODES_LKC 1
typedef struct { DECLARE_BITMAP(bits, 64); } nodemask_t;
#define NODE_MASK_NONE { { 0 } }
#define NODE_MASK_ALL { { 1 } }
#define node_set(n, m) set_bit((n), (m).bits)
#define node_clear(n, m) clear_bit((n), (m).bits)
#define node_isset(n, m) test_bit((n), (m).bits)
#define nodes_clear(m) bitmap_zero((m).bits, 64)
#define nodes_empty(m) bitmap_empty((m).bits, 64)
#define nodes_weight(m) bitmap_weight((m).bits, 64)
#define __nodes_weight(m, n) bitmap_weight((m)->bits, (n))
extern nodemask_t lkc_node_possible_map;
#define node_possible_map lkc_node_possible_map
#define node_online_map lkc_node_possible_map
#define first_node(m) ((int)find_first_bit((m).bits, 64))
#define next_node(n, m) ((int)find_next_bit((m).bits, 64, (unsigned long)(n) + 1))
#define for_each_node_mask(n, m) for ((n) = first_node(m); (n) < MAX_NUMNODES; (n) = next_node((n), (m)))
#define for_each_node(n) for ((n) = 0; (n) < MAX_NUMNODES; (n)++)
#define for_each_online_node(n) for_each_node(n)
#define for_each_node_state(n, s) for_each_node(n)
#define N_MEMORY 0
#define N_CPU 1
#define N_ONLINE 2
#define N_POSSIBLE 3
#define num_possible_nodes() 1
#define num_online_nodes() 1
#define node_online(n) ((n) == 0)
#define node_possible(n) ((n) == 0)
#define node_state(n, s) ((n) == 0)
#define nr_node_ids 1
#define numa_node_id() 0
#define numa_mem_id() 0
#define cpu_to_node(c) 0
#define dev_to_node(d) NUMA_NO_NODE
#define cpumask_of_node(n) cpu_possible_mask
#define node_distance(a, b) ((a) == (b) ? 10 : 20)

// --- tasks -----------------------------------------------------------------------------------------------------------
// A task_struct is the Linux view of the thread running nvidia-uvm code. NVGUVM enters nvidia-uvm only through
// lkc_task_enter / lkc_task_leave (one ioctl, open, close or start), from lkc kernel threads, or from the interrupt
// path, so current is always an lkc task: never a guess at another thread.
#define TASK_COMM_LEN 16
#define TASK_RUNNING 0
#define TASK_INTERRUPTIBLE 1
#define TASK_UNINTERRUPTIBLE 2
#define TASK_KILLABLE TASK_UNINTERRUPTIBLE
#define PF_KTHREAD 0x00200000
#define PF_MEMALLOC 0x00000800
#define PF_EXITING 0x00000004
struct mm_struct;
struct task_struct {
    struct mm_struct *mm;
    pid_t pid, tgid;
    unsigned int flags;
    char comm[TASK_COMM_LEN];
    int state;
    // lkc
    thread_t thread;
    proc_t proc;
    struct lkc_kthread *kthread;
    struct task_struct *lkc_next;
    void *stack;
};
#define KSTK_EIP(t) 0ul
struct task_struct *lkc_current(void);
#define current lkc_current()
#define get_current() lkc_current()
void lkc_task_enter(struct task_struct *t, struct mm_struct *mm);
void lkc_task_leave(struct task_struct *t);
bool fatal_signal_pending(struct task_struct *t);
#define signal_pending(t) fatal_signal_pending(t)
#define set_current_state(s) (current->state = (s))
#define __set_current_state(s) (current->state = (s))
#define task_pid_nr(t) ((t)->pid)
#define task_tgid_nr(t) ((t)->tgid)
#define task_pid_vnr(t) ((t)->pid)
#define task_tgid_vnr(t) ((t)->tgid)
#define get_task_comm(buf, t) strlcpy((buf), (t)->comm, sizeof(buf))
void schedule(void);
long schedule_timeout(long timeout);
#define schedule_timeout_uninterruptible(t) ({ set_current_state(TASK_UNINTERRUPTIBLE); schedule_timeout(t); })
#define schedule_timeout_interruptible(t) ({ set_current_state(TASK_INTERRUPTIBLE); schedule_timeout(t); })
#define yield() schedule()
#define MAX_SCHEDULE_TIMEOUT LONG_MAX
static inline void *task_stack_page(const struct task_struct *t) { return NULL; }
#define THREAD_SIZE (16 * 1024)

// --- spin locks ------------------------------------------------------------------------------------------------------
typedef struct { volatile u32 locked; } spinlock_t;
typedef spinlock_t raw_spinlock_t;
typedef struct { volatile s32 count; } rwlock_t;   // > 0 readers, -1 a writer
#define __SPIN_LOCK_UNLOCKED(n) { 0 }
#define DEFINE_SPINLOCK(n) spinlock_t n = __SPIN_LOCK_UNLOCKED(n)
static inline void spin_lock_init(spinlock_t *l) { l->locked = 0; }
#define raw_spin_lock_init spin_lock_init
void lkc_spin_lock(spinlock_t *l);
void lkc_spin_unlock(spinlock_t *l);
bool lkc_spin_trylock(spinlock_t *l);
#define spin_lock(l) lkc_spin_lock(l)
#define spin_unlock(l) lkc_spin_unlock(l)
#define spin_trylock(l) lkc_spin_trylock(l)
#define spin_lock_irq(l) lkc_spin_lock(l)
#define spin_unlock_irq(l) lkc_spin_unlock(l)
#define spin_lock_bh(l) lkc_spin_lock(l)
#define spin_unlock_bh(l) lkc_spin_unlock(l)
#define spin_lock_irqsave(l, f) do { (f) = 0; lkc_spin_lock(l); } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(f); lkc_spin_unlock(l); } while (0)
#define spin_is_locked(l) (READ_ONCE((l)->locked) != 0)
#define assert_spin_locked(l) BUG_ON(!spin_is_locked(l))
#define raw_spin_lock spin_lock
#define raw_spin_unlock spin_unlock
#define raw_spin_lock_irqsave spin_lock_irqsave
#define raw_spin_unlock_irqrestore spin_unlock_irqrestore
static inline void rwlock_init(rwlock_t *l) { l->count = 0; }
void lkc_read_lock(rwlock_t *l);
void lkc_read_unlock(rwlock_t *l);
void lkc_write_lock(rwlock_t *l);
void lkc_write_unlock(rwlock_t *l);
#define read_lock(l) lkc_read_lock(l)
#define read_unlock(l) lkc_read_unlock(l)
#define write_lock(l) lkc_write_lock(l)
#define write_unlock(l) lkc_write_unlock(l)
#define read_lock_irqsave(l, f) do { (f) = 0; lkc_read_lock(l); } while (0)
#define read_unlock_irqrestore(l, f) do { (void)(f); lkc_read_unlock(l); } while (0)
#define write_lock_irqsave(l, f) do { (f) = 0; lkc_write_lock(l); } while (0)
#define write_unlock_irqrestore(l, f) do { (void)(f); lkc_write_unlock(l); } while (0)

// --- sleeping locks --------------------------------------------------------------------------------------------------
struct lockdep_map { int unused; };
struct lock_class_key { int unused; };
#define lockdep_assert_held(l) do { } while (0)
#define lockdep_set_class(l, k) do { } while (0)
#define lockdep_set_class_and_name(l, k, n) do { } while (0)
#define SINGLE_DEPTH_NESTING 1
struct mutex { spinlock_t wait_lock; thread_t owner; u32 waiters; };
#define DEFINE_MUTEX(n) struct mutex n = { { 0 }, NULL, 0 }
static inline void mutex_init(struct mutex *m) { m->wait_lock.locked = 0; m->owner = NULL; m->waiters = 0; }
#define __mutex_init(m, n, k) mutex_init(m)
static inline void mutex_destroy(struct mutex *m) { }
void mutex_lock(struct mutex *m);
int mutex_lock_interruptible(struct mutex *m);
int mutex_lock_killable(struct mutex *m);
#define mutex_lock_nested(m, sub) mutex_lock(m)
int mutex_trylock(struct mutex *m);
void mutex_unlock(struct mutex *m);
static inline bool mutex_is_locked(struct mutex *m) { return READ_ONCE(m->owner) != NULL; }

struct rw_semaphore { spinlock_t wait_lock; s32 count; thread_t owner; u32 waiters; };   // count > 0 readers, -1 writer
#define DECLARE_RWSEM(n) struct rw_semaphore n = { { 0 }, 0, NULL, 0 }
static inline void init_rwsem(struct rw_semaphore *s) { s->wait_lock.locked = 0; s->count = 0; s->owner = NULL; s->waiters = 0; }
void down_read(struct rw_semaphore *s);
int down_read_trylock(struct rw_semaphore *s);
int down_read_killable(struct rw_semaphore *s);
void up_read(struct rw_semaphore *s);
void down_write(struct rw_semaphore *s);
int down_write_trylock(struct rw_semaphore *s);
int down_write_killable(struct rw_semaphore *s);
void up_write(struct rw_semaphore *s);
void downgrade_write(struct rw_semaphore *s);
#define down_read_nested(s, sub) down_read(s)
#define down_write_nested(s, sub) down_write(s)
#define down_read_non_owner(s) down_read(s)
#define up_read_non_owner(s) up_read(s)
static inline int rwsem_is_locked(struct rw_semaphore *s) { return READ_ONCE(s->count) != 0; }
#define lockdep_assert_held_write(s) do { } while (0)
#define lockdep_assert_held_read(s) do { } while (0)

struct semaphore { spinlock_t lock; s32 count; u32 waiters; };
static inline void sema_init(struct semaphore *s, int v) { s->lock.locked = 0; s->count = v; s->waiters = 0; }
void down(struct semaphore *s);
int down_interruptible(struct semaphore *s);
int down_killable(struct semaphore *s);
int down_trylock(struct semaphore *s);
int down_timeout(struct semaphore *s, long jiffies);
void up(struct semaphore *s);

// --- wait queues and completions -------------------------------------------------------------------------------------
struct wait_queue_head { spinlock_t lock; u32 waiters; };
typedef struct wait_queue_head wait_queue_head_t;
#define DECLARE_WAIT_QUEUE_HEAD(n) wait_queue_head_t n = { { 0 }, 0 }
static inline void init_waitqueue_head(wait_queue_head_t *q) { q->lock.locked = 0; q->waiters = 0; }
void wake_up(wait_queue_head_t *q);
#define wake_up_all(q) wake_up(q)
#define wake_up_interruptible(q) wake_up(q)
#define wake_up_interruptible_all(q) wake_up(q)
// lkc_wait_prepare asserts a wait on the queue (under its lock, so no wake_up after it is lost); then either
// lkc_wait_cancel withdraws it (the condition became true meanwhile) or lkc_wait_block blocks until a wake_up or the
// deadline (0: none) and answers whether the deadline passed.
void lkc_wait_prepare(wait_queue_head_t *q);
void lkc_wait_cancel(wait_queue_head_t *q);
bool lkc_wait_block(wait_queue_head_t *q, u64 deadline_abs);
u64 lkc_deadline_after_jiffies(long timeout);
#define wait_event(wq, cond) do { while (!(cond)) { lkc_wait_prepare(&(wq)); if (cond) { lkc_wait_cancel(&(wq)); break; } lkc_wait_block(&(wq), 0); } } while (0)
#define wait_event_interruptible(wq, cond) ({ wait_event(wq, cond); 0; })
#define wait_event_killable(wq, cond) ({ wait_event(wq, cond); 0; })
#define wait_event_timeout(wq, cond, timeout) ({                                                                \
    long __ret = (timeout); u64 __dl = lkc_deadline_after_jiffies(__ret); bool __to = false;                      \
    while (!(cond) && !__to) { lkc_wait_prepare(&(wq)); if (cond) { lkc_wait_cancel(&(wq)); break; }          \
                               __to = lkc_wait_block(&(wq), __dl); }                                              \
    (cond) ? (__ret ? __ret : 1) : 0; })
#define wait_event_interruptible_timeout(wq, cond, t) wait_event_timeout(wq, cond, t)
void wake_up_bit(void *word, int bit);
// wait_on_bit_lock: sets the bit, sleeping until it is clear; wake_up_bit wakes the waiters of that word and bit
int wait_on_bit_lock(unsigned long *word, int bit, unsigned int mode);
#define clear_and_wake_up_bit(bit, word) do { clear_bit_unlock((bit), (word)); smp_mb__after_atomic(); wake_up_bit((word), (bit)); } while (0)

struct completion { unsigned int done; wait_queue_head_t wait; };
#define DECLARE_COMPLETION(n) struct completion n = { 0, { { 0 }, 0 } }
#define DECLARE_COMPLETION_ONSTACK(n) DECLARE_COMPLETION(n)
static inline void init_completion(struct completion *c) { c->done = 0; init_waitqueue_head(&c->wait); }
static inline void reinit_completion(struct completion *c) { c->done = 0; }
void complete(struct completion *c);
void complete_all(struct completion *c);
void wait_for_completion(struct completion *c);
unsigned long wait_for_completion_timeout(struct completion *c, unsigned long timeout);
bool try_wait_for_completion(struct completion *c);
bool completion_done(struct completion *c);

// --- kernel threads --------------------------------------------------------------------------------------------------
struct task_struct *kthread_create_on_node(int (*fn)(void *), void *data, int node, const char *namefmt, ...) __printf(4, 5);
#define kthread_create(fn, data, namefmt, ...) kthread_create_on_node((fn), (data), NUMA_NO_NODE, (namefmt), ##__VA_ARGS__)
#define kthread_run(fn, data, namefmt, ...) ({ struct task_struct *__k = kthread_create((fn), (data), (namefmt), ##__VA_ARGS__); \
                                               if (!IS_ERR(__k)) wake_up_process(__k); __k; })
int wake_up_process(struct task_struct *t);
int kthread_stop(struct task_struct *t);
bool kthread_should_stop(void);
#define set_cpus_allowed_ptr(t, m) 0
#define kthread_bind(t, c) do { } while (0)

// --- RCU: nvidia-uvm reads under rcu_read_lock only what writers publish with rcu_assign_pointer and free after
// synchronize_rcu; lkc's grace period is a pass over every CPU, which no reader can span with interrupts off.
#define rcu_read_lock() lkc_irq_off()
#define rcu_read_unlock() lkc_irq_on()
#define rcu_dereference(p) READ_ONCE(p)
#define rcu_dereference_protected(p, c) (p)
#define rcu_access_pointer(p) READ_ONCE(p)
#define rcu_assign_pointer(p, v) smp_store_release(&(p), (v))
#define RCU_INIT_POINTER(p, v) WRITE_ONCE((p), (v))
void synchronize_rcu(void);

// --- time ------------------------------------------------------------------------------------------------------------
#define HZ 1000
#undef MSEC_PER_SEC
#define MSEC_PER_SEC 1000L
#undef USEC_PER_MSEC
#define USEC_PER_MSEC 1000L
#undef NSEC_PER_USEC
#define NSEC_PER_USEC 1000L
#undef NSEC_PER_MSEC
#define NSEC_PER_MSEC 1000000L
#undef USEC_PER_SEC
#define USEC_PER_SEC 1000000L
#undef NSEC_PER_SEC
#define NSEC_PER_SEC 1000000000L
u64 lkc_jiffies(void);
#define jiffies ((unsigned long)lkc_jiffies())
#define get_jiffies_64() lkc_jiffies()
#define INITIAL_JIFFIES 0
static inline unsigned long msecs_to_jiffies(unsigned int m) { return m; }
static inline unsigned long usecs_to_jiffies(unsigned int u) { return (u + 999) / 1000; }
static inline unsigned int jiffies_to_msecs(unsigned long j) { return (unsigned int)j; }
static inline unsigned int jiffies_to_usecs(unsigned long j) { return (unsigned int)(j * 1000); }
#define time_after(a, b) ((long)((b) - (a)) < 0)
#define time_before(a, b) time_after(b, a)
#define time_after_eq(a, b) ((long)((a) - (b)) >= 0)
#define time_before_eq(a, b) time_after_eq(b, a)
#define time_after64(a, b) ((s64)((b) - (a)) < 0)
#define time_before64(a, b) time_after64(b, a)
u64 ktime_get_raw_ns(void);
u64 ktime_get_ns(void);
static inline ktime_t ktime_get_raw(void) { return (ktime_t)ktime_get_raw_ns(); }
static inline ktime_t ktime_get(void) { return (ktime_t)ktime_get_ns(); }
static inline s64 ktime_to_ns(ktime_t t) { return t; }
static inline s64 ktime_to_us(ktime_t t) { return t / 1000; }
static inline s64 ktime_to_ms(ktime_t t) { return t / 1000000; }
static inline ktime_t ktime_sub(ktime_t a, ktime_t b) { return a - b; }
static inline ktime_t ktime_add(ktime_t a, ktime_t b) { return a + b; }
static inline ktime_t ktime_add_ns(ktime_t a, u64 n) { return a + (s64)n; }
static inline ktime_t ktime_add_us(ktime_t a, u64 u) { return a + (s64)u * 1000; }
static inline ktime_t ktime_add_ms(ktime_t a, u64 m) { return a + (s64)m * 1000000; }
static inline bool ktime_after(ktime_t a, ktime_t b) { return a > b; }
static inline bool ktime_before(ktime_t a, ktime_t b) { return a < b; }
static inline s64 ktime_us_delta(ktime_t a, ktime_t b) { return (a - b) / 1000; }
static inline ktime_t ns_to_ktime(u64 n) { return (ktime_t)n; }
static inline u64 ktime_get_real_ns(void) { return ktime_get_ns(); }
struct timespec64 { s64 tv_sec; long tv_nsec; };
void ktime_get_raw_ts64(struct timespec64 *ts);
void ktime_get_real_ts64(struct timespec64 *ts);
#define ktime_get_ts64 ktime_get_raw_ts64
void udelay(unsigned long us);
void ndelay(unsigned long ns);
void mdelay(unsigned long ms);
void msleep(unsigned int ms);
void usleep_range(unsigned long min_us, unsigned long max_us);
#define fsleep(us) usleep_range((us), (us))
