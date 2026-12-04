/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

// lkc base (lkc_base.h): printk, bitmaps, hashing, sorting, random bytes and strings. Written for lkc; no Linux code.
#include "lkc.h"

extern void read_random(void *buffer, unsigned int numBytes);
extern unsigned OSBacktrace(void **bt, unsigned maxAddrs);

// --- printk: the kernel log, without the "<n>" level prefix ---------------------------------------------------------
int vprintk(const char *fmt, va_list ap)
{
    char line[512];
    if (fmt[0] == '<' && fmt[1] >= '0' && fmt[1] <= '7' && fmt[2] == '>') fmt += 3;
    const int n = vsnprintf(line, sizeof(line), fmt, ap);
    IOLog("%s", line);
    return n;
}

int printk(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vprintk(fmt, ap);
    va_end(ap);
    return n;
}

// --- module parameters (lkc_base.h module_param) ----------------------------------------------------------------------
extern boolean_t PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg);
extern const struct lkc_param lkc_params_start __asm("section$start$__DATA$__lkc_params");
extern const struct lkc_param lkc_params_end __asm("section$end$__DATA$__lkc_params");
// Only diagnostics: uvm_debug_prints turns on nvidia-uvm's UVM_ERR_PRINT/UVM_DBG_PRINT lines (uvm_common.c).
static const char *const lkc_params_allowed[] = { "uvm_debug_prints" };

void lkc_params_apply(void)
{
    for (const struct lkc_param *p = &lkc_params_start; p < &lkc_params_end; p++) {
        bool allowed = false;
        for (size_t i = 0; i < sizeof(lkc_params_allowed) / sizeof(lkc_params_allowed[0]); i++)
            if (!strcmp(p->name, lkc_params_allowed[i])) allowed = true;
        if (!allowed || p->string || (p->size != 1 && p->size != 2 && p->size != 4 && p->size != 8)) continue;
        char key[96];
        snprintf(key, sizeof(key), "nvguvm.%s", p->name);
        if (PE_parse_boot_argn(key, p->addr, (int)p->size)) IOLog("lkc: parameter %s set from boot-args\n", p->name);
    }
}

void lkc_dump_stack(void)
{
    void *bt[16];
    const unsigned n = OSBacktrace(bt, 16);
    for (unsigned i = 0; i < n; i++) IOLog("lkc: frame %u %p\n", i, bt[i]);
}

int vscnprintf(char *buf, size_t size, const char *fmt, va_list args)
{
    if (!size) return 0;
    const int n = vsnprintf(buf, size, fmt, args);
    return n < 0 ? 0 : (size_t)n >= size ? (int)size - 1 : n;
}

int scnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const int n = vscnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

// --- bitmaps ---------------------------------------------------------------------------------------------------------
static unsigned long find_bit(const unsigned long *a, const unsigned long *b, unsigned long size, unsigned long off,
                              unsigned long invert)
{
    if (off >= size) return size;
    unsigned long w = BIT_WORD(off);
    unsigned long v = (a[w] ^ invert) & (b ? b[w] : ~0ul) & BITMAP_FIRST_WORD_MASK(off);
    for (;;) {
        if (v) {
            const unsigned long r = w * BITS_PER_LONG + __ffs(v);
            return r < size ? r : size;
        }
        if (++w * BITS_PER_LONG >= size) return size;
        v = (a[w] ^ invert) & (b ? b[w] : ~0ul);
    }
}

unsigned long find_next_bit(const unsigned long *a, unsigned long size, unsigned long off)
{ return find_bit(a, NULL, size, off, 0); }
unsigned long find_next_zero_bit(const unsigned long *a, unsigned long size, unsigned long off)
{ return find_bit(a, NULL, size, off, ~0ul); }
unsigned long find_next_and_bit(const unsigned long *a, const unsigned long *b, unsigned long size, unsigned long off)
{ return find_bit(a, b, size, off, 0); }

unsigned long find_last_bit(const unsigned long *a, unsigned long size)
{
    if (!size) return size;
    unsigned long w = (size - 1) / BITS_PER_LONG;
    unsigned long v = a[w] & BITMAP_LAST_WORD_MASK(size);
    for (;;) {
        if (v) return w * BITS_PER_LONG + __fls(v);
        if (w-- == 0) return size;
        v = a[w];
    }
}

#define WORDS(n) BITS_TO_LONGS(n)
#define LASTMASK(n) BITMAP_LAST_WORD_MASK(n)
void bitmap_zero(unsigned long *d, unsigned int n) { memset(d, 0, WORDS(n) * sizeof(long)); }
void bitmap_fill(unsigned long *d, unsigned int n)
{ if (!n) return; memset(d, 0xff, WORDS(n) * sizeof(long)); d[WORDS(n) - 1] &= LASTMASK(n); }
void bitmap_copy(unsigned long *d, const unsigned long *s, unsigned int n) { memmove(d, s, WORDS(n) * sizeof(long)); }

