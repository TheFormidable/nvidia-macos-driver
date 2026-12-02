/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * nvmtl_link_tables.h - a function that reads a visible function table linked into its AIR text, in pure C (round 20):
 * the translator's runtime-table link (wrapper nvmtl_link_runtime: translator/src/lib.rs
 * specialize_runtime_table_module, linked_functions.rs rewrite_runtime_table_lookups, specialize_visible_function_tables
 * with its flow through helpers and pointer-slot parameters, the dispatchers and their type match (native/parse.rs
 * parse_type), drop_dead_table_lookups, the null and sentinel comparisons, append_dependency_module_dedupe, up to 8
 * rounds) ported line for line on top of nvmtl_link_refs.h, so such a function is linked without the translator on the
 * AIR-to-NIR road. Its text is the translator's byte for byte (tools/test_link_tables.c holds the two to that).
 *
 * What the port does not follow it declines (NVMTL_LINK_TABLES_DECLINE: the plugin links with the translator, as before
 * round 20): every error of the translator's (the translator then gives its own message), a byte past ASCII, an
 * intersection test in the entry (ift_runtime.rs rewrite_runtime_intersection_tables), and a kernel whose table
 * argument the kernel metadata parse could read otherwise than the text says (one under a function constant, implicit
 * imageblocks, more than one kernel in the module).
 */
#ifndef NVMTL_LINK_TABLES_H
#define NVMTL_LINK_TABLES_H
#include "nvmtl_link_refs.h"

#define NVMTL_LINK_TABLES_OK 0
#define NVMTL_LINK_TABLES_DECLINE 2

/* ---- small text helpers, as linked_functions.rs has them ---- */

/* value_operand: the last whitespace-separated word ("" for none) */
static struct nvtr_s nvlt_value(struct nvtr_s a)
{
    size_t e = a.n;
    while (e && nvtr_ws(a.p[e - 1])) e--;
    size_t b = e;
    while (b && !nvtr_ws(a.p[b - 1])) b--;
    return nvtr_mk(a.p + b, e - b);
}
/* str::parse::<u32>: an optional '+', then digits only, no overflow */
static int nvlt_u32(struct nvtr_s s, uint32_t *out)
{
    size_t i = 0;
    if (s.n && s.p[0] == '+') i = 1;
    if (i >= s.n) return 0;
    uint64_t v = 0;
    for (; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9') return 0;
        v = v * 10 + (uint64_t)(s.p[i] - '0');
        if (v > UINT32_MAX) return 0;
    }
    *out = (uint32_t)v;
    return 1;
}
static int nvlt_integer_operand(struct nvtr_s a, uint32_t *out) { return nvlt_u32(nvlt_value(a), out); }
/* matching_paren: the ')' that closes the '(' at open, -1 if none */
static long nvlt_paren(struct nvtr_s t, size_t open)
{
    size_t depth = 0;
    for (size_t i = open; i < t.n; i++) {
        if (t.p[i] == '(') depth++;
        else if (t.p[i] == ')') { if (!depth) return -1; if (--depth == 0) return (long)i; }
    }
    return -1;
}
/* split_top_level (linked_functions.rs): at the delimiter outside ( [ { <, each part trimmed */
struct nvlt_parts { struct nvtr_s *v; size_t n, cap; int oom; };
static void nvlt_parts_add(struct nvlt_parts *p, struct nvtr_s s)
{
    if (p->n == p->cap) {
        size_t c = p->cap ? p->cap * 2 : 16;
        struct nvtr_s *q = realloc(p->v, c * sizeof *q);
        if (!q) { p->oom = 1; return; }
        p->v = q; p->cap = c;
    }
    p->v[p->n++] = s;
}
static void nvlt_split(struct nvtr_s t, char delim, struct nvlt_parts *out)
{
    out->n = 0;
    size_t depth = 0, start = 0;
    for (size_t i = 0; i < t.n; i++) {
        const char c = t.p[i];
        if (c == '(' || c == '[' || c == '{' || c == '<') depth++;
        else if ((c == ')' || c == ']' || c == '}' || c == '>') && depth > 0) depth--;
        else if (c == delim && depth == 0) { nvlt_parts_add(out, nvtr_trim(nvtr_mk(t.p + start, i - start))); start = i + 1; }
    }
    nvlt_parts_add(out, nvtr_trim(nvtr_mk(t.p + start, t.n - start)));
}
/* call_arguments: the parts of the first parenthesised list; 0 when there is none or it is unterminated */
static int nvlt_call_arguments(struct nvtr_s instr, struct nvlt_parts *out)
{
    const long open = nvtr_chr(instr, '(');
    if (open < 0) return 0;
    const long close = nvlt_paren(instr, (size_t)open);
    if (close < 0) return 0;
    nvlt_split(nvtr_mk(instr.p + open + 1, (size_t)(close - open - 1)), ',', out);
    return !out->oom;
}
/* global_token: the global at at (quoted or not) and the '(' after it */
static int nvlt_global_token(struct nvtr_s t, size_t at, struct nvtr_s *g, size_t *open)
{
    if (at >= t.n || t.p[at] != '@') return 0;
    if (at + 1 < t.n && t.p[at + 1] == '"') {
        int escaped = 0;
        for (size_t i = at + 2; i < t.n; i++) {
            const char c = t.p[i];
            if (c == '"' && !escaped) {
                const size_t end = i + 1;
                const long o = nvtr_chr(nvlr_sub(t, end), '(');
                if (o < 0) return 0;
                *g = nvtr_mk(t.p + at, end - at); *open = end + (size_t)o;
                return 1;
            }
            escaped = c == '\\' && !escaped;
            if (c != '\\') escaped = 0;
        }
        return 0;
    }
    const long o = nvtr_chr(nvlr_sub(t, at), '(');
    if (o < 0) return 0;
    *g = nvlr_trim_end(nvtr_mk(t.p + at, (size_t)o)); *open = at + (size_t)o;
    return 1;
}
/* definition_global */
static int nvlt_definition_global(struct nvtr_s line, struct nvtr_s *g)
{
    struct nvtr_s t = nvtr_trim_start(line);
    if (!nvtr_starts(t, "define ")) return 0;
    const long at = nvtr_chr(t, '@');
    size_t open;
    return at >= 0 && nvlt_global_token(t, (size_t)at, g, &open);
}
/* named_call: the callee of "call ... @g(...)", its '(' and ')', the arguments */
static int nvlt_named_call(struct nvtr_s line, struct nvtr_s *g, size_t *open, size_t *close, struct nvlt_parts *args)
{
    const long call = nvtr_find(line, "call ");
    if (call < 0) return 0;
    const long at = nvtr_chr(nvlr_sub(line, (size_t)call + 5), '@');
    if (at < 0) return 0;
    if (!nvlt_global_token(line, (size_t)call + 5 + (size_t)at, g, open)) return 0;
    const long c = nvlt_paren(line, *open);
    if (c < 0) return 0;
    *close = (size_t)c;
    nvlt_split(nvtr_mk(line.p + *open + 1, *close - *open - 1), ',', args);
    return !args->oom;
}
/* cast_source_value */
static int nvlt_cast_source(struct nvtr_s instr, struct nvtr_s *src)
{
    const long sp = nvtr_chr(instr, ' ');
    if (sp < 0) return 0;
    struct nvtr_s rest = nvlr_sub(instr, (size_t)sp + 1);
    const long to = nvlr_rfind(rest, " to ");
    if (to < 0) return 0;
    struct nvtr_s v = nvlt_value(nvtr_mk(rest.p, (size_t)to));
    if (!v.n || v.p[0] != '%') return 0;
    *src = v;
    return 1;
}
/* mentions_value: value in line, not followed by an alphanumeric, '_' or '.' */
static int nvlt_mentions(struct nvtr_s line, struct nvtr_s value)
{
    if (!value.n) return 1;
    for (size_t i = 0; i + value.n <= line.n; i++) {
        if (memcmp(line.p + i, value.p, value.n)) continue;
        if (i + value.n == line.n) return 1;
        const char c = line.p[i + value.n];
        if (!(nvlr_alnum((unsigned char)c) || c == '_' || c == '.')) return 1;
        i += value.n - 1;
    }
    return 0;
}
/* contains_llvm_value: value bounded on both sides by a byte that is not a name byte */
static int nvlt_contains_value(struct nvtr_s text, struct nvtr_s value)
{
    if (!value.n) return 1;
    for (size_t i = 0; i + value.n <= text.n; i++) {
        if (memcmp(text.p + i, value.p, value.n)) continue;
        const int before = i == 0 || !nvlr_name_byte((unsigned char)text.p[i - 1]);
        const int after = i + value.n == text.n || !nvlr_name_byte((unsigned char)text.p[i + value.n]);
        if (before && after) return 1;
    }
    return 0;
}
/* " = " split: result (trimmed) and instruction */
static int nvlt_assign(struct nvtr_s t, struct nvtr_s *result, struct nvtr_s *instr)
{
    const long eq = nvtr_find(t, " = ");
    if (eq < 0) return 0;
    *result = nvtr_trim(nvtr_mk(t.p, (size_t)eq));
    *instr = nvlr_sub(t, (size_t)eq + 3);
    return 1;
}

/* ---- native/parse.rs parse_type, as a canonical spelling: two types are the same LlType when their spellings are the
 * same (Void "v", Float "f", Half "h", BFloat "bf", Int "iN", Ptr "pN", Vector "<N x T>", Array "[N x T]", Struct
 * "{T,T}", Named its name) ---- */
