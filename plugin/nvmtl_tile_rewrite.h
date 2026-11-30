/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * nvmtl_tile_rewrite.h - a tile function's AIR text rewritten into the compute kernel its tile pipeline runs (tile
 * shading, NVMTL_TILE_SHADING=1), in pure C: the translator's rewrite (translator/src/native/tile_imageblock.rs and the
 * wrapper's nvmtl_tile_rewrite checks) ported line for line, so the AIR-to-NIR road makes a tile pipeline without the
 * translator (round 19). The text it gives is the translator's byte for byte, and so is every error message;
 * tools/test_tile_rewrite.c holds the two to that over every tile function of the AIR cache and the translator's own
 * shapes, at several tile sizes and sample counts.
 *
 * Per attachment A the function touches, a read_write texture argument at location 120 + A
 * (NVMTL_TILE_TEXTURE_BASE) and a threadgroup_position_in_grid argument are added, the imageblock argument removed,
 * and every imageblock access becomes a read or write of the attachment's storage image at
 * threadgroup_position * tile + coordinate. Where the translator would panic on text Apple's compiler does not write
 * (a multisampled access with too few operands), this returns an error.
 */
#ifndef NVMTL_TILE_REWRITE_H
#define NVMTL_TILE_REWRITE_H
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NVMTL_TILE_TEXTURE_BASE 120u

/* a growable string */
struct nvtr_buf { char *p; size_t n, cap; int oom; };
static void nvtr_put(struct nvtr_buf *b, const char *s, size_t n)
{
    if (b->oom) return;
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 256;
        while (c < b->n + n + 1) c *= 2;
        char *q = realloc(b->p, c);
        if (!q) { b->oom = 1; return; }
        b->p = q; b->cap = c;
    }
    memcpy(b->p + b->n, s, n); b->n += n; b->p[b->n] = 0;
}
static void nvtr_puts(struct nvtr_buf *b, const char *s) { nvtr_put(b, s, strlen(s)); }
static void nvtr_printf(struct nvtr_buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void nvtr_printf(struct nvtr_buf *b, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    char small[512];
    int k = vsnprintf(small, sizeof small, fmt, ap);
    va_end(ap);
    if (k < 0) { b->oom = 1; return; }
    if ((size_t)k < sizeof small) { nvtr_put(b, small, (size_t)k); return; }
    char *big = malloc((size_t)k + 1);
    if (!big) { b->oom = 1; return; }
    va_start(ap, fmt); vsnprintf(big, (size_t)k + 1, fmt, ap); va_end(ap);
    nvtr_put(b, big, (size_t)k); free(big);
}

/* a slice of the text */
struct nvtr_s { const char *p; size_t n; };
static struct nvtr_s nvtr_mk(const char *p, size_t n) { struct nvtr_s s = { p, n }; return s; }
static int nvtr_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }   /* Rust's ASCII whitespace */
static struct nvtr_s nvtr_trim_start(struct nvtr_s s) { while (s.n && nvtr_ws(*s.p)) { s.p++; s.n--; } return s; }
static struct nvtr_s nvtr_trim(struct nvtr_s s) { s = nvtr_trim_start(s); while (s.n && nvtr_ws(s.p[s.n - 1])) s.n--; return s; }
static int nvtr_starts(struct nvtr_s s, const char *x) { size_t k = strlen(x); return s.n >= k && !memcmp(s.p, x, k); }
static long nvtr_find(struct nvtr_s s, const char *x)
{
    const size_t k = strlen(x);
    if (!k) return 0;
    for (size_t i = 0; i + k <= s.n; i++) if (s.p[i] == x[0] && !memcmp(s.p + i, x, k)) return (long)i;
    return -1;
}
static int nvtr_has(struct nvtr_s s, const char *x) { return nvtr_find(s, x) >= 0; }
static long nvtr_chr(struct nvtr_s s, char c) { const char *q = s.n ? memchr(s.p, c, s.n) : NULL; return q ? (long)(q - s.p) : -1; }
static int nvtr_eq(struct nvtr_s s, const char *x) { return s.n == strlen(x) && !memcmp(s.p, x, s.n); }
/* Rust's u32 parse: an optional '+', then one or more digits, no overflow */
static int nvtr_u32(struct nvtr_s s, uint32_t *out)
{
    if (s.n && s.p[0] == '+') { s.p++; s.n--; }
    if (!s.n) return 0;
    uint64_t v = 0;
    for (size_t i = 0; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9') return 0;
        v = v * 10 + (uint64_t)(s.p[i] - '0');
        if (v > 0xffffffffull) return 0;
    }
    *out = (uint32_t)v; return 1;
}
/* s.split(c).nth(1): what follows the first c, up to the next c; 0 if s has no c */
static int nvtr_nth1(struct nvtr_s s, char c, struct nvtr_s *out)
{
    long i = nvtr_chr(s, c);
    if (i < 0) return 0;
    struct nvtr_s r = nvtr_mk(s.p + i + 1, s.n - (size_t)i - 1);
    long j = nvtr_chr(r, c);
    if (j >= 0) r.n = (size_t)j;
    *out = r; return 1;
}
/* s.split(c).next(): up to the first c */
static struct nvtr_s nvtr_first(struct nvtr_s s, char c) { long i = nvtr_chr(s, c); if (i >= 0) s.n = (size_t)i; return s; }
/* s.rsplit(c).next(): after the last c */
static struct nvtr_s nvtr_last(struct nvtr_s s, char c)
{
    for (size_t i = s.n; i > 0; i--) if (s.p[i - 1] == c) return nvtr_mk(s.p + i, s.n - i);
    return s;
}

