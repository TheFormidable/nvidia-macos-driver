/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * nvmtl_fc_gates.h (round 21) - the value the translator's specialization gives a function-constant gate, without the
 * translator: for the plugin's mesh lowering (nvmtl_mesh_lower.h), whose outputs a [[function_constant]] can gate.
 *
 * The translator decides a gate in fc_air_specialize.rs specialize_air_function_constants_unfolded: every given
 * constant the module declares gets its value as its global's initializer, a call of air.is_function_constant_defined
 * of one becomes "icmp eq i32 0, 0", and specialize_function_constant_metadata rewrites each gate whose global
 * meta/globals.rs static_init_int_global_values works out in that text (each static initializer's lines read as one
 * straight line; a value it cannot work out unknown; a global stored with an unknown value unknown at the end). NVK's
 * frontend has the same reading for its reflection (nvk_air_to_nir.c air_tx_*, round 13); this is that port again,
 * line for line, without Mesa's allocator and tables, so the plugin can link it.
 *
 * nvfg_run reads the text with the given constants; nvfg_gate gives a gate node's value: 1 enabled, 0 disabled, -1 no
 * value (the translator leaves that gate as it is), -2 the specialization fails or nothing given is declared (the
 * translator's text is the AIR's own: no gate is rewritten). */
#ifndef NVMTL_FC_GATES_H
#define NVMTL_FC_GATES_H
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct nvfg_s { const char *p; size_t n; };
static struct nvfg_s nvfg_mk(const char *p, size_t n) { struct nvfg_s s = { p, n }; return s; }
static bool nvfg_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
static struct nvfg_s nvfg_trim_start(struct nvfg_s s) { while (s.n && nvfg_ws(*s.p)) s.p++, s.n--; return s; }
static struct nvfg_s nvfg_trim(struct nvfg_s s) { s = nvfg_trim_start(s); while (s.n && nvfg_ws(s.p[s.n - 1])) s.n--; return s; }
static ptrdiff_t nvfg_find(struct nvfg_s s, const char *needle)
{
    const size_t k = strlen(needle);
    if (k > s.n) return -1;
    for (size_t i = 0; i + k <= s.n; i++) if (!memcmp(s.p + i, needle, k)) return (ptrdiff_t)i;
    return -1;
}
static ptrdiff_t nvfg_rfind_c(struct nvfg_s s, char c) { for (size_t i = s.n; i > 0; i--) if (s.p[i - 1] == c) return (ptrdiff_t)(i - 1); return -1; }
static ptrdiff_t nvfg_find_c(struct nvfg_s s, char c) { const char *q = s.n ? memchr(s.p, c, s.n) : NULL; return q ? q - s.p : -1; }
static bool nvfg_starts(struct nvfg_s s, const char *pre) { const size_t k = strlen(pre); return s.n >= k && !memcmp(s.p, pre, k); }
static bool nvfg_strip(struct nvfg_s *s, const char *pre)
{
    if (!nvfg_starts(*s, pre)) return false;
    const size_t k = strlen(pre);
    s->p += k; s->n -= k;
    return true;
}
static bool nvfg_eq(struct nvfg_s s, const char *z) { return s.n == strlen(z) && !memcmp(s.p, z, s.n); }
/* str::split_once */
static bool nvfg_split_once(struct nvfg_s s, const char *sep, struct nvfg_s *a, struct nvfg_s *b)
{
    const ptrdiff_t at = nvfg_find(s, sep);
    if (at < 0) return false;
    *a = nvfg_mk(s.p, (size_t)at);
    *b = nvfg_mk(s.p + at + strlen(sep), s.n - (size_t)at - strlen(sep));
    return true;
}
/* str::split(c).nth(k) */
static bool nvfg_piece(struct nvfg_s s, char c, unsigned k, struct nvfg_s *out)
{
    for (;;) {
        const ptrdiff_t at = nvfg_find_c(s, c);
        const struct nvfg_s here = nvfg_mk(s.p, at < 0 ? s.n : (size_t)at);
        if (!k) { *out = here; return true; }
        if (at < 0) return false;
        s = nvfg_mk(s.p + at + 1, s.n - (size_t)at - 1);
        k--;
    }
}
/* str::split_whitespace().last(), or s trimmed when it has none */
static struct nvfg_s nvfg_last_word(struct nvfg_s s)
{
    s = nvfg_trim(s);
    size_t i = s.n;
    while (i && !nvfg_ws(s.p[i - 1])) i--;
    return nvfg_mk(s.p + i, s.n - i);
}
/* str::split_whitespace().next() */
static bool nvfg_first_word(struct nvfg_s s, struct nvfg_s *w)
{
    s = nvfg_trim_start(s);
    size_t i = 0;
    while (i < s.n && !nvfg_ws(s.p[i])) i++;
    *w = nvfg_mk(s.p, i);
    return i > 0;
}
static struct nvfg_s nvfg_trim_end_commas(struct nvfg_s s) { while (s.n && s.p[s.n - 1] == ',') s.n--; return s; }
/* u64::from_str and i64::from_str */
static bool nvfg_parse_u64(struct nvfg_s s, uint64_t *out)
{
    if (s.n && s.p[0] == '+') s.p++, s.n--;
    if (!s.n) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9') return false;
        const uint64_t d = (uint64_t)(s.p[i] - '0');
        if (v > (UINT64_MAX - d) / 10) return false;
        v = v * 10 + d;
    }
    *out = v;
    return true;
}
static bool nvfg_parse_i64(struct nvfg_s s, int64_t *out)
{
    bool neg = false;
    if (s.n && (s.p[0] == '+' || s.p[0] == '-')) neg = s.p[0] == '-', s.p++, s.n--;
    if (!s.n) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9') return false;
        v = v * 10 + (uint64_t)(s.p[i] - '0');
        if (v > (uint64_t)INT64_MAX + (neg ? 1 : 0)) return false;
    }
    *out = neg ? (int64_t)(0 - v) : (int64_t)v;
    return true;
}
/* value.parse::<u64>().or_else(|_| value.parse::<i64>().map(|v| v as u64)) */
static bool nvfg_parse_int(struct nvfg_s s, uint64_t *out)
{
    int64_t i;
    if (nvfg_parse_u64(s, out)) return true;
    if (!nvfg_parse_i64(s, &i)) return false;
    *out = (uint64_t)i;
    return true;
}
static bool nvfg_parse_u32(struct nvfg_s s, uint32_t *out)
{
    uint64_t v;
    if (!nvfg_parse_u64(s, &v) || v > UINT32_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

/* an arena: everything the reading makes, freed at once */
struct nvfg_blk { struct nvfg_blk *next; size_t used, cap; unsigned char mem[]; };
static void *nvfg_alloc(struct nvfg_blk **a, size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!*a || (*a)->used + n > (*a)->cap) {
        const size_t cap = n > 65536 ? n : 65536;
        struct nvfg_blk *b = malloc(sizeof *b + cap);
        if (!b) return NULL;
        b->next = *a; b->used = 0; b->cap = cap;
        *a = b;
    }
    void *p = (*a)->mem + (*a)->used;
    (*a)->used += n;
    memset(p, 0, n);
    return p;
}
static void nvfg_arena_free(struct nvfg_blk *a) { while (a) { struct nvfg_blk *n = a->next; free(a); a = n; } }

enum nvfg_kind { NVFG_BOOL, NVFG_INT, NVFG_VEC };
struct nvfg_val { enum nvfg_kind k; uint64_t v; unsigned lanes; uint64_t *lane; };
struct nvfg_ent { struct nvfg_ent *next; char *key; size_t kn; struct nvfg_val *val; };
#define NVFG_BUCKETS 512
struct nvfg_map { struct nvfg_ent *b[NVFG_BUCKETS]; };

struct nvfg {
    struct nvfg_blk *mem;
    bool oom;
    struct nvfg_s text;
    struct nvfg_map *globals;   /* "@name" -> value */
    struct nvfg_map *unknown;   /* "@name" stored with a value not worked out (val unused) */
    struct nvfg_map *env;       /* "%name" of the static initializer being read */
    /* the given constants the module declares (fc_air_specialize.rs requested), with the line's replacement */
    unsigned nreq;
    struct { uint32_t index; char *type_name, *literal; bool replaced; } req[256];
    bool run, ok;
};

static uint32_t nvfg_hash(struct nvfg_s k) { uint32_t h = 2166136261u; for (size_t i = 0; i < k.n; i++) h = (h ^ (unsigned char)k.p[i]) * 16777619u; return h; }
static struct nvfg_ent **nvfg_slot(struct nvfg_map *m, struct nvfg_s k)
{
    struct nvfg_ent **e = &m->b[nvfg_hash(k) % NVFG_BUCKETS];
    while (*e && !((*e)->kn == k.n && !memcmp((*e)->key, k.p, k.n))) e = &(*e)->next;
    return e;
}
static struct nvfg_val *nvfg_get(struct nvfg_map *m, struct nvfg_s k) { struct nvfg_ent **e = nvfg_slot(m, k); return *e ? (*e)->val : NULL; }
static bool nvfg_has(struct nvfg_map *m, struct nvfg_s k) { return *nvfg_slot(m, k) != NULL; }
static void nvfg_put(struct nvfg *x, struct nvfg_map *m, struct nvfg_s k, struct nvfg_val *v)
{
    struct nvfg_ent **e = nvfg_slot(m, k);
    if (*e) { (*e)->val = v; return; }
    struct nvfg_ent *n = nvfg_alloc(&x->mem, sizeof *n);
    char *key = nvfg_alloc(&x->mem, k.n + 1);
    if (!n || !key) { x->oom = true; return; }
    memcpy(key, k.p, k.n);
    n->key = key; n->kn = k.n; n->val = v;
    *e = n;
}
static void nvfg_del(struct nvfg_map *m, struct nvfg_s k) { struct nvfg_ent **e = nvfg_slot(m, k); if (*e) *e = (*e)->next; }
static char *nvfg_strndup(struct nvfg *x, const char *p, size_t n)
{
    char *d = nvfg_alloc(&x->mem, n + 1);
    if (!d) { x->oom = true; return NULL; }
    memcpy(d, p, n);
    return d;
}
static char *nvfg_printf(struct nvfg *x, const char *fmt, ...)
{
    va_list ap, aq;
    va_start(ap, fmt);
    va_copy(aq, ap);
    const int k = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *d = k >= 0 ? nvfg_alloc(&x->mem, (size_t)k + 1) : NULL;
    if (d) vsnprintf(d, (size_t)k + 1, fmt, aq);
    else x->oom = true;
    va_end(aq);
    return d;
}
static struct nvfg_val *nvfg_new(struct nvfg *x, enum nvfg_kind k, uint64_t v)
{
    struct nvfg_val *r = nvfg_alloc(&x->mem, sizeof *r);
    if (!r) { x->oom = true; return NULL; }
    r->k = k; r->v = v;
    return r;
}

/* parse_global_name: from the first '@' to whitespace or one of ",)([]" */
static bool nvfg_global_name(struct nvfg_s s, struct nvfg_s *name)
{
    const ptrdiff_t at = nvfg_find_c(s, '@');
    if (at < 0) return false;
    size_t i = (size_t)at;
    while (i < s.n && !nvfg_ws(s.p[i]) && !strchr(",)([]", s.p[i])) i++;
    *name = nvfg_mk(s.p + at, i - (size_t)at);
    return name->n > 1;
}
/* integer_result_width_and_mask: the first word (split at whitespace and commas) that is 'i' and a u32 */
static bool nvfg_width_mask(struct nvfg_s s, uint32_t *width, uint64_t *mask)
{
    size_t i = 0;
    while (i <= s.n) {
        size_t j = i;
        while (j < s.n && !nvfg_ws(s.p[j]) && s.p[j] != ',') j++;
        struct nvfg_s w = nvfg_mk(s.p + i, j - i);
        uint32_t bits;
        if (nvfg_strip(&w, "i") && nvfg_parse_u32(w, &bits)) {
            if (bits >= 1 && bits <= 63) { *width = bits; *mask = (UINT64_C(1) << bits) - 1; return true; }
            if (bits == 64) { *width = 64; *mask = UINT64_MAX; return true; }
            return false;
        }
        i = j + 1;
    }
    return false;
}
/* integer_initializer: a global's integer or integer-vector initializer */
static struct nvfg_val *nvfg_initializer(struct nvfg *x, struct nvfg_s rest)
{
    struct nvfg_s before, init;
    if (!nvfg_split_once(rest, " global ", &before, &init) && !nvfg_split_once(rest, " constant ", &before, &init)) return NULL;
    const bool fc_section = nvfg_find(rest, "air.fc_initializer") >= 0;
    if (nvfg_starts(init, "<")) {
        const ptrdiff_t end = nvfg_find_c(init, '>');
        if (end < 0) return NULL;
        struct nvfg_s vty = nvfg_mk(init.p + 1, (size_t)end - 1), lanes_s, ety;
        if (!nvfg_split_once(vty, " x ", &lanes_s, &ety)) return NULL;
        uint64_t lanes;
        uint32_t width;
        struct nvfg_s ew = ety;
        if (!nvfg_parse_u64(lanes_s, &lanes) || !nvfg_strip(&ew, "i") || !nvfg_parse_u32(ew, &width) || !width || width > 32 || lanes > 4096)
            return NULL;
        struct nvfg_s vec = nvfg_trim_start(nvfg_mk(init.p + end + 1, init.n - (size_t)end - 1));
        if (nvfg_starts(vec, "<")) {
            const ptrdiff_t close = nvfg_find_c(vec, '>');
            if (close < 0) return NULL;
            vec.n = (size_t)close + 1;
        } else {
            struct nvfg_s first;
            nvfg_piece(vec, ',', 0, &first);
            vec = nvfg_trim(first);
        }
        struct nvfg_val *r = nvfg_new(x, NVFG_VEC, 0);
        if (!r) return NULL;
        r->lanes = (unsigned)lanes;
        r->lane = nvfg_alloc(&x->mem, (r->lanes + 1) * sizeof *r->lane);
        if (!r->lane) { x->oom = true; return NULL; }
        if (nvfg_eq(vec, "undef") || nvfg_eq(vec, "zeroinitializer")) return fc_section ? r : NULL;
        if (!nvfg_strip(&vec, "<") || !vec.n || vec.p[vec.n - 1] != '>') return NULL;
        vec.n--;
        const uint64_t mask = width == 32 ? UINT32_MAX : (UINT64_C(1) << width) - 1;
        unsigned got = 0;
        for (unsigned k = 0;; k++) {
            struct nvfg_s lane, ty, val;
            if (!nvfg_piece(vec, ',', k, &lane)) break;
            lane = nvfg_trim(lane);
            uint64_t v;
            if (!nvfg_split_once(lane, " ", &ty, &val) || ty.n != ety.n || memcmp(ty.p, ety.p, ty.n) || !nvfg_parse_int(val, &v)) return NULL;
            if (got < r->lanes) r->lane[got] = v & mask;
            got++;
        }
        return got == r->lanes ? r : NULL;
    }
    struct nvfg_s ty, val, tw;
    uint32_t width;
    uint64_t mask;
    if (!nvfg_first_word(init, &ty)) return NULL;
    tw = ty;
    if (!nvfg_strip(&tw, "i") || !nvfg_parse_u32(tw, &width) || (width != 8 && width != 16 && width != 32 && width != 64) ||
        !nvfg_width_mask(ty, &width, &mask))
        return NULL;
    if (!nvfg_first_word(nvfg_mk(ty.p + ty.n, init.n - (size_t)(ty.p + ty.n - init.p)), &val)) return NULL;
    val = nvfg_trim_end_commas(val);
    if (nvfg_eq(val, "undef") && fc_section) return nvfg_new(x, NVFG_INT, 0);
    uint64_t v;
    if (!nvfg_parse_int(val, &v)) return NULL;
    return nvfg_new(x, NVFG_INT, v & mask);
}
/* eval_value_token */
static struct nvfg_val *nvfg_token(struct nvfg *x, struct nvfg_s tok)
{
    tok = nvfg_trim_end_commas(nvfg_trim(tok));
    if (nvfg_eq(tok, "true")) return nvfg_new(x, NVFG_BOOL, 1);
    if (nvfg_eq(tok, "false")) return nvfg_new(x, NVFG_BOOL, 0);
    if (nvfg_starts(tok, "%")) return nvfg_get(x->env, tok);
    if (nvfg_starts(tok, "@")) return nvfg_get(x->globals, tok);
    uint64_t v;
    return nvfg_parse_int(tok, &v) ? nvfg_new(x, NVFG_INT, v) : NULL;
}
/* value_token */
static struct nvfg_s nvfg_value_token(struct nvfg_s s) { return nvfg_trim_end_commas(nvfg_last_word(s)); }
static bool nvfg_int(struct nvfg *x, struct nvfg_s s, uint64_t *v)
{
    const struct nvfg_val *r = nvfg_token(x, nvfg_value_token(s));
    if (!r || r->k == NVFG_VEC) return false;
    *v = r->v;
    return true;
}
static bool nvfg_two(struct nvfg *x, struct nvfg_s s, uint64_t *a, uint64_t *b)
{
    struct nvfg_s p0, p1;
    return nvfg_piece(s, ',', 0, &p0) && nvfg_piece(s, ',', 1, &p1) && nvfg_int(x, p0, a) && nvfg_int(x, p1, b);
}
static int64_t nvfg_signed(uint64_t v, uint32_t width)
{
    const unsigned shift = 64 - (width < 64 ? width : 64);
    return shift >= 64 ? 0 : (int64_t)(v << shift) >> shift;
}
/* the arguments of a call: between the first '(' and the last ')' */
static bool nvfg_call_args(struct nvfg_s s, struct nvfg_s *args)
{
    const ptrdiff_t open = nvfg_find_c(s, '(');
    if (open < 0) return false;
    struct nvfg_s after = nvfg_mk(s.p + open + 1, s.n - (size_t)open - 1);
    const ptrdiff_t close = nvfg_rfind_c(after, ')');
    if (close < 0) return false;
    *args = nvfg_mk(after.p, (size_t)close);
    return true;
}
/* eval_static_rhs */
static struct nvfg_val *nvfg_rhs(struct nvfg *x, struct nvfg_s rhs)
{
    static const char *const minmax[] = { "umax", "umin", "smax", "smin" };
    static const char *const binops[] = { "add", "sub", "mul", "and", "or", "xor", "udiv", "urem", "sdiv", "srem", "shl", "lshr", "ashr" };
    if (nvfg_find(rhs, "@air.is_function_constant_defined(") >= 0) return nvfg_new(x, NVFG_BOOL, 0);
    for (unsigned m = 0; m < 4; m++) {
        char pat[32];
        snprintf(pat, sizeof pat, "@llvm.%s.", minmax[m]);
        struct nvfg_s a, rest, args;
        if (!nvfg_split_once(rhs, pat, &a, &rest)) continue;
        uint64_t l, r, mask;
        uint32_t width;
        if (!nvfg_call_args(rest, &args) || !nvfg_two(x, args, &l, &r) || !nvfg_width_mask(args, &width, &mask)) return NULL;
        l &= mask, r &= mask;
        const int64_t sl = nvfg_signed(l, width), sr = nvfg_signed(r, width);
        const uint64_t v = m == 0 ? (l > r ? l : r) : m == 1 ? (l < r ? l : r) : m == 2 ? (uint64_t)(sl > sr ? sl : sr) : (uint64_t)(sl < sr ? sl : sr);
        return nvfg_new(x, NVFG_INT, v & mask);
    }
    if (nvfg_find(rhs, "@air.normalize_function_constant_predicate.") >= 0) {
        struct nvfg_s args;
        uint64_t v;
        if (!nvfg_call_args(rhs, &args) || !nvfg_int(x, args, &v)) return NULL;
        return nvfg_new(x, NVFG_INT, v != 0);
    }
    if (nvfg_starts(rhs, "load ")) {
        struct nvfg_s g;
        if (!nvfg_global_name(rhs, &g)) return NULL;
        return nvfg_get(x->globals, g);
    }
    struct nvfg_s rest = rhs;
    if (nvfg_strip(&rest, "extractelement ")) {
        struct nvfg_s p0, p1;
        uint64_t idx;
        if (!nvfg_piece(rest, ',', 0, &p0) || !nvfg_piece(rest, ',', 1, &p1)) return NULL;
        const struct nvfg_val *vec = nvfg_token(x, nvfg_last_word(p0));
        if (!vec || !nvfg_int(x, p1, &idx) || vec->k != NVFG_VEC || idx >= vec->lanes) return NULL;
        return nvfg_new(x, NVFG_INT, vec->lane[idx]);
    }
    for (unsigned o = 0; o < sizeof binops / sizeof binops[0]; o++) {
        rest = rhs;
        if (!nvfg_strip(&rest, binops[o]) || !nvfg_strip(&rest, " ")) continue;
        uint64_t l, r, mask, v;
        uint32_t width;
        if (!nvfg_two(x, rest, &l, &r) || !nvfg_width_mask(rest, &width, &mask)) return NULL;
        l &= mask, r &= mask;
        const int64_t sl = nvfg_signed(l, width), sr = nvfg_signed(r, width);
        switch (o) {
        case 0: v = l + r; break;
        case 1: v = l - r; break;
        case 2: v = l * r; break;
        case 3: v = l & r; break;
        case 4: v = l | r; break;
        case 5: v = l ^ r; break;
        case 6: if (!r) return NULL; v = l / r; break;
        case 7: if (!r) return NULL; v = l % r; break;
        case 8: if (!sr || (sl == INT64_MIN && sr == -1)) return NULL; v = (uint64_t)(sl / sr); break;
        case 9: if (!sr || (sl == INT64_MIN && sr == -1)) return NULL; v = (uint64_t)(sl % sr); break;
        case 10: if (r >= width) return NULL; v = l << r; break;
        case 11: if (r >= width) return NULL; v = l >> r; break;
        default: if (r >= width) return NULL; v = (uint64_t)(sl >> (r < 63 ? r : 63)); break;
        }
        return nvfg_new(x, NVFG_INT, v & mask);
    }
    rest = rhs;
    if (nvfg_strip(&rest, "icmp ")) {
        struct nvfg_s pred, ops;
        uint64_t l, r, mask;
        uint32_t width;
        if (!nvfg_split_once(rest, " ", &pred, &ops) || !nvfg_two(x, ops, &l, &r) || !nvfg_width_mask(ops, &width, &mask)) return NULL;
        l &= mask, r &= mask;
        const int64_t sl = nvfg_signed(l, width), sr = nvfg_signed(r, width);
        bool b;
        if (nvfg_eq(pred, "eq")) b = l == r;
        else if (nvfg_eq(pred, "ne")) b = l != r;
        else if (nvfg_eq(pred, "ugt")) b = l > r;
        else if (nvfg_eq(pred, "uge")) b = l >= r;
        else if (nvfg_eq(pred, "ult")) b = l < r;
        else if (nvfg_eq(pred, "ule")) b = l <= r;
        else if (nvfg_eq(pred, "sgt")) b = sl > sr;
        else if (nvfg_eq(pred, "sge")) b = sl >= sr;
        else if (nvfg_eq(pred, "slt")) b = sl < sr;
        else if (nvfg_eq(pred, "sle")) b = sl <= sr;
        else return NULL;
        return nvfg_new(x, NVFG_BOOL, b);
    }
    rest = rhs;
    if (nvfg_strip(&rest, "select ")) {
        struct nvfg_s p0, pc;
        if (!nvfg_piece(rest, ',', 0, &p0)) return NULL;
        const struct nvfg_val *c = nvfg_token(x, nvfg_value_token(p0));
        if (!c || c->k == NVFG_VEC) return NULL;
        if (!nvfg_piece(rest, ',', c->v ? 1 : 2, &pc)) return NULL;
        return nvfg_token(x, nvfg_value_token(pc));
    }
    rest = rhs;
    if (nvfg_strip(&rest, "trunc ") || nvfg_strip(&rest, "zext ")) {
        struct nvfg_s val, to;
        uint64_t v, mask;
        uint32_t width;
        if (!nvfg_split_once(rest, " to ", &val, &to) || !nvfg_int(x, val, &v) || !nvfg_width_mask(to, &width, &mask)) return NULL;
        return nvfg_new(x, NVFG_INT, v & mask);
    }
    if (nvfg_find(rhs, "function_constant_predicate") >= 0) {
        const ptrdiff_t open = nvfg_rfind_c(rhs, '('), close = nvfg_rfind_c(rhs, ')');
        uint64_t v;
        if (open < 0 || close < 0 || close < open + 1 || !nvfg_int(x, nvfg_mk(rhs.p + open + 1, (size_t)(close - open - 1)), &v)) return NULL;
        return nvfg_new(x, NVFG_INT, v);
    }
    return NULL;
}
/* air_static_init.rs define_line_declares_static_initializer: the attributes after the parameter list name the section
 * "air.static_init" */
static bool nvfg_static_init_define(struct nvfg_s line)
{
    size_t depth = 0, i = 0;
    bool quoted = false, escaped = false, found = false;
    for (; i < line.n; i++) {
        const char c = line.p[i];
        if (quoted) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
            continue;
        }
        if (c == '"') quoted = true;
        else if (c == '(') depth++;
        else if (c == ')') {
            if (!depth) return false;
            if (--depth == 0) { found = true; break; }
        }
    }
    if (!found) return false;
    struct nvfg_s rest = nvfg_mk(line.p + i + 1, line.n - i - 1);
    for (ptrdiff_t at; (at = nvfg_find(rest, "section ")) >= 0;) {
        struct nvfg_s after = nvfg_trim_start(nvfg_mk(rest.p + at + 8, rest.n - (size_t)at - 8));
        if (nvfg_strip(&after, "\"")) {
            const ptrdiff_t end = nvfg_find_c(after, '"');
            if (end >= 0 && nvfg_eq(nvfg_mk(after.p, (size_t)end), "air.static_init")) return true;
        }
        rest = nvfg_mk(rest.p + at + 8, rest.n - (size_t)at - 8);
    }
    return false;
}
/* fc_specialize.rs fc_init_index: the digits after the first "MTL_FC_INIT_" */
static bool nvfg_fc_index(struct nvfg_s s, uint32_t *index)
{
    const ptrdiff_t at = nvfg_find(s, "MTL_FC_INIT_");
    if (at < 0) return false;
    size_t i = (size_t)at + 12, j = i;
    while (j < s.n && s.p[j] >= '0' && s.p[j] <= '9') j++;
    return nvfg_parse_u32(nvfg_mk(s.p + i, j - i), index);
}
/* one line of the specialized text (specialize_air_function_constants_unfolded): *out the line as that text has it;
 * false where the specialization fails */