static int nvlt_type(struct nvtr_s s, struct nvtr_buf *o);
static int nvlt_struct_fields(struct nvtr_s s, struct nvtr_buf *o)
{
    nvtr_puts(o, "{");
    if (nvtr_trim(s).n) {
        struct nvlr_list parts = { 0 };
        nvli_split_top(s, ',', &parts);
        for (size_t i = 0; i < parts.n; i++) {
            if (i) nvtr_puts(o, ",");
            if (!nvlt_type(nvlr_cs(parts.v[i]), o)) { nvlr_free(&parts); return 0; }
        }
        if (parts.oom) { nvlr_free(&parts); return 0; }
        nvlr_free(&parts);
    }
    nvtr_puts(o, "}");
    return 1;
}
/* split_vector_type: "N x T" (the first top-level 'x' after digits only); 0 on its error */
static int nvlt_vector_split(struct nvtr_s s, uint32_t *n, struct nvtr_s *elem)
{
    int depth = 0;
    for (size_t i = 0; i < s.n; i++) {
        const char c = s.p[i];
        if (c == '<' || c == '[' || c == '{' || c == '(') depth++;
        else if (c == '>' || c == ']' || c == '}' || c == ')') depth--;
        else if (c == 'x' && depth == 0) {
            struct nvtr_s before = nvtr_trim(nvtr_mk(s.p, i));
            int digits = 1;
            for (size_t k = 0; k < before.n; k++) if (before.p[k] < '0' || before.p[k] > '9') digits = 0;
            if (digits) {
                if (!nvlt_u32(before, n) || (before.n && before.p[0] == '+')) return 0;
                *elem = nvtr_trim(nvlr_sub(s, i + 1));
                return 1;
            }
        }
    }
    return 0;
}
static int nvlt_type(struct nvtr_s s, struct nvtr_buf *o)
{
    s = nvtr_trim(s);
    /* strip_leading_fast_math_flags */
    for (;;) {
        struct nvlr_list toks = { 0 };
        nvli_split_ws(s, &toks);
        const char *f = toks.n ? toks.v[0] : NULL;
        const int flag = f && (!strcmp(f, "fast") || !strcmp(f, "nnan") || !strcmp(f, "ninf") || !strcmp(f, "nsz") ||
                               !strcmp(f, "arcp") || !strcmp(f, "contract") || !strcmp(f, "afn") || !strcmp(f, "reassoc") ||
                               !strcmp(f, "volatile"));
        const size_t fl = flag ? strlen(f) : 0;
        nvlr_free(&toks);
        if (!flag) break;
        s = nvtr_trim_start(nvlr_sub(s, fl));
    }
    if (nvtr_eq(s, "void") || nvtr_eq(s, "metadata")) { nvtr_puts(o, "v"); return 1; }
    if (nvtr_eq(s, "float")) { nvtr_puts(o, "f"); return 1; }
    if (nvtr_eq(s, "half")) { nvtr_puts(o, "h"); return 1; }
    if (nvtr_eq(s, "bfloat")) { nvtr_puts(o, "bf"); return 1; }
    if (s.n && s.p[0] == 'i') {
        struct nvtr_s bits = nvlr_sub(s, 1);
        int digits = 1;
        for (size_t k = 0; k < bits.n; k++) if (bits.p[k] < '0' || bits.p[k] > '9') digits = 0;
        if (digits) {
            uint32_t b;
            if (!nvlt_u32(bits, &b)) return 0;
            nvtr_printf(o, "i%u", b);
            return 1;
        }
    }
    if (s.n && s.p[0] == '%') {
        struct nvtr_s name = nvlr_sub(s, 1);
        if (name.n >= 2 && name.p[0] == '"' && name.p[name.n - 1] == '"' && !memchr(name.p + 1, '"', name.n - 2)) {
            nvtr_put(o, s.p, s.n);
            return 1;
        }
        int plain = name.n > 0;
        for (size_t k = 0; k < name.n; k++)
            if (!(nvlr_alnum((unsigned char)name.p[k]) || name.p[k] == '.' || name.p[k] == '_')) plain = 0;
        if (plain) { nvtr_put(o, s.p, s.n); return 1; }
    }
    if (nvtr_eq(s, "ptr")) { nvtr_puts(o, "p0"); return 1; }
    if (nvtr_starts(s, "ptr addrspace(")) {
        struct nvtr_s rest = nvlr_sub(s, strlen("ptr addrspace("));
        uint32_t a;
        if (!rest.n || rest.p[rest.n - 1] != ')' || !nvlt_u32(nvtr_mk(rest.p, rest.n - 1), &a)) return 0;
        nvtr_printf(o, "p%u", a);
        return 1;
    }
    if (s.n >= 2 && s.p[0] == '<' && s.p[s.n - 1] == '>') {
        struct nvtr_s inner = nvtr_trim(nvtr_mk(s.p + 1, s.n - 2));
        if (inner.n >= 2 && inner.p[0] == '{' && inner.p[inner.n - 1] == '}') return nvlt_struct_fields(nvtr_mk(inner.p + 1, inner.n - 2), o);
        uint32_t lanes; struct nvtr_s elem;
        if (!nvlt_vector_split(inner, &lanes, &elem)) return 0;
        nvtr_printf(o, "<%u x ", lanes);
        if (!nvlt_type(elem, o)) return 0;
        nvtr_puts(o, ">");
        return 1;
    }
    if (s.n >= 2 && s.p[0] == '{' && s.p[s.n - 1] == '}') return nvlt_struct_fields(nvtr_mk(s.p + 1, s.n - 2), o);
    if (s.n >= 2 && s.p[0] == '[' && s.p[s.n - 1] == ']') {
        struct nvtr_s inner = nvtr_trim(nvtr_mk(s.p + 1, s.n - 2));
        uint32_t len; struct nvtr_s elem;
        if (!nvlt_vector_split(inner, &len, &elem)) return 0;
        nvtr_printf(o, "[%u x ", len);
        if (!nvlt_type(elem, o)) return 0;
        nvtr_puts(o, "]");
        return 1;
    }
    if (s.n && s.p[s.n - 1] == '*') {
        /* a typed pointer (split_trailing_addrspace): declined here (AIR text is opaque-pointer) */
        return 0;
    }
    return 0;
}
/* a candidate type: the tokens [from, to) joined by single spaces */
static int nvlt_type_tokens(const struct nvlr_list *toks, size_t from, size_t to, struct nvtr_buf *o)
{
    struct nvtr_buf c = { 0 };
    for (size_t i = from; i < to; i++) { if (i > from) nvtr_puts(&c, " "); nvtr_puts(&c, toks->v[i]); }
    if (c.oom) { free(c.p); return 0; }
    struct nvtr_buf t = { 0 };
    const int ok = nvlt_type(nvtr_mk(c.p ? c.p : "", c.n), &t);
    if (ok && !t.oom) { nvtr_put(o, t.p ? t.p : "", t.n); }
    free(c.p); free(t.p);
    return ok;
}
/* parse_type_prefix: the longest leading run of words that is a type */
static int nvlt_type_prefix(struct nvtr_s s, struct nvtr_buf *o)
{
    struct nvlr_list toks = { 0 };
    nvli_split_ws(s, &toks);
    int ok = 0;
    for (size_t i = toks.n; i >= 1 && !ok; i--) ok = nvlt_type_tokens(&toks, 0, i, o);
    nvlr_free(&toks);
    return ok;
}
/* parse_return_type: the longest trailing run of words that is a type */
static int nvlt_return_type(struct nvtr_s s, struct nvtr_buf *o)
{
    struct nvlr_list toks = { 0 };
    nvli_split_ws(s, &toks);
    int ok = 0;
    for (size_t i = 0; i < toks.n && !ok; i++) ok = nvlt_type_tokens(&toks, i, toks.n, o);
    nvlr_free(&toks);
    return ok;
}

/* ---- the linkage ---- */
struct nvlt_fn { uint32_t index; const char *symbol, *module; };
struct nvlt_table { uint32_t param; uint32_t size; const struct nvlt_fn *entries; size_t n; };
#define NVLT_FROM_BODY UINT32_MAX
static int nvlt_from_body(const struct nvlt_table *t) { return t->param == NVLT_FROM_BODY; }
static void nvlt_tag(struct nvtr_buf *b, const struct nvlt_table *t)
{
    if (nvlt_from_body(t)) nvtr_puts(b, "body"); else nvtr_printf(b, "p%u", t->param);
}


/* ---- function_signatures: each defined function's parameter values ---- */
struct nvlt_sig { char *global; struct nvlr_list params; };
struct nvlt_sigs { struct nvlt_sig *v; size_t n, cap; };
static void nvlt_sigs_free(struct nvlt_sigs *s)
{
    for (size_t i = 0; i < s->n; i++) { free(s->v[i].global); nvlr_free(&s->v[i].params); }
    free(s->v); memset(s, 0, sizeof *s);
}
static const struct nvlt_sig *nvlt_sig_get(const struct nvlt_sigs *s, struct nvtr_s g)
{
    for (size_t i = 0; i < s->n; i++) if (strlen(s->v[i].global) == g.n && !memcmp(s->v[i].global, g.p, g.n)) return &s->v[i];
    return NULL;
}
/* parameter_values: 0 on its error (a parameter with no SSA name) */
static int nvlt_param_values(struct nvtr_s body, struct nvlr_list *out)
{
    body = nvtr_trim(body);
    if (!body.n) return 1;
    struct nvlt_parts parts = { 0 };
    nvlt_split(body, ',', &parts);
    int ok = !parts.oom;
    for (size_t i = 0; ok && i < parts.n; i++) {
        struct nvtr_s v = nvlt_value(parts.v[i]);
        if (!v.n || v.p[0] != '%') ok = 0;
        else nvlr_add_s(out, v);
    }
    free(parts.v);
    return ok && !out->oom;
}
static int nvlt_signatures(const char *ll, struct nvlt_sigs *out)
{
    struct nvtr_buf sig = { 0 };
    int collecting = 0, ok = 1;
    struct nvlr_it it = nvlr_lines(ll, strlen(ll));
    struct nvtr_s line;
    while (ok && nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        if (!collecting && nvtr_starts(t, "define ")) { collecting = 1; sig.n = 0; }
        if (!collecting) continue;
        nvtr_put(&sig, t.p, t.n); nvtr_puts(&sig, " ");
        if (!nvtr_has(t, "{")) continue;
        struct nvtr_s ss = nvtr_mk(sig.p, sig.n), g;
        if (sig.oom || !nvlt_definition_global(ss, &g)) { ok = 0; break; }
        /* signature.find("{global}(") */
        long open = -1;
        for (size_t i = 0; i + g.n < ss.n; i++) if (!memcmp(ss.p + i, g.p, g.n) && ss.p[i + g.n] == '(') { open = (long)(i + g.n); break; }
        if (open < 0) { ok = 0; break; }
        const long close = nvlt_paren(ss, (size_t)open);
        if (close < 0) { ok = 0; break; }
        if (nvlt_sig_get(out, g)) { ok = 0; break; }
        if (out->n == out->cap) {
            size_t c = out->cap ? out->cap * 2 : 32;
            struct nvlt_sig *q = realloc(out->v, c * sizeof *q);
            if (!q) { ok = 0; break; }
            out->v = q; out->cap = c;
        }
        struct nvlt_sig *e = &out->v[out->n];
        memset(e, 0, sizeof *e);
        e->global = nvlr_dup(g);
        if (!e->global || !nvlt_param_values(nvtr_mk(ss.p + open + 1, (size_t)(close - open - 1)), &e->params)) {
            free(e->global); nvlr_free(&e->params); ok = 0; break;
        }
        out->n++;
        collecting = 0;
    }
    if (collecting) ok = 0;
    free(sig.p);
    return ok;
}

/* ---- the flow (LinkedFlow) and the per-function maps ---- */
struct nvlt_fk { char *fn; size_t ord; const struct nvlt_table *t; };
struct nvlt_fv { char *fn, *val; const struct nvlt_table *t; };
struct nvlt_fks { struct nvlt_fk *v; size_t n, cap; int oom; };
struct nvlt_fvs { struct nvlt_fv *v; size_t n, cap; int oom; };
struct nvlt_flow { struct nvlt_fks table_params, pointer_params; struct nvlt_fvs table_values; };
static void nvlt_flow_free(struct nvlt_flow *f)
{
    for (size_t i = 0; i < f->table_params.n; i++) free(f->table_params.v[i].fn);
    for (size_t i = 0; i < f->pointer_params.n; i++) free(f->pointer_params.v[i].fn);
    for (size_t i = 0; i < f->table_values.n; i++) { free(f->table_values.v[i].fn); free(f->table_values.v[i].val); }
    free(f->table_params.v); free(f->pointer_params.v); free(f->table_values.v);
    memset(f, 0, sizeof *f);
}
static struct nvlt_fk *nvlt_fk_get(const struct nvlt_fks *m, struct nvtr_s fn, size_t ord)
{
    for (size_t i = 0; i < m->n; i++)
        if (m->v[i].ord == ord && strlen(m->v[i].fn) == fn.n && !memcmp(m->v[i].fn, fn.p, fn.n)) return &m->v[i];
    return NULL;
}
static void nvlt_fk_put(struct nvlt_fks *m, struct nvtr_s fn, size_t ord, const struct nvlt_table *t)
{
    struct nvlt_fk *e = nvlt_fk_get(m, fn, ord);
    if (e) { e->t = t; return; }
    if (m->n == m->cap) {
        size_t c = m->cap ? m->cap * 2 : 16;
        struct nvlt_fk *q = realloc(m->v, c * sizeof *q);
        if (!q) { m->oom = 1; return; }
        m->v = q; m->cap = c;
    }
    m->v[m->n].fn = nvlr_dup(fn); m->v[m->n].ord = ord; m->v[m->n].t = t;
    if (!m->v[m->n].fn) { m->oom = 1; return; }
    m->n++;
}
static void nvlt_fv_put(struct nvlt_fvs *m, struct nvtr_s fn, struct nvtr_s val, const struct nvlt_table *t)
{
    for (size_t i = 0; i < m->n; i++)
        if (strlen(m->v[i].fn) == fn.n && !memcmp(m->v[i].fn, fn.p, fn.n) && strlen(m->v[i].val) == val.n &&
            !memcmp(m->v[i].val, val.p, val.n)) { m->v[i].t = t; return; }
    if (m->n == m->cap) {
        size_t c = m->cap ? m->cap * 2 : 16;
        struct nvlt_fv *q = realloc(m->v, c * sizeof *q);
        if (!q) { m->oom = 1; return; }
        m->v = q; m->cap = c;
    }
    m->v[m->n].fn = nvlr_dup(fn); m->v[m->n].val = nvlr_dup(val); m->v[m->n].t = t;
    if (!m->v[m->n].fn || !m->v[m->n].val) { m->oom = 1; return; }
    m->n++;
}
/* value -> table, and value -> (table, index) (PointerTrace) */
struct nvlt_vt { char *val; const struct nvlt_table *t; char *index; };
struct nvlt_vts { struct nvlt_vt *v; size_t n, cap; int oom; };
static void nvlt_vts_clear(struct nvlt_vts *m) { for (size_t i = 0; i < m->n; i++) { free(m->v[i].val); free(m->v[i].index); } m->n = 0; }
static void nvlt_vts_free(struct nvlt_vts *m) { nvlt_vts_clear(m); free(m->v); memset(m, 0, sizeof *m); }
static struct nvlt_vt *nvlt_vt_get(const struct nvlt_vts *m, struct nvtr_s val)
{
    for (size_t i = 0; i < m->n; i++) if (strlen(m->v[i].val) == val.n && !memcmp(m->v[i].val, val.p, val.n)) return &m->v[i];
    return NULL;
}
static void nvlt_vt_put(struct nvlt_vts *m, struct nvtr_s val, const struct nvlt_table *t, struct nvtr_s index)
{
    char *ix = nvlr_dup(index);
    if (!ix) { m->oom = 1; return; }
    struct nvlt_vt *e = nvlt_vt_get(m, val);
    if (e) { e->t = t; free(e->index); e->index = ix; return; }
    if (m->n == m->cap) {
        size_t c = m->cap ? m->cap * 2 : 16;
        struct nvlt_vt *q = realloc(m->v, c * sizeof *q);
        if (!q) { free(ix); m->oom = 1; return; }
        m->v = q; m->cap = c;
    }
    m->v[m->n].val = nvlr_dup(val); m->v[m->n].t = t; m->v[m->n].index = ix;
    if (!m->v[m->n].val) { free(ix); m->oom = 1; return; }
    m->n++;
}

