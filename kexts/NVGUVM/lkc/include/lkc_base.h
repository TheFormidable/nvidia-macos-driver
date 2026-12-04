/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// lkc base: types, compiler and kernel.h macros, printk, BUG/WARN, bit operations, bitmaps, lists, atomics, errors.
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>
#include <sys/types.h>
#include <sys/errno.h>
#include <libkern/libkern.h>
#include <libkern/OSAtomic.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <IOKit/IOLib.h>
#include <sys/kernel_types.h>

// libkern.h has min() and max() functions for u_int; Linux's are type-generic macros.
#undef min
#undef max
// and ffs() and fls() for int; Linux's fls takes unsigned int and its __ffs/__fls work on longs.
#define ffs(x) lkc_ffs(x)
#define fls(x) lkc_fls(x)

// --- types -----------------------------------------------------------------------------------------------------------
typedef int8_t   s8;   typedef uint8_t  u8;
typedef int16_t  s16;  typedef uint16_t u16;
typedef int32_t  s32;  typedef uint32_t u32;
typedef int64_t  s64;  typedef uint64_t u64;
typedef int8_t   __s8;  typedef uint8_t  __u8;
typedef int16_t  __s16; typedef uint16_t __u16;
typedef int32_t  __s32; typedef uint32_t __u32;
typedef int64_t  __s64; typedef uint64_t __u64;
typedef u64 phys_addr_t;
typedef u64 resource_size_t;
typedef u64 dma_addr_t;
typedef unsigned int gfp_t;
typedef long long loff_t;
typedef s64 ktime_t;
typedef unsigned long pgoff_t;
typedef struct { u64 pgprot; } pgprot_t;
typedef struct { int counter; } atomic_t;
typedef struct { s64 counter; } atomic64_t;
typedef atomic64_t atomic_long_t;
typedef u16 __le16; typedef u32 __le32; typedef u64 __le64;
typedef unsigned long kernel_ulong_t;
typedef unsigned long ulong;
typedef unsigned short umode_t;

// --- compiler --------------------------------------------------------------------------------------------------------
#define __user
#define __iomem
#define __force
#define __must_check __attribute__((warn_unused_result))
#define __always_inline inline __attribute__((always_inline))
#define noinline __attribute__((noinline))
#define __maybe_unused __attribute__((unused))
#define __always_unused __attribute__((unused))
#undef __used
#define __used __attribute__((used))
#define __packed __attribute__((packed))
#define __aligned(x) __attribute__((aligned(x)))
#define __printf(a, b) __attribute__((format(printf, a, b)))
#define __read_mostly
#define ____cacheline_aligned __attribute__((aligned(64)))
#define ____cacheline_aligned_in_smp ____cacheline_aligned
#define __cacheline_aligned ____cacheline_aligned
#define L1_CACHE_BYTES 64
#define SMP_CACHE_BYTES 64
#define __init
#define __exit
#undef __cold
#define __cold
#define __rcu
#define __percpu
#define __acquires(x)
#define __releases(x)
#define __must_hold(x)
#define fallthrough __attribute__((fallthrough))
#ifndef likely
#define likely(x)   __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#endif
#define barrier() __asm__ __volatile__("" ::: "memory")
#define READ_ONCE(x) (*(const volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, v) do { *(volatile __typeof__(x) *)&(x) = (v); } while (0)
#define ACCESS_ONCE(x) (*(volatile __typeof__(x) *)&(x))
#define mb()   __asm__ __volatile__("mfence" ::: "memory")
#define rmb()  __asm__ __volatile__("lfence" ::: "memory")
#define wmb()  __asm__ __volatile__("sfence" ::: "memory")
#define smp_mb()  mb()
#define smp_rmb() barrier()
#define smp_wmb() barrier()
#define smp_mb__before_atomic() barrier()
#define smp_mb__after_atomic()  barrier()
#define smp_load_acquire(p) ({ __typeof__(*(p)) ___v = READ_ONCE(*(p)); barrier(); ___v; })
#define smp_store_release(p, v) do { barrier(); WRITE_ONCE(*(p), (v)); } while (0)
#define dma_rmb() barrier()
#define dma_wmb() barrier()
#define cpu_relax() __asm__ __volatile__("pause" ::: "memory")
#define container_of(ptr, type, member) ((type *)(void *)((char *)(ptr) - offsetof(type, member)))
#define BUILD_BUG_ON(c) _Static_assert(!(c), "BUILD_BUG_ON(" #c ")")
#define BUILD_BUG_ON_NOT_POWER_OF_2(n) BUILD_BUG_ON((n) == 0 || (((n) & ((n) - 1)) != 0))
#define BUILD_BUG_ON_MSG(c, m) _Static_assert(!(c), m)
#define BUILD_BUG_ON_ZERO(e) ((int)(sizeof(struct { int:(-!!(e)); })))
#define __same_type(a, b) __builtin_types_compatible_p(__typeof__(a), __typeof__(b))
#define __must_be_array(a) BUILD_BUG_ON_ZERO(__same_type((a), &(a)[0]))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]) + __must_be_array(a))
#define __stringify_1(x) #x
#define __stringify(x) __stringify_1(x)
#define EXPORT_SYMBOL(s)
#define EXPORT_SYMBOL_GPL(s)
#define THIS_MODULE ((struct module *)0)
struct module;
#define MODULE_LICENSE(x)
#define MODULE_INFO(a, b)
#define MODULE_VERSION(x)
#define MODULE_DESCRIPTION(x)
#define MODULE_AUTHOR(x)
#define MODULE_ALIAS_CHARDEV_MAJOR(x)
#define module_init(f)
#define module_exit(f)