static bool nvfg_special_line(struct nvfg *x, struct nvfg_s line, struct nvfg_s *out)
{
    *out = line;
    if (nvfg_starts(nvfg_trim_start(line), "declare ")) return true;
    if (nvfg_find(line, "@air.is_function_constant_defined(") >= 0) {
        uint32_t index;
        if (!nvfg_fc_index(line, &index)) return false;
        for (unsigned r = 0; r < x->nreq; r++) {
            if (x->req[r].index != index) continue;
            struct nvfg_s res, b;
            if (!nvfg_split_once(line, " = ", &res, &b)) return false;
            char *o = nvfg_printf(x, "%.*s = icmp eq i32 0, 0", (int)res.n, res.p);
            if (!o) return false;
            *out = nvfg_mk(o, strlen(o));
            return true;
        }
    }
    struct nvfg_s decl = nvfg_trim_start(line);
    uint32_t index;
    if (!nvfg_starts(decl, "@") || nvfg_find(line, " = ") < 0 || !nvfg_fc_index(line, &index)) return true;
    for (unsigned r = 0; r < x->nreq; r++) {
        if (x->req[r].index != index) continue;
        const bool in_section = nvfg_find(line, "air.fc_initializer") >= 0;
        char *cn = nvfg_printf(x, " constant %s undef", x->req[r].type_name), *gn = nvfg_printf(x, " global %s undef", x->req[r].type_name);
        if (!cn || !gn) return false;
        ptrdiff_t at = nvfg_find(line, cn);
        const char *needle = cn, *kw = " constant ";
        if (at < 0) { at = nvfg_find(line, gn); needle = gn, kw = " global "; }
        if (at < 0) return !in_section;
        char *o = nvfg_printf(x, "%.*s%s%s%.*s", (int)at, line.p, kw, x->req[r].literal, (int)(line.n - (size_t)at - strlen(needle)),
                              line.p + at + strlen(needle));
        if (!o) return false;
        *out = nvfg_mk(o, strlen(o));
        x->req[r].replaced = true;
        return true;
    }
    return true;
}
/* str::lines: at '\n', a '\r' before it dropped */
static bool nvfg_next_line(struct nvfg_s *rest, struct nvfg_s *line)
{
    if (!rest->n) return false;
    const ptrdiff_t nl = nvfg_find_c(*rest, '\n');
    const size_t k = nl < 0 ? rest->n : (size_t)nl;
    *line = nvfg_mk(rest->p, k);
    if (line->n && line->p[line->n - 1] == '\r') line->n--;
    rest->p += nl < 0 ? k : k + 1;
    rest->n -= nl < 0 ? k : k + 1;
    return true;
}
/* raw.split(';').next().unwrap_or(raw).trim() */
static struct nvfg_s nvfg_code(struct nvfg_s line) { struct nvfg_s c; nvfg_piece(line, ';', 0, &c); return nvfg_trim(c); }
static uint32_t nvfg_scalar_size(const char *t)
{
    return !strcmp(t, "i1") || !strcmp(t, "i8") ? 1 : !strcmp(t, "i16") || !strcmp(t, "half") || !strcmp(t, "bfloat") ? 2 :
           !strcmp(t, "i32") || !strcmp(t, "float") ? 4 : !strcmp(t, "i64") || !strcmp(t, "double") ? 8 : 0;
}
/* llvm_typed_literal's scalar_literal for an integer type (the only literals integer_initializer reads); a type it does
 * not read gets a literal it does not read either. false where the translator's specialization fails. */