/* visible_table_values: (function, first argument's value) of every table intrinsic */
static void nvlt_body_values(const char *ll, struct nvlt_fvs *out, const struct nvlt_table *t)
{
    struct nvtr_s cur = { 0 };
    int in = 0;
    struct nvlr_it it = nvlr_lines(ll, strlen(ll));
    struct nvtr_s line;
    struct nvlt_parts args = { 0 };
    while (nvlr_next(&it, &line)) {
        struct nvtr_s t2 = nvtr_trim_start(line), g;
        if (nvlt_definition_global(t2, &g)) { cur = g; in = 1; continue; }
        if (nvtr_eq(t2, "}")) { in = 0; continue; }
        if (!in) continue;
        if (!nvtr_has(t2, "@air.get_function_pointer_visible_function_table(") && !nvtr_has(t2, "@air.get_size_visible_function_table(") &&
            !nvtr_has(t2, "@air.is_null_visible_function_table("))
            continue;
        if (nvlt_call_arguments(t2, &args) && args.n) nvlt_fv_put(out, cur, nvlt_value(args.v[0]), t);
    }
    free(args.v);
}

/* insert_flow_parameter: 1 inserted, 0 already that table, -1 another table (the translator's error) */
static int nvlt_insert_flow(struct nvlt_fks *m, struct nvtr_s fn, size_t ord, const struct nvlt_table *t)
{
    struct nvlt_fk *e = nvlt_fk_get(m, fn, ord);
    if (e) return e->t == t ? 0 : -1;
    nvlt_fk_put(m, fn, ord, t);
    return 1;
}

/* propagate_linked_flow; 0 on an error */
static int nvlt_propagate(const char *ll, const struct nvlt_sigs *sigs, struct nvlt_flow *flow)
{
    struct nvlt_vts tables = { 0 }, pointers = { 0 };
    struct nvlt_parts args = { 0 };
    int ok = 1;
    for (;;) {
        int changed = 0, in = 0;
        nvlt_vts_clear(&tables); nvlt_vts_clear(&pointers);
        struct nvlr_it it = nvlr_lines(ll, strlen(ll));
        struct nvtr_s line;
        while (ok && nvlr_next(&it, &line)) {
            struct nvtr_s t = nvtr_trim_start(line), g;
            if (nvlt_definition_global(t, &g)) {
                in = 1;
                nvlt_vts_clear(&tables); nvlt_vts_clear(&pointers);
                const struct nvlt_sig *sg = nvlt_sig_get(sigs, g);
                if (!sg) { ok = 0; break; }
                for (size_t o = 0; o < sg->params.n; o++) {
                    struct nvlt_fk *e = nvlt_fk_get(&flow->table_params, g, o);
                    if (e) nvlt_vt_put(&tables, nvlr_cs(sg->params.v[o]), e->t, nvlr_cs(""));
                    e = nvlt_fk_get(&flow->pointer_params, g, o);
                    if (e) nvlt_vt_put(&pointers, nvlr_cs(sg->params.v[o]), e->t, nvlr_cs(""));
                }
                continue;
            }
            if (nvtr_eq(t, "}")) { in = 0; continue; }
            if (!in) continue;
            struct nvtr_s result, instr;
            if (nvlt_assign(t, &result, &instr)) {
                if (nvtr_has(instr, "@air.get_function_pointer_visible_function_table(")) {
                    if (!nvlt_call_arguments(instr, &args)) { ok = 0; break; }
                    struct nvlt_vt *e = args.n ? nvlt_vt_get(&tables, nvlt_value(args.v[0])) : NULL;
                    if (e) nvlt_vt_put(&pointers, result, e->t, nvlr_cs(""));
                } else if (nvtr_starts(instr, "bitcast ") || nvtr_starts(instr, "addrspacecast ")) {
                    struct nvtr_s src;
                    struct nvlt_vt *e = nvlt_cast_source(instr, &src) ? nvlt_vt_get(&pointers, src) : NULL;
                    if (e) nvlt_vt_put(&pointers, result, e->t, nvlr_cs(""));
                } else if (nvtr_starts(instr, "phi ") || nvtr_starts(instr, "select ")) {
                    const struct nvlt_table *first = NULL; int same = 1, any = 0;
                    for (size_t k = 0; k < pointers.n; k++) {
                        if (!nvlt_contains_value(instr, nvlr_cs(pointers.v[k].val))) continue;
                        if (!any) { first = pointers.v[k].t; any = 1; } else if (pointers.v[k].t != first) same = 0;
                    }
                    if (any && same) nvlt_vt_put(&pointers, result, first, nvlr_cs(""));
                }
            }
            struct nvtr_s callee; size_t open, close;
            if (!nvlt_named_call(t, &callee, &open, &close, &args)) continue;
            const struct nvlt_sig *cs = nvlt_sig_get(sigs, callee);
            if (!cs) continue;
            for (size_t o = 0; o < args.n && o < cs->params.n; o++) {
                struct nvtr_s v = nvlt_value(args.v[o]);
                struct nvlt_vt *e = nvlt_vt_get(&tables, v);
                if (e) { const int r = nvlt_insert_flow(&flow->table_params, callee, o, e->t); if (r < 0) { ok = 0; break; } changed |= r; }
                e = nvlt_vt_get(&pointers, v);
                if (e) { const int r = nvlt_insert_flow(&flow->pointer_params, callee, o, e->t); if (r < 0) { ok = 0; break; } changed |= r; }
            }
        }
        if (!ok || !changed) break;
    }
    if (tables.oom || pointers.oom || args.oom || flow->table_params.oom || flow->pointer_params.oom || flow->table_values.oom) ok = 0;
    nvlt_vts_free(&tables); nvlt_vts_free(&pointers); free(args.v);
    return ok;
}

/* visible_table_flow; 0 on an error */
static int nvlt_table_flow(const char *ll, const char *entry, const struct nvlt_table *tables, size_t ntables,
                           struct nvlt_sigs *sigs, struct nvlt_flow *flow)
{
    if (!nvlt_signatures(ll, sigs)) return 0;
    struct nvtr_buf m = { 0 };
    char *eg = nvlr_llvm_global(nvlr_cs(entry), &m);
    free(m.p);
    if (!eg) return 0;
    const struct nvlt_sig *es = nvlt_sig_get(sigs, nvlr_cs(eg));
    int ok = es != NULL;
    for (size_t i = 0; ok && i < ntables; i++) {
        const struct nvlt_table *t = &tables[i];
        if (nvlt_from_body(t)) { nvlt_body_values(ll, &flow->table_values, t); continue; }
        if (t->param >= es->params.n) { ok = 0; break; }
        if (nvlt_fk_get(&flow->table_params, nvlr_cs(eg), t->param)) { ok = 0; break; }
        nvlt_fk_put(&flow->table_params, nvlr_cs(eg), t->param, t);
    }
    free(eg);
    return ok && nvlt_propagate(ll, sigs, flow);
}

/* pointer_slot_parameter: "%metal2vulkan.table.param{ordinal}.slot", with a suffix past the function's own names */
static void nvlt_slot_param(struct nvtr_buf *b, size_t ord, const struct nvlt_sig *sig)
{
    struct nvtr_buf base = { 0 };
    nvtr_printf(&base, "%%metal2vulkan.table.param%zu.slot", ord);
    if (!base.p) { b->oom = 1; return; }
    if (!nvlr_has_s(&sig->params, nvlr_cs(base.p))) { nvtr_puts(b, base.p); free(base.p); return; }
    for (size_t suffix = 1;; suffix++) {
        struct nvtr_buf c = { 0 };
        nvtr_printf(&c, "%s.%zu", base.p, suffix);
        if (!c.p) { b->oom = 1; free(base.p); return; }
        if (!nvlr_has_s(&sig->params, nvlr_cs(c.p))) { nvtr_puts(b, c.p); free(c.p); break; }
        free(c.p);
    }
    free(base.p);
}
/* pointer_parameter_ordinals: sorted */
static size_t nvlt_pointer_ordinals(const struct nvlt_flow *flow, struct nvtr_s fn, size_t *out, size_t cap)
{
    size_t n = 0;
    for (size_t i = 0; i < flow->pointer_params.n; i++) {
        const struct nvlt_fk *e = &flow->pointer_params.v[i];
        if (strlen(e->fn) != fn.n || memcmp(e->fn, fn.p, fn.n)) continue;
        if (n < cap) out[n] = e->ord;
        n++;
    }
    if (n > cap) return SIZE_MAX;
    for (size_t i = 1; i < n; i++) for (size_t j = i; j > 0 && out[j - 1] > out[j]; j--) { size_t x = out[j]; out[j] = out[j - 1]; out[j - 1] = x; }
    return n;
}