// module_param: each scalar parameter is recorded in __DATA,__lkc_params (name, address, size). lkc_params_apply sets
// only the ones on its allowlist from a boot-arg "nvguvm.<name>"; every other parameter keeps its default.
struct lkc_param { const char *name; void *addr; unsigned int size; unsigned int string; };
#define LKC_PARAM_ENTRY(pname, var)                                                                                     \
    static const struct lkc_param __lkc_param_##var __attribute__((used, aligned(8), section("__DATA,__lkc_params"))) = \
        { #pname, &(var), sizeof(var), __builtin_types_compatible_p(__typeof__(var), char *) };
#define module_param(name, type, perm) LKC_PARAM_ENTRY(name, name)
#define module_param_named(name, value, type, perm) LKC_PARAM_ENTRY(name, value)
void lkc_params_apply(void);
#define module_param_array(name, type, nump, perm)
#define module_param_string(name, string, len, perm)
#define MODULE_PARM_DESC(name, desc)

// --- kernel.h --------------------------------------------------------------------------------------------------------
#define min(a, b) ({ __typeof__(a) __a = (a); __typeof__(b) __b = (b); __a < __b ? __a : __b; })
#define max(a, b) ({ __typeof__(a) __a = (a); __typeof__(b) __b = (b); __a > __b ? __a : __b; })
#define min3(a, b, c) min(min(a, b), c)
#define max3(a, b, c) max(max(a, b), c)
#define min_t(t, a, b) ({ t __a = (a); t __b = (b); __a < __b ? __a : __b; })
#define max_t(t, a, b) ({ t __a = (a); t __b = (b); __a > __b ? __a : __b; })
#define clamp(v, lo, hi) min(max(v, lo), hi)
#define clamp_t(t, v, lo, hi) min_t(t, max_t(t, v, lo), hi)
#define swap(a, b) do { __typeof__(a) __t = (a); (a) = (b); (b) = __t; } while (0)
#define abs(x) ({ __typeof__(x) __x = (x); __x < 0 ? -__x : __x; })
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define DIV_ROUND_UP_ULL(n, d) DIV_ROUND_UP((unsigned long long)(n), (d))
#define roundup(x, y) ((((x) + ((y) - 1)) / (y)) * (y))
#define rounddown(x, y) ((x) - ((x) % (y)))
#define __round_mask(x, y) ((__typeof__(x))((y) - 1))
#define round_up(x, y) ((((x) - 1) | __round_mask(x, y)) + 1)
#define round_down(x, y) ((x) & ~__round_mask(x, y))
#define ALIGN(x, a) (((x) + ((__typeof__(x))(a) - 1)) & ~((__typeof__(x))(a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((__typeof__(x))(a) - 1))
#define IS_ALIGNED(x, a) (((x) & ((__typeof__(x))(a) - 1)) == 0)
#define PTR_ALIGN(p, a) ((__typeof__(p))ALIGN((unsigned long)(p), (a)))
#define upper_32_bits(n) ((u32)(((n) >> 16) >> 16))
#define lower_32_bits(n) ((u32)((n) & 0xffffffff))
#define U8_MAX  ((u8)~0U)
#define U16_MAX ((u16)~0U)
#define U32_MAX ((u32)~0U)
#define U64_MAX ((u64)~0ULL)
#define S32_MAX ((s32)(U32_MAX >> 1))
#define S64_MAX ((s64)(U64_MAX >> 1))
#ifndef INT_MAX
#define INT_MAX ((int)(~0U >> 1))
#define INT_MIN (-INT_MAX - 1)
#define UINT_MAX (~0U)
#define LONG_MAX ((long)(~0UL >> 1))
#define ULONG_MAX (~0UL)
#define LLONG_MAX ((long long)(~0ULL >> 1))
#define ULLONG_MAX (~0ULL)
#endif
#define SZ_1K   0x00000400
#define SZ_4K   0x00001000
#define SZ_8K   0x00002000
#define SZ_16K  0x00004000
#define SZ_32K  0x00008000
#define SZ_64K  0x00010000
#define SZ_128K 0x00020000
#define SZ_256K 0x00040000
#define SZ_512K 0x00080000
#define SZ_1M   0x00100000
#define SZ_2M   0x00200000
#define SZ_4M   0x00400000
#define SZ_8M   0x00800000
#define SZ_16M  0x01000000
#define SZ_32M  0x02000000
#define SZ_64M  0x04000000
#define SZ_128M 0x08000000
#define SZ_256M 0x10000000
#define SZ_512M 0x20000000
#define SZ_1G   0x40000000
#define SZ_2G   0x80000000ULL
#define SZ_4G   0x100000000ULL
#define KB(x) ((x) * 1024ULL)
#define BITS_PER_BYTE 8
#define BITS_PER_LONG_LONG 64
#define BITS_TO_LONGS(n) DIV_ROUND_UP(n, BITS_PER_LONG)
#define BIT(n) (1UL << (n))
#define BIT_ULL(n) (1ULL << (n))
#define BIT_MASK(n) (1UL << ((n) % BITS_PER_LONG))
#define BIT_WORD(n) ((n) / BITS_PER_LONG)
#define GENMASK(h, l) (((~0UL) - (1UL << (l)) + 1) & (~0UL >> (BITS_PER_LONG - 1 - (h))))
#define GENMASK_ULL(h, l) (((~0ULL) - (1ULL << (l)) + 1) & (~0ULL >> (63 - (h))))
#define do_div(n, base) ({ u32 __b = (base); u32 __r = (u32)((u64)(n) % __b); (n) = (u64)(n) / __b; __r; })
static inline u64 div_u64(u64 d, u32 v) { return d / v; }
static inline s64 div_s64(s64 d, s32 v) { return d / v; }
static inline u64 div64_u64(u64 d, u64 v) { return d / v; }
static inline u64 div_u64_rem(u64 d, u32 v, u32 *r) { *r = (u32)(d % v); return d / v; }
static inline u64 div64_u64_rem(u64 d, u64 v, u64 *r) { *r = d % v; return d / v; }
#define mult_frac(x, n, d) ({ __typeof__(x) __q = (x) / (d); __typeof__(x) __r = (x) % (d); __q * (n) + __r * (n) / (d); })
#define sizeof_field(T, m) sizeof(((T *)0)->m)
#define FIELD_SIZEOF(T, m) sizeof_field(T, m)
#define offsetofend(T, m) (offsetof(T, m) + sizeof_field(T, m))
#define struct_size(p, member, n) (sizeof(*(p)) + sizeof(*(p)->member) * (n))
#define might_sleep() do { } while (0)
#define might_fault() do { } while (0)
#define cond_resched() lkc_cond_resched()
#define IS_ENABLED(c) (defined(c))
#define kstrtoul(s, b, r) lkc_kstrtoul((s), (b), (r))
void lkc_cond_resched(void);
int lkc_kstrtoul(const char *s, unsigned int base, unsigned long *res);

// --- printk ----------------------------------------------------------------------------------------------------------
#define KERN_EMERG   "<0>"
#define KERN_ALERT   "<1>"
#define KERN_CRIT    "<2>"
#define KERN_ERR     "<3>"
#define KERN_WARNING "<4>"
#define KERN_NOTICE  "<5>"
#define KERN_INFO    "<6>"
#define KERN_DEBUG   "<7>"
#define KERN_CONT    ""
#define KERN_DEFAULT ""
int printk(const char *fmt, ...) __printf(1, 2);
int vprintk(const char *fmt, va_list ap);
#ifndef pr_fmt
#define pr_fmt(fmt) fmt
#endif
#define pr_emerg(fmt, ...)   printk(KERN_EMERG pr_fmt(fmt), ##__VA_ARGS__)
#define pr_alert(fmt, ...)   printk(KERN_ALERT pr_fmt(fmt), ##__VA_ARGS__)
#define pr_crit(fmt, ...)    printk(KERN_CRIT pr_fmt(fmt), ##__VA_ARGS__)
#define pr_err(fmt, ...)     printk(KERN_ERR pr_fmt(fmt), ##__VA_ARGS__)
#define pr_warn(fmt, ...)    printk(KERN_WARNING pr_fmt(fmt), ##__VA_ARGS__)
#define pr_warning pr_warn
#define pr_notice(fmt, ...)  printk(KERN_NOTICE pr_fmt(fmt), ##__VA_ARGS__)
#define pr_info(fmt, ...)    printk(KERN_INFO pr_fmt(fmt), ##__VA_ARGS__)
#define pr_cont(fmt, ...)    printk(KERN_CONT fmt, ##__VA_ARGS__)
#define no_printk(fmt, ...) ({ if (0) printk(fmt, ##__VA_ARGS__); 0; })
#define printk_ratelimited(fmt, ...) printk(fmt, ##__VA_ARGS__)
#define pr_debug(fmt, ...)   do { if (0) printk(KERN_DEBUG pr_fmt(fmt), ##__VA_ARGS__); } while (0)
#define pr_devel(fmt, ...)   pr_debug(fmt, ##__VA_ARGS__)
#define pr_info_ratelimited(fmt, ...) pr_info(fmt, ##__VA_ARGS__)
#define pr_err_ratelimited(fmt, ...)  pr_err(fmt, ##__VA_ARGS__)
#define pr_warn_ratelimited(fmt, ...) pr_warn(fmt, ##__VA_ARGS__)
#define pr_info_once(fmt, ...) ({ static bool __p; if (!__p) { __p = true; pr_info(fmt, ##__VA_ARGS__); } })
#define pr_warn_once(fmt, ...) ({ static bool __p; if (!__p) { __p = true; pr_warn(fmt, ##__VA_ARGS__); } })
#define printk_ratelimit() 1
#define dump_stack() lkc_dump_stack()
void lkc_dump_stack(void);
struct ratelimit_state { int interval, burst; };
#define DEFINE_RATELIMIT_STATE(name, i, b) struct ratelimit_state name = { (i), (b) }
#define __ratelimit(rs) 1
#define DEFAULT_RATELIMIT_INTERVAL (5 * HZ)
#define DEFAULT_RATELIMIT_BURST 10

// --- BUG / WARN: a BUG stops the kernel as Linux's does; WARN logs and continues --------------------------------------
#define BUG() panic("nvidia-uvm BUG at %s:%d", __FILE__, __LINE__)
#define BUG_ON(c) do { if (unlikely(c)) BUG(); } while (0)
#define WARN(c, fmt, ...) ({ int __w = !!(c); if (unlikely(__w)) { printk(KERN_WARNING "WARNING at %s:%d: " fmt, __FILE__, __LINE__, ##__VA_ARGS__); } unlikely(__w); })
#define WARN_ON(c) ({ int __w = !!(c); if (unlikely(__w)) printk(KERN_WARNING "WARNING at %s:%d\n", __FILE__, __LINE__); unlikely(__w); })
#define WARN_ON_ONCE(c) ({ static bool __o; int __w = !!(c); if (unlikely(__w) && !__o) { __o = true; printk(KERN_WARNING "WARNING at %s:%d\n", __FILE__, __LINE__); } unlikely(__w); })
#define WARN_ONCE(c, fmt, ...) ({ static bool __o; int __w = !!(c); if (unlikely(__w) && !__o) { __o = true; printk(KERN_WARNING fmt, ##__VA_ARGS__); } unlikely(__w); })

// --- errors ----------------------------------------------------------------------------------------------------------
// Linux's errno numbers, which nvidia-uvm returns from its file operations: NVGUVM's user client gives them back as the
// Linux ioctl answer, so they are Linux's values, not BSD's (sys/errno.h).
#undef EPERM
#undef ENOENT
#undef ESRCH
#undef EINTR
#undef EIO
#undef ENXIO
#undef E2BIG
#undef ENOEXEC
#undef EBADF
#undef ECHILD
#undef EAGAIN
#undef ENOMEM
#undef EACCES
#undef EFAULT
#undef EBUSY
#undef EEXIST
#undef ENODEV
#undef EINVAL
#undef ENOSPC
#undef ERANGE
#undef ENOSYS
#undef ENOTSUPP
#undef EOPNOTSUPP
#undef ETIMEDOUT
#undef ENOTTY
#undef EDEADLK
#undef ENODATA
#undef EOVERFLOW
#undef ENOTEMPTY
#undef EWOULDBLOCK
#undef EALREADY
#define EPERM 1
#define ENOENT 2
#define ESRCH 3
#define EINTR 4
#define EIO 5
#define ENXIO 6
#define E2BIG 7
#define ENOEXEC 8
#define EBADF 9
#define ECHILD 10
#define EAGAIN 11
#define EWOULDBLOCK EAGAIN
#define ENOMEM 12
#define EACCES 13
#define EFAULT 14
#define EBUSY 16
#define EEXIST 17
#define ENODEV 19
#define EINVAL 22
#define ENOTTY 25
#define ENOSPC 28
#define ERANGE 34
#define EDEADLK 35
#define ENOSYS 38
#define ENOTEMPTY 39
#define ENODATA 61
#define EOVERFLOW 75
#define EOPNOTSUPP 95
#define ETIMEDOUT 110
#define EALREADY 114
#define EBADFD 77
#define ERESTARTSYS 512
#define ENOTSUPP 524
#define MAX_ERRNO 4095
#define IS_ERR_VALUE(x) unlikely((unsigned long)(void *)(x) >= (unsigned long)-MAX_ERRNO)
static inline void *ERR_PTR(long e) { return (void *)e; }
static inline long PTR_ERR(const void *p) { return (long)p; }
static inline bool IS_ERR(const void *p) { return IS_ERR_VALUE((unsigned long)p); }
static inline bool IS_ERR_OR_NULL(const void *p) { return !p || IS_ERR(p); }
static inline void *ERR_CAST(const void *p) { return (void *)p; }
static inline int PTR_ERR_OR_ZERO(const void *p) { return IS_ERR(p) ? (int)PTR_ERR(p) : 0; }

// --- bit operations --------------------------------------------------------------------------------------------------
static inline int lkc_fls(unsigned int x) { return x ? 32 - __builtin_clz(x) : 0; }
static inline int fls64(u64 x) { return x ? 64 - __builtin_clzll(x) : 0; }
static inline int lkc_ffs(int x) { return __builtin_ffs(x); }
static inline unsigned long __ffs(unsigned long x) { return (unsigned long)__builtin_ctzl(x); }
static inline unsigned long __fls(unsigned long x) { return (unsigned long)(63 - __builtin_clzl(x)); }
static inline unsigned long ffz(unsigned long x) { return __ffs(~x); }
static inline unsigned int hweight8(unsigned int w) { return (unsigned int)__builtin_popcount(w & 0xff); }
static inline unsigned int hweight16(unsigned int w) { return (unsigned int)__builtin_popcount(w & 0xffff); }
static inline unsigned int hweight32(unsigned int w) { return (unsigned int)__builtin_popcount(w); }
static inline unsigned long hweight64(u64 w) { return (unsigned long)__builtin_popcountll(w); }
static inline unsigned long hweight_long(unsigned long w) { return (unsigned long)__builtin_popcountl(w); }
static inline void set_bit(long nr, volatile unsigned long *a)
{ __atomic_fetch_or(&a[BIT_WORD(nr)], BIT_MASK(nr), __ATOMIC_SEQ_CST); }
static inline void clear_bit(long nr, volatile unsigned long *a)
{ __atomic_fetch_and(&a[BIT_WORD(nr)], ~BIT_MASK(nr), __ATOMIC_SEQ_CST); }
static inline void change_bit(long nr, volatile unsigned long *a)
{ __atomic_fetch_xor(&a[BIT_WORD(nr)], BIT_MASK(nr), __ATOMIC_SEQ_CST); }
static inline bool test_and_set_bit(long nr, volatile unsigned long *a)
{ return (__atomic_fetch_or(&a[BIT_WORD(nr)], BIT_MASK(nr), __ATOMIC_SEQ_CST) & BIT_MASK(nr)) != 0; }
static inline bool test_and_clear_bit(long nr, volatile unsigned long *a)
{ return (__atomic_fetch_and(&a[BIT_WORD(nr)], ~BIT_MASK(nr), __ATOMIC_SEQ_CST) & BIT_MASK(nr)) != 0; }
static inline bool test_and_set_bit_lock(long nr, volatile unsigned long *a) { return test_and_set_bit(nr, a); }
static inline void clear_bit_unlock(long nr, volatile unsigned long *a) { clear_bit(nr, a); }
static inline void __set_bit(long nr, volatile unsigned long *a) { a[BIT_WORD(nr)] |= BIT_MASK(nr); }
static inline void __clear_bit(long nr, volatile unsigned long *a) { a[BIT_WORD(nr)] &= ~BIT_MASK(nr); }
static inline void __change_bit(long nr, volatile unsigned long *a) { a[BIT_WORD(nr)] ^= BIT_MASK(nr); }
static inline bool __test_and_set_bit(long nr, volatile unsigned long *a)
{ bool o = (a[BIT_WORD(nr)] & BIT_MASK(nr)) != 0; a[BIT_WORD(nr)] |= BIT_MASK(nr); return o; }
static inline bool __test_and_clear_bit(long nr, volatile unsigned long *a)
{ bool o = (a[BIT_WORD(nr)] & BIT_MASK(nr)) != 0; a[BIT_WORD(nr)] &= ~BIT_MASK(nr); return o; }
static inline bool test_bit(long nr, const volatile unsigned long *a) { return (a[BIT_WORD(nr)] & BIT_MASK(nr)) != 0; }
// ilog2 and its kin are integer constant expressions for a constant argument (nvidia-uvm sizes bit-fields and arrays
// with them), as Linux's const_ilog2 makes them.
#define lkc_const_ilog2(n) ( \
    (n) & (1ULL << 63) ? 63 : \
    (n) & (1ULL << 62) ? 62 : \
    (n) & (1ULL << 61) ? 61 : \
    (n) & (1ULL << 60) ? 60 : \
    (n) & (1ULL << 59) ? 59 : \
    (n) & (1ULL << 58) ? 58 : \
    (n) & (1ULL << 57) ? 57 : \
    (n) & (1ULL << 56) ? 56 : \
    (n) & (1ULL << 55) ? 55 : \
    (n) & (1ULL << 54) ? 54 : \
    (n) & (1ULL << 53) ? 53 : \
    (n) & (1ULL << 52) ? 52 : \
    (n) & (1ULL << 51) ? 51 : \
    (n) & (1ULL << 50) ? 50 : \
    (n) & (1ULL << 49) ? 49 : \
    (n) & (1ULL << 48) ? 48 : \
    (n) & (1ULL << 47) ? 47 : \
    (n) & (1ULL << 46) ? 46 : \
    (n) & (1ULL << 45) ? 45 : \
    (n) & (1ULL << 44) ? 44 : \
    (n) & (1ULL << 43) ? 43 : \
    (n) & (1ULL << 42) ? 42 : \
    (n) & (1ULL << 41) ? 41 : \
    (n) & (1ULL << 40) ? 40 : \
    (n) & (1ULL << 39) ? 39 : \
    (n) & (1ULL << 38) ? 38 : \
    (n) & (1ULL << 37) ? 37 : \
    (n) & (1ULL << 36) ? 36 : \
    (n) & (1ULL << 35) ? 35 : \
    (n) & (1ULL << 34) ? 34 : \
    (n) & (1ULL << 33) ? 33 : \
    (n) & (1ULL << 32) ? 32 : \
    (n) & (1ULL << 31) ? 31 : \
    (n) & (1ULL << 30) ? 30 : \
    (n) & (1ULL << 29) ? 29 : \
    (n) & (1ULL << 28) ? 28 : \
    (n) & (1ULL << 27) ? 27 : \
    (n) & (1ULL << 26) ? 26 : \
    (n) & (1ULL << 25) ? 25 : \
    (n) & (1ULL << 24) ? 24 : \
    (n) & (1ULL << 23) ? 23 : \
    (n) & (1ULL << 22) ? 22 : \
    (n) & (1ULL << 21) ? 21 : \
    (n) & (1ULL << 20) ? 20 : \
    (n) & (1ULL << 19) ? 19 : \
    (n) & (1ULL << 18) ? 18 : \
    (n) & (1ULL << 17) ? 17 : \
    (n) & (1ULL << 16) ? 16 : \
    (n) & (1ULL << 15) ? 15 : \
    (n) & (1ULL << 14) ? 14 : \
    (n) & (1ULL << 13) ? 13 : \
    (n) & (1ULL << 12) ? 12 : \
    (n) & (1ULL << 11) ? 11 : \
    (n) & (1ULL << 10) ? 10 : \
    (n) & (1ULL << 9) ? 9 : \
    (n) & (1ULL << 8) ? 8 : \
    (n) & (1ULL << 7) ? 7 : \
    (n) & (1ULL << 6) ? 6 : \
    (n) & (1ULL << 5) ? 5 : \
    (n) & (1ULL << 4) ? 4 : \
    (n) & (1ULL << 3) ? 3 : \
    (n) & (1ULL << 2) ? 2 : \
    (n) & (1ULL << 1) ? 1 : 0)