static bool nvfg_literal(struct nvfg *x, const char *type_name, const char *abi, const uint8_t *bytes, uint32_t size, char **out)
{
    const char *us = strrchr(abi, '_');
    const bool bool_abi = !strcmp(abi, "b") || (us && !strcmp(us + 1, "b"));
    if (type_name[0] == '<') {
        unsigned lanes = 0;
        char scalar[16];
        if (sscanf(type_name, "<%u x %15[a-z0-9]>", &lanes, scalar) != 2 || lanes < 1 || lanes > 4) return false;
        const uint32_t ss = nvfg_scalar_size(scalar);
        if (!ss || size != ss * lanes) return false;
        char *s = nvfg_printf(x, "<");
        for (unsigned l = 0; s && l < lanes; l++) {
            char *lit;
            if (!nvfg_literal(x, scalar, bool_abi ? "b" : "", bytes + l * ss, ss, &lit)) return false;
            s = nvfg_printf(x, "%s%s%s %s", s, l ? ", " : "", scalar, lit);
        }
        if (s) s = nvfg_printf(x, "%s>", s);
        *out = s;
        return s != NULL;
    }
    const uint32_t need = nvfg_scalar_size(type_name);
    if (!need || size != need) return false;
    uint64_t u = 0;
    memcpy(&u, bytes, size);
    if (!strcmp(type_name, "i1")) {
        if (bytes[0] > 1) return false;
        *out = nvfg_printf(x, "%u", bytes[0]);
        return *out != NULL;
    }
    if (type_name[0] == 'i') {
        if (bool_abi && u > 1) return false;
        *out = nvfg_printf(x, "%llu", (unsigned long long)u);
        return *out != NULL;
    }
    if (!strcmp(type_name, "float")) {
        float f;
        memcpy(&f, bytes, 4);
        const double d = f;
        const float back = (float)d;
        if (memcmp(&back, bytes, 4)) return false;
    }
    /* half, bfloat, float, double: an LLVM hexadecimal literal, which integer_initializer does not read */
    *out = nvfg_printf(x, "0x0");
    return *out != NULL;
}
/* the values static_init_int_global_values finds in the specialized text: true and x->globals filled, or false where the
 * specialization fails or the text cannot be read as the translator reads it */