/* ---- the linked function's type (linked_function_type) and the indirect call's (indirect_call_shape) ---- */
static int nvlt_fn_type(const struct nvlt_fn *f, struct nvtr_buf *ret, struct nvlr_list *args)
{
    struct nvtr_buf m = { 0 };
    char *g = nvlr_llvm_global(nvlr_cs(f->symbol), &m);
    free(m.p);
    if (!g) return 0;
    struct nvtr_buf want = { 0 };
    nvtr_printf(&want, "%s(", g);
    struct nvtr_buf sig = { 0 };
    int collecting = 0;
    struct nvlr_it it = nvlr_lines(f->module, strlen(f->module));
    struct nvtr_s line;
    while (nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        if (!collecting && nvtr_starts(t, "define ") && want.p && nvtr_has(t, want.p)) collecting = 1;
        if (collecting) {
            nvtr_put(&sig, t.p, t.n); nvtr_puts(&sig, " ");
            if (nvtr_has(t, "{")) break;
        }
    }
    free(want.p);
    int ok = sig.n > 0 && !sig.oom;
    struct nvtr_s ss = nvtr_mk(sig.p, sig.n);
    long at = ok ? nvtr_find(ss, g) : -1;
    long open = -1, close = -1;
    if (at >= 0) {
        const long o = nvtr_chr(nvlr_sub(ss, (size_t)at + strlen(g)), '(');
        if (o >= 0) open = at + (long)strlen(g) + o;
    }
    if (open >= 0) close = nvlt_paren(ss, (size_t)open);
    ok = ok && at >= 0 && open >= 0 && close >= 0 && nvlt_return_type(nvtr_mk(ss.p, (size_t)at), ret);
    if (ok) {
        struct nvtr_s params = nvtr_mk(ss.p + open + 1, (size_t)(close - open - 1));
        if (nvtr_trim(params).n) {
            struct nvlt_parts parts = { 0 };
            nvlt_split(params, ',', &parts);
            ok = !parts.oom;
            for (size_t i = 0; ok && i < parts.n; i++) {
                struct nvtr_buf t = { 0 };
                ok = nvlt_type_prefix(parts.v[i], &t) && !t.oom;
                if (ok) nvlr_add(args, t.p ? t.p : strdup(""));
                else free(t.p);
            }
            free(parts.v);
        }
    }
    free(sig.p); free(g);
    return ok && !args->oom && !ret->oom;
}
struct nvlt_call { struct nvtr_s ret; struct nvlt_parts argtys; };
/* indirect_call_callee: the "%callee" before the call's '(' */
static int nvlt_indirect_callee(struct nvtr_s line, size_t *start, size_t *end, struct nvtr_s *callee)
{
    const long call = nvtr_find(line, "call ");
    if (call < 0) return 0;
    const long o = nvtr_chr(nvlr_sub(line, (size_t)call + 5), '(');
    if (o < 0) return 0;
    const size_t open = (size_t)call + 5 + (size_t)o;
    size_t st = 0;
    for (size_t i = open; i-- > 0;) if (nvtr_ws(line.p[i])) { st = i + 1; break; }
    *start = st; *end = open; *callee = nvtr_mk(line.p + st, open - st);
    return callee->n && callee->p[0] == '%';
}
/* indirect_call_shape (the call's argument types as written); 0 on its error */
static int nvlt_call_shape(struct nvtr_s line, size_t cs, size_t ce, struct nvlt_call *c)
{
    long call = -1;
    for (size_t i = cs >= 5 ? cs - 5 + 1 : 0; i-- > 0;) if (!memcmp(line.p + i, "call ", 5)) { call = (long)i; break; }
    if (call < 0) return 0;
    struct nvtr_s rt = nvtr_trim(nvtr_mk(line.p + call + 5, cs - (size_t)call - 5));
    for (;;) {
        const long sp = nvtr_chr(rt, ' ');
        if (sp < 0) break;
        struct nvtr_s first = nvtr_mk(rt.p, (size_t)sp);
        if (nvtr_eq(first, "fast") || nvtr_eq(first, "nnan") || nvtr_eq(first, "ninf") || nvtr_eq(first, "nsz") ||
            nvtr_eq(first, "arcp") || nvtr_eq(first, "contract") || nvtr_eq(first, "afn") || nvtr_eq(first, "reassoc"))
            rt = nvtr_trim_start(nvlr_sub(rt, (size_t)sp + 1));
        else break;
    }
    if (!rt.n) return 0;
    const long close = nvlt_paren(line, ce);
    if (close < 0) return 0;
    c->ret = rt;
    c->argtys.n = 0;
    struct nvtr_s args = nvtr_mk(line.p + ce + 1, (size_t)close - ce - 1);
    if (!nvtr_trim(args).n) return 1;
    struct nvlt_parts parts = { 0 };
    nvlt_split(args, ',', &parts);
    int ok = !parts.oom;
    for (size_t i = 0; ok && i < parts.n; i++) {
        /* argument_type: what is before the value's last occurrence, trimmed at its end */
        struct nvtr_s a = parts.v[i], v = nvlt_value(a);
        long te = -1;   /* argument.rfind(value): the empty value is found at the end */
        if (!v.n) te = (long)a.n;
        else for (size_t k = a.n - v.n + 1; k-- > 0;) if (!memcmp(a.p + k, v.p, v.n)) { te = (long)k; break; }
        if (te <= 0) { ok = 0; break; }
        struct nvtr_s ty = nvlr_trim_end(nvtr_mk(a.p, (size_t)te));
        if (!ty.n) { ok = 0; break; }
        nvlt_parts_add(&c->argtys, ty);
    }
    free(parts.v);
    return ok && !c->argtys.oom;
}
/* linked_function_matches_call: 1 same type, 0 not, -1 an error */
static int nvlt_matches(const struct nvlt_fn *f, const struct nvlt_call *c)
{
    struct nvtr_buf fr = { 0 }, cr = { 0 };
    struct nvlr_list fa = { 0 };
    int r = -1;
    if (nvlt_fn_type(f, &fr, &fa) && nvlt_type_prefix(c->ret, &cr) && !cr.oom) {
        r = fr.n == cr.n && (!fr.n || !memcmp(fr.p, cr.p, fr.n)) && fa.n == c->argtys.n;
        for (size_t i = 0; r == 1 && i < fa.n; i++) {
            struct nvtr_buf t = { 0 };
            if (!nvlt_type_prefix(c->argtys.v[i], &t) || t.oom) { free(t.p); r = -1; break; }
            if (strlen(fa.v[i]) != t.n || memcmp(fa.v[i], t.p ? t.p : "", t.n)) r = 0;
            free(t.p);
        }
        /* every call argument is parsed before the comparison in the translator: one that fails is its error */
        for (size_t i = 0; r == 0 && i < c->argtys.n; i++) {
            struct nvtr_buf t = { 0 };
            if (!nvlt_type_prefix(c->argtys.v[i], &t)) r = -1;
            free(t.p);
        }
    }
    free(fr.p); free(cr.p); nvlr_free(&fa);
    return r;
}

/* zero_of */
static const char *nvlt_zero(struct nvtr_s rt)
{
    struct nvtr_s t = nvtr_trim(rt);
    if (t.n && t.p[0] == 'i') {
        int digits = 1;
        for (size_t k = 1; k < t.n; k++) if (t.p[k] < '0' || t.p[k] > '9') digits = 0;
        if (digits) return "0";
    }
    if (nvtr_eq(t, "float") || nvtr_eq(t, "double") || nvtr_eq(t, "half") || nvtr_eq(t, "bfloat") || nvtr_eq(t, "fp128") ||
        nvtr_eq(t, "x86_fp80"))
        return "0.0";
    return "zeroinitializer";
}
/* a dispatcher (Dispatcher) */
struct nvlt_disp { char *name; const struct nvlt_fn **entries; size_t n; char *ret; struct nvlr_list argtys; char *key; };
/* dispatcher_definition */
static int nvlt_dispatcher(struct nvtr_buf *o, const struct nvlt_disp *d)
{
    struct nvtr_buf m = { 0 };
    char *g = nvlr_llvm_global(nvlr_cs(d->name), &m);
    free(m.p);
    if (!g) return 0;
    struct nvtr_buf fwd = { 0 };
    for (size_t i = 0; i < d->argtys.n; i++) { if (i) nvtr_puts(&fwd, ", "); nvtr_printf(&fwd, "%s %%arg%zu", d->argtys.v[i], i); }
    nvtr_printf(o, "define internal %s %s(i32 %%metal2vulkan_slot%s", d->ret, g, d->argtys.n ? ", " : "");
    for (size_t i = 0; i < d->argtys.n; i++) { if (i) nvtr_puts(o, ", "); nvtr_printf(o, "%s %%arg%zu", d->argtys.v[i], i); }
    nvtr_puts(o, ") {\nentry:\n  switch i32 %metal2vulkan_slot, label %invalid [");
    for (size_t i = 0; i < d->n; i++) nvtr_printf(o, " i32 %u, label %%case_%u", d->entries[i]->index, d->entries[i]->index);
    nvtr_puts(o, " ]\n\n");
    const int is_void = !strcmp(d->ret, "void");
    int ok = 1;
    for (size_t i = 0; i < d->n && ok; i++) {
        nvtr_printf(o, "case_%u:\n", d->entries[i]->index);
        char *tg = nvlr_llvm_global(nvlr_cs(d->entries[i]->symbol), &m);
        free(m.p); m.p = NULL; m.n = m.cap = 0;
        if (!tg) { ok = 0; break; }
        if (is_void) nvtr_printf(o, "  call void %s(%s)\n  ret void\n\n", tg, fwd.p ? fwd.p : "");
        else nvtr_printf(o, "  %%result_%u = call %s %s(%s)\n  br label %%exit\n\n", d->entries[i]->index, d->ret, tg, fwd.p ? fwd.p : "");
        free(tg);
    }
    nvtr_puts(o, "invalid:\n");
    nvtr_puts(o, is_void ? "  ret void\n" : "  br label %exit\n");
    if (!is_void) {
        nvtr_puts(o, "\nexit:\n  %result = phi ");
        nvtr_puts(o, d->ret);
        nvtr_puts(o, " ");
        for (size_t i = 0; i < d->n; i++) {
            if (i) nvtr_puts(o, ", ");
            nvtr_printf(o, "[ %%result_%u, %%case_%u ]", d->entries[i]->index, d->entries[i]->index);
        }
        nvtr_printf(o, ", [ %s, %%invalid ]", nvlt_zero(nvlr_cs(d->ret)));
        nvtr_printf(o, "\n  ret %s %%result\n", d->ret);
    }
    nvtr_puts(o, "}\n");
    free(fwd.p); free(g);
    return ok && !fwd.oom;
}

/* ---- the null and sentinel comparisons ---- */
/* null_pointer_comparison / opaque_sentinel_comparison: the compared "%value" and whether the test is eq */
static int nvlt_compare(struct nvtr_s instr, const char *against, struct nvtr_s *value, int *eq)
{
    struct nvtr_s ops;
    if (nvtr_starts(instr, "icmp eq ")) { *eq = 1; ops = nvlr_sub(instr, 8); }
    else if (nvtr_starts(instr, "icmp ne ")) { *eq = 0; ops = nvlr_sub(instr, 8); }
    else return 0;
    struct nvlt_parts p = { 0 };
    nvlt_split(ops, ',', &p);
    int ok = 0;
    if (!p.oom && p.n == 2) {
        struct nvtr_s l = nvlt_value(p.v[0]), r = nvlt_value(p.v[1]);
        if (nvtr_eq(r, against) && l.n && l.p[0] == '%') { *value = l; ok = 1; }
        else if (nvtr_eq(l, against) && r.n && r.p[0] == '%') { *value = r; ok = 1; }
    }
    free(p.v);
    return ok;
}
/* fresh_presence_value */
static char *nvlt_presence(const char *module, size_t *counter)
{
    for (;;) {
        struct nvtr_buf v = { 0 };
        nvtr_printf(&v, "%%metal2vulkan.table.present.%zu", *counter);
        (*counter)++;
        if (!v.p) return NULL;
        if (!nvlt_contains_value(nvlr_cs(module), nvlr_cs(v.p))) return v.p;
        free(v.p);
    }
}
/* authored_null_comparison; 0 on its error */
static int nvlt_null_compare(struct nvtr_buf *o, struct nvtr_s result, const struct nvlt_table *t, const char *index, int eq,
                             size_t *counter, const char *module)
{
    uint32_t ix;
    if (nvlt_integer_operand(nvlr_cs(index), &ix)) {
        int populated = 0;
        for (size_t i = 0; i < t->n; i++) if (t->entries[i].index == ix) populated = 1;
        nvtr_put(o, result.p, result.n);
        nvtr_printf(o, " = or i1 false, %s", (populated != eq) ? "true" : "false");
        return 1;
    }
    if (!nvtr_starts(nvtr_trim_start(nvlr_cs(index)), "i32 ")) return 0;
    struct nvtr_s slot = nvlt_value(nvlr_cs(index));
    char *present = NULL;
    int first = 1;
    for (size_t i = 0; i < t->n; i++) {
        char *cmp = nvlt_presence(module, counter);
        if (!cmp) { free(present); return 0; }
        if (!first) nvtr_puts(o, "\n");
        first = 0;
        nvtr_printf(o, "%s = icmp eq i32 %.*s, %u", cmp, (int)slot.n, slot.p, t->entries[i].index);
        if (present) {
            char *comb = nvlt_presence(module, counter);
            if (!comb) { free(cmp); free(present); return 0; }
            nvtr_printf(o, "\n%s = or i1 %s, %s", comb, present, cmp);
            free(present); free(cmp);
            present = comb;
        } else {
            present = cmp;
        }
    }
    if (!first) nvtr_puts(o, "\n");
    nvtr_put(o, result.p, result.n);
    if (eq) nvtr_printf(o, " = xor i1 %s, true", present ? present : "false");
    else nvtr_printf(o, " = or i1 %s, false", present ? present : "false");
    free(present);
    return 1;
}