#define ilog2(n) (__builtin_constant_p(n) ? lkc_const_ilog2((u64)(n)) : (fls64((u64)(n)) - 1))
#define is_power_of_2(n) (((n) != 0) && (((n) & ((n) - 1)) == 0))
#define order_base_2(n) ((n) > 1 ? ilog2((n) - 1) + 1 : 0)
#define roundup_pow_of_two(n) (__builtin_constant_p(n) ? (((n) <= 1) ? 1UL : (1UL << (ilog2((n) - 1) + 1))) : lkc_roundup_pow_of_two(n))
#define rounddown_pow_of_two(n) (1UL << ilog2(n))
static inline unsigned long lkc_roundup_pow_of_two(unsigned long n) { return n <= 1 ? 1 : 1UL << fls64(n - 1); }

// --- bitmaps ---------------------------------------------------------------------------------------------------------
#define DECLARE_BITMAP(name, bits) unsigned long name[BITS_TO_LONGS(bits)]
#define BITMAP_FIRST_WORD_MASK(start) (~0UL << ((start) & (BITS_PER_LONG - 1)))
#define BITMAP_LAST_WORD_MASK(nbits) (~0UL >> (-(nbits) & (BITS_PER_LONG - 1)))
unsigned long find_next_bit(const unsigned long *a, unsigned long size, unsigned long off);
unsigned long find_next_zero_bit(const unsigned long *a, unsigned long size, unsigned long off);
unsigned long find_last_bit(const unsigned long *a, unsigned long size);
unsigned long find_next_and_bit(const unsigned long *a, const unsigned long *b, unsigned long size, unsigned long off);
#define find_first_bit(a, size) find_next_bit((a), (size), 0)
#define find_first_zero_bit(a, size) find_next_zero_bit((a), (size), 0)
#define for_each_set_bit(bit, addr, size) \
    for ((bit) = find_first_bit((addr), (size)); (bit) < (size); (bit) = find_next_bit((addr), (size), (bit) + 1))