/* the text's lines, as Rust's str::lines: split at '\n', a '\r' before it dropped, no empty line after a last '\n' */
struct nvtr_lines { struct nvtr_s *l; size_t n; };
static int nvtr_split_lines(const char *text, struct nvtr_lines *out)
{
    size_t cap = 1024, n = 0, len = strlen(text);
    struct nvtr_s *l = malloc(cap * sizeof *l);
    if (!l) return 0;
    size_t at = 0;
    while (at < len) {
        const char *nl = memchr(text + at, '\n', len - at);
        size_t e = nl ? (size_t)(nl - text) : len;
        struct nvtr_s s = nvtr_mk(text + at, e - at);
        if (nl && s.n && s.p[s.n - 1] == '\r') s.n--;
        else if (!nl && s.n && s.p[s.n - 1] == '\r') s.n--;   /* str::lines strips a final line's '\r' too */
        if (n == cap) { struct nvtr_s *q = realloc(l, (cap *= 2) * sizeof *l); if (!q) { free(l); return 0; } l = q; }
        l[n++] = s;
        at = nl ? e + 1 : len;
    }
    out->l = l; out->n = n; return 1;
}

/* air_text.rs split_args: commas at depth 0 of <([{ }])>, each trimmed, an empty last one dropped */
struct nvtr_args { struct nvtr_s a[32]; size_t n; int over; };
static void nvtr_split_args(struct nvtr_s s, struct nvtr_args *out)
{
    out->n = 0; out->over = 0;
    int depth = 0; size_t start = 0;
    for (size_t i = 0; i < s.n; i++) {
        const char c = s.p[i];
        if (c == '<' || c == '(' || c == '[' || c == '{') depth++;
        else if (c == '>' || c == ')' || c == ']' || c == '}') depth--;
        else if (c == ',' && depth == 0) {
            if (out->n < 32) out->a[out->n++] = nvtr_trim(nvtr_mk(s.p + start, i - start)); else out->over = 1;
            start = i + 1;
        }
    }
    struct nvtr_s last = nvtr_trim(nvtr_mk(s.p + start, s.n - start));
    if (last.n) { if (out->n < 32) out->a[out->n++] = last; else out->over = 1; }
}
/* air_text.rs call_arguments: between the line's first '(' and its matching ')' */
static int nvtr_call_arguments(struct nvtr_s line, struct nvtr_s *out)
{
    long open = nvtr_chr(line, '(');
    if (open < 0) return 0;
    int depth = 0;
    for (size_t i = (size_t)open; i < line.n; i++) {
        if (line.p[i] == '(') depth++;
        else if (line.p[i] == ')' && --depth == 0) { *out = nvtr_mk(line.p + open + 1, i - (size_t)open - 1); return 1; }
    }
    return 0;
}