/* ---- drop_dead_table_lookups ---- */
static char *nvlt_drop_dead(char *module)
{
    static const char *const lookup = "@air.get_function_pointer_visible_function_table(";
    static const char *const casts[5] = { "bitcast ", "addrspacecast ", "freeze ", "ptrtoint ", "inttoptr " };
    if (!strstr(module, lookup)) return module;
    struct nvtr_lines L;
    if (!nvtr_split_lines(module, &L)) { free(module); return NULL; }
    /* (a text with a '\r' is declined before: str::lines and nvtr_split_lines agree on the rest) */
    char *dead = calloc(L.n ? L.n : 1, 1);
    struct nvlt_parts derived = { 0 };
    if (!dead) { free(L.l); free(module); return NULL; }
    for (;;) {
        int dropped = 0;
        size_t start = 0;
        for (size_t i = 0; i <= L.n; i++) {
            /* a function's lines run up to its "}" (a dropped line is none) */
            if (i != L.n && (dead[i] || !nvtr_eq(nvtr_trim_start(L.l[i]), "}"))) continue;
            derived.n = 0;
            for (int pass = 0; pass < 2; pass++)
                for (size_t k = start; k < i; k++) {
                    if (dead[k]) continue;
                    struct nvtr_s r, ins;
                    if (!nvlt_assign(nvtr_trim_start(L.l[k]), &r, &ins)) continue;
                    if (!r.n || r.p[0] != '%') continue;
                    int have = 0;
                    for (size_t d = 0; d < derived.n; d++) if (nvlr_eqs(derived.v[d], r)) have = 1;
                    if (have) continue;
                    int is = 0;
                    if (pass == 0) is = nvtr_has(ins, lookup);
                    else {
                        int cast = 0;
                        for (int c = 0; c < 5; c++) if (nvtr_starts(ins, casts[c])) cast = 1;
                        if (cast) for (size_t d = 0; d < derived.n && !is; d++) if (nvlt_mentions(ins, derived.v[d])) is = 1;
                    }
                    if (is) nvlt_parts_add(&derived, r);
                }
            for (size_t d = 0; d < derived.n; d++) {
                long at = -1;
                for (size_t k = start; k < i && at < 0; k++) {
                    if (dead[k]) continue;
                    struct nvtr_s r, ins;
                    if (nvlt_assign(nvtr_trim_start(L.l[k]), &r, &ins) && nvlr_eqs(r, derived.v[d])) at = (long)k;
                }
                if (at < 0) continue;
                int used = 0;
                for (size_t m = start; m < i && !used; m++) if ((long)m != at && !dead[m] && nvlt_mentions(L.l[m], derived.v[d])) used = 1;
                if (used) continue;
                dead[at] = 1;
                dropped = 1;
            }
            start = i + 1;
        }
        if (!dropped) break;
    }
    struct nvtr_buf out = { 0 };
    for (size_t i = 0; i < L.n; i++) if (!dead[i]) { nvtr_put(&out, L.l[i].p, L.l[i].n); nvtr_puts(&out, "\n"); }
    free(dead); free(derived.v); free(L.l); free(module);
    if (out.oom || derived.oom) { free(out.p); return NULL; }
    return out.p ? out.p : strdup("");
}

/* ---- specialize_visible_function_tables ---- */
struct nvlt_link {
    const struct nvlr_ref *refs; size_t nrefs;
    const struct nvlt_table *tables; size_t ntables;
};
static int nvlt_put_module(const char ***mods, size_t *n, size_t *cap, const char *m)
{
    for (size_t i = 0; i < *n; i++) if ((*mods)[i] == m || !strcmp((*mods)[i], m)) return 1;
    if (*n == *cap) {
        size_t c = *cap ? *cap * 2 : 8;
        const char **q = realloc(*mods, c * sizeof *q);
        if (!q) return 0;
        *mods = q; *cap = c;
    }
    (*mods)[(*n)++] = m;
    return 1;
}
/* seed_function_values; 0 on its error */
static int nvlt_seed(struct nvtr_s g, const struct nvlt_sigs *sigs, const struct nvlt_flow *flow, struct nvlt_vts *tables,
                     struct nvlt_vts *pointers)
{
    const struct nvlt_sig *sg = nvlt_sig_get(sigs, g);
    if (!sg) return 0;
    for (size_t i = 0; i < flow->table_values.n; i++)
        if (strlen(flow->table_values.v[i].fn) == g.n && !memcmp(flow->table_values.v[i].fn, g.p, g.n))
            nvlt_vt_put(tables, nvlr_cs(flow->table_values.v[i].val), flow->table_values.v[i].t, nvlr_cs(""));
    for (size_t o = 0; o < sg->params.n; o++) {
        struct nvlt_fk *e = nvlt_fk_get(&flow->table_params, g, o);
        if (e) nvlt_vt_put(tables, nvlr_cs(sg->params.v[o]), e->t, nvlr_cs(""));
        e = nvlt_fk_get(&flow->pointer_params, g, o);
        if (e) {
            struct nvtr_buf ix = { 0 };
            nvtr_puts(&ix, "i32 ");
            nvlt_slot_param(&ix, o, sg);
            if (ix.oom || !ix.p) { free(ix.p); return 0; }
            nvlt_vt_put(pointers, nvlr_cs(sg->params.v[o]), e->t, nvlr_cs(ix.p));
            free(ix.p);
        }
    }
    return !tables->oom && !pointers->oom;
}
/* append_pointer_slot_parameters; the line (malloc'd), NULL on its error */
static char *nvlt_slot_params(struct nvtr_s line, struct nvtr_s g, const struct nvlt_sigs *sigs, const struct nvlt_flow *flow)
{
    size_t ords[64];
    const size_t n = nvlt_pointer_ordinals(flow, g, ords, 64);
    if (n == SIZE_MAX) return NULL;
    if (!n) return nvlr_dup(line);
    const struct nvlt_sig *sg = nvlt_sig_get(sigs, g);
    if (!sg) return NULL;
    long at = -1;
    for (size_t i = 0; i + g.n <= line.n; i++) if (!memcmp(line.p + i, g.p, g.n)) { at = (long)i; break; }
    if (at < 0) return NULL;
    const long o = nvtr_chr(nvlr_sub(line, (size_t)at + g.n), '(');
    if (o < 0) return NULL;
    const size_t open = (size_t)at + g.n + (size_t)o;
    const long close = nvlt_paren(line, open);
    if (close < 0) return NULL;
    struct nvtr_buf b = { 0 };
    nvtr_put(&b, line.p, (size_t)close);
    if (nvtr_trim(nvtr_mk(line.p + open + 1, (size_t)close - open - 1)).n) nvtr_puts(&b, ", ");
    for (size_t i = 0; i < n; i++) { if (i) nvtr_puts(&b, ", "); nvtr_puts(&b, "i32 "); nvlt_slot_param(&b, ords[i], sg); }
    nvtr_put(&b, line.p + close, line.n - (size_t)close);
    if (b.oom) { free(b.p); return NULL; }
    return b.p;
}
/* append_pointer_slot_call_arguments: 1 rewritten (*out), 0 not a call that needs it, -1 its error */
static int nvlt_slot_args(struct nvtr_s line, const struct nvlt_sigs *sigs, const struct nvlt_flow *flow,
                          const struct nvlt_vts *pointers, char **out)
{
    struct nvtr_s callee; size_t open, close;
    struct nvlt_parts args = { 0 };
    if (!nvlt_named_call(line, &callee, &open, &close, &args)) { free(args.v); return args.oom ? -1 : 0; }
    size_t ords[64];
    const size_t n = nvlt_pointer_ordinals(flow, callee, ords, 64);
    if (n == SIZE_MAX) { free(args.v); return -1; }
    if (!n || !nvlt_sig_get(sigs, callee)) { free(args.v); return 0; }
    struct nvtr_buf add = { 0 };
    for (size_t i = 0; i < n; i++) {
        if (ords[i] >= args.n) { free(args.v); free(add.p); return -1; }
        struct nvlt_vt *e = nvlt_vt_get(pointers, nvlt_value(args.v[ords[i]]));
        if (!e) { free(args.v); free(add.p); return -1; }
        if (i) nvtr_puts(&add, ", ");
        nvtr_puts(&add, e->index);
    }
    /* round 20: each traced pointer argument becomes null - the callee reads its slot parameter instead, and the
     * lookup the pointer came from is then dead (drop_dead_table_lookups), where it stayed live before */
    size_t vat[64], vlen[64];
    for (size_t i = 0; i < n; i++) {
        struct nvtr_s v = nvlt_value(args.v[ords[i]]);
        vat[i] = (size_t)(v.p - line.p); vlen[i] = v.n;
    }
    for (size_t i = 1; i < n; i++) for (size_t j = i; j > 0 && vat[j - 1] > vat[j]; j--) {
        size_t x = vat[j]; vat[j] = vat[j - 1]; vat[j - 1] = x; x = vlen[j]; vlen[j] = vlen[j - 1]; vlen[j - 1] = x; }
    free(args.v);
    struct nvtr_buf b = { 0 };
    size_t from = 0;
    for (size_t i = 0; i < n; i++) {
        if (vat[i] < from) continue;   /* the same argument twice */
        nvtr_put(&b, line.p + from, vat[i] - from); nvtr_puts(&b, "null"); from = vat[i] + vlen[i];
    }
    nvtr_put(&b, line.p + from, close - from);
    if (nvtr_trim(nvtr_mk(line.p + open + 1, close - open - 1)).n) nvtr_puts(&b, ", ");
    if (add.p) nvtr_put(&b, add.p, add.n);
    nvtr_put(&b, line.p + close, line.n - close);
    free(add.p);
    if (b.oom) { free(b.p); return -1; }
    *out = b.p ? b.p : strdup("");
    return 1;
}
static void nvlt_disps_free(struct nvlt_disp *d, size_t n)
{
    for (size_t i = 0; i < n; i++) { free(d[i].name); free(d[i].entries); free(d[i].ret); nvlr_free(&d[i].argtys); free(d[i].key); }
    free(d);
}
/* specialize_visible_function_tables: NVMTL_LINK_TABLES_OK with *out, or NVMTL_LINK_TABLES_DECLINE */
static int nvlt_specialize_tables(const char *ll, const char *entry, const struct nvlt_link *K, char **out)
{
    *out = NULL;
    if (!K->ntables) { *out = strdup(ll); return *out ? NVMTL_LINK_TABLES_OK : NVMTL_LINK_TABLES_DECLINE; }
    struct nvlt_sigs sigs = { 0 };
    struct nvlt_flow flow = { 0 };
    struct nvlt_vts tables = { 0 }, pointers = { 0 }, sentinels = { 0 };
    struct nvtr_buf o = { 0 };
    const char **mods = NULL; size_t nmods = 0, capmods = 0;
    struct nvlt_disp *disps = NULL; size_t ndisps = 0;
    size_t presence = 0;
    char *cur = NULL;
    struct nvlt_parts args = { 0 };
    int ok = nvlt_table_flow(ll, entry, K->tables, K->ntables, &sigs, &flow);
    struct nvlr_it it = nvlr_lines(ll, strlen(ll));
    struct nvtr_s ln;
    while (ok && nvlr_next(&it, &ln)) {

        struct nvtr_s line = ln, t = nvtr_trim_start(line), g;
        if (nvlt_definition_global(t, &g)) {
            const int closes = nvlr_ends(t, "}");
            free(cur); cur = nvlr_dup(g);
            nvlt_vts_clear(&tables); nvlt_vts_clear(&pointers); nvlt_vts_clear(&sentinels);
            if (!cur || !nvlt_seed(g, &sigs, &flow, &tables, &pointers)) { ok = 0; break; }
            char *l2 = nvlt_slot_params(line, g, &sigs, &flow);
            if (!l2) { ok = 0; break; }
            nvtr_puts(&o, l2); nvtr_puts(&o, "\n");
            free(l2);
            if (closes) { free(cur); cur = NULL; }
            continue;
        }
        if (nvtr_eq(t, "}")) {
            nvtr_put(&o, line.p, line.n); nvtr_puts(&o, "\n");
            free(cur); cur = NULL;
            nvlt_vts_clear(&tables); nvlt_vts_clear(&pointers); nvlt_vts_clear(&sentinels);
            continue;
        }
        if (!cur) { nvtr_put(&o, line.p, line.n); nvtr_puts(&o, "\n"); continue; }
        {
            char *rw = NULL;
            const int r = nvlt_slot_args(line, &sigs, &flow, &pointers, &rw);
            if (r < 0) { ok = 0; break; }
            if (r > 0) { nvtr_puts(&o, rw); nvtr_puts(&o, "\n"); free(rw); continue; }
        }
        struct nvtr_buf repl = { 0 };
        int have_repl = 0;
        struct nvtr_s result, instr;
        if (nvlt_assign(t, &result, &instr)) {
            if (nvtr_has(instr, "@air.get_function_pointer_visible_function_table(")) {
                if (!nvlt_call_arguments(instr, &args) || args.n < 2) { ok = 0; break; }
                struct nvlt_vt *e = nvlt_vt_get(&tables, nvlt_value(args.v[0]));
                if (e) nvlt_vt_put(&pointers, result, e->t, args.v[1]);
            } else if (nvtr_has(instr, "@air.get_size_visible_function_table(")) {
                if (!nvlt_call_arguments(instr, &args)) { ok = 0; break; }
                struct nvlt_vt *e = args.n ? nvlt_vt_get(&tables, nvlt_value(args.v[0])) : NULL;
                if (e) { nvtr_put(&repl, result.p, result.n); nvtr_printf(&repl, " = add i32 0, %u", e->t->size); have_repl = 1; }
            } else if (nvtr_has(instr, "@air.is_null_visible_function_table(")) {
                if (!nvlt_call_arguments(instr, &args)) { ok = 0; break; }
                if (args.n && nvlt_vt_get(&tables, nvlt_value(args.v[0]))) { nvtr_put(&repl, result.p, result.n); nvtr_puts(&repl, " = or i1 false, false"); have_repl = 1; }
            } else {
                struct nvtr_s v; int eq;
                if (nvlt_compare(instr, "null", &v, &eq)) {
                    struct nvlt_vt *e = nvlt_vt_get(&pointers, v);
                    if (e) {
                        if (!nvlt_null_compare(&repl, result, e->t, e->index, eq, &presence, ll)) { free(repl.p); ok = 0; break; }
                        have_repl = 1;
                    }
                } else if (nvtr_starts(instr, "ptrtoint ")) {
                    struct nvtr_s src;
                    struct nvlt_vt *e = nvlt_cast_source(instr, &src) ? nvlt_vt_get(&pointers, src) : NULL;
                    if (e) nvlt_vt_put(&sentinels, result, e->t, nvlr_cs(e->index));
                } else if (nvtr_starts(instr, "trunc ")) {
                    struct nvtr_s src;
                    struct nvlt_vt *e = nvlt_cast_source(instr, &src) ? nvlt_vt_get(&sentinels, src) : NULL;
                    if (e) { const struct nvlt_table *tt = e->t; char *ix = strdup(e->index); if (!ix) { ok = 0; break; }
                             nvlt_vt_put(&sentinels, result, tt, nvlr_cs(ix)); free(ix); }
                } else if (nvlt_compare(instr, "1", &v, &eq)) {
                    if (nvlt_vt_get(&sentinels, v)) { nvtr_put(&repl, result.p, result.n); nvtr_printf(&repl, " = or i1 false, %s", eq ? "false" : "true"); have_repl = 1; }
                } else if (nvtr_starts(instr, "bitcast ") || nvtr_starts(instr, "addrspacecast ")) {
                    struct nvtr_s src;
                    struct nvlt_vt *e = nvlt_cast_source(instr, &src) ? nvlt_vt_get(&pointers, src) : NULL;
                    if (e) { const struct nvlt_table *tt = e->t; char *ix = strdup(e->index); if (!ix) { ok = 0; break; }
                             nvlt_vt_put(&pointers, result, tt, nvlr_cs(ix)); free(ix); }
                }
            }
        }
        if (have_repl) {
            nvtr_put(&o, line.p, line.n - t.n);
            if (repl.p) nvtr_put(&o, repl.p, repl.n);
            nvtr_puts(&o, "\n");
            free(repl.p);
            continue;
        }
        free(repl.p);
        size_t cs, ce; struct nvtr_s callee;
        struct nvlt_vt *ptr = nvlt_indirect_callee(t, &cs, &ce, &callee) ? nvlt_vt_get(&pointers, callee) : NULL;
        if (!ptr) { nvtr_put(&o, line.p, line.n); nvtr_puts(&o, "\n"); continue; }
        const struct nvlt_table *tb = ptr->t;
        char *index = strdup(ptr->index);
        struct nvlt_call call = { 0 };
        if (!index || !nvlt_call_shape(t, cs, ce, &call)) { free(index); free(call.argtys.v); ok = 0; break; }
        char *global = NULL;
        int prepend = 0;
        uint32_t ix;
        struct nvtr_buf m = { 0 };
        if (nvlt_integer_operand(nvlr_cs(index), &ix)) {
            const struct nvlt_fn *f = NULL;
            for (size_t k = 0; k < tb->n && !f; k++) if (tb->entries[k].index == ix) f = &tb->entries[k];
            if (!f || nvlt_matches(f, &call) != 1 || !nvlt_put_module(&mods, &nmods, &capmods, f->module)) ok = 0;
            else global = nvlr_llvm_global(nvlr_cs(f->symbol), &m);
        } else if (!nvtr_starts(nvtr_trim_start(nvlr_cs(index)), "i32 ")) {
            ok = 0;
        } else {
            struct nvtr_buf key = { 0 };
            nvlt_tag(&key, tb); nvtr_puts(&key, "|"); nvtr_put(&key, call.ret.p, call.ret.n); nvtr_puts(&key, "|");
            for (size_t k = 0; k < call.argtys.n; k++) { if (k) nvtr_puts(&key, ","); nvtr_put(&key, call.argtys.v[k].p, call.argtys.v[k].n); }
            const char *name = NULL;
            for (size_t k = 0; k < ndisps && key.p; k++) if (!strcmp(disps[k].key, key.p)) name = disps[k].name;
            if (!key.p || key.oom) ok = 0;
            else if (!name) {
                struct nvtr_buf nb = { 0 };
                nvtr_puts(&nb, "metal2vulkan.linked.table."); nvlt_tag(&nb, tb); nvtr_printf(&nb, ".dispatch.%zu", ndisps);
                struct nvlt_disp d = { 0 };
                d.name = nb.p; d.key = key.p; key.p = NULL;
                d.entries = calloc(tb->n ? tb->n : 1, sizeof *d.entries);
                d.ret = nvlr_dup(call.ret);
                for (size_t k = 0; k < call.argtys.n; k++) nvlr_add_s(&d.argtys, call.argtys.v[k]);
                ok = d.name && d.key && d.entries && d.ret && !d.argtys.oom;
                for (size_t k = 0; ok && k < tb->n; k++) {
                    const int r = nvlt_matches(&tb->entries[k], &call);
                    if (r < 0) ok = 0; else if (r) d.entries[d.n++] = &tb->entries[k];
                }
                if (ok && !d.n) ok = 0;
                struct nvlt_disp *q = ok ? realloc(disps, (ndisps + 1) * sizeof *q) : NULL;
                if (!q) { ok = 0; free(d.name); free(d.key); free(d.entries); free(d.ret); nvlr_free(&d.argtys); }
                else {
                    disps = q; disps[ndisps++] = d; name = d.name;
                    for (size_t k = 0; ok && k < d.n; k++) if (!nvlt_put_module(&mods, &nmods, &capmods, d.entries[k]->module)) ok = 0;
                }
            }
            free(key.p);
            if (ok) { global = nvlr_llvm_global(nvlr_cs(name), &m); prepend = 1; }
        }
        free(m.p);
        free(call.argtys.v);
        if (!ok || !global) { free(index); free(global); ok = 0; break; }
        const size_t lead = line.n - t.n;
        nvtr_put(&o, line.p, lead + cs);
        nvtr_puts(&o, global);
        nvtr_put(&o, t.p + ce, 1);
        if (prepend) { nvtr_puts(&o, index); if (!(ce + 1 < t.n && t.p[ce + 1] == ')')) nvtr_puts(&o, ", "); }
        nvtr_put(&o, t.p + ce + 1, t.n - ce - 1);
        nvtr_puts(&o, "\n");
        free(index); free(global);

    }
    char *text = NULL;
    for (size_t i = 0; ok && i < ndisps; i++) { nvtr_puts(&o, "\n"); if (!nvlt_dispatcher(&o, &disps[i])) ok = 0; }
    if (ok && !o.oom) text = o.p ? o.p : strdup("");
    else free(o.p);
    for (size_t i = 0; ok && text && i < nmods; i++) {
        /* "\n", then the module with its references linked (and its inliner), appended with the dedupe */
        size_t L = strlen(text);
        char *t2 = realloc(text, L + 2);
        if (!t2) { ok = 0; break; }
        text = t2; text[L] = '\n'; text[L + 1] = 0;
        char *resolved = NULL;
        struct nvtr_buf msg = { 0 };
        if (nvlr_refs_core(mods[i], K->refs, K->nrefs, 1, &resolved, &msg) != NVMTL_LINK_REFS_OK) { free(msg.p); ok = 0; break; }
        free(msg.p);
        text = nvlr_append(text, resolved, 1);
        free(resolved);
        if (!text) ok = 0;
    }
    if (ok && text) text = nvlt_drop_dead(text);
    else { free(text); text = NULL; }
    if (args.oom || tables.oom || pointers.oom || sentinels.oom) { free(text); text = NULL; }
    free(cur); free(args.v); free(mods);
    nvlt_disps_free(disps, ndisps);
    nvlt_vts_free(&tables); nvlt_vts_free(&pointers); nvlt_vts_free(&sentinels);
    nvlt_flow_free(&flow); nvlt_sigs_free(&sigs);
    if (!text) return NVMTL_LINK_TABLES_DECLINE;
    *out = text;
    return NVMTL_LINK_TABLES_OK;
}