#define for_each_set_bit_from(bit, addr, size) \
    for ((bit) = find_next_bit((addr), (size), (bit)); (bit) < (size); (bit) = find_next_bit((addr), (size), (bit) + 1))
#define for_each_clear_bit(bit, addr, size) \
    for ((bit) = find_first_zero_bit((addr), (size)); (bit) < (size); (bit) = find_next_zero_bit((addr), (size), (bit) + 1))
#define for_each_clear_bit_from(bit, addr, size) \
    for ((bit) = find_next_zero_bit((addr), (size), (bit)); (bit) < (size); (bit) = find_next_zero_bit((addr), (size), (bit) + 1))
void bitmap_zero(unsigned long *d, unsigned int n);
void bitmap_fill(unsigned long *d, unsigned int n);
void bitmap_copy(unsigned long *d, const unsigned long *s, unsigned int n);
bool bitmap_and(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int n);
void bitmap_or(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int n);
void bitmap_xor(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int n);
bool bitmap_andnot(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int n);
void bitmap_complement(unsigned long *d, const unsigned long *s, unsigned int n);
bool bitmap_equal(const unsigned long *a, const unsigned long *b, unsigned int n);
bool bitmap_intersects(const unsigned long *a, const unsigned long *b, unsigned int n);
bool bitmap_subset(const unsigned long *a, const unsigned long *b, unsigned int n);
bool bitmap_empty(const unsigned long *s, unsigned int n);
bool bitmap_full(const unsigned long *s, unsigned int n);
unsigned int bitmap_weight(const unsigned long *s, unsigned int n);
void bitmap_set(unsigned long *m, unsigned int start, unsigned int n);
void bitmap_clear(unsigned long *m, unsigned int start, unsigned int n);
void bitmap_shift_left(unsigned long *d, const unsigned long *s, unsigned int shift, unsigned int n);
void bitmap_shift_right(unsigned long *d, const unsigned long *s, unsigned int shift, unsigned int n);
unsigned long bitmap_find_next_zero_area(unsigned long *m, unsigned long size, unsigned long start, unsigned int nr,
                                         unsigned long align_mask);