/* node_line_id: "!N = ..." */
static int nvtr_node_line_id(struct nvtr_s line, uint32_t *id)
{
    struct nvtr_s t = nvtr_trim_start(line);
    if (!nvtr_starts(t, "!")) return 0;
    struct nvtr_s rest = nvtr_mk(t.p + 1, t.n - 1);
    size_t d = 0;
    while (d < rest.n && rest.p[d] >= '0' && rest.p[d] <= '9') d++;
    if (!d) return 0;
    struct nvtr_s after = nvtr_trim_start(nvtr_mk(rest.p + d, rest.n - d));
    if (!nvtr_starts(after, "=")) return 0;
    return nvtr_u32(nvtr_mk(rest.p, d), id);
}
/* node_refs: the !N tokens of a node's body, split at , { } and whitespace */
struct nvtr_refs { uint32_t *v; size_t n, cap; };
static void nvtr_node_refs(struct nvtr_s body, struct nvtr_refs *out)
{
    out->n = 0;
    size_t i = 0;
    while (i <= body.n) {
        size_t j = i;
        while (j < body.n && !(body.p[j] == ',' || body.p[j] == '{' || body.p[j] == '}' || nvtr_ws(body.p[j]))) j++;
        struct nvtr_s tok = nvtr_mk(body.p + i, j - i);
        uint32_t v;
        if (nvtr_starts(tok, "!") && nvtr_u32(nvtr_mk(tok.p + 1, tok.n - 1), &v)) {
            if (out->n == out->cap) {
                size_t c = out->cap ? out->cap * 2 : 16;
                uint32_t *q = realloc(out->v, c * sizeof *q);
                if (!q) return;
                out->v = q; out->cap = c;
            }
            out->v[out->n++] = v;
        }
        i = j + 1;
    }
}

struct nvtr_elem { const char *name, *ty, *tex; };
static const struct nvtr_elem nvtr_f16 = { "f16", "half", "half" }, nvtr_f32 = { "f32", "float", "float" };
/* shape: "v4f16" -> 4 lanes of half, "f32" -> 1 lane of float */
static int nvtr_shape(struct nvtr_s suffix, uint32_t *lanes, const struct nvtr_elem **e)
{
    struct nvtr_s rest = suffix;
    uint32_t n = 1;
    if (nvtr_starts(suffix, "v")) {
        struct nvtr_s r = nvtr_mk(suffix.p + 1, suffix.n - 1);
        size_t d = 0;
        while (d < r.n && r.p[d] >= '0' && r.p[d] <= '9') d++;
        if (!nvtr_u32(nvtr_mk(r.p, d), &n) || (d && r.p[0] == '+')) return 0;
        rest = nvtr_mk(r.p + d, r.n - d);
    }
    if (n < 1 || n > 4) return 0;
    if (nvtr_eq(rest, "f16")) *e = &nvtr_f16;
    else if (nvtr_eq(rest, "f32")) *e = &nvtr_f32;
    else return 0;
    *lanes = n; return 1;
}
static void nvtr_vec_ty(struct nvtr_buf *b, uint32_t lanes, const struct nvtr_elem *e)
{
    if (lanes == 1) nvtr_puts(b, e->ty); else nvtr_printf(b, "<%u x %s>", lanes, e->ty);
}