static bool nvfg_read(struct nvfg *x, const uint32_t *fc_index, const uint32_t *fc_size, const uint8_t *const *fc_payload, size_t nfc)
{
    x->globals = nvfg_alloc(&x->mem, sizeof *x->globals);
    x->unknown = nvfg_alloc(&x->mem, sizeof *x->unknown);
    if (!x->globals || !x->unknown) return false;
    /* meta::parse_function_constants: the declared constants, the first of each index */
    struct nvfg_s rest = x->text, line;
    struct { uint32_t index; char *type_name, *abi; } decl[256];
    unsigned ndecl = 0;
    while (nvfg_next_line(&rest, &line)) {
        struct nvfg_s l = nvfg_trim_start(line), name, after, base, marker;
        const ptrdiff_t eq = nvfg_find(l, " = ");
        if (!nvfg_starts(l, "@") || nvfg_find(l, ".MTL_FC_INIT_") < 0 || eq < 0) continue;
        name = nvfg_trim(nvfg_mk(l.p + 1, (size_t)eq - 1));
        if (!nvfg_split_once(name, ".MTL_FC_INIT_", &base, &marker)) continue;
        size_t d = 0;
        while (d < marker.n && marker.p[d] >= '0' && marker.p[d] <= '9') d++;
        uint32_t index;
        if (!nvfg_parse_u32(nvfg_mk(marker.p, d), &index)) continue;
        bool dup = false;
        for (unsigned k = 0; k < ndecl; k++) dup |= decl[k].index == index;
        if (dup) continue;
        if (ndecl == 256) return false;
        struct nvfg_s abi = nvfg_mk(marker.p + d, marker.n - d), tyw;
        if (!nvfg_strip(&abi, "_")) abi.n = 0;
        /* fc_global_decl_type_and_initializer: the type after the first " constant " (or " global "), in the piece up to
         * the next one (split(..).nth(1)) */
        after = nvfg_mk(l.p + eq + 3, l.n - (size_t)eq - 3);
        char *type_name = nvfg_printf(x, "%s", "");
        struct nvfg_s a, b, b2, b3;
        const char *kw = nvfg_find(after, " constant ") >= 0 ? " constant " : " global ";
        if (nvfg_split_once(after, kw, &a, &b)) {
            if (nvfg_split_once(b, kw, &b2, &b3)) b = b2;
            b = nvfg_trim_start(b);
            if (nvfg_starts(b, "<")) {
                const ptrdiff_t end = nvfg_find_c(b, '>');
                if (end >= 0) type_name = nvfg_strndup(x, b.p, (size_t)end + 1);
            } else if (nvfg_first_word(b, &tyw)) {
                type_name = nvfg_strndup(x, tyw.p, tyw.n);
            }
        }
        decl[ndecl].index = index;
        decl[ndecl].type_name = type_name;
        decl[ndecl].abi = nvfg_strndup(x, abi.p, abi.n);
        if (!type_name || !decl[ndecl].abi) return false;
        ndecl++;
    }
    /* requested: the given constants the module declares, with their literals */
    x->nreq = 0;
    for (size_t i = 0; i < nfc; i++) {
        for (unsigned k = 0; k < ndecl; k++) {
            if (decl[k].index != fc_index[i]) continue;
            if (x->nreq == 256 || !fc_payload[i]) return false;
            char *lit;
            if (!nvfg_literal(x, decl[k].type_name, decl[k].abi, fc_payload[i], fc_size[i], &lit)) return false;
            x->req[x->nreq].index = decl[k].index;
            x->req[x->nreq].type_name = decl[k].type_name;
            x->req[x->nreq].literal = nvfg_printf(x, "%s %s", decl[k].type_name, lit);
            x->req[x->nreq].replaced = false;
            if (!x->req[x->nreq].literal) return false;
            x->nreq++;
        }
    }
    /* parse_static_global_initializers, over the specialized lines */
    rest = x->text;
    while (nvfg_next_line(&rest, &line)) {
        struct nvfg_s sl, name, init;
        if (!nvfg_special_line(x, line, &sl)) return false;
        struct nvfg_s c = nvfg_code(sl);
        if (nvfg_starts(c, "@") && (nvfg_find(c, " global ") >= 0 || nvfg_find(c, " constant ") >= 0) && nvfg_split_once(c, " = ", &name, &init)) {
            struct nvfg_val *v = nvfg_initializer(x, init);
            if (v) nvfg_put(x, x->globals, nvfg_trim(name), v);
        }
    }
    for (unsigned r = 0; r < x->nreq; r++)
        if (!x->req[r].replaced) return false;   /* "AIR function-constant specialization did not replace index(es)" */
    /* static_init_global_values: each static initializer's lines in text order */
    bool in_init = false;
    rest = x->text;
    while (nvfg_next_line(&rest, &line)) {
        struct nvfg_s sl;
        if (!nvfg_special_line(x, line, &sl)) return false;
        struct nvfg_s c = nvfg_code(sl), r = c, name, rhs;
        if (nvfg_starts(c, "define ")) {
            in_init = nvfg_static_init_define(c);
            x->env = nvfg_alloc(&x->mem, sizeof *x->env);
            if (!x->env) return false;
        } else if (!in_init || !c.n || c.p[c.n - 1] == ':' || nvfg_starts(c, "switch ")) {
            /* nothing */
        } else if (nvfg_eq(c, "}")) {
            in_init = false;
        } else if (nvfg_strip(&r, "store ")) {
            struct nvfg_s value, ptr, g;
            if (nvfg_split_once(r, ",", &value, &ptr) && nvfg_global_name(ptr, &g)) {
                struct nvfg_val *v = nvfg_token(x, nvfg_value_token(value));
                if (v) {
                    nvfg_del(x->unknown, g);
                    uint32_t w;
                    uint64_t mask = UINT32_MAX;
                    nvfg_width_mask(value, &w, &mask);
                    if (v->k == NVFG_INT) v = nvfg_new(x, NVFG_INT, v->v & mask);
                    if (v) nvfg_put(x, x->globals, g, v);
                } else {
                    nvfg_del(x->globals, g);
                    nvfg_put(x, x->unknown, g, NULL);
                }
            }
        } else if (nvfg_split_once(c, " = ", &name, &rhs)) {
            name = nvfg_trim(name);
            if (nvfg_starts(name, "%") && x->env) {
                struct nvfg_val *v = nvfg_rhs(x, nvfg_trim(rhs));
                if (v) nvfg_put(x, x->env, name, v);
            }
        }
        if (x->oom) return false;
    }
    return !x->oom;
}