// --- atomics ---------------------------------------------------------------------------------------------------------
#define ATOMIC_INIT(i) { (i) }
#define ATOMIC64_INIT(i) { (i) }
#define ATOMIC_LONG_INIT(i) { (i) }
#define LKC_ATOMIC_OPS(pfx, T, V)                                                                                        \
static inline V pfx##_read(const T *v) { return __atomic_load_n(&v->counter, __ATOMIC_RELAXED); }                        \
static inline void pfx##_set(T *v, V i) { __atomic_store_n(&v->counter, i, __ATOMIC_RELAXED); }                           \
static inline V pfx##_read_acquire(const T *v) { return __atomic_load_n(&v->counter, __ATOMIC_ACQUIRE); }                \
static inline void pfx##_set_release(T *v, V i) { __atomic_store_n(&v->counter, i, __ATOMIC_RELEASE); }                   \
static inline void pfx##_add(V i, T *v) { __atomic_fetch_add(&v->counter, i, __ATOMIC_SEQ_CST); }                         \
static inline void pfx##_sub(V i, T *v) { __atomic_fetch_sub(&v->counter, i, __ATOMIC_SEQ_CST); }                         \
static inline void pfx##_inc(T *v) { pfx##_add(1, v); }                                                                   \
static inline void pfx##_dec(T *v) { pfx##_sub(1, v); }                                                                   \
static inline V pfx##_add_return(V i, T *v) { return __atomic_add_fetch(&v->counter, i, __ATOMIC_SEQ_CST); }              \
static inline V pfx##_sub_return(V i, T *v) { return __atomic_sub_fetch(&v->counter, i, __ATOMIC_SEQ_CST); }              \
static inline V pfx##_inc_return(T *v) { return pfx##_add_return(1, v); }                                                \
static inline V pfx##_dec_return(T *v) { return pfx##_sub_return(1, v); }                                                \
static inline V pfx##_fetch_add(V i, T *v) { return __atomic_fetch_add(&v->counter, i, __ATOMIC_SEQ_CST); }               \
static inline V pfx##_fetch_sub(V i, T *v) { return __atomic_fetch_sub(&v->counter, i, __ATOMIC_SEQ_CST); }               \
static inline V pfx##_fetch_or(V i, T *v) { return __atomic_fetch_or(&v->counter, i, __ATOMIC_SEQ_CST); }                 \
static inline V pfx##_fetch_and(V i, T *v) { return __atomic_fetch_and(&v->counter, i, __ATOMIC_SEQ_CST); }               \
static inline void pfx##_or(V i, T *v) { __atomic_fetch_or(&v->counter, i, __ATOMIC_SEQ_CST); }                           \
static inline void pfx##_and(V i, T *v) { __atomic_fetch_and(&v->counter, i, __ATOMIC_SEQ_CST); }                         \
static inline bool pfx##_dec_and_test(T *v) { return pfx##_sub_return(1, v) == 0; }                                      \
static inline bool pfx##_inc_and_test(T *v) { return pfx##_add_return(1, v) == 0; }                                      \
static inline bool pfx##_sub_and_test(V i, T *v) { return pfx##_sub_return(i, v) == 0; }                                 \
static inline V pfx##_xchg(T *v, V n) { return __atomic_exchange_n(&v->counter, n, __ATOMIC_SEQ_CST); }                   \
static inline V pfx##_cmpxchg(T *v, V o, V n)                                                                             \
{ __atomic_compare_exchange_n(&v->counter, &o, n, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return o; }                 \
static inline bool pfx##_try_cmpxchg(T *v, V *o, V n)                                                                     \
{ return __atomic_compare_exchange_n(&v->counter, o, n, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }                     \
static inline V pfx##_fetch_add_unless(T *v, V a, V u)                                                                    \
{ V c = pfx##_read(v); do { if (c == u) break; } while (!pfx##_try_cmpxchg(v, &c, c + a)); return c; }                     \
static inline bool pfx##_add_unless(T *v, V a, V u) { return pfx##_fetch_add_unless(v, a, u) != u; }                      \
static inline bool pfx##_inc_not_zero(T *v) { return pfx##_add_unless(v, 1, 0); }
LKC_ATOMIC_OPS(atomic, atomic_t, int)
LKC_ATOMIC_OPS(atomic64, atomic64_t, s64)
LKC_ATOMIC_OPS(atomic_long, atomic_long_t, s64)
static inline int atomic_dec_if_positive(atomic_t *v)
{ int c = atomic_read(v), d; do { d = c - 1; if (d < 0) break; } while (!atomic_try_cmpxchg(v, &c, d)); return d; }
#define xchg(p, n) __atomic_exchange_n((p), (n), __ATOMIC_SEQ_CST)
#define cmpxchg(p, o, n) ({ __typeof__(*(p)) __o = (o); __atomic_compare_exchange_n((p), &__o, (n), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); __o; })
#define try_cmpxchg(p, po, n) __atomic_compare_exchange_n((p), (po), (n), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)

// --- lists (include/linux/list.h) ------------------------------------------------------------------------------------
struct list_head { struct list_head *next, *prev; };
struct hlist_head { struct hlist_node *first; };
struct hlist_node { struct hlist_node *next, **pprev; };
#define LIST_HEAD_INIT(name) { &(name), &(name) }
#define LIST_HEAD(name) struct list_head name = LIST_HEAD_INIT(name)
static inline void INIT_LIST_HEAD(struct list_head *l) { WRITE_ONCE(l->next, l); l->prev = l; }
static inline void __list_add(struct list_head *n, struct list_head *prev, struct list_head *next)
{ next->prev = n; n->next = next; n->prev = prev; WRITE_ONCE(prev->next, n); }
static inline void list_add(struct list_head *n, struct list_head *h) { __list_add(n, h, h->next); }
static inline void list_add_tail(struct list_head *n, struct list_head *h) { __list_add(n, h->prev, h); }
static inline void __list_del(struct list_head *prev, struct list_head *next) { next->prev = prev; WRITE_ONCE(prev->next, next); }
static inline void __list_del_entry(struct list_head *e) { __list_del(e->prev, e->next); }
#define LIST_POISON1 ((struct list_head *)0x100)
#define LIST_POISON2 ((struct list_head *)0x122)
static inline void list_del(struct list_head *e) { __list_del_entry(e); e->next = LIST_POISON1; e->prev = LIST_POISON2; }
static inline void list_del_init(struct list_head *e) { __list_del_entry(e); INIT_LIST_HEAD(e); }
static inline void list_replace(struct list_head *o, struct list_head *n)
{ n->next = o->next; n->next->prev = n; n->prev = o->prev; n->prev->next = n; }
static inline void list_replace_init(struct list_head *o, struct list_head *n) { list_replace(o, n); INIT_LIST_HEAD(o); }
static inline void list_move(struct list_head *e, struct list_head *h) { __list_del_entry(e); list_add(e, h); }
static inline void list_move_tail(struct list_head *e, struct list_head *h) { __list_del_entry(e); list_add_tail(e, h); }
static inline bool list_is_last(const struct list_head *e, const struct list_head *h) { return e->next == h; }
static inline bool list_is_first(const struct list_head *e, const struct list_head *h) { return e->prev == h; }
static inline bool list_empty(const struct list_head *h) { return READ_ONCE(h->next) == h; }
static inline bool list_empty_careful(const struct list_head *h) { return h->next == h && h->next == h->prev; }
static inline bool list_is_singular(const struct list_head *h) { return !list_empty(h) && h->next == h->prev; }
static inline void __list_splice(const struct list_head *l, struct list_head *prev, struct list_head *next)
{ struct list_head *f = l->next, *t = l->prev; f->prev = prev; prev->next = f; t->next = next; next->prev = t; }
static inline void list_splice(const struct list_head *l, struct list_head *h) { if (!list_empty(l)) __list_splice(l, h, h->next); }
static inline void list_splice_tail(struct list_head *l, struct list_head *h) { if (!list_empty(l)) __list_splice(l, h->prev, h); }
static inline void list_splice_init(struct list_head *l, struct list_head *h)
{ if (!list_empty(l)) { __list_splice(l, h, h->next); INIT_LIST_HEAD(l); } }
static inline void list_splice_tail_init(struct list_head *l, struct list_head *h)
{ if (!list_empty(l)) { __list_splice(l, h->prev, h); INIT_LIST_HEAD(l); } }
static inline void __list_cut_position(struct list_head *l, struct list_head *h, struct list_head *e)
{ struct list_head *nf = e->next; l->next = h->next; l->next->prev = l; l->prev = e; e->next = l; h->next = nf; nf->prev = h; }
static inline void list_cut_position(struct list_head *l, struct list_head *h, struct list_head *e)
{
    if (list_empty(h)) return;
    if (list_is_singular(h) && h->next != e && h != e) return;
    if (e == h) INIT_LIST_HEAD(l); else __list_cut_position(l, h, e);
}
static inline void list_rotate_left(struct list_head *h) { if (!list_empty(h)) list_move_tail(h->next, h); }
static inline size_t list_count_nodes(struct list_head *h) { size_t n = 0; for (struct list_head *p = h->next; p != h; p = p->next) n++; return n; }
#define list_entry(ptr, type, member) container_of(ptr, type, member)
#define list_first_entry(ptr, type, member) list_entry((ptr)->next, type, member)
#define list_last_entry(ptr, type, member) list_entry((ptr)->prev, type, member)
#define list_first_entry_or_null(ptr, type, member) \
    ({ struct list_head *__h = (ptr); struct list_head *__p = READ_ONCE(__h->next); __p != __h ? list_entry(__p, type, member) : NULL; })
#define list_next_entry(pos, member) list_entry((pos)->member.next, __typeof__(*(pos)), member)
#define list_prev_entry(pos, member) list_entry((pos)->member.prev, __typeof__(*(pos)), member)
#define list_entry_is_head(pos, head, member) (&(pos)->member == (head))
#define list_for_each(pos, head) for (pos = (head)->next; pos != (head); pos = pos->next)
#define list_for_each_safe(pos, n, head) for (pos = (head)->next, n = pos->next; pos != (head); pos = n, n = pos->next)
#define list_for_each_prev(pos, head) for (pos = (head)->prev; pos != (head); pos = pos->prev)
#define list_for_each_entry(pos, head, member)                                                    \
    for (pos = list_first_entry(head, __typeof__(*pos), member); !list_entry_is_head(pos, head, member); \
         pos = list_next_entry(pos, member))
#define list_for_each_entry_reverse(pos, head, member)                                            \
    for (pos = list_last_entry(head, __typeof__(*pos), member); !list_entry_is_head(pos, head, member); \
         pos = list_prev_entry(pos, member))
#define list_for_each_entry_continue(pos, head, member)                                           \
    for (pos = list_next_entry(pos, member); !list_entry_is_head(pos, head, member); pos = list_next_entry(pos, member))
#define list_for_each_entry_from(pos, head, member)                                               \
    for (; !list_entry_is_head(pos, head, member); pos = list_next_entry(pos, member))
#define list_for_each_entry_safe(pos, n, head, member)                                            \
    for (pos = list_first_entry(head, __typeof__(*pos), member), n = list_next_entry(pos, member); \
         !list_entry_is_head(pos, head, member); pos = n, n = list_next_entry(n, member))
#define list_for_each_entry_safe_reverse(pos, n, head, member)                                    \
    for (pos = list_last_entry(head, __typeof__(*pos), member), n = list_prev_entry(pos, member); \
         !list_entry_is_head(pos, head, member); pos = n, n = list_prev_entry(n, member))
#define list_for_each_entry_safe_from(pos, n, head, member)                                       \
    for (n = list_next_entry(pos, member); !list_entry_is_head(pos, head, member); pos = n, n = list_next_entry(n, member))
#define list_prepare_entry(pos, head, member) ((pos) ? : list_entry(head, __typeof__(*pos), member))
#define HLIST_HEAD_INIT { .first = NULL }
#define INIT_HLIST_HEAD(p) ((p)->first = NULL)
static inline void INIT_HLIST_NODE(struct hlist_node *h) { h->next = NULL; h->pprev = NULL; }
static inline bool hlist_unhashed(const struct hlist_node *h) { return !h->pprev; }
static inline bool hlist_empty(const struct hlist_head *h) { return !READ_ONCE(h->first); }
static inline void __hlist_del(struct hlist_node *n)
{ struct hlist_node *next = n->next, **pprev = n->pprev; WRITE_ONCE(*pprev, next); if (next) next->pprev = pprev; }
static inline void hlist_del(struct hlist_node *n) { __hlist_del(n); n->next = NULL; n->pprev = NULL; }
static inline void hlist_del_init(struct hlist_node *n) { if (!hlist_unhashed(n)) { __hlist_del(n); INIT_HLIST_NODE(n); } }
static inline void hlist_add_head(struct hlist_node *n, struct hlist_head *h)
{ struct hlist_node *f = h->first; n->next = f; if (f) f->pprev = &n->next; WRITE_ONCE(h->first, n); n->pprev = &h->first; }
#define hlist_entry(ptr, type, member) container_of(ptr, type, member)
#define hlist_entry_safe(ptr, type, member) ({ __typeof__(ptr) ____p = (ptr); ____p ? hlist_entry(____p, type, member) : NULL; })
#define hlist_for_each_entry(pos, head, member) \
    for (pos = hlist_entry_safe((head)->first, __typeof__(*(pos)), member); pos; \
         pos = hlist_entry_safe((pos)->member.next, __typeof__(*(pos)), member))
#define hlist_for_each_entry_safe(pos, n, head, member) \
    for (pos = hlist_entry_safe((head)->first, __typeof__(*pos), member); pos && ({ n = pos->member.next; 1; }); \
         pos = hlist_entry_safe(n, __typeof__(*pos), member))

// --- jhash, sort, random, string -------------------------------------------------------------------------------------
u32 jhash(const void *key, u32 length, u32 initval);
u32 jhash2(const u32 *k, u32 length, u32 initval);
static inline u32 jhash_2words(u32 a, u32 b, u32 initval) { u32 k[2] = { a, b }; return jhash2(k, 2, initval); }
static inline u32 jhash_1word(u32 a, u32 initval) { return jhash2(&a, 1, initval); }
static inline u32 hash_32(u32 v, unsigned int bits) { return (v * 0x61C88647u) >> (32 - bits); }
static inline u32 hash_64(u64 v, unsigned int bits) { return (u32)((v * 0x61C8864680B583EBull) >> (64 - bits)); }
#define hash_long(v, b) hash_64((v), (b))
#define hash_ptr(p, b) hash_64((u64)(uintptr_t)(p), (b))
void sort(void *base, size_t num, size_t size, int (*cmp)(const void *, const void *), void (*swp)(void *, void *, int));
void get_random_bytes(void *buf, size_t n);
u32 get_random_u32(void);
u64 get_random_u64(void);
static inline u32 prandom_u32(void) { return get_random_u32(); }
static inline const char *kbasename(const char *path)
{ const char *b = path; for (; *path; path++) if (*path == '/') b = path + 1; return b; }
size_t strscpy(char *d, const char *s, size_t n);
char *kstrdup(const char *s, gfp_t gfp);
int sscanf(const char *buf, const char *fmt, ...);
static inline bool isspace_lkc(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
static inline char *skip_spaces(const char *s) { while (isspace_lkc(*s)) s++; return (char *)s; }
int scnprintf(char *buf, size_t size, const char *fmt, ...) __printf(3, 4);
int vscnprintf(char *buf, size_t size, const char *fmt, va_list args);

// --- byte order: x86_64 is little-endian ------------------------------------------------------------------------------
#define cpu_to_le16(x) ((__le16)(u16)(x))
#define cpu_to_le32(x) ((__le32)(u32)(x))
#define cpu_to_le64(x) ((__le64)(u64)(x))
#define le16_to_cpu(x) ((u16)(__le16)(x))
#define le32_to_cpu(x) ((u32)(__le32)(x))
#define le64_to_cpu(x) ((u64)(__le64)(x))