static int nvtr_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* The rewrite, as nvmtl_tile_rewrite (the wrapper) and tile_imageblock::rewrite give it: 0 and *out (malloc'd, the
 * text) or -1 and err (the translator's message). */
__attribute__((unused)) static int nvmtl_tile_rewrite_text(const char *ll, uint32_t tw, uint32_t th, uint32_t samples, char **out, char *err, size_t err_len)
{
    struct nvtr_buf eb = { 0 };
    struct nvtr_buf o = { 0 };
    struct nvtr_lines L = { 0 };
    struct nvtr_refs kref = { 0 }, aref = { 0 };
    uint32_t *arg_nodes = NULL; size_t n_arg = 0;
    int rc = -1;
    *out = NULL;
#define FAIL(...) do { nvtr_printf(&eb, __VA_ARGS__); goto done; } while (0)
    if (!ll) FAIL("null tile argument");
    if (tw == 0 || th == 0 || tw > 1024 || th > 1024) FAIL("tile %ux%u is outside 1..1024", tw, th);
    if (!(samples == 1 || samples == 2 || samples == 4 || samples == 8)) FAIL("%u samples is not a Metal sample count", samples);
    const int ms = samples > 1;
    struct nvtr_s all = nvtr_mk(ll, strlen(ll));
    if (!nvtr_has(all, "implicit_imageblock")) FAIL("the function has no implicit imageblock access to rewrite");
    static const char *const banned[] = { "air.imageblock_data", "air.get_imageblock_width", "air.get_imageblock_height",
                                          "explicit_imageblock", "threadgroup_imageblock" };
    for (size_t i = 0; i < sizeof banned / sizeof banned[0]; i++)
        if (nvtr_has(all, banned[i])) FAIL("tile function uses %s, which is not carried (only implicit-layout imageblocks)", banned[i]);
    if (!nvtr_split_lines(ll, &L)) FAIL("out of memory");
    /* the kernel's argument list node */
    long kl = -1;
    for (size_t i = 0; i < L.n && kl < 0; i++) if (nvtr_starts(nvtr_trim_start(L.l[i]), "!air.kernel")) kl = (long)i;
    if (kl < 0) FAIL("no !air.kernel");
    long eq = nvtr_chr(L.l[kl], '=');
    if (eq < 0) FAIL("bad !air.kernel");
    nvtr_node_refs(nvtr_mk(L.l[kl].p + eq + 1, L.l[kl].n - (size_t)eq - 1), &kref);
    if (!kref.n) FAIL("empty !air.kernel");
    const uint32_t kernel_node = kref.v[0];
    /* node_text(id): the first line that is node id, after its '=', trimmed */
#define NODE_TEXT(id, var) do { var.p = NULL; var.n = 0; for (size_t q_ = 0; q_ < L.n; q_++) { uint32_t i_; \
        if (nvtr_node_line_id(L.l[q_], &i_) && i_ == (id)) { long e_ = nvtr_chr(L.l[q_], '='); \
            var = nvtr_trim(nvtr_mk(L.l[q_].p + e_ + 1, L.l[q_].n - (size_t)e_ - 1)); if (!var.p) var.p = ""; break; } } } while (0)
    struct nvtr_s knode; NODE_TEXT(kernel_node, knode);
    if (!knode.p) FAIL("kernel node missing");
    struct nvtr_s nm;
    if (!nvtr_nth1(knode, '@', &nm)) FAIL("kernel name");
    { size_t k = 0; while (k < nm.n && nm.p[k] != ',' && !nvtr_ws(nm.p[k])) k++; nm.n = k; }
    char *name = strndup(nm.p, nm.n);
    if (!name) FAIL("out of memory");
    nvtr_node_refs(knode, &kref);
    if (kref.n < 2) { free(name); FAIL("kernel has no argument list"); }
    const uint32_t arg_list_id = kref.v[1];
    struct nvtr_s alist; NODE_TEXT(arg_list_id, alist);
    if (!alist.p) { free(name); FAIL("argument list missing"); }
    nvtr_node_refs(alist, &aref);
    arg_nodes = aref.v; n_arg = aref.n; aref.v = NULL;
    /* which argument is the imageblock */
    long ib_param = -1;
    for (size_t k = 0; k < n_arg; k++) {
        struct nvtr_s tx; NODE_TEXT(arg_nodes[k], tx);
        if (!tx.p) tx = nvtr_mk("", 0);
        if (nvtr_has(tx, "\"air.imageblock\"")) {
            if (!nvtr_has(tx, "\"implicit\"")) { free(name); FAIL("explicit-layout imageblocks are not carried"); }
            ib_param = (long)k;
        }
    }
    if (ib_param < 0) { free(name); FAIL("the kernel has no imageblock argument"); }
    uint32_t max_id = 0;
    for (size_t i = 0; i < L.n; i++) { uint32_t id; if (nvtr_node_line_id(L.l[i], &id) && id > max_id) max_id = id; }

    /* gather the accesses: attachment -> element (0 none) */
    const struct nvtr_elem *atts[8] = { 0 };
    unsigned natts = 0;
    for (size_t i = 0; i < L.n; i++) {
        struct nvtr_s t = nvtr_trim_start(L.l[i]);
        if (!(nvtr_has(t, "call ") && nvtr_has(t, "implicit_imageblock."))) continue;
        struct nvtr_s callee;
        if (nvtr_nth1(t, '@', &callee)) callee = nvtr_first(callee, '('); else callee = nvtr_mk("", 0);
        struct nvtr_s suffix = nvtr_last(callee, '.');
        uint32_t lanes; const struct nvtr_elem *e;
        if (!nvtr_shape(suffix, &lanes, &e)) { free(name); FAIL("imageblock access %.*s: only half and float attachments are carried", (int)callee.n, callee.p); }
        struct nvtr_s ca; if (!nvtr_call_arguments(t, &ca)) ca = nvtr_mk("", 0);
        struct nvtr_args args; nvtr_split_args(ca, &args);
        const int store = nvtr_has(callee, ".store.");
        const size_t ai = store ? 1 : 0;
        if (ai >= args.n) { free(name); FAIL("imageblock access with no attachment index"); }
        uint32_t a;
        if (!nvtr_u32(nvtr_last(args.a[ai], ' '), &a)) { free(name); FAIL("imageblock access with a computed attachment index: %.*s", (int)t.n, t.p); }
        const size_t ri = store ? 3 : 2;
        struct nvtr_s rate = ri < args.n ? nvtr_last(args.a[ri], ' ') : nvtr_mk("", 0);
        if (ms && !nvtr_eq(rate, "2")) { free(name); FAIL("a multisampled attachment is accessed per sample only (imageblock_data_rate::sample); this access has rate %.*s: %.*s", (int)rate.n, rate.p, (int)t.n, t.p); }
        if (a >= 8) { free(name); FAIL("attachment %u: a render pass has at most 8 colour attachments", a); }
        if (atts[a] && strcmp(atts[a]->name, e->name)) { free(name); FAIL("attachment %u is accessed as both %s and %s", a, atts[a]->name, e->name); }
        if (!atts[a]) natts++;
        atts[a] = e;
    }
    if (!natts) { free(name); FAIL("no imageblock access found"); }

    char at_name[1100];
    snprintf(at_name, sizeof at_name, "@%s(", name);
    unsigned n = 0;
    int emitted = 0;   /* out.join("\n"): a break before every line but the first written */