/* Reads text (to its first 0) with the constants given (fc_index[i]: its payload fc_payload[i], fc_size[i] bytes). */
static void nvfg_run(struct nvfg *x, const char *text, const uint32_t *fc_index, const uint32_t *fc_size, const uint8_t *const *fc_payload,
                     size_t nfc)
{
    memset(x, 0, sizeof *x);
    x->text = nvfg_mk(text, strlen(text));
    x->run = nvfg_read(x, fc_index, fc_size, fc_payload, nfc);
    x->ok = x->run && x->nreq > 0;
}
static void nvfg_free(struct nvfg *x) { nvfg_arena_free(x->mem); memset(x, 0, sizeof *x); }

/* static_init_int_global_values of global: 1 (not 0), 0, -1 none (a vector, unknown, never worked out); -2 when the
 * translator's text is not specialized (nvfg_run failed, or nothing given is declared) */
static int nvfg_global(struct nvfg *x, struct nvfg_s global)
{
    if (!x->ok) return -2;
    const struct nvfg_val *v = nvfg_get(x->globals, global);
    if (!v || nvfg_has(x->unknown, global) || v->k == NVFG_VEC) return -1;
    return (uint32_t)v->v != 0;
}

/* meta/mod.rs collect_nodes: node id's body ("!N = !{BODY}" or "!N = distinct !{BODY}", the trailing '}' dropped) */
static bool nvfg_node_body(struct nvfg_s text, uint32_t id, struct nvfg_s *body)
{
    struct nvfg_s rest = text, line;
    bool found = false;
    while (nvfg_next_line(&rest, &line)) {
        struct nvfg_s l = nvfg_trim(line), a, b;
        if (!nvfg_strip(&l, "!")) continue;
        size_t plen;
        ptrdiff_t eq = nvfg_find(l, " = !{");
        if (eq >= 0) plen = 5;
        else if ((eq = nvfg_find(l, " = distinct !{")) >= 0) plen = 14;
        else continue;
        uint32_t n;
        if (!nvfg_parse_u32(nvfg_mk(l.p, (size_t)eq), &n) || n != id) continue;
        a = nvfg_mk(l.p + eq + plen, l.n - (size_t)eq - plen);
        if (a.n && a.p[a.n - 1] == '}') a.n--;
        b = a;
        *body = b;
        found = true;   /* HashMap::insert: the last line of the id wins */
    }
    return found;
}
/* meta/mod.rs function_constant_gate_global over the gate's line (role_strings' first "function_constant"), then
 * specialize_function_constant_metadata's value: 1 enabled, 0 disabled, -1 or -2 the gate is left as it is */