/* ---- rewrite_runtime_table_lookups ---- */
/* trace_visible_function_table_parameters: (function, value) pairs that are a table; 0 on its error */
static int nvlt_trace(const char *ll, const char *entry, const uint32_t *probe, size_t np, struct nvlt_fvs *traced)
{
    struct nvlt_table *t = calloc(np ? np : 1, sizeof *t);
    if (!t) return 0;
    for (size_t i = 0; i < np; i++) { t[i].param = probe[i]; t[i].size = 1; }
    struct nvlt_sigs sigs = { 0 };
    struct nvlt_flow flow = { 0 };
    int ok = nvlt_table_flow(ll, entry, t, np, &sigs, &flow);
    for (size_t i = 0; ok && i < flow.table_values.n; i++)
        nvlt_fv_put(traced, nvlr_cs(flow.table_values.v[i].fn), nvlr_cs(flow.table_values.v[i].val), NULL);
    for (size_t i = 0; ok && i < flow.table_params.n; i++) {
        const struct nvlt_sig *sg = nvlt_sig_get(&sigs, nvlr_cs(flow.table_params.v[i].fn));
        if (!sg || flow.table_params.v[i].ord >= sg->params.n) { ok = 0; break; }
        nvlt_fv_put(traced, nvlr_cs(flow.table_params.v[i].fn), nvlr_cs(sg->params.v[flow.table_params.v[i].ord]), NULL);
    }
    nvlt_flow_free(&flow); nvlt_sigs_free(&sigs); free(t);
    return ok && !traced->oom;
}
static int nvlt_traced(const struct nvlt_fvs *m, struct nvtr_s fn, struct nvtr_s val)
{
    for (size_t i = 0; i < m->n; i++)
        if (strlen(m->v[i].fn) == fn.n && !memcmp(m->v[i].fn, fn.p, fn.n) && strlen(m->v[i].val) == val.n && !memcmp(m->v[i].val, val.p, val.n))
            return 1;
    return 0;
}
/* the text after the first "!{i32 " up to its ',', as a u32 */
static int nvlt_md_index(struct nvtr_s l, uint32_t *idx)
{
    const long at = nvtr_find(l, "!{i32 ");
    if (at < 0) return 0;
    struct nvtr_s r = nvlr_sub(l, (size_t)at + 6);
    const long nx = nvtr_find(r, "!{i32 ");
    if (nx >= 0) r.n = (size_t)nx;
    return nvlt_u32(nvtr_trim(nvtr_first(r, ',')), idx);
}
static int nvlt_has_u32(const uint32_t *v, size_t n, uint32_t x) { for (size_t i = 0; i < n; i++) if (v[i] == x) return 1; return 0; }
/* *out (malloc'd), or 0 on its error */
static int nvlt_rewrite_lookups(const char *ll, const char *entry, const uint32_t *idx, size_t nidx, int from_body, char **out)
{
    *out = NULL;
    if (!nidx && !from_body) { *out = strdup(ll); return *out != NULL; }
    uint32_t probe[65];
    if (nidx > 64) return 0;
    memcpy(probe, idx, nidx * sizeof *idx);
    size_t np = nidx;
    if (from_body) probe[np++] = NVLT_FROM_BODY;
    struct nvlt_fvs traced = { 0 };
    if (!nvlt_trace(ll, entry, probe, np, &traced)) { for (size_t i = 0; i < traced.n; i++) { free(traced.v[i].fn); free(traced.v[i].val); } free(traced.v); return 0; }
    static const char *const lookup = "@air.get_function_pointer_visible_function_table(";
    struct nvtr_buf o = { 0 };
    struct nvtr_s cur = { 0 };
    int in = 0, ok = 1;
    size_t counter = 0, rewrote = 0;
    struct nvlt_parts args = { 0 };
    struct nvlr_it it = nvlr_lines(ll, strlen(ll));
    struct nvtr_s line;
    while (ok && nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line), g, result, instr;
        if (nvlt_definition_global(t, &g)) { cur = g; in = 1; }
        else if (nvtr_eq(t, "}")) in = 0;
        if (in && nvlt_assign(t, &result, &instr) && nvtr_has(instr, lookup)) {
            if (!nvlt_call_arguments(instr, &args) || args.n < 2) { ok = 0; break; }
            struct nvtr_s targ = nvtr_trim(args.v[0]), tv = nvlt_value(targ);
            if (nvlt_traced(&traced, cur, tv)) {
                struct nvtr_s ty = nvtr_trim(nvtr_mk(targ.p, targ.n - tv.n));
                if (!nvtr_starts(ty, "ptr")) { ok = 0; break; }
                /* the GEP's base: the pointer type ("ptr addrspace(N)" or "ptr") and the value alone */
                struct nvtr_s pty = nvlr_cs("ptr");
                if (nvtr_starts(ty, "ptr addrspace(")) {
                    const long c = nvtr_chr(nvlr_sub(ty, 14), ')');
                    if (c >= 0) pty = nvtr_mk(ty.p, 14 + (size_t)c + 1);
                }
                struct nvtr_s slot = nvtr_trim(args.v[1]);
                const size_t k = counter++;
                const int ind = (int)(line.n - t.n);
                nvtr_printf(&o, "%.*s%%m2v.vft.p%zu = getelementptr inbounds i64, %.*s %.*s, %.*s\n", ind, line.p, k, (int)pty.n, pty.p,
                            (int)tv.n, tv.p, (int)slot.n, slot.p);
                nvtr_printf(&o, "%.*s%%m2v.vft.id%zu = load i64, ptr addrspace(1) %%m2v.vft.p%zu, align 8\n", ind, line.p, k, k);
                nvtr_printf(&o, "%.*s%%m2v.vft.s%zu = trunc i64 %%m2v.vft.id%zu to i32\n", ind, line.p, k, k);
                const long at = nvtr_find(instr, lookup);
                nvtr_printf(&o, "%.*s%.*s = %.*s@air.get_function_pointer_visible_function_table(%.*s, i32 %%m2v.vft.s%zu)\n", ind, line.p,
                            (int)result.n, result.p, (int)at, instr.p, (int)targ.n, targ.p, k);
                rewrote++;
                continue;
            }
        }
        nvtr_put(&o, line.p, line.n); nvtr_puts(&o, "\n");
    }
    for (size_t i = 0; i < traced.n; i++) { free(traced.v[i].fn); free(traced.v[i].val); }
    free(traced.v); free(args.v);
    if (!ok || !rewrote || o.oom) { free(o.p); return 0; }
    /* the tables' metadata: a buffer of ulong in device memory */
    struct nvtr_buf r = { 0 };
    it = nvlr_lines(o.p, o.n);
    static const char *const tn = "!\"air.arg_type_name\", !\"visible_function_table\"";
    while (ok && nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        uint32_t ix;
        if (nvtr_starts(t, "!") && nvtr_has(line, "!\"air.visible_function_table\"") && nvlt_md_index(line, &ix) && nvlt_has_u32(idx, nidx, ix)) {
            const long a = nvtr_find(line, "!\"air.visible_function_table\"");
            struct nvtr_buf l1 = { 0 };
            nvtr_put(&l1, line.p, (size_t)a); nvtr_puts(&l1, "!\"air.buffer\"");
            nvtr_put(&l1, line.p + a + strlen("!\"air.visible_function_table\""), line.n - (size_t)a - strlen("!\"air.visible_function_table\""));
            struct nvtr_s s1 = nvtr_mk(l1.p, l1.n);
            const long b = l1.p ? nvtr_find(s1, tn) : -1;
            if (b < 0) { free(l1.p); ok = 0; break; }
            nvtr_put(&r, s1.p, (size_t)b);
            nvtr_puts(&r, "!\"air.address_space\", i32 1, !\"air.arg_type_size\", i32 8, !\"air.arg_type_align_size\", i32 8, !\"air.arg_type_name\", !\"ulong\"");
            nvtr_put(&r, s1.p + b + strlen(tn), s1.n - (size_t)b - strlen(tn));
            nvtr_puts(&r, "\n");
            free(l1.p);
            continue;
        }
        nvtr_put(&r, line.p, line.n); nvtr_puts(&r, "\n");
    }
    free(o.p);
    if (!ok || r.oom) { free(r.p); return 0; }
    *out = r.p ? r.p : strdup("");
    return *out != NULL;
}