#define BEGIN() do { if (emitted) nvtr_puts(&o, "\n"); emitted = 1; } while (0)
    for (size_t li = 0; li < L.n; li++) {
        const struct nvtr_s l = L.l[li];
        const struct nvtr_s t = nvtr_trim_start(l);
        const struct nvtr_s indent = nvtr_mk(l.p, l.n - t.n);
        if (nvtr_starts(t, "define ") && nvtr_has(t, at_name)) {
            /* the parameter list edit */
            const size_t open = (size_t)nvtr_find(t, at_name) + strlen(name) + 2;
            int depth = 1; size_t close = open;
            for (size_t i = open; i < t.n; i++) {
                if (t.p[i] == '(') depth++;
                else if (t.p[i] == ')' && --depth == 0) { close = i; break; }
            }
            struct nvtr_args params; nvtr_split_args(nvtr_mk(t.p + open, close - open), &params);
            if ((size_t)ib_param >= params.n || params.over) { free(name); FAIL("imageblock argument index outside the parameter list"); }
            BEGIN();
            nvtr_put(&o, indent.p, indent.n);
            nvtr_put(&o, t.p, open);
            int first = 1;
            for (size_t k = 0; k < params.n; k++) {
                if ((long)k == ib_param) continue;
                if (!first) nvtr_puts(&o, ", ");
                nvtr_put(&o, params.a[k].p, params.a[k].n); first = 0;
            }
            for (unsigned a = 0; a < 8; a++) if (atts[a]) { if (!first) nvtr_puts(&o, ", "); nvtr_printf(&o, "ptr addrspace(1) %%tile.tex%u", a); first = 0; }
            if (!first) nvtr_puts(&o, ", ");
            nvtr_puts(&o, "<2 x i32> %tile.tg");
            nvtr_put(&o, t.p + close, t.n - close);
            continue;
        }
        if (nvtr_has(t, "call ") && nvtr_has(t, "@air.get_imageblock_samples")) {
            struct nvtr_s result = nvtr_trim(nvtr_first(t, '='));
            BEGIN();
            nvtr_put(&o, indent.p, indent.n);
            nvtr_printf(&o, "%.*s = add i16 %u, 0", (int)result.n, result.p, samples);
            continue;
        }
        if (nvtr_has(t, "call ") && nvtr_has(t, "implicit_imageblock.")) {
            n++;
            struct nvtr_s callee;
            if (nvtr_nth1(t, '@', &callee)) callee = nvtr_first(callee, '('); else callee = nvtr_mk("", 0);
            uint32_t lanes; const struct nvtr_elem *e;
            nvtr_shape(nvtr_last(callee, '.'), &lanes, &e);
            struct nvtr_s ca; nvtr_call_arguments(t, &ca);
            struct nvtr_args args; nvtr_split_args(ca, &args);
            const int store = nvtr_has(callee, ".store.");
            const size_t a_i = store ? 1 : 0, c_i = store ? 2 : 1, s_i = store ? 4 : 3;
            if (c_i >= args.n || (ms && s_i >= args.n)) { free(name); FAIL("imageblock access with too few operands: %.*s", (int)t.n, t.p); }
            uint32_t a; nvtr_u32(nvtr_last(args.a[a_i], ' '), &a);
            const struct nvtr_s coord = nvtr_last(args.a[c_i], ' ');
            const char *I = indent.p; const int IN = (int)indent.n;
            BEGIN();
            nvtr_printf(&o, "%.*s%%tile.%u.c = zext <2 x i16> %.*s to <2 x i32>\n", IN, I, n, (int)coord.n, coord.p);
            nvtr_printf(&o, "%.*s%%tile.%u.o = mul <2 x i32> %%tile.tg, <i32 %u, i32 %u>\n", IN, I, n, tw, th);
            nvtr_printf(&o, "%.*s%%tile.%u.p = add <2 x i32> %%tile.%u.o, %%tile.%u.c", IN, I, n, n, n);
            char t4[32]; snprintf(t4, sizeof t4, "<4 x %s>", e->ty);
            char tex[48]; snprintf(tex, sizeof tex, "ptr addrspace(1) %%tile.tex%u", a);
            char smp[32] = "";
            if (ms) {
                const struct nvtr_s idx = nvtr_last(args.a[s_i], ' ');
                nvtr_printf(&o, "\n%.*s%%tile.%u.smp = zext i16 %.*s to i32", IN, I, n, (int)idx.n, idx.p);
                snprintf(smp, sizeof smp, "%%tile.%u.smp", n);
            }
            if (store) {
                const struct nvtr_s v = nvtr_last(args.a[0], ' ');
                char v4[32];
                struct nvtr_buf vb = { 0 };
                if (lanes == 4) nvtr_put(&vb, v.p, v.n);
                else {
                    snprintf(v4, sizeof v4, "%%tile.%u.v4", n); nvtr_puts(&vb, v4);
                    if (lanes == 1) nvtr_printf(&o, "\n%.*s%s = insertelement %s zeroinitializer, %s %.*s, i32 0", IN, I, v4, t4, e->ty, (int)v.n, v.p);
                    else {
                        nvtr_printf(&o, "\n%.*s%s = shufflevector ", IN, I, v4);
                        nvtr_vec_ty(&o, lanes, e); nvtr_printf(&o, " %.*s, ", (int)v.n, v.p);
                        nvtr_vec_ty(&o, lanes, e); nvtr_puts(&o, " zeroinitializer, <4 x i32> <i32 0, i32 1, i32 2, i32 3>");
                    }
                }
                if (ms) nvtr_printf(&o, "\n%.*scall void @air.write_texture_2d_ms.v4%s(%s, <2 x i32> %%tile.%u.p, i32 %s, %s %s, i32 0, i32 3)",
                                    IN, I, e->name, tex, n, smp, t4, vb.p ? vb.p : "");
                else nvtr_printf(&o, "\n%.*scall void @air.write_texture_2d.v4%s(%s, <2 x i32> %%tile.%u.p, %s %s, i32 0, i32 3)",
                                 IN, I, e->name, tex, n, t4, vb.p ? vb.p : "");
                free(vb.p);
            } else {
                struct nvtr_s result = nvtr_trim(nvtr_first(t, '='));
                nvtr_printf(&o, "\n%.*s%%tile.%u.s = call ptr addrspace(2) @air.get_read_sampler()", IN, I, n);
                if (ms) nvtr_printf(&o, "\n%.*s%%tile.%u.r = call { %s, i8 } @air.read_texture_2d_ms.v4%s(%s, ptr addrspace(2) %%tile.%u.s, <2 x i32> %%tile.%u.p, i32 %s, i32 1)",
                                    IN, I, n, t4, e->name, tex, n, n, smp);
                else nvtr_printf(&o, "\n%.*s%%tile.%u.r = call { %s, i8 } @air.read_texture_2d.v4%s(%s, ptr addrspace(2) %%tile.%u.s, <2 x i32> %%tile.%u.p, <2 x i32> zeroinitializer, i32 0, i32 3)",
                                 IN, I, n, t4, e->name, tex, n, n);
                nvtr_printf(&o, "\n%.*s%%tile.%u.t = extractvalue { %s, i8 } %%tile.%u.r, 0", IN, I, n, t4, n);
                if (lanes == 4) nvtr_printf(&o, "\n%.*s%.*s = bitcast %s %%tile.%u.t to %s", IN, I, (int)result.n, result.p, t4, n, t4);
                else if (lanes == 1) nvtr_printf(&o, "\n%.*s%.*s = extractelement %s %%tile.%u.t, i32 0", IN, I, (int)result.n, result.p, t4, n);
                else {
                    nvtr_printf(&o, "\n%.*s%.*s = shufflevector %s %%tile.%u.t, %s poison, <%u x i32> <", IN, I, (int)result.n, result.p, t4, n, t4, lanes);
                    for (uint32_t k = 0; k < lanes; k++) nvtr_printf(&o, "%si32 %u", k ? ", " : "", k);
                    nvtr_puts(&o, ">");
                }
            }
            continue;
        }
        uint32_t id;
        const int is_node = nvtr_node_line_id(l, &id);
        /* the argument list: renumbered, the imageblock's node dropped, ours added */
        if (is_node && id == arg_list_id) {
            BEGIN();
            nvtr_printf(&o, "!%u = !{", arg_list_id);
            int first = 1;
            for (size_t k = 0; k < n_arg; k++) if ((long)k != ib_param) { nvtr_printf(&o, "%s!%u", first ? "" : ", ", arg_nodes[k]); first = 0; }
            for (unsigned k = 0; k < natts + 1; k++) { nvtr_printf(&o, "%s!%u", first ? "" : ", ", max_id + 1 + k); first = 0; }
            nvtr_puts(&o, "}");
            continue;
        }
        if (is_node) {
            long k = -1;
            for (size_t q = 0; q < n_arg && k < 0; q++) if (arg_nodes[q] == id) k = (long)q;
            if (k >= 0) {
                if (k == ib_param)   /* the imageblock's node: gone */
                    continue;
                if (k > ib_param) {   /* the argument index is the first field */
                    long b = nvtr_find(l, "!{i32 ");
                    if (b < 0) { free(name); FAIL("argument node shape"); }
                    struct nvtr_s rest = nvtr_mk(l.p + b + 6, l.n - (size_t)b - 6);
                    size_t d = 0; while (d < rest.n && rest.p[d] >= '0' && rest.p[d] <= '9') d++;
                    BEGIN();
                    nvtr_put(&o, l.p, (size_t)b);
                    nvtr_printf(&o, "!{i32 %ld", k - 1);
                    nvtr_put(&o, rest.p + d, rest.n - d);
                    continue;
                }
            }
        }
        BEGIN();
        nvtr_put(&o, l.p, l.n);
    }
    /* the new metadata nodes */
    const uint32_t first_new = max_id + 1, base_idx = (uint32_t)(n_arg - 1);
    unsigned k = 0;
    for (unsigned a = 0; a < 8; a++) {
        if (!atts[a]) continue;
        BEGIN();
        nvtr_printf(&o, "!%u = !{i32 %u, !\"air.texture\", !\"air.location_index\", i32 %u, i32 1, !\"air.read_write\", !\"air.arg_type_name\", !\"texture2d%s<%s, read_write>\", !\"air.arg_name\", !\"tile_tex%u\"}",
                    first_new + k, base_idx + k, NVMTL_TILE_TEXTURE_BASE + a, ms ? "_ms" : "", atts[a]->tex, a);
        k++;
    }
    BEGIN();
    nvtr_printf(&o, "!%u = !{i32 %u, !\"air.threadgroup_position_in_grid\", !\"air.arg_type_name\", !\"uint2\", !\"air.arg_name\", !\"tile_tg\"}\n",
                first_new + natts, base_idx + natts);
    /* the declarations (a sorted set), each added unless a declare line already names it */
    char *decl[8]; unsigned nd = 0;
    {
        struct nvtr_buf d = { 0 };
        nvtr_puts(&d, "declare ptr addrspace(2) @air.get_read_sampler()"); decl[nd++] = d.p;
        const struct nvtr_elem *seen[2] = { 0 };
        for (unsigned a = 0; a < 8; a++) {
            const struct nvtr_elem *e = atts[a];
            if (!e || seen[0] == e || seen[1] == e) continue;
            seen[seen[0] ? 1 : 0] = e;
            struct nvtr_buf r = { 0 }, w = { 0 };
            if (ms) {
                nvtr_printf(&r, "declare { <4 x %s>, i8 } @air.read_texture_2d_ms.v4%s(ptr addrspace(1), ptr addrspace(2), <2 x i32>, i32, i32)", e->ty, e->name);
                nvtr_printf(&w, "declare void @air.write_texture_2d_ms.v4%s(ptr addrspace(1), <2 x i32>, i32, <4 x %s>, i32, i32)", e->name, e->ty);
            } else {
                nvtr_printf(&r, "declare { <4 x %s>, i8 } @air.read_texture_2d.v4%s(ptr addrspace(1), ptr addrspace(2), <2 x i32>, <2 x i32>, i32, i32)", e->ty, e->name);
                nvtr_printf(&w, "declare void @air.write_texture_2d.v4%s(ptr addrspace(1), <2 x i32>, <4 x %s>, i32, i32)", e->name, e->ty);
            }
            decl[nd++] = r.p; decl[nd++] = w.p;
        }
    }
    qsort(decl, nd, sizeof decl[0], nvtr_cmp);
    for (unsigned i = 0; i < nd; i++) {
        if (!decl[i]) { o.oom = 1; continue; }
        struct nvtr_s ds = nvtr_mk(decl[i], strlen(decl[i]));
        struct nvtr_s sym;
        nvtr_nth1(ds, '@', &sym); sym = nvtr_first(sym, '(');
        char pat[160]; snprintf(pat, sizeof pat, "@%.*s(", (int)sym.n, sym.p);
        int declared = 0;
        struct nvtr_lines tl = { 0 };
        if (o.p && nvtr_split_lines(o.p, &tl)) {
            for (size_t q = 0; q < tl.n && !declared; q++) declared = nvtr_starts(tl.l[q], "declare") && nvtr_has(tl.l[q], pat);
            free(tl.l);
        }
        if (!declared) { nvtr_puts(&o, decl[i]); nvtr_puts(&o, "\n"); }
        free(decl[i]);
    }
    free(name);
    if (o.oom) FAIL("out of memory");
    *out = o.p; o.p = NULL; rc = 0;
done:
#undef FAIL
#undef NODE_TEXT
#undef BEGIN
    if (rc && err && err_len) snprintf(err, err_len, "%s", eb.p ? eb.p : "the tile rewrite failed");
    free(eb.p); free(o.p); free(L.l); free(kref.v); free(aref.v); free(arg_nodes);
    return rc;
}
#endif