static int nvfg_gate(struct nvfg *x, struct nvfg_s line)
{
    /* role_strings(body).first() == "function_constant" */
    const ptrdiff_t r0 = nvfg_find(line, "!\"air.");
    if (r0 < 0) return -1;
    struct nvfg_s role = nvfg_mk(line.p + r0 + 6, line.n - (size_t)r0 - 6);
    const ptrdiff_t q = nvfg_find_c(role, '"');
    if (q >= 0) role.n = (size_t)q;
    if (!nvfg_eq(role, "function_constant")) return -1;
    /* refs_in: each piece split at ',' that trims to '!' and a u32 */
    for (unsigned k = 0;; k++) {
        struct nvfg_s piece, body, name;
        if (!nvfg_piece(line, ',', k, &piece)) break;
        piece = nvfg_trim(piece);
        uint32_t id;
        if (!nvfg_strip(&piece, "!") || !nvfg_parse_u32(piece, &id)) continue;
        if (!nvfg_node_body(x->text, id, &body)) continue;
        const ptrdiff_t at = nvfg_find_c(body, '@');
        if (at < 0) continue;
        size_t i = (size_t)at;
        while (i < body.n && !nvfg_ws(body.p[i]) && !strchr(",)([]", body.p[i])) i++;
        name = nvfg_mk(body.p + at, i - (size_t)at);
        if (name.n <= 1) continue;
        return nvfg_global(x, name);
    }
    return -1;
}
#endif