bool bitmap_and(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int n)
{
    unsigned long any = 0;
    for (unsigned int i = 0; i < WORDS(n); i++) {
        d[i] = a[i] & b[i];
        any |= (i == WORDS(n) - 1) ? d[i] & LASTMASK(n) : d[i];
    }
    return any != 0;
}

void bitmap_or(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int n)
{ for (unsigned int i = 0; i < WORDS(n); i++) d[i] = a[i] | b[i]; }
void bitmap_xor(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int n)
{ for (unsigned int i = 0; i < WORDS(n); i++) d[i] = a[i] ^ b[i]; }

bool bitmap_andnot(unsigned long *d, const unsigned long *a, const unsigned long *b, unsigned int n)
{
    unsigned long any = 0;
    for (unsigned int i = 0; i < WORDS(n); i++) {
        d[i] = a[i] & ~b[i];
        any |= (i == WORDS(n) - 1) ? d[i] & LASTMASK(n) : d[i];
    }
    return any != 0;
}

void bitmap_complement(unsigned long *d, const unsigned long *s, unsigned int n)
{ for (unsigned int i = 0; i < WORDS(n); i++) d[i] = ~s[i]; }

static bool bitmap_all(const unsigned long *a, const unsigned long *b, unsigned int n, int op)
{
    // op 0: equal, 1: intersects (any), 2: subset (a within b), 3: empty, 4: full
    for (unsigned int i = 0; i < WORDS(n); i++) {
        const unsigned long m = (i == WORDS(n) - 1) ? LASTMASK(n) : ~0ul;
        switch (op) {
        case 0: if ((a[i] ^ b[i]) & m) return false; break;
        case 1: if (a[i] & b[i] & m) return true; break;
        case 2: if (a[i] & ~b[i] & m) return false; break;
        case 3: if (a[i] & m) return false; break;
        case 4: if (~a[i] & m) return false; break;
        }
    }
    return op != 1;
}

bool bitmap_equal(const unsigned long *a, const unsigned long *b, unsigned int n) { return bitmap_all(a, b, n, 0); }
bool bitmap_intersects(const unsigned long *a, const unsigned long *b, unsigned int n) { return bitmap_all(a, b, n, 1); }
bool bitmap_subset(const unsigned long *a, const unsigned long *b, unsigned int n) { return bitmap_all(a, b, n, 2); }
bool bitmap_empty(const unsigned long *s, unsigned int n) { return bitmap_all(s, NULL, n, 3); }
bool bitmap_full(const unsigned long *s, unsigned int n) { return bitmap_all(s, NULL, n, 4); }

unsigned int bitmap_weight(const unsigned long *s, unsigned int n)
{
    unsigned int w = 0;
    for (unsigned int i = 0; i < WORDS(n); i++)
        w += (unsigned int)hweight_long((i == WORDS(n) - 1) ? s[i] & LASTMASK(n) : s[i]);
    return w;
}

void bitmap_set(unsigned long *m, unsigned int start, unsigned int n) { while (n--) __set_bit(start++, m); }
void bitmap_clear(unsigned long *m, unsigned int start, unsigned int n) { while (n--) __clear_bit(start++, m); }

void bitmap_shift_right(unsigned long *d, const unsigned long *s, unsigned int shift, unsigned int n)
{
    for (unsigned int i = 0; i < n; i++) {
        if (i + shift < n && test_bit(i + shift, s)) __set_bit(i, d);
        else __clear_bit(i, d);
    }
}

void bitmap_shift_left(unsigned long *d, const unsigned long *s, unsigned int shift, unsigned int n)
{
    for (unsigned int i = n; i-- > 0;) {
        if (i >= shift && test_bit(i - shift, s)) __set_bit(i, d);
        else __clear_bit(i, d);
    }
}

unsigned long bitmap_find_next_zero_area(unsigned long *m, unsigned long size, unsigned long start, unsigned int nr,
                                         unsigned long align_mask)
{
    for (;;) {
        unsigned long idx = (find_next_zero_bit(m, size, start) + align_mask) & ~align_mask;
        unsigned long end = idx + nr;
        if (end > size) return end;
        unsigned long i = find_next_bit(m, end, idx);
        if (i < end) { start = i + 1; continue; }
        return idx;
    }
}

// --- hashing: Bob Jenkins' lookup3 (public domain), the function Linux's jhash is ---------------------------------------
static inline u32 rol32(u32 w, unsigned s) { return (w << s) | (w >> (32 - s)); }
#define JMIX(a, b, c) do { a -= c; a ^= rol32(c, 4); c += b; b -= a; b ^= rol32(a, 6); a += c; c -= b; c ^= rol32(b, 8); \
    b += a; a -= c; a ^= rol32(c, 16); c += b; b -= a; b ^= rol32(a, 19); a += c; c -= b; c ^= rol32(b, 4); b += a; } while (0)
#define JFINAL(a, b, c) do { c ^= b; c -= rol32(b, 14); a ^= c; a -= rol32(c, 11); b ^= a; b -= rol32(a, 25); \
    c ^= b; c -= rol32(b, 16); a ^= c; a -= rol32(c, 4); b ^= a; b -= rol32(a, 14); c ^= b; c -= rol32(b, 24); } while (0)