/* ---- validate_linkage (any error is the translator's: declined) ---- */
static int nvlt_validate(const struct nvlt_link *K)
{
    for (size_t i = 0; i < K->nrefs; i++) {
        if (!nvlr_module_defines(K->refs[i].module, nvlr_cs(K->refs[i].symbol))) return 0;
        for (size_t j = 0; j < i; j++) if (!strcmp(K->refs[j].symbol, K->refs[i].symbol)) return 0;
    }
    for (size_t t = 0; t < K->ntables; t++) {
        const struct nvlt_table *tb = &K->tables[t];
        for (size_t u = 0; u < t; u++) if (K->tables[u].param == tb->param) return 0;
        if (!tb->size) return 0;
        for (size_t e = 0; e < tb->n; e++) {
            const struct nvlt_fn *f = &tb->entries[e];
            if (f->index >= tb->size || (e && tb->entries[e - 1].index >= f->index)) return 0;
            if (!nvlr_module_defines(f->module, nvlr_cs(f->symbol))) return 0;
            for (size_t i = 0; i < K->nrefs; i++) if (!strcmp(K->refs[i].symbol, f->symbol) && strcmp(K->refs[i].module, f->module)) return 0;
            for (size_t u = 0; u <= t; u++)
                for (size_t e2 = 0; e2 < (u == t ? e : K->tables[u].n); e2++)
                    if (!strcmp(K->tables[u].entries[e2].symbol, f->symbol) && strcmp(K->tables[u].entries[e2].module, f->module)) return 0;
        }
    }
    return 1;
}

/* ---- meta::entry_name and the table arguments ---- */
/* collect_nodes' last "!id = !{body}" (or distinct) */
static int nvlt_node(const char *ll, uint32_t id, struct nvtr_s *body)
{
    int have = 0;
    struct nvlr_it it = nvlr_lines(ll, strlen(ll));
    struct nvtr_s line;
    while (nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim(line);
        if (!nvtr_starts(t, "!")) continue;
        struct nvtr_s rest = nvlr_sub(t, 1);
        long eq = nvtr_find(rest, " = !{");
        size_t pl = 5;
        if (eq < 0) { eq = nvtr_find(rest, " = distinct !{"); pl = 14; }
        uint64_t v;
        if (eq < 0 || !nvlr_u64(nvtr_mk(rest.p, (size_t)eq), &v) || v != id) continue;
        *body = nvlr_sub(rest, (size_t)eq + pl);
        if (body->n && body->p[body->n - 1] == '}') body->n--;
        have = 1;
    }
    return have;
}
/* stage_root: the first "!air.<stage> = !{!N", and how many functions the root names (more than one: declined) */
static int nvlt_stage_root(const char *ll, const char *stage, uint32_t *root, size_t *count)
{
    char needle[64];
    snprintf(needle, sizeof needle, "!air.%s = !{!", stage);
    struct nvlr_it it = nvlr_lines(ll, strlen(ll));
    struct nvtr_s line;
    while (nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim(line);
        if (!nvtr_starts(t, needle)) continue;
        struct nvtr_s rest = nvlr_sub(t, strlen(needle));
        size_t d = 0;
        while (d < rest.n && rest.p[d] >= '0' && rest.p[d] <= '9') d++;
        uint64_t v;
        if (!nvlr_u64(nvtr_mk(rest.p, d), &v) || v > UINT32_MAX) return 0;
        *root = (uint32_t)v;
        *count = 1;
        for (size_t k = 0; k < t.n; k++) if (t.p[k] == ',') (*count)++;
        return 1;
    }
    return 0;
}
/* meta::entry_name (an unquoted ASCII name; a quoted one is declined) */
static char *nvlt_entry_name(const char *ll, const char *stage)
{
    uint32_t root; size_t count;
    struct nvtr_s body;
    if (!nvlt_stage_root(ll, stage, &root, &count) || !nvlt_node(ll, root, &body)) return NULL;
    const long at = nvtr_chr(body, '@');
    if (at < 0) return NULL;
    struct nvtr_s after = nvlr_sub(body, (size_t)at + 1);
    size_t n = 0;
    while (n < after.n && (nvlr_alnum((unsigned char)after.p[n]) || after.p[n] == '_' || after.p[n] == '.' || after.p[n] == '$')) n++;
    if (!n) return NULL;
    return nvlr_dup(nvtr_mk(after.p, n));
}
/* the refs of a node body ("!N" parts between commas) */
static size_t nvlt_refs(struct nvtr_s body, uint32_t *out, size_t cap)
{
    size_t n = 0, start = 0;
    for (size_t i = 0; i <= body.n; i++) {
        if (i < body.n && body.p[i] != ',') continue;
        struct nvtr_s part = nvtr_trim(nvtr_mk(body.p + start, i - start));
        uint32_t v;
        if (part.n > 1 && part.p[0] == '!' && nvlt_u32(nvlr_sub(part, 1), &v) && n < cap) out[n++] = v;
        start = i + 1;
    }
    return n;
}
/* the indices of the kernel's visible-function-table arguments (parse_air_kernel_meta's roles); 0 to decline */
static int nvlt_kernel_tables(const char *ll, uint32_t *idx, size_t *n)
{
    *n = 0;
    if (strstr(ll, "implicit_imageblock")) return 0;
    uint32_t root; size_t count;
    struct nvtr_s rootc, argl;
    if (!nvlt_stage_root(ll, "kernel", &root, &count) || count != 1 || !nvlt_node(ll, root, &rootc)) return 0;
    uint32_t refs[8];
    if (nvlt_refs(rootc, refs, 8) < 2 || !nvlt_node(ll, refs[1], &argl)) return 0;
    uint32_t args[256];
    const size_t na = nvlt_refs(argl, args, 256);
    if (na >= 256) return 0;
    for (size_t i = 0; i < na; i++) {
        struct nvtr_s node;
        if (!nvlt_node(ll, args[i], &node)) continue;
        const int vft = nvtr_has(node, "!\"air.visible_function_table\"");
        const long q = nvtr_find(node, "!\"air.");
        if (q < 0) continue;
        struct nvtr_s role = nvlr_sub(node, (size_t)q + 6);
        role = nvtr_first(role, '"');
        if (vft && !nvtr_eq(role, "visible_function_table")) return 0;   /* under a function constant, or another role first */
        if (!nvtr_eq(role, "visible_function_table")) continue;
        /* first_i32: the first "i32" word followed by a number (its commas trimmed at the end) */
        int have = 0; uint32_t v = 0;
        struct nvtr_s w[2] = { { 0 } };
        size_t nw = 0, at = 0;
        while (!have && at < node.n) {
            while (at < node.n && nvtr_ws(node.p[at])) at++;
            if (at >= node.n) break;
            size_t e = at;
            while (e < node.n && !nvtr_ws(node.p[e])) e++;
            w[0] = w[1]; w[1] = nvtr_mk(node.p + at, e - at); nw++;
            if (nw >= 2 && nvtr_eq(w[0], "i32")) {
                struct nvtr_s nx = w[1];
                while (nx.n && nx.p[nx.n - 1] == ',') nx.n--;
                if (nvlt_u32(nx, &v)) have = 1;
            }
            at = e;
        }
        if (!have) continue;
        if (*n >= 64) return 0;
        idx[(*n)++] = v;
    }
    return 1;
}
/* a render stage's: the "!{i32 N," of every metadata line naming air.visible_function_table, sorted and unique */
static int nvlt_stage_tables(const char *ll, uint32_t *idx, size_t *n)
{
    *n = 0;
    struct nvlr_it it = nvlr_lines(ll, strlen(ll));
    struct nvtr_s line;
    while (nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        uint32_t v;
        if (!nvtr_starts(t, "!") || !nvtr_has(t, "!\"air.visible_function_table\"") || !nvlt_md_index(t, &v)) continue;
        if (nvlt_has_u32(idx, *n, v)) continue;
        if (*n >= 64) return 0;
        idx[(*n)++] = v;
    }
    for (size_t i = 1; i < *n; i++) for (size_t j = i; j > 0 && idx[j - 1] > idx[j]; j--) { uint32_t x = idx[j]; idx[j] = idx[j - 1]; idx[j - 1] = x; }
    return 1;
}