#define JHASH_INITVAL 0xdeadbeef

u32 jhash(const void *key, u32 length, u32 initval)
{
    const u8 *k = key;
    u32 a, b, c;
    a = b = c = JHASH_INITVAL + length + initval;
    while (length > 12) {
        u32 w[3];
        memcpy(w, k, 12);
        a += w[0]; b += w[1]; c += w[2];
        JMIX(a, b, c);
        length -= 12;
        k += 12;
    }
    u8 t[12] = { 0 };
    memcpy(t, k, length);
    switch (length) {
    case 12: case 11: case 10: case 9: c += (u32)t[8] | (u32)t[9] << 8 | (u32)t[10] << 16 | (u32)t[11] << 24; fallthrough;
    case 8: case 7: case 6: case 5: b += (u32)t[4] | (u32)t[5] << 8 | (u32)t[6] << 16 | (u32)t[7] << 24; fallthrough;
    case 4: case 3: case 2: case 1: a += (u32)t[0] | (u32)t[1] << 8 | (u32)t[2] << 16 | (u32)t[3] << 24;
        JFINAL(a, b, c);
        break;
    case 0: break;
    }
    return c;
}

u32 jhash2(const u32 *k, u32 length, u32 initval)
{
    u32 a, b, c;
    a = b = c = JHASH_INITVAL + (length << 2) + initval;
    while (length > 3) {
        a += k[0]; b += k[1]; c += k[2];
        JMIX(a, b, c);
        length -= 3;
        k += 3;
    }
    switch (length) {
    case 3: c += k[2]; fallthrough;
    case 2: b += k[1]; fallthrough;
    case 1: a += k[0]; JFINAL(a, b, c); break;
    case 0: break;
    }
    return c;
}

// --- sort: heapsort, in place, as Linux's sort() ---------------------------------------------------------------------
static void sort_swap(void *a, void *b, size_t size)
{
    u8 *x = a, *y = b;
    while (size--) { u8 t = *x; *x++ = *y; *y++ = t; }
}

void sort(void *base, size_t num, size_t size, int (*cmp)(const void *, const void *), void (*swp)(void *, void *, int))
{
    u8 *b = base;
#define ELEM(i) (b + (i) * size)
#define SWAP(i, j) (swp ? swp(ELEM(i), ELEM(j), (int)size) : sort_swap(ELEM(i), ELEM(j), size))
    if (num < 2) return;
    for (size_t start = num / 2; start-- > 0;) {
        for (size_t r = start; 2 * r + 1 < num;) {
            size_t c = 2 * r + 1;
            if (c + 1 < num && cmp(ELEM(c), ELEM(c + 1)) < 0) c++;
            if (cmp(ELEM(r), ELEM(c)) >= 0) break;
            SWAP(r, c);
            r = c;
        }
    }
    for (size_t end = num - 1; end > 0; end--) {
        SWAP(0, end);
        for (size_t r = 0; 2 * r + 1 < end;) {
            size_t c = 2 * r + 1;
            if (c + 1 < end && cmp(ELEM(c), ELEM(c + 1)) < 0) c++;
            if (cmp(ELEM(r), ELEM(c)) >= 0) break;
            SWAP(r, c);
            r = c;
        }
    }
#undef SWAP
#undef ELEM
}

// --- random, strings, numbers ----------------------------------------------------------------------------------------
void get_random_bytes(void *buf, size_t n) { read_random(buf, (unsigned int)n); }
u32 get_random_u32(void) { u32 v; read_random(&v, sizeof(v)); return v; }
u64 get_random_u64(void) { u64 v; read_random(&v, sizeof(v)); return v; }

size_t strscpy(char *d, const char *s, size_t n)
{
    if (!n) return (size_t)-E2BIG;
    size_t i = 0;
    for (; i + 1 < n && s[i]; i++) d[i] = s[i];
    d[i] = 0;
    return s[i] ? (size_t)-E2BIG : i;
}

char *kstrdup(const char *s, gfp_t gfp)
{
    if (!s) return NULL;
    const size_t n = strlen(s) + 1;
    char *d = kmalloc(n, gfp);
    if (d) memcpy(d, s, n);
    return d;
}

int lkc_kstrtoul(const char *s, unsigned int base, unsigned long *res)
{
    unsigned long v = 0;
    if (base == 0) {
        base = 10;
        if (s[0] == '0') { base = 8; s++; if (*s == 'x' || *s == 'X') { base = 16; s++; } }
    } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    if (!*s) return -EINVAL;
    for (; *s && *s != '\n'; s++) {
        unsigned d;
        if (*s >= '0' && *s <= '9') d = (unsigned)(*s - '0');
        else if (*s >= 'a' && *s <= 'f') d = (unsigned)(*s - 'a' + 10);
        else if (*s >= 'A' && *s <= 'F') d = (unsigned)(*s - 'A' + 10);
        else return -EINVAL;
        if (d >= base) return -EINVAL;
        if (v > (ULONG_MAX - d) / base) return -ERANGE;
        v = v * base + d;
    }
    *res = v;
    return 0;
}