/* the text has a byte past ASCII or a '\r' (declined) */
static int nvlt_plain(const char *s) { for (; *s; s++) if ((unsigned char)*s >= 0x80 || *s == '\r') return 0; return 1; }
/* a call of the lookup intrinsic is left */
static int nvlt_lookup_live(const char *text)
{
    struct nvlr_it it = nvlr_lines(text, strlen(text));
    struct nvtr_s line;
    while (nvlr_next(&it, &line))
        if (nvtr_has(line, "@air.get_function_pointer_visible_function_table(") && nvtr_has(line, "call ")) return 1;
    return 0;
}
/* specialize_linked_module (tables, then references, then the opaque intersection tables: none here) */
static int nvlt_linked_module(const char *ll, const char *stage, const struct nvlt_link *K, char **out)
{
    *out = NULL;
    char *entry = nvlt_entry_name(ll, stage);
    if (!entry) return NVMTL_LINK_TABLES_DECLINE;
    char *tabled = NULL;
    int rc = nvlt_specialize_tables(ll, entry, K, &tabled);
    free(entry);
    if (rc != NVMTL_LINK_TABLES_OK) return NVMTL_LINK_TABLES_DECLINE;
    struct nvtr_buf msg = { 0 };
    rc = nvlr_refs_core(tabled, K->refs, K->nrefs, 1, out, &msg);
    free(msg.p); free(tabled);
    return rc == NVMTL_LINK_REFS_OK ? NVMTL_LINK_TABLES_OK : NVMTL_LINK_TABLES_DECLINE;
}

/* ift_runtime.rs split_top: at ',' outside ( { < [, the depth signed; parts trimmed; an empty last part dropped */
static void nvlt_split_signed(struct nvtr_s t, struct nvlt_parts *out)
{
    out->n = 0;
    long depth = 0;
    size_t start = 0;
    for (size_t i = 0; i < t.n; i++) {
        const char c = t.p[i];
        if (c == '(' || c == '{' || c == '<' || c == '[') depth++;
        else if (c == ')' || c == '}' || c == '>' || c == ']') depth--;
        if (c == ',' && depth == 0) { nvlt_parts_add(out, nvtr_trim(nvtr_mk(t.p + start, i - start))); start = i + 1; }
    }
    struct nvtr_s last = nvtr_trim(nvtr_mk(t.p + start, t.n - start));
    if (last.n) nvlt_parts_add(out, last);
}
/* meta/intersections.rs AirIntersectionFamily::parse on "air.intersect.<tags>": its argument_count and
 * intersection_table_argument_index; 0 where the parse is an error */
static int nvlt_isect_family(struct nvtr_s tags, size_t *count, size_t *table)
{
    if (!tags.n) return 0;
    int ifb = 0, inst = 0, tri = 0, curve = 0, world = 0, user = 0, pm = 0, im = 0, ext = 0;
    for (size_t at = 0;;) {
        size_t e = at;
        while (e < tags.n && tags.p[e] != '.') e++;
        struct nvtr_s tok = nvtr_mk(tags.p + at, e - at);
        if (nvtr_eq(tok, "intersection_function_buffer") && !ifb) ifb = 1;
        else if (nvtr_eq(tok, "instancing") && !inst) inst = 1;
        else if (nvtr_eq(tok, "multi_level_instancing") && !inst) inst = 2;
        else if (nvtr_eq(tok, "triangle_data") && !tri) tri = 1;
        else if (nvtr_eq(tok, "curve_data") && !curve) curve = 1;
        else if (nvtr_eq(tok, "world_space_data") && !world) world = 1;
        else if (nvtr_eq(tok, "user_data") && !user) user = 1;
        else if (nvtr_eq(tok, "primitive_motion") && !pm) pm = 1;
        else if (nvtr_eq(tok, "instance_motion") && !im) im = 1;
        else if (nvtr_eq(tok, "extended_limits") && !ext) ext = 1;
        else return 0;
        if (e >= tags.n) break;
        at = e + 1;
    }
    if ((user && !ifb) || (im && !inst) || (world && !inst)) return 0;
    *count = 18 + (inst == 1 ? 2 : inst == 2 ? 5 : 0) + (size_t)ifb * 4 + (size_t)(pm || im) + (size_t)user;
    *table = 5 + (size_t)(inst != 0) + (size_t)(pm || im);
    return 1;
}
/* rewrite_runtime_intersection_tables over the entry [def, end): 1 when every intersection in it passes the null
 * intersection function table (the call is left as it is, and with none rewritten the text comes back unchanged); 0
 * for any other intersection (a real table, motion or curve tags, a family that does not parse, an operand count that
 * is not the family's), which the translator then links or refuses with its own message. MetalAbyss rayOracle (an
 * intersector<triangle_data> on a primitive acceleration structure, no table) reached the translator only because its
 * null table reads as a table to nvmtl_air_reads_function_table. */
static int nvlt_null_table_intersects(const char *def, const char *end)
{
    struct nvlt_parts args = { 0 };
    int ok = 1;
    for (const char *p = def; p < end && ok;) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const size_t n = nl ? (size_t)(nl - p) : (size_t)(end - p);
        struct nvtr_s l = nvtr_mk(p, n);
        p = nl ? nl + 1 : end;
        if (l.p == def) continue;
        const long call_at = nvtr_find(l, "@air.intersect.");
        if (call_at < 0 || !nvtr_has(l, "call ")) continue;
        struct nvtr_s after = nvlr_sub(l, (size_t)call_at);
        const long open = nvtr_chr(after, '(');
        if (open < 0) { ok = 0; break; }
        const size_t name_end = (size_t)call_at + (size_t)open;
        struct nvtr_s tags = nvtr_mk(l.p + call_at + strlen("@air.intersect."), name_end - (size_t)call_at - strlen("@air.intersect."));
        if (nvtr_has(tags, "motion") || nvtr_has(tags, "curve")) { ok = 0; break; }
        const long close = nvlr_rfind(l, ")");
        if (close < 0 || (size_t)close < name_end + 1) { ok = 0; break; }
        nvlt_split_signed(nvtr_mk(l.p + name_end + 1, (size_t)close - name_end - 1), &args);
        size_t want, table;
        if (args.oom || !nvlt_isect_family(tags, &want, &table) || args.n != want) { ok = 0; break; }
        struct nvtr_s v = nvlt_value(args.v[table]);
        if (nvtr_eq(v, "null")) continue;
        /* defining_line: the entry's first line that starts (after its indent) with "<value> = " */
        int is_null = 0;
        if (v.n) {
            for (const char *q = def; q < end;) {
                const char *qn = memchr(q, '\n', (size_t)(end - q));
                const size_t qlen = qn ? (size_t)(qn - q) : (size_t)(end - q);
                struct nvtr_s d = nvtr_trim_start(nvtr_mk(q, qlen));
                q = qn ? qn + 1 : end;
                if (d.n >= v.n + 3 && !memcmp(d.p, v.p, v.n) && !memcmp(d.p + v.n, " = ", 3)) {
                    is_null = nvtr_has(d, "@air.get_null_intersection_function_table");
                    break;
                }
            }
        }
        if (!is_null) ok = 0;
    }
    free(args.v);
    return ok;
}

/* specialize_runtime_table_module: the linked text (*out, malloc'd), or NVMTL_LINK_TABLES_DECLINE (the translator links
 * it, and gives its own error where it has one) */
static int nvmtl_link_tables_text(const char *ll, const char *stage, const char *const *rsyms, const char *const *rmods, size_t nref,
                                  const char *const *csyms, const char *const *cmods, size_t ncand, char **out)
{
    *out = NULL;
    if (!nvlt_plain(ll)) return NVMTL_LINK_TABLES_DECLINE;
    for (size_t i = 0; i < nref; i++) if (!nvlt_plain(rmods[i]) || !nvlt_plain(rsyms[i])) return NVMTL_LINK_TABLES_DECLINE;
    for (size_t i = 0; i < ncand; i++) if (!nvlt_plain(cmods[i]) || !nvlt_plain(csyms[i])) return NVMTL_LINK_TABLES_DECLINE;
    if (strcmp(stage, "kernel") && strcmp(stage, "vertex") && strcmp(stage, "fragment")) return NVMTL_LINK_TABLES_DECLINE;
    char *entry = nvlt_entry_name(ll, stage);
    if (!entry) return NVMTL_LINK_TABLES_DECLINE;
    uint32_t idx[64]; size_t nidx = 0;
    int ok = !strcmp(stage, "kernel") ? nvlt_kernel_tables(ll, idx, &nidx) : nvlt_stage_tables(ll, idx, &nidx);
    const int from_body = ok && !nidx && strstr(ll, "@air.get_function_pointer_visible_function_table(") != NULL;
    char *rewritten = NULL;
    if (ok) ok = nvlt_rewrite_lookups(ll, entry, idx, nidx, from_body, &rewritten);
    /* rewrite_runtime_intersection_tables: an entry with an intersection test that reads a table is the translator's;
     * without one, or with only null tables (nvlt_null_table_intersects), the text as it is once the entry's definition
     * and its end are found */
    if (ok) {
        struct nvtr_buf want = { 0 };
        nvtr_printf(&want, "@%s(", entry);
        const char *at = want.p ? strstr(rewritten, want.p) : NULL;
        const char *def = NULL;
        for (const char *p = rewritten; at && p < at;) { const char *q = strstr(p, "define "); if (!q || q >= at) break; def = q; p = q + 1; }
        const char *end = def ? strstr(def, "\n}\n") : NULL;
        if (!def || !end) ok = 0;
        else ok = nvlt_null_table_intersects(def, end + 3);
        free(want.p);
    }
    struct nvlt_fn *entries = calloc(ncand ? ncand : 1, sizeof *entries);
    struct nvlr_ref *refs = calloc(nref ? nref : 1, sizeof *refs);
    struct nvlt_table tables[65];
    size_t ntables = 0;
    if (!entries || !refs) ok = 0;
    for (size_t k = 0; ok && k < ncand; k++) { entries[k].index = (uint32_t)k + 1; entries[k].symbol = csyms[k]; entries[k].module = cmods[k]; }
    for (size_t k = 0; ok && k < nref; k++) { refs[k].symbol = rsyms[k]; refs[k].module = rmods[k]; }
    if (ok && !ncand && (nidx || from_body)) ok = 0;
    for (size_t k = 0; ok && k < nidx; k++) tables[ntables++] = (struct nvlt_table){ idx[k], (uint32_t)ncand + 1, entries, ncand };
    if (ok && from_body) tables[ntables++] = (struct nvlt_table){ NVLT_FROM_BODY, (uint32_t)ncand + 1, entries, ncand };
    struct nvlt_link K = { refs, nref, tables, ntables };
    if (ok) ok = nvlt_validate(&K);
    char *text = NULL;
    if (ok) ok = nvlt_linked_module(rewritten, stage, &K, &text) == NVMTL_LINK_TABLES_OK;
    for (int rounds = 0; ok && rounds < 8 && nvlt_lookup_live(text); rounds++) {
        char *again = NULL, *next = NULL;
        if (!nvlt_rewrite_lookups(text, entry, idx, nidx, from_body, &again)) { ok = 0; break; }
        const int r = nvlt_linked_module(again, stage, &K, &next);
        free(again);
        if (r != NVMTL_LINK_TABLES_OK) { ok = 0; break; }
        if (!strcmp(next, text)) { free(next); break; }
        free(text); text = next;
    }
    if (ok && nvlt_lookup_live(text)) ok = 0;
    free(entry); free(rewritten); free(entries); free(refs);
    if (!ok) { free(text); return NVMTL_LINK_TABLES_DECLINE; }
    *out = text;
    return NVMTL_LINK_TABLES_OK;
}
#endif
