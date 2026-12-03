/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * nvmtl_link_refs.h - a function's visible-function references linked into its AIR text, in pure C (round 20): the
 * translator's link (translator/src/lib.rs specialize_linked_module with visible references only, linked_functions.rs
 * specialize_visible_function_references and what it calls: the stub rewrite, the dependency append with its named
 * type and local global renames and its constexpr samplers, visible_function_reference_symbols) ported line for line,
 * so a linked function is made without the translator on the AIR-to-NIR road. The text it gives is the translator's
 * byte for byte, and so is every error message; tools/test_link_refs.c holds the two to that over the AIR cache's
 * functions with references and the modules that define them.
 *
 * The last step, native::inline_direct_function_pointer_consumers (native/inline.rs: an internal function a linked
 * function's pointer is passed to inlined into its callers, as RenderBox's custom_effect_fragment passes its custom_fn),
 * is ported too, but for two shapes it declines (NVMTL_LINK_REFS_INLINE: the caller links with the translator, as
 * before round 20): a byte past ASCII in the text, and an argument of the inlined call that is a constant expression or
 * an aggregate.
 */
#ifndef NVMTL_LINK_REFS_H
#define NVMTL_LINK_REFS_H
#include "nvmtl_tile_rewrite.h"   /* nvtr_buf, nvtr_s and their helpers */

#define NVMTL_LINK_REFS_OK 0
#define NVMTL_LINK_REFS_ERROR 1    /* the translator's error, in *err */
#define NVMTL_LINK_REFS_INLINE 2   /* the translator's inliner would change the text: link with the translator */

/* Rust's str::lines: split at "\n" (and "\r\n"), no empty line after the last "\n" */
struct nvlr_it { const char *p, *end; };
static struct nvlr_it nvlr_lines(const char *s, size_t n) { struct nvlr_it it = { s, s + n }; return it; }
static int nvlr_next(struct nvlr_it *it, struct nvtr_s *line)
{
    if (it->p >= it->end) return 0;
    const char *nl = memchr(it->p, '\n', (size_t)(it->end - it->p));
    const char *e = nl ? nl : it->end;
    line->p = it->p; line->n = (size_t)(e - it->p);
    if (nl && line->n && line->p[line->n - 1] == '\r') line->n--;
    it->p = nl ? nl + 1 : it->end;
    return 1;
}
static struct nvtr_s nvlr_cs(const char *s) { return nvtr_mk(s, strlen(s)); }
static struct nvtr_s nvlr_trim_end(struct nvtr_s s) { while (s.n && nvtr_ws(s.p[s.n - 1])) s.n--; return s; }
static int nvlr_ends(struct nvtr_s s, const char *x) { size_t k = strlen(x); return s.n >= k && !memcmp(s.p + s.n - k, x, k); }
static struct nvtr_s nvlr_sub(struct nvtr_s s, size_t from) { return from <= s.n ? nvtr_mk(s.p + from, s.n - from) : nvtr_mk(s.p + s.n, 0); }
static int nvlr_eqs(struct nvtr_s a, struct nvtr_s b) { return a.n == b.n && !memcmp(a.p, b.p, a.n); }
static long nvlr_rfind(struct nvtr_s s, const char *x)
{
    const size_t k = strlen(x);
    if (k > s.n) return -1;
    for (size_t i = s.n - k + 1; i-- > 0;) if (!memcmp(s.p + i, x, k)) return (long)i;
    return -1;
}
static char *nvlr_dup(struct nvtr_s s) { char *d = malloc(s.n + 1); if (d) { memcpy(d, s.p, s.n); d[s.n] = 0; } return d; }
static int nvlr_name_byte(unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '.' || c == '$' || c == '-'; }
static int nvlr_alnum(unsigned char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

/* a list of owned strings */
struct nvlr_list { char **v; size_t n, cap; int oom; };
static void nvlr_add(struct nvlr_list *l, char *s)
{
    if (!s) { l->oom = 1; return; }
    if (l->n == l->cap) {
        size_t c = l->cap ? l->cap * 2 : 16;
        char **q = realloc(l->v, c * sizeof *q);
        if (!q) { free(s); l->oom = 1; return; }
        l->v = q; l->cap = c;
    }
    l->v[l->n++] = s;
}
static void nvlr_add_s(struct nvlr_list *l, struct nvtr_s s) { nvlr_add(l, nvlr_dup(s)); }
static int nvlr_has_s(const struct nvlr_list *l, struct nvtr_s s)
{
    for (size_t i = 0; i < l->n; i++) if (strlen(l->v[i]) == s.n && !memcmp(l->v[i], s.p, s.n)) return 1;
    return 0;
}
static void nvlr_free(struct nvlr_list *l) { for (size_t i = 0; i < l->n; i++) free(l->v[i]); free(l->v); memset(l, 0, sizeof *l); }

/* Rust's {:?} of a string (the error messages quote symbols that way) */
static void nvlr_debug(struct nvtr_buf *b, struct nvtr_s s)
{
    nvtr_puts(b, "\"");
    for (size_t i = 0; i < s.n; i++) {
        const unsigned char c = (unsigned char)s.p[i];
        if (c == '"') nvtr_puts(b, "\\\"");
        else if (c == '\\') nvtr_puts(b, "\\\\");
        else if (c == '\n') nvtr_puts(b, "\\n");
        else if (c == '\r') nvtr_puts(b, "\\r");
        else if (c == '\t') nvtr_puts(b, "\\t");
        else if (c == 0) nvtr_puts(b, "\\0");
        else if (c < 0x20 || c == 0x7f) nvtr_printf(b, "\\u{%x}", c);
        else nvtr_put(b, (const char *)&s.p[i], 1);
    }
    nvtr_puts(b, "\"");
}

/* the error message, as the translator spells it */
static void nvlr_err(char *err, size_t errlen, struct nvtr_buf *m)
{
    if (err && errlen) { size_t k = m->n < errlen - 1 ? m->n : errlen - 1; if (m->p) memcpy(err, m->p, k); err[k] = 0; }
    free(m->p); m->p = NULL; m->n = m->cap = 0;
}

/* linked_functions.rs llvm_global: "@symbol", quoted when the name needs it; NULL (with the message) when invalid */
static char *nvlr_llvm_global(struct nvtr_s sym, struct nvtr_buf *msg)
{
    int bad = !sym.n;
    for (size_t i = 0; i < sym.n; i++) if (sym.p[i] == '\n' || sym.p[i] == '\r' || sym.p[i] == 0) bad = 1;
    if (bad) { nvtr_puts(msg, "invalid linked LLVM function symbol "); nvlr_debug(msg, sym); return NULL; }
    struct nvtr_buf g = { 0 };
    int plain = 1;
    for (size_t i = 0; i < sym.n; i++) if (!nvlr_name_byte((unsigned char)sym.p[i])) plain = 0;
    if (plain) { nvtr_puts(&g, "@"); nvtr_put(&g, sym.p, sym.n); }
    else {
        nvtr_puts(&g, "@\"");
        for (size_t i = 0; i < sym.n; i++) {
            if (sym.p[i] == '\\') nvtr_puts(&g, "\\5C");
            else if (sym.p[i] == '"') nvtr_puts(&g, "\\22");
            else nvtr_put(&g, &sym.p[i], 1);
        }
        nvtr_puts(&g, "\"");
    }
    if (g.oom) { free(g.p); return NULL; }
    return g.p ? g.p : strdup("");
}

/* module_defines: a "define " line naming "global(" */
static int nvlr_module_defines(const char *module, struct nvtr_s sym)
{
    struct nvtr_buf m = { 0 };
    char *g = nvlr_llvm_global(sym, &m);
    free(m.p);
    if (!g) return 0;
    struct nvtr_buf want = { 0 };
    nvtr_puts(&want, g); nvtr_puts(&want, "(");
    free(g);
    int found = 0;
    struct nvlr_it it = nvlr_lines(module, strlen(module));
    struct nvtr_s line;
    while (!found && nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        if (nvtr_starts(t, "define ") && want.p && nvtr_has(t, want.p)) found = 1;
    }
    free(want.p);
    return found;
}

/* llvm_quoted_string: the text up to the closing quote, and the bytes taken with it; -1 when there is none */
static long nvlr_quoted(struct nvtr_s s, struct nvtr_s *body)
{
    int escaped = 0;
    for (size_t i = 0; i < s.n; i++) {
        const char c = s.p[i];
        if (c == '"' && !escaped) { *body = nvtr_mk(s.p, i); return (long)(i + 1); }
        escaped = c == '\\' && !escaped;
        if (c != '\\') escaped = 0;
    }
    return -1;
}

/* llvm_metadata_global_end */
static long nvlr_md_global_end(struct nvtr_s s, size_t at)
{
    if (at >= s.n || s.p[at] != '@') return -1;
    if (at + 1 >= s.n || s.p[at + 1] != '"') {
        for (size_t i = at; i < s.n; i++) if (s.p[i] == ',' || nvtr_ws(s.p[i])) return (long)i;
        return -1;
    }
    struct nvtr_s body;
    const long k = nvlr_quoted(nvlr_sub(s, at + 2), &body);
    return k < 0 ? -1 : (long)(at + 2) + k;
}

/* the length of the UTF-8 sequence at s, 0 when it is not one (String::from_utf8) */
static size_t nvlr_utf8(const unsigned char *s, size_t n)
{
    if (!n) return 0;
    const unsigned char c = s[0];
    size_t k; uint32_t cp;
    if (c < 0x80) return 1;
    else if (c >= 0xc2 && c <= 0xdf) { k = 2; cp = c & 0x1f; }
    else if (c >= 0xe0 && c <= 0xef) { k = 3; cp = c & 0x0f; }
    else if (c >= 0xf0 && c <= 0xf4) { k = 4; cp = c & 0x07; }
    else return 0;
    if (n < k) return 0;
    for (size_t i = 1; i < k; i++) { if ((s[i] & 0xc0) != 0x80) return 0; cp = (cp << 6) | (s[i] & 0x3f); }
    if ((k == 3 && cp < 0x800) || (k == 4 && (cp < 0x10000 || cp > 0x10ffff)) || (cp >= 0xd800 && cp <= 0xdfff)) return 0;
    return k;
}

/* decode_llvm_string: "\XX" escapes; the result must be UTF-8 */
static char *nvlr_decode(struct nvtr_s enc, struct nvtr_buf *msg)
{
    struct nvtr_buf out = { 0 };
    for (size_t i = 0; i < enc.n;) {
        if (enc.p[i] == '\\') {
            if (i + 3 > enc.n) { nvtr_puts(msg, "unterminated LLVM string escape in "); nvlr_debug(msg, enc); free(out.p); return NULL; }
            int v = 0, ok = 1;
            for (size_t j = 1; j <= 2; j++) {
                const char h = enc.p[i + j];
                v <<= 4;
                if (h >= '0' && h <= '9') v |= h - '0';
                else if (h >= 'a' && h <= 'f') v |= h - 'a' + 10;
                else if (h >= 'A' && h <= 'F') v |= h - 'A' + 10;
                else ok = 0;
            }
            if (!ok) { nvtr_puts(msg, "invalid LLVM string escape in "); nvlr_debug(msg, enc); free(out.p); return NULL; }
            const char c = (char)v; nvtr_put(&out, &c, 1); i += 3;
        } else { nvtr_put(&out, &enc.p[i], 1); i++; }
    }
    for (size_t i = 0; i < out.n;) {
        const size_t k = nvlr_utf8((const unsigned char *)out.p + i, out.n - i);
        if (!k) { nvtr_puts(msg, "non-UTF-8 LLVM symbol in "); nvlr_debug(msg, enc); free(out.p); return NULL; }
        i += k;
    }
    return out.p ? out.p : strdup("");
}

/* air_visible_function_references: (stub global, logical symbol) per !air.visible_function_reference node, once per
 * stub; -1 with the message on a malformed one */
static int nvlr_references(const char *module, struct nvlr_list *stubs, struct nvlr_list *syms, struct nvtr_buf *msg)
{
    static const char marker[] = "!\"air.visible_function_reference\", ptr ";
    struct nvlr_list seen_stub = { 0 }, seen_sym = { 0 };
    struct nvlr_it it = nvlr_lines(module, strlen(module));
    struct nvtr_s line;
    int rc = 0;
    while (rc == 0 && nvlr_next(&it, &line)) {
        const long mk = nvtr_find(line, marker);
        if (mk < 0) continue;
        struct nvtr_s body = nvlr_sub(line, (size_t)mk + sizeof marker - 1);
        const long at = nvtr_chr(body, '@');
        if (at < 0) { nvtr_puts(msg, "AIR visible-function reference has no stub global: "); nvtr_put(msg, line.p, line.n); rc = -1; break; }
        const long end = nvlr_md_global_end(body, (size_t)at);
        if (end < 0) { nvtr_puts(msg, "AIR visible-function reference has malformed stub global: "); nvtr_put(msg, line.p, line.n); rc = -1; break; }
        struct nvtr_s stub = nvtr_mk(body.p + at, (size_t)(end - at));
        struct nvtr_s rest = nvlr_sub(body, (size_t)end);
        const long ns = nvtr_find(rest, ", !\"");
        if (ns < 0) { nvtr_puts(msg, "AIR visible-function reference has no logical symbol: "); nvtr_put(msg, line.p, line.n); rc = -1; break; }
        struct nvtr_s enc;
        if (nvlr_quoted(nvlr_sub(rest, (size_t)ns + 4), &enc) < 0) {
            nvtr_puts(msg, "AIR visible-function reference has malformed logical symbol: "); nvtr_put(msg, line.p, line.n); rc = -1; break;
        }
        char *sym = nvlr_decode(enc, msg);
        if (!sym) { rc = -1; break; }
        size_t k = 0;
        while (k < seen_stub.n && !(strlen(seen_stub.v[k]) == stub.n && !memcmp(seen_stub.v[k], stub.p, stub.n))) k++;
        if (k < seen_stub.n) {
            if (strcmp(seen_sym.v[k], sym)) {
                nvtr_puts(msg, "AIR visible-function stub "); nvtr_put(msg, stub.p, stub.n); nvtr_puts(msg, " maps to both ");
                nvlr_debug(msg, nvlr_cs(seen_sym.v[k])); nvtr_puts(msg, " and "); nvlr_debug(msg, nvlr_cs(sym));
                free(sym); rc = -1; break;
            }
            free(seen_sym.v[k]); seen_sym.v[k] = sym;   /* the map keeps the latest (the same) symbol */
            continue;
        }
        nvlr_add_s(&seen_stub, stub); nvlr_add(&seen_sym, strdup(sym));
        nvlr_add_s(stubs, stub); nvlr_add(syms, sym);
    }
    nvlr_free(&seen_stub); nvlr_free(&seen_sym);
    if (!rc && (stubs->oom || syms->oom || msg->oom)) rc = -1;
    return rc;
}

/* visible_function_reference_symbols: the symbols, in the order the module names them; 0, or -1 with *err */
static int nvmtl_link_vrefs(const char *ll, struct nvlr_list *syms, char *err, size_t errlen)
{
    struct nvlr_list stubs = { 0 };
    struct nvtr_buf msg = { 0 };
    const int rc = nvlr_references(ll, &stubs, syms, &msg);
    nvlr_free(&stubs);
    if (rc) { nvlr_err(err, errlen, &msg); return -1; }
    free(msg.p);
    return 0;
}

/* the link's own state */
struct nvlr_ref { const char *symbol, *module; };
struct nvlr_link {
    const struct nvlr_ref *refs; size_t nrefs;
    struct nvlr_list used;          /* the symbols resolved (a set) */
    const struct nvlr_ref **pending; size_t npending, cap;
};

/* rewrite_visible_reference_stubs: each stub renamed to its symbol (an unresolved one to symbol.MTL_UNRESOLVED_VISIBLE_FN),
 * the reference list and its nodes dropped; NULL with the message */
static char *nvlr_rewrite_stubs(struct nvlr_link *L, const char *module, struct nvtr_buf *msg)
{
    struct nvlr_list stubs = { 0 }, syms = { 0 }, from = { 0 }, to = { 0 };
    if (nvlr_references(module, &stubs, &syms, msg)) { nvlr_free(&stubs); nvlr_free(&syms); return NULL; }
    for (size_t i = 0; i < stubs.n; i++) {
        const struct nvlr_ref *dep = NULL;
        for (size_t r = 0; r < L->nrefs && !dep; r++) if (!strcmp(L->refs[r].symbol, syms.v[i])) dep = &L->refs[r];
        char *target;
        if (!dep) {
            struct nvtr_buf u = { 0 };
            nvtr_puts(&u, syms.v[i]); nvtr_puts(&u, ".MTL_UNRESOLVED_VISIBLE_FN");
            target = u.p ? nvlr_llvm_global(nvlr_cs(u.p), msg) : NULL;
            free(u.p);
        } else {
            if (!nvlr_has_s(&L->used, nvlr_cs(dep->symbol))) nvlr_add(&L->used, strdup(dep->symbol));
            if (L->npending == L->cap) {
                size_t c = L->cap ? L->cap * 2 : 16;
                const struct nvlr_ref **q = realloc(L->pending, c * sizeof *q);
                if (!q) { target = NULL; goto fail; }
                L->pending = q; L->cap = c;
            }
            L->pending[L->npending++] = dep;
            target = nvlr_llvm_global(nvlr_cs(syms.v[i]), msg);
        }
        if (!target) goto fail;
        nvlr_add(&from, strdup(stubs.v[i])); nvlr_add(&to, target);
    }
    {
        struct nvtr_buf out = { 0 };
        struct nvlr_it it = nvlr_lines(module, strlen(module));
        struct nvtr_s line;
        while (nvlr_next(&it, &line)) {
            struct nvtr_s t = nvtr_trim_start(line);
            if (nvtr_starts(t, "!air.visible_function_references =")) continue;
            if (nvtr_starts(t, "!") && nvtr_has(line, "= !{!\"air.visible_function_reference\"")) continue;
            char *cur = nvlr_dup(line);
            for (size_t r = 0; cur && r < from.n; r++) {
                /* str::replace: every occurrence, left to right */
                struct nvtr_buf rb = { 0 };
                const size_t fl = strlen(from.v[r]);
                const char *p = cur;
                for (;;) {
                    const char *q = fl ? strstr(p, from.v[r]) : NULL;
                    if (!q) { nvtr_puts(&rb, p); break; }
                    nvtr_put(&rb, p, (size_t)(q - p)); nvtr_puts(&rb, to.v[r]); p = q + fl;
                }
                free(cur);
                cur = rb.oom ? NULL : (rb.p ? rb.p : strdup(""));
                if (rb.oom) free(rb.p);
            }
            if (!cur) { free(out.p); goto fail; }
            nvtr_puts(&out, cur); nvtr_puts(&out, "\n");
            free(cur);
        }
        nvlr_free(&stubs); nvlr_free(&syms); nvlr_free(&from); nvlr_free(&to);
        if (out.oom) { free(out.p); return NULL; }
        return out.p ? out.p : strdup("");
    }
fail:
    nvlr_free(&stubs); nvlr_free(&syms); nvlr_free(&from); nvlr_free(&to);
    return NULL;
}

/* named_type_definitions: (name, body) of "%name = type body" lines, in order */
static void nvlr_named_types(const char *text, struct nvlr_list *names, struct nvlr_list *bodies)
{
    struct nvlr_it it = nvlr_lines(text, strlen(text));
    struct nvtr_s line;
    while (nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        if (!nvtr_starts(t, "%")) continue;
        const long k = nvtr_find(t, " = type ");
        if (k < 0) continue;
        nvlr_add_s(names, nvtr_trim(nvtr_mk(t.p, (size_t)k)));
        nvlr_add_s(bodies, nvtr_trim(nvlr_sub(t, (size_t)k + 8)));
    }
}

struct nvlr_rename { char *from, *to; };
static int nvlr_rename_cmp(const void *a, const void *b)
{
    const struct nvlr_rename *x = a, *y = b;
    const size_t lx = strlen(x->from), ly = strlen(y->from);
    if (lx != ly) return lx > ly ? -1 : 1;
    return strcmp(x->from, y->from);
}

/* replace_named_type / replace_global_name: a whole token only (not followed by a name character) */
static char *nvlr_replace_token(const char *text, const char *from, const char *to, int global)
{
    struct nvtr_buf out = { 0 };
    const size_t fl = strlen(from);
    const char *rest = text;
    for (;;) {
        const char *at = strstr(rest, from);
        if (!at) { nvtr_puts(&out, rest); break; }
        nvtr_put(&out, rest, (size_t)(at - rest));
        const unsigned char after = (unsigned char)at[fl];
        const int name = after && (global ? nvlr_name_byte(after) : (nvlr_alnum(after) || after == '_' || after == '.'));
        nvtr_puts(&out, name ? from : to);
        rest = at + fl;
    }
    if (out.oom) { free(out.p); return NULL; }
    return out.p ? out.p : strdup("");
}

/* disambiguate_named_types */
static char *nvlr_disambiguate_types(const char *output, const char *module)
{
    struct nvlr_list hn = { 0 }, hb = { 0 }, mn = { 0 }, mb = { 0 };
    nvlr_named_types(output, &hn, &hb);
    nvlr_named_types(module, &mn, &mb);
    struct nvlr_rename *rn = NULL; size_t nr = 0;
    char *text = NULL;
    if (hn.n && mn.n) {
        rn = calloc(mn.n ? mn.n : 1, sizeof *rn);
        for (size_t i = 0; rn && i < mn.n; i++) {
            int clashes = 0, renamed = 0;
            for (size_t j = 0; j < hn.n; j++) if (!strcmp(hn.v[j], mn.v[i]) && strcmp(hb.v[j], mb.v[i])) clashes = 1;
            for (size_t j = 0; j < nr; j++) if (!strcmp(rn[j].from, mn.v[i])) renamed = 1;
            if (!clashes || renamed) continue;
            for (size_t k = 0;; k++) {
                char cand[1024];
                /* round 20: a quoted name keeps its suffix inside the quotes (%"a::b".linked0 is no LLVM name) */
                const size_t ml = strlen(mn.v[i]);
                const int quoted = ml >= 3 && mn.v[i][0] == '%' && mn.v[i][1] == '"' && mn.v[i][ml - 1] == '"';
                const int w = quoted ? snprintf(cand, sizeof cand, "%.*s.linked%zu\"", (int)(ml - 1), mn.v[i], k)
                                     : snprintf(cand, sizeof cand, "%s.linked%zu", mn.v[i], k);
                if ((size_t)w >= sizeof cand) { k = (size_t)-1; break; }
                int taken = strstr(output, cand) || strstr(module, cand);
                for (size_t j = 0; !taken && j < hn.n; j++) taken = !strcmp(hn.v[j], cand);
                for (size_t j = 0; !taken && j < mn.n; j++) taken = !strcmp(mn.v[j], cand);
                for (size_t j = 0; !taken && j < nr; j++) taken = !strcmp(rn[j].to, cand);
                if (!taken) { rn[nr].from = strdup(mn.v[i]); rn[nr].to = strdup(cand); nr++; break; }
            }
        }
    }
    if (nr) {
        qsort(rn, nr, sizeof *rn, nvlr_rename_cmp);
        text = strdup(module);
        for (size_t i = 0; text && i < nr; i++) { char *t2 = nvlr_replace_token(text, rn[i].from, rn[i].to, 0); free(text); text = t2; }
    } else {
        text = strdup(module);
    }
    for (size_t i = 0; i < nr; i++) { free(rn[i].from); free(rn[i].to); }
    free(rn);
    nvlr_free(&hn); nvlr_free(&hb); nvlr_free(&mn); nvlr_free(&mb);
    return text;
}

/* global_definition: "@name = ..." (an unquoted name), and whether it is internal or private */
static int nvlr_global_def(struct nvtr_s line, struct nvtr_s *name, int *local)
{
    struct nvtr_s t = nvtr_trim_start(line);
    if (!nvtr_starts(t, "@")) return 0;
    struct nvtr_s rest = nvlr_sub(t, 1);
    const long eq = nvtr_find(rest, " = ");
    if (eq <= 0) return 0;
    for (long i = 0; i < eq; i++) if (!nvlr_name_byte((unsigned char)rest.p[i])) return 0;
    *name = nvtr_mk(rest.p, (size_t)eq);
    struct nvtr_s tail = nvlr_sub(rest, (size_t)eq + 3);
    if (local) *local = nvtr_starts(tail, "internal ") || nvtr_starts(tail, "private ");
    return 1;
}

/* global_line_key: the line trimmed, a trailing ", align N" set aside */
static struct nvtr_s nvlr_line_key(struct nvtr_s line)
{
    struct nvtr_s t = nvtr_trim(line);
    const long at = nvlr_rfind(t, ", align ");
    if (at >= 0 && t.n > (size_t)at + 8) {
        int digits = 1;
        for (size_t i = (size_t)at + 8; i < t.n; i++) if (t.p[i] < '0' || t.p[i] > '9') digits = 0;
        if (digits) return nvtr_mk(t.p, (size_t)at);
    }
    return t;
}

/* disambiguate_local_globals */
static char *nvlr_disambiguate_globals(const char *output, const char *module)
{
    struct nvlr_list hn = { 0 }, hk = { 0 };
    struct nvlr_it it = nvlr_lines(output, strlen(output));
    struct nvtr_s line, name;
    int local;
    while (nvlr_next(&it, &line))
        if (nvlr_global_def(line, &name, &local) && !nvlr_has_s(&hn, name)) { nvlr_add_s(&hn, name); nvlr_add_s(&hk, nvlr_line_key(line)); }
    struct nvlr_rename *rn = NULL; size_t nr = 0, cap = 0;
    it = nvlr_lines(module, strlen(module));
    while (nvlr_next(&it, &line)) {
        if (!nvlr_global_def(line, &name, &local)) continue;
        size_t h = 0;
        while (h < hn.n && !(strlen(hn.v[h]) == name.n && !memcmp(hn.v[h], name.p, name.n))) h++;
        if (h == hn.n) continue;
        int renamed = 0;
        for (size_t j = 0; j < nr; j++) if (strlen(rn[j].from) == name.n && !memcmp(rn[j].from, name.p, name.n)) renamed = 1;
        if (!local || nvlr_eqs(nvlr_cs(hk.v[h]), nvlr_line_key(line)) || renamed) continue;
        if (nr == cap) { cap = cap ? cap * 2 : 8; struct nvlr_rename *q = realloc(rn, cap * sizeof *q); if (!q) break; rn = q; }
        char *nm = nvlr_dup(name);
        for (size_t k = 0; nm; k++) {
            char cand[1024], at[1026];
            if ((size_t)snprintf(cand, sizeof cand, "%s.linked%zu", nm, k) >= sizeof cand) break;
            snprintf(at, sizeof at, "@%s", cand);
            int taken = strstr(output, at) || strstr(module, at);
            for (size_t j = 0; !taken && j < nr; j++) taken = !strcmp(rn[j].to, cand);
            if (!taken) { rn[nr].from = nm; rn[nr].to = strdup(cand); nr++; nm = NULL; break; }
        }
        free(nm);
    }
    char *text = strdup(module);
    if (nr) {
        qsort(rn, nr, sizeof *rn, nvlr_rename_cmp);
        for (size_t i = 0; text && i < nr; i++) {
            char f[1100], t2[1100];
            snprintf(f, sizeof f, "@%s", rn[i].from); snprintf(t2, sizeof t2, "@%s", rn[i].to);
            char *x = nvlr_replace_token(text, f, t2, 1); free(text); text = x;
        }
    }
    for (size_t i = 0; i < nr; i++) { free(rn[i].from); free(rn[i].to); }
    free(rn);
    nvlr_free(&hn); nvlr_free(&hk);
    return text;
}

/* a node id: Rust's u64 parse of digits */
static int nvlr_u64(struct nvtr_s s, uint64_t *out)
{
    if (s.n && s.p[0] == '+') { s.p++; s.n--; }
    if (!s.n) return 0;
    uint64_t v = 0;
    for (size_t i = 0; i < s.n; i++) {
        if (s.p[i] < '0' || s.p[i] > '9') return 0;
        const uint64_t d = (uint64_t)(s.p[i] - '0');
        if (v > (UINT64_MAX - d) / 10) return 0;
        v = v * 10 + d;
    }
    *out = v;
    return 1;
}

/* sampler_state_nodes: the !air.sampler_state nodes !air.sampler_states lists: (global name, node body) */
static void nvlr_sampler_nodes(const char *module, struct nvlr_list *names, struct nvlr_list *bodies)
{
    uint64_t *ids = NULL; char **nb = NULL; size_t nn = 0, ncap = 0;
    uint64_t *root = NULL; size_t nroot = 0;
    struct nvlr_it it = nvlr_lines(module, strlen(module));
    struct nvtr_s line;
    while (nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim(line);
        if (nvtr_starts(t, "!air.sampler_states = !{")) {
            struct nvtr_s body = nvlr_sub(t, strlen("!air.sampler_states = !{"));
            while (body.n && body.p[body.n - 1] == '}') body.n--;
            free(root); root = NULL; nroot = 0;
            size_t start = 0;
            for (size_t i = 0; i <= body.n; i++) {
                if (i < body.n && body.p[i] != ',') continue;
                struct nvtr_s r = nvtr_trim(nvtr_mk(body.p + start, i - start));
                uint64_t v;
                if (nvtr_starts(r, "!") && nvlr_u64(nvlr_sub(r, 1), &v)) {
                    uint64_t *q = realloc(root, (nroot + 1) * sizeof *q);
                    if (q) { root = q; root[nroot++] = v; }
                }
                start = i + 1;
            }
        } else if (nvtr_starts(t, "!")) {
            struct nvtr_s rest = nvlr_sub(t, 1);
            const long eq = nvtr_find(rest, " = ");
            uint64_t id;
            if (eq < 0 || !nvlr_u64(nvtr_mk(rest.p, (size_t)eq), &id)) continue;
            size_t k = 0;
            while (k < nn && ids[k] != id) k++;
            if (k == nn) {
                if (nn == ncap) {
                    ncap = ncap ? ncap * 2 : 64;
                    uint64_t *qi = realloc(ids, ncap * sizeof *qi); char **qb = realloc(nb, ncap * sizeof *qb);
                    if (qi) ids = qi;
                    if (qb) nb = qb;
                    if (!qi || !qb) break;
                }
                ids[nn] = id; nb[nn] = NULL; nn++;
            }
            free(nb[k]); nb[k] = nvlr_dup(nvlr_sub(rest, (size_t)eq + 3));   /* the map keeps the last */
        }
    }
    for (size_t r = 0; r < nroot; r++) {
        size_t k = 0;
        while (k < nn && ids[k] != root[r]) k++;
        if (k == nn || !nb[k]) continue;
        struct nvtr_s body = nvlr_cs(nb[k]);
        if (!nvtr_has(body, "!\"air.sampler_state\"")) continue;
        const long at = nvtr_chr(body, '@');
        if (at < 0) continue;
        size_t e = (size_t)at + 1;
        while (e < body.n && nvlr_name_byte((unsigned char)body.p[e])) e++;
        if (e == (size_t)at + 1) continue;
        nvlr_add_s(names, nvtr_mk(body.p + at + 1, e - (size_t)at - 1));
        nvlr_add(bodies, strdup(nb[k]));
    }
    for (size_t k = 0; k < nn; k++) free(nb[k]);
    free(ids); free(nb); free(root);
}

/* register_dependency_samplers */
static char *nvlr_register_samplers(char *output, const struct nvlr_list *dn, const struct nvlr_list *db)
{
    if (!dn->n) return output;
    struct nvlr_list listed = { 0 }, lb = { 0 }, defined = { 0 }, added = { 0 }, refs = { 0 };
    nvlr_sampler_nodes(output, &listed, &lb);
    struct nvlr_it it = nvlr_lines(output, strlen(output));
    struct nvtr_s line, name;
    int local;
    uint64_t next = 0; int any = 0;
    while (nvlr_next(&it, &line)) {
        if (nvlr_global_def(line, &name, &local)) nvlr_add_s(&defined, name);
        struct nvtr_s t = nvtr_trim_start(line);
        if (!nvtr_starts(t, "!")) continue;
        struct nvtr_s node = nvlr_sub(t, 1);
        size_t d = 0;
        while (d < node.n && node.p[d] >= '0' && node.p[d] <= '9') d++;
        uint64_t v;
        if (!d || !nvtr_starts(nvlr_sub(node, d), " = ") || !nvlr_u64(nvtr_mk(node.p, d), &v)) continue;
        if (!any || v + 1 > next) next = v + 1;
        any = 1;
    }
    struct nvtr_buf lines = { 0 };
    for (size_t i = 0; i < dn->n; i++) {
        struct nvtr_s nm = nvlr_cs(dn->v[i]);
        if (nvlr_has_s(&listed, nm) || !nvlr_has_s(&defined, nm) || nvlr_has_s(&added, nm)) continue;
        nvlr_add(&added, strdup(dn->v[i]));
        nvtr_printf(&lines, "!%llu = %s\n", (unsigned long long)next, db->v[i]);
        char r[32]; snprintf(r, sizeof r, "!%llu", (unsigned long long)next);
        nvlr_add(&refs, strdup(r));
        next++;
    }
    char *result = output;
    if (refs.n) {
        struct nvtr_buf out = { 0 }, joined = { 0 };
        for (size_t i = 0; i < refs.n; i++) { if (i) nvtr_puts(&joined, ", "); nvtr_puts(&joined, refs.v[i]); }
        int rooted = 0;
        it = nvlr_lines(output, strlen(output));
        static const char pfx[] = "!air.sampler_states = !{";
        while (nvlr_next(&it, &line)) {
            struct nvtr_s t = nvlr_trim_end(line);
            if (!rooted && nvtr_starts(t, pfx) && nvlr_ends(t, "}")) {
                struct nvtr_s inner = nvtr_trim(nvtr_mk(t.p + sizeof pfx - 1, t.n - (sizeof pfx - 1) - 1));
                nvtr_puts(&out, pfx);
                if (inner.n) { nvtr_put(&out, inner.p, inner.n); nvtr_puts(&out, ", "); }
                nvtr_puts(&out, joined.p ? joined.p : ""); nvtr_puts(&out, "}\n");
                rooted = 1;
                continue;
            }
            nvtr_put(&out, line.p, line.n); nvtr_puts(&out, "\n");
        }
        if (!rooted) { nvtr_puts(&out, pfx); nvtr_puts(&out, joined.p ? joined.p : ""); nvtr_puts(&out, "}\n"); }
        if (lines.p) nvtr_puts(&out, lines.p);
        free(joined.p);
        if (out.oom) { free(out.p); result = NULL; free(output); }
        else { free(output); result = out.p ? out.p : strdup(""); }
    }
    free(lines.p);
    nvlr_free(&listed); nvlr_free(&lb); nvlr_free(&defined); nvlr_free(&added); nvlr_free(&refs);
    return result;
}

/* append_dependency_module_dedupe (the runtime-table link's, DedupeDependencies): a function or global the output
 * already defines or declares is not added again, nor a named type spelled the same; then the module's lines as the
 * plain append keeps them */
static char *nvlr_append_dedupe(char *output, const char *module)
{
    struct nvlr_list already = { 0 }, named = { 0 };
    struct nvlr_it it = nvlr_lines(output, strlen(output));
    struct nvtr_s line;
    while (nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        if (nvtr_starts(t, "define ") || nvtr_starts(t, "declare ")) {
            const long at = nvtr_chr(t, '@');
            if (at >= 0) nvlr_add_s(&already, nvtr_first(nvlr_sub(t, (size_t)at), '('));
        } else if (nvtr_starts(t, "@")) {
            const long eq = nvtr_find(t, " = ");
            nvlr_add_s(&already, nvtr_trim(eq >= 0 ? nvtr_mk(t.p, (size_t)eq) : t));
        }
        if (nvtr_starts(t, "%") && nvtr_has(t, " = type ")) nvlr_add_s(&named, t);
    }
    struct nvtr_buf out = { 0 };
    nvtr_puts(&out, output);
    free(output);
    int skipping = 0;
    it = nvlr_lines(module, strlen(module));
    while (nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        if (skipping) { if (nvtr_eq(t, "}")) skipping = 0; continue; }
        if (nvtr_starts(t, "define ") || nvtr_starts(t, "declare ")) {
            const long at = nvtr_chr(t, '@');
            struct nvtr_s g = at >= 0 ? nvtr_first(nvlr_sub(t, (size_t)at), '(') : nvtr_mk(t.p, 0);
            if (nvlr_has_s(&already, g)) { skipping = nvtr_starts(t, "define ") && !nvlr_ends(t, "}"); continue; }
        } else if (nvtr_starts(t, "@")) {
            const long eq = nvtr_find(t, " = ");
            if (nvlr_has_s(&already, nvtr_trim(eq >= 0 ? nvtr_mk(t.p, (size_t)eq) : t))) continue;
        } else if (nvtr_has(t, " = type ") && nvtr_starts(t, "%")) {
            if (nvlr_has_s(&named, t)) continue;
        }
        if (nvtr_starts(t, "; ModuleID =") || nvtr_starts(t, "source_filename =") || nvtr_starts(t, "target datalayout =") ||
            nvtr_starts(t, "target triple =") || nvtr_starts(t, "attributes #") || nvtr_starts(t, "!"))
            continue;
        nvtr_put(&out, line.p, line.n); nvtr_puts(&out, "\n");
    }
    nvlr_free(&already); nvlr_free(&named);
    if (out.oom) { free(out.p); return NULL; }
    return out.p ? out.p : strdup("");
}

/* append_dependency_module; dedupe: the runtime-table link's (append_dependency_module_dedupe) */
static char *nvlr_append(char *output, const char *dep, int dedupe)
{
    char *m1 = nvlr_disambiguate_types(output, dep);
    char *m2 = m1 ? nvlr_disambiguate_globals(output, m1) : NULL;
    free(m1);
    if (!m2) { free(output); return NULL; }
    struct nvlr_list sn = { 0 }, sb = { 0 }, globals = { 0 };
    nvlr_sampler_nodes(m2, &sn, &sb);
    if (dedupe) {
        char *result = nvlr_append_dedupe(output, m2);
        free(m2);
        if (result) result = nvlr_register_samplers(result, &sn, &sb);
        nvlr_free(&sn); nvlr_free(&sb);
        return result;
    }
    struct nvlr_it it = nvlr_lines(output, strlen(output));
    struct nvtr_s line;
    while (nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim(line);
        if (nvtr_starts(t, "@") && nvtr_has(t, " = ")) nvlr_add_s(&globals, nvlr_line_key(line));
    }
    struct nvtr_buf out = { 0 };
    nvtr_puts(&out, output);
    free(output);
    it = nvlr_lines(m2, strlen(m2));
    while (nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        if (nvtr_starts(t, "; ModuleID =") || nvtr_starts(t, "source_filename =") || nvtr_starts(t, "target datalayout =") ||
            nvtr_starts(t, "target triple =") || nvtr_starts(t, "attributes #") || nvtr_starts(t, "!") ||
            (nvtr_starts(t, "@") && nvlr_has_s(&globals, nvlr_line_key(line))))
            continue;
        nvtr_put(&out, line.p, line.n); nvtr_puts(&out, "\n");
    }
    free(m2);
    char *result = out.oom ? NULL : (out.p ? out.p : strdup(""));
    if (out.oom) free(out.p);
    if (result) result = nvlr_register_samplers(result, &sn, &sb);
    nvlr_free(&sn); nvlr_free(&sb); nvlr_free(&globals);
    return result;
}

/* ---- native/inline.rs: inline_direct_function_pointer_consumers and the text inliner it runs (try_inline with one
 * target and the linked function selected), ported line for line. What the port does not follow it declines
 * (nvli.decline: the caller links with the translator): a line with a byte past ASCII (the translator's renames read
 * such a byte as a char of its own), and a call argument of the internal function whose value is a constant
 * expression or an aggregate (parse_value's longer forms). ---- */

struct nvli_item { int func; char *header; struct nvlr_list body; };   /* body: a function's lines, or raw lines */
struct nvli_items { struct nvli_item *v; size_t n; };
struct nvli { int decline, oom; };

static int nvli_ascii(const char *s) { for (; *s; s++) if ((unsigned char)*s >= 0x80) return 0; return 1; }
static int nvli_wsc(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }   /* char::is_whitespace, ASCII */
static int nvli_namec(char c) { return nvlr_alnum((unsigned char)c) || c == '_' || c == '.' || c == '$' || c == '-'; }

static void nvli_free_items(struct nvli_items *it)
{
    for (size_t i = 0; i < it->n; i++) { free(it->v[i].header); nvlr_free(&it->v[i].body); }
    free(it->v); it->v = NULL; it->n = 0;
}

/* lex::split_top_level_whitespace (strings and brackets kept whole) */
static void nvli_split_ws(struct nvtr_s s, struct nvlr_list *out)
{
    int depth = 0, in_string = 0, escaped = 0;
    long start = -1;
    for (size_t i = 0; i < s.n; i++) {
        const char c = s.p[i];
        if (in_string) {
            if (escaped) escaped = 0; else if (c == '\\') escaped = 1; else if (c == '"') in_string = 0;
            continue;
        }
        if (c == '"') { if (start < 0) start = (long)i; in_string = 1; continue; }
        if (c == '<' || c == '[' || c == '{' || c == '(') { if (start < 0) start = (long)i; depth++; }
        else if (c == '>' || c == ']' || c == '}' || c == ')') depth--;
        else if (nvli_wsc(c) && depth == 0) { if (start >= 0) { nvlr_add_s(out, nvtr_mk(s.p + start, i - (size_t)start)); start = -1; } }
        else if (start < 0) start = (long)i;
    }
    if (start >= 0) nvlr_add_s(out, nvtr_mk(s.p + start, s.n - (size_t)start));
}

/* lex::split_top_level (parts trimmed) */
static void nvli_split_top(struct nvtr_s s, char sep, struct nvlr_list *out)
{
    int depth = 0, in_string = 0, escaped = 0;
    size_t start = 0;
    for (size_t i = 0; i < s.n; i++) {
        const char c = s.p[i];
        if (in_string) {
            if (escaped) escaped = 0; else if (c == '\\') escaped = 1; else if (c == '"') in_string = 0;
            continue;
        }
        if (c == '"') { in_string = 1; continue; }
        if (c == '<' || c == '[' || c == '{' || c == '(') depth++;
        else if (c == '>' || c == ']' || c == '}' || c == ')') depth--;
        else if (c == sep && depth == 0) { nvlr_add_s(out, nvtr_trim(nvtr_mk(s.p + start, i - start))); start = i + 1; }
    }
    nvlr_add_s(out, nvtr_trim(nvtr_mk(s.p + start, s.n - start)));
}

/* lex::matching_delim for parentheses (no string handling) */
static long nvli_match_paren(struct nvtr_s s, size_t open)
{
    if (open >= s.n || s.p[open] != '(') return -1;
    int depth = 0;
    for (size_t i = open; i < s.n; i++) {
        if (s.p[i] == '(') depth++;
        else if (s.p[i] == ')') { depth--; if (!depth) return (long)i; }
    }
    return -1;
}

static char *nvli_join(const struct nvlr_list *t, size_t from)
{
    struct nvtr_buf b = { 0 };
    for (size_t i = from; i < t->n; i++) { if (i > from) nvtr_puts(&b, " "); nvtr_puts(&b, t->v[i]); }
    if (b.oom) { free(b.p); return NULL; }
    return b.p ? b.p : strdup("");
}

struct nvli_sig { char *name; int internal, static_init; char *ret_ty; struct nvlr_list params; };
static void nvli_sig_free(struct nvli_sig *s) { free(s->name); free(s->ret_ty); nvlr_free(&s->params); memset(s, 0, sizeof *s); }

/* parse_def_header */
static int nvli_def_header(const char *header, struct nvli_sig *sig)
{
    memset(sig, 0, sizeof *sig);
    struct nvtr_s h = nvtr_trim(nvlr_cs(header));
    if (!nvtr_starts(h, "define")) return 0;
    struct nvtr_s rest = nvtr_trim_start(nvlr_sub(h, 6));
    const long at = nvtr_chr(rest, '@');
    if (at < 0) return 0;
    const long pr = nvtr_chr(nvlr_sub(rest, (size_t)at), '(');
    if (pr < 0) return 0;
    const size_t paren = (size_t)at + (size_t)pr;
    struct nvtr_s name = nvtr_trim(nvtr_mk(rest.p + at, paren - (size_t)at));
    if (name.n < 2) return 0;
    struct nvtr_s pre = nvtr_trim(nvtr_mk(rest.p, (size_t)at));
    int internal = nvtr_starts(name, "@gld.");
    for (size_t i = 0; i < pre.n && !internal; i++)   /* pre.split_whitespace() contains "internal" */
        if ((i == 0 || nvli_wsc(pre.p[i - 1])) && pre.n - i >= 8 && !memcmp(pre.p + i, "internal", 8) &&
            (i + 8 == pre.n || nvli_wsc(pre.p[i + 8])))
            internal = 1;
    /* ret_type_from_pre */
    static const char *const kw[] = { "internal", "fastcc", "coldcc", "cc", "weak", "weak_odr", "linkonce", "linkonce_odr",
        "private", "external", "available_externally", "dso_local", "dso_preemptable", "hidden", "protected", "default",
        "signext", "zeroext", "noundef" };
    struct nvlr_list toks = { 0 };
    nvli_split_ws(pre, &toks);
    size_t k = 0;
    for (; k < toks.n; k++) {
        int is_kw = 0;
        for (size_t w = 0; w < sizeof kw / sizeof *kw; w++) if (!strcmp(toks.v[k], kw[w])) is_kw = 1;
        if (!is_kw) break;
    }
    sig->ret_ty = k < toks.n ? nvli_join(&toks, k) : strdup("");
    nvlr_free(&toks);
    const long close = nvli_match_paren(rest, paren);
    if (close < 0) { free(sig->ret_ty); sig->ret_ty = NULL; return 0; }
    struct nvtr_s ps = nvtr_trim(nvtr_mk(rest.p + paren + 1, (size_t)close - paren - 1));
    if (ps.n) {
        struct nvlr_list chunks = { 0 };
        nvli_split_top(ps, ',', &chunks);
        for (size_t i = 0; i < chunks.n; i++) {
            struct nvtr_s c = nvtr_trim(nvlr_cs(chunks.v[i]));
            if (nvlr_eqs(c, nvlr_cs("..."))) { nvlr_add(&sig->params, strdup("")); continue; }
            struct nvlr_list t = { 0 };
            nvli_split_ws(c, &t);
            if (t.n && t.v[t.n - 1][0] == '%') nvlr_add(&sig->params, strdup(t.v[t.n - 1]));
            else nvlr_add(&sig->params, strdup(""));
            nvlr_free(&t);
        }
        nvlr_free(&chunks);
    }
    /* air_static_init::tail_declares_static_init_section */
    struct nvtr_s tail = nvlr_sub(rest, (size_t)close + 1);
    for (;;) {
        const long s = nvtr_find(tail, "section ");
        if (s < 0) break;
        struct nvtr_s after = nvtr_trim_start(nvlr_sub(tail, (size_t)s + 8));
        if (nvtr_starts(after, "\"")) {
            struct nvtr_s q = nvlr_sub(after, 1);
            const long e = nvtr_chr(q, '"');
            if (e >= 0 && nvlr_eqs(nvtr_mk(q.p, (size_t)e), nvlr_cs("air.static_init"))) { sig->static_init = 1; break; }
        }
        tail = nvlr_sub(tail, (size_t)s + 8);
    }
    sig->name = nvlr_dup(name);
    sig->internal = internal;
    return sig->name && sig->ret_ty;
}

/* parse_value's verdict on a call argument's suffix: 1 a value, 0 not one, -1 a form this port does not follow */
static int nvli_value(const char *v, int single)
{
    if (v[0] == '%' || v[0] == '@') return 1;
    static const char *const words[] = { "undef", "poison", "zeroinitializer", "null", "true", "false" };
    for (size_t i = 0; i < sizeof words / sizeof *words; i++) if (!strcmp(v, words[i])) return 1;
    if (v[0] == '<' || v[0] == '[' || v[0] == '{' || !strncmp(v, "c\"", 2) || !strncmp(v, "splat (", 7) ||
        !strncmp(v, "getelementptr ", 14) || !strncmp(v, "inttoptr (", 10) || !strncmp(v, "bitcast (", 9))
        return -1;
    if (!single) return 0;
    /* a literal: an integer, or LLVM's float spellings */
    const char *p = v;
    if (*p == '-' || *p == '+') p++;
    if (!*p) return -1;
    int digits = 1, dec = 1;
    for (const char *q = p; *q; q++) { if (*q < '0' || *q > '9') digits = 0; if (!((*q >= '0' && *q <= '9') || *q == '.' || *q == 'e' || *q == 'E' || *q == '+' || *q == '-')) dec = 0; }
    if (digits) return 1;
    if (dec && strchr(p, '.') && p[0] >= '0' && p[0] <= '9') return 1;
    return -1;
}

struct nvli_call { char *result, *callee, *ret_ty; struct nvlr_list args; };
static void nvli_call_free(struct nvli_call *c) { free(c->result); free(c->callee); free(c->ret_ty); nvlr_free(&c->args); memset(c, 0, sizeof *c); }

/* parse_call: 1 a call, 0 not one; the arguments are read only for a callee in want (NULL: any), and a form not followed
 * there declines */
static int nvli_parse_call(struct nvli *X, const char *line, const struct nvlr_list *want, struct nvli_call *c)
{
    memset(c, 0, sizeof *c);
    if (!strstr(line, "call ")) return 0;
    struct nvtr_s t = nvtr_trim(nvlr_cs(line)), rhs = t;
    const long eq = nvtr_find(t, " = ");
    if (eq >= 0 && nvtr_starts(nvtr_trim(nvtr_mk(t.p, (size_t)eq)), "%")) {
        c->result = nvlr_dup(nvtr_trim(nvtr_mk(t.p, (size_t)eq)));
        rhs = nvtr_trim(nvlr_sub(t, (size_t)eq + 3));
    }
    /* strip_leading_word(rhs, tail/musttail/notail) */
    {
        struct nvtr_s ts = nvtr_trim_start(rhs);
        static const char *const w[] = { "tail", "musttail", "notail" };
        for (size_t i = 0; i < 3; i++) {
            const size_t k = strlen(w[i]);
            if (nvtr_starts(ts, w[i]) && ts.n > k && nvli_wsc(ts.p[k])) { rhs = nvlr_sub(ts, k); break; }
        }
    }
    rhs = nvtr_trim_start(rhs);
    if (!nvtr_starts(rhs, "call ")) { nvli_call_free(c); return 0; }
    struct nvtr_s ac = nvlr_sub(rhs, 5);
    const long at = nvtr_chr(ac, '@');
    if (at < 0 || nvtr_chr(nvtr_mk(ac.p, (size_t)at), '(') >= 0) { nvli_call_free(c); return 0; }
    const long pr = nvtr_chr(nvlr_sub(ac, (size_t)at), '(');
    if (pr < 0) { nvli_call_free(c); return 0; }
    const size_t paren = (size_t)at + (size_t)pr;
    struct nvtr_s callee = nvtr_trim(nvtr_mk(ac.p + at, paren - (size_t)at));
    int ws = 0;
    for (size_t i = 0; i < callee.n; i++) if (nvli_wsc(callee.p[i])) ws = 1;
    if (callee.n < 2 || ws) { nvli_call_free(c); return 0; }
    const long close = nvli_match_paren(ac, paren);
    if (close < 0) { nvli_call_free(c); return 0; }
    c->callee = nvlr_dup(callee);
    if (want && !nvlr_has_s(want, callee)) return 1;   /* its arguments are not read */
    /* ret_type_from_call_prefix */
    static const char *const skip[] = { "fastcc", "coldcc", "cc", "tailcc", "swiftcc", "swifttailcc", "cfguard_checkcc", "fast",
        "nnan", "ninf", "nsz", "arcp", "contract", "afn", "reassoc", "signext", "zeroext", "noundef", "nonnull", "noalias", "inreg",
        "returned" };
    struct nvlr_list toks = { 0 };
    nvli_split_ws(nvtr_trim(nvtr_mk(ac.p, (size_t)at)), &toks);
    size_t k = 0;
    while (k < toks.n) {
        int sk = 0;
        for (size_t w = 0; w < sizeof skip / sizeof *skip; w++) if (!strcmp(toks.v[k], skip[w])) sk = 1;
        if (sk) { k++; continue; }
        if ((!strcmp(toks.v[k], "align") || !strcmp(toks.v[k], "dereferenceable")) && k + 1 < toks.n) {
            int dg = 1; for (const char *q = toks.v[k + 1]; *q; q++) if (*q < '0' || *q > '9') dg = 0;
            if (dg) { k += 2; continue; }
        }
        break;
    }
    c->ret_ty = nvli_join(&toks, k);
    nvlr_free(&toks);
    /* parse_call_args */
    struct nvtr_s as = nvtr_trim(nvtr_mk(ac.p + paren + 1, (size_t)close - paren - 1));
    if (as.n) {
        struct nvlr_list chunks = { 0 };
        nvli_split_top(as, ',', &chunks);
        for (size_t i = 0; i < chunks.n; i++) {
            struct nvtr_s ch = nvtr_trim(nvlr_cs(chunks.v[i]));
            if (nvlr_eqs(ch, nvlr_cs("..."))) { nvlr_free(&chunks); nvli_call_free(c); return 0; }
            struct nvlr_list tk = { 0 };
            nvli_split_ws(ch, &tk);
            char *val = NULL;
            for (size_t s = 1; s < tk.n && !val; s++) {
                char *v = nvli_join(&tk, s);
                if (!v) break;
                const int r = nvli_value(v, s + 1 == tk.n);
                if (r < 0) { X->decline = 1; free(v); break; }
                if (r) val = v; else free(v);
            }
            nvlr_free(&tk);
            if (!val) { nvlr_free(&chunks); nvli_call_free(c); return 0; }
            nvlr_add(&c->args, val);
        }
        nvlr_free(&chunks);
    }
    return 1;
}

/* parse_items */
static int nvli_parse_items(const char *src, struct nvli_items *out)
{
    struct nvlr_list lines = { 0 };
    struct nvlr_it it = nvlr_lines(src, strlen(src));
    struct nvtr_s line;
    while (nvlr_next(&it, &line)) nvlr_add_s(&lines, line);
    memset(out, 0, sizeof *out);
    out->v = calloc(lines.n + 1, sizeof *out->v);
    size_t raw = 0, i = 0;
    int ok = out->v != NULL;
    while (ok && i < lines.n) {
        struct nvtr_s l = nvlr_cs(lines.v[i]);
        if (nvtr_starts(l, "define") && nvlr_ends(nvlr_trim_end(l), "{")) {
            if (raw != i) {
                struct nvli_item *r = &out->v[out->n++];
                for (size_t k = raw; k < i; k++) nvlr_add(&r->body, strdup(lines.v[k]));
            }
            size_t j = i + 1;
            while (j < lines.n && !nvlr_eqs(nvtr_trim(nvlr_cs(lines.v[j])), nvlr_cs("}"))) j++;
            if (j >= lines.n) { ok = 0; break; }
            struct nvli_item *f = &out->v[out->n++];
            f->func = 1; f->header = strdup(lines.v[i]);
            for (size_t k = i + 1; k < j; k++) nvlr_add(&f->body, strdup(lines.v[k]));
            i = j + 1; raw = i;
        } else i++;
    }
    if (ok && raw != lines.n) {
        struct nvli_item *r = &out->v[out->n++];
        for (size_t k = raw; k < lines.n; k++) nvlr_add(&r->body, strdup(lines.v[k]));
    }
    nvlr_free(&lines);
    if (!ok) nvli_free_items(out);
    return ok;
}

/* block_label_id: the bare label of a "name:" line */
static int nvli_label(const char *line, struct nvtr_s *bare)
{
    struct nvtr_s rest = nvtr_trim_start(nvlr_cs(line));
    const long colon = nvtr_chr(rest, ':');
    if (colon <= 0) return 0;
    struct nvtr_s id = nvtr_mk(rest.p, (size_t)colon);
    if (nvtr_starts(id, "%")) id = nvlr_sub(id, 1);
    for (size_t i = 0; i < id.n; i++) if (!nvli_namec(id.p[i])) return 0;
    struct nvtr_s after = nvtr_trim_start(nvlr_sub(rest, (size_t)colon + 1));
    if (after.n && after.p[0] != ';') return 0;
    *bare = id;
    return 1;
}

/* parse_ret: 0 not one, 1 "ret void", 2 a value (*val) */
static int nvli_ret(const char *line, char **val)
{
    struct nvtr_s t = nvtr_trim(nvlr_cs(line));
    if (!nvtr_starts(t, "ret")) return 0;
    struct nvtr_s rest = nvlr_sub(t, 3);
    if (!rest.n || !nvli_wsc(rest.p[0])) return 0;
    rest = nvtr_trim(rest);
    if (nvlr_eqs(rest, nvlr_cs("void"))) return 1;
    struct nvlr_list tk = { 0 };
    nvli_split_ws(rest, &tk);
    int r = 0;
    if (tk.n >= 2) { if (val) *val = strdup(tk.v[tk.n - 1]); r = 2; }
    nvlr_free(&tk);
    return r;
}

static int nvli_is_phi(const char *line)
{
    struct nvtr_s t = nvtr_trim(nvlr_cs(line));
    const long eq = nvtr_find(t, " = ");
    if (eq < 0) return 0;
    struct nvtr_s r = nvtr_trim_start(nvlr_sub(t, (size_t)eq + 3));
    return nvtr_starts(r, "phi ") || nvlr_eqs(r, nvlr_cs("phi"));
}

/* a name -> replacement map (lookups only) */
struct nvli_map { struct nvlr_list k, v; };
static const char *nvli_get(const struct nvli_map *m, struct nvtr_s key)
{
    for (size_t i = m->k.n; i-- > 0;) if (strlen(m->k.v[i]) == key.n && !memcmp(m->k.v[i], key.p, key.n)) return m->v.v[i];
    return NULL;
}
static void nvli_set(struct nvli_map *m, const char *key, char *val)
{
    for (size_t i = 0; i < m->k.n; i++) if (!strcmp(m->k.v[i], key)) { free(m->v.v[i]); m->v.v[i] = val; return; }
    nvlr_add(&m->k, strdup(key)); nvlr_add(&m->v, val);
}
static void nvli_map_free(struct nvli_map *m) { nvlr_free(&m->k); nvlr_free(&m->v); }

/* relabel_phi_preds and rename_phi_pred_labels: a phi's [value, %label] arms, the label mapped */
static char *nvli_phi_arms(const char *line, const char *only, const char *to, const struct nvli_map *labels)
{
    struct nvtr_buf out = { 0 };
    const char *rest = line;
    for (;;) {
        const char *open = strchr(rest, '[');
        if (!open) { nvtr_puts(&out, rest); break; }
        nvtr_put(&out, rest, (size_t)(open - rest) + 1);
        const char *after = open + 1, *close = strchr(after, ']');
        if (!close) { nvtr_puts(&out, after); break; }
        struct nvtr_s inner = nvtr_mk(after, (size_t)(close - after));
        struct nvlr_list parts = { 0 };
        nvli_split_top(inner, ',', &parts);
        int done = 0;
        if (parts.n == 2) {
            struct nvtr_s lbl = nvtr_trim(nvlr_cs(parts.v[1]));
            if (nvtr_starts(lbl, "%")) lbl = nvlr_sub(lbl, 1);
            const char *rep = only ? (nvlr_eqs(lbl, nvlr_cs(only)) ? to : NULL) : nvli_get(labels, lbl);
            if (rep) { nvtr_printf(&out, " %s, %%%s ", parts.v[0], rep); done = 1; }
        }
        if (!done) nvtr_put(&out, inner.p, inner.n);
        nvlr_free(&parts);
        nvtr_puts(&out, "]");
        rest = close + 1;
    }
    if (out.oom) { free(out.p); return NULL; }
    return out.p ? out.p : strdup("");
}

static int nvli_preceded_by_label(const struct nvtr_buf *out)
{
    struct nvtr_s s = nvtr_mk(out->p ? out->p : "", out->n);
    struct nvtr_s t = nvlr_trim_end(s);
    if (t.n == s.n) return 0;
    size_t i = t.n;
    while (i > 0 && !nvli_wsc(t.p[i - 1])) i--;
    return nvlr_eqs(nvtr_mk(t.p + i, t.n - i), nvlr_cs("label"));
}

/* rename_line */
static char *nvli_rename(const char *line, const struct nvli_map *values, const struct nvli_map *labels)
{
    struct nvtr_buf out = { 0 };
    struct nvtr_s bare;
    if (nvli_label(line, &bare) && 1) {
        /* rewrite_block_label_line */
        struct nvtr_s l = nvlr_cs(line), rest = nvtr_trim_start(l);
        const size_t ws = l.n - rest.n;
        const long colon = nvtr_chr(rest, ':');
        nvtr_put(&out, l.p, ws);
        const char *nb = nvli_get(labels, bare);
        if (nb) nvtr_puts(&out, nb); else nvtr_put(&out, bare.p, bare.n);
        nvtr_puts(&out, ":");
        /* rewrite_preds_comment */
        struct nvtr_s after = nvlr_sub(rest, (size_t)colon + 1);
        for (size_t i = 0; i < after.n;) {
            if (after.p[i] == '%') {
                size_t j = i + 1;
                while (j < after.n && nvli_namec(after.p[j])) j++;
                const char *rep = nvli_get(labels, nvtr_mk(after.p + i + 1, j - i - 1));
                if (rep) { nvtr_puts(&out, "%"); nvtr_puts(&out, rep); }
                else nvtr_put(&out, after.p + i, j - i);
                i = j;
                continue;
            }
            nvtr_put(&out, after.p + i, 1); i++;
        }
        if (out.oom) { free(out.p); return NULL; }
        return out.p ? out.p : strdup("");
    }
    const size_t n = strlen(line);
    for (size_t i = 0; i < n;) {
        if (line[i] == '%') {
            const size_t start = i;
            i++;
            while (i < n && nvli_namec(line[i])) i++;
            struct nvtr_s name = nvtr_mk(line + start, i - start), b2 = nvtr_mk(line + start + 1, i - start - 1);
            const char *rep;
            if (nvli_preceded_by_label(&out) && (rep = nvli_get(labels, b2))) { nvtr_puts(&out, "%"); nvtr_puts(&out, rep); }
            else if ((rep = nvli_get(values, name))) nvtr_puts(&out, rep);
            else nvtr_put(&out, name.p, name.n);
            continue;
        }
        nvtr_put(&out, line + i, 1); i++;
    }
    char *s1 = out.oom ? NULL : (out.p ? out.p : strdup(""));
    if (out.oom) free(out.p);
    if (!s1) return NULL;
    /* rename_bare_label_refs */
    if (labels->k.n && strstr(s1, "label ")) {
        struct nvtr_buf o2 = { 0 };
        const size_t m = strlen(s1);
        for (size_t i = 0; i < m;) {
            if (!strncmp(s1 + i, "label", 5) && (i == 0 || !nvli_namec(s1[i - 1])) && i + 5 < m && nvli_wsc(s1[i + 5])) {
                nvtr_puts(&o2, "label");
                size_t j = i + 5;
                while (j < m && nvli_wsc(s1[j])) { nvtr_put(&o2, s1 + j, 1); j++; }
                if (j < m && s1[j] != '%') {
                    const size_t s = j;
                    while (j < m && nvli_namec(s1[j])) j++;
                    const char *rep = nvli_get(labels, nvtr_mk(s1 + s, j - s));
                    if (rep) nvtr_puts(&o2, rep); else nvtr_put(&o2, s1 + s, j - s);
                }
                i = j;
                continue;
            }
            nvtr_put(&o2, s1 + i, 1); i++;
        }
        free(s1);
        s1 = o2.oom ? NULL : (o2.p ? o2.p : strdup(""));
        if (o2.oom) free(o2.p);
        if (!s1) return NULL;
    }
    if (labels->k.n && nvli_is_phi(s1)) { char *s2 = nvli_phi_arms(s1, NULL, NULL, labels); free(s1); s1 = s2; }
    return s1;
}

static size_t nvli_lead(const char *line) { size_t i = 0; while (line[i] && nvli_wsc(line[i])) i++; return i; }

/* collect_callee_locals: the values a body defines and its labels, in order, once each */
static void nvli_locals(const struct nvlr_list *body, struct nvlr_list *values, struct nvlr_list *labels)
{
    for (size_t i = 0; i < body->n; i++) {
        struct nvtr_s bare;
        if (nvli_label(body->v[i], &bare)) { if (!nvlr_has_s(labels, bare)) nvlr_add_s(labels, bare); continue; }
        struct nvtr_s t = nvtr_trim(nvlr_cs(body->v[i]));
        const long eq = nvtr_find(t, " = ");
        if (eq < 0) continue;
        struct nvtr_s lhs = nvtr_trim(nvtr_mk(t.p, (size_t)eq));
        if (nvtr_starts(lhs, "%") && !nvlr_has_s(values, lhs)) nvlr_add_s(values, lhs);
    }
}

static int nvli_single_block_leaf(const struct nvlr_list *body)
{
    size_t labels = 0, rets = 0;
    for (size_t i = 0; i < body->n; i++) {
        struct nvtr_s bare;
        if (nvli_label(body->v[i], &bare)) labels++;
        if (nvli_ret(body->v[i], NULL)) rets++;
        struct nvtr_s t = nvtr_trim_start(nvlr_cs(body->v[i]));
        if (nvtr_starts(t, "br ") || nvtr_starts(t, "switch ") || nvtr_starts(t, "indirectbr ") || nvtr_starts(t, "unreachable")) return 0;
    }
    return labels <= 1 && rets == 1;
}

/* the internal function the inline targets */
struct nvli_target { struct nvli_sig sig; struct nvlr_list body; };

/* inline_one with the caller's CFG kept (preserve_caller_cfg): body with the call at idx inlined; 0 when it is not */
static int nvli_inline_one(struct nvli *X, struct nvlr_list *body, size_t idx, const struct nvli_target *T, size_t *counter)
{
    struct nvlr_list want = { 0 };
    nvlr_add(&want, strdup(T->sig.name));
    struct nvli_call call;
    const int pc = nvli_parse_call(X, body->v[idx], &want, &call);
    nvlr_free(&want);
    if (!pc || X->decline || !call.callee || strcmp(call.callee, T->sig.name)) { nvli_call_free(&call); return 0; }
    if (T->sig.params.n != call.args.n) { nvli_call_free(&call); return 0; }
    struct nvlr_list nb = { 0 }, vals = { 0 }, labs = { 0 };
    struct nvli_map vm = { 0 }, lm = { 0 };
    int ok = 1;
    const int leaf = nvli_single_block_leaf(&T->body);
    char prefix[64];
    snprintf(prefix, sizeof prefix, ".inl%zu", *counter);
    (*counter)++;
    nvli_locals(&T->body, &vals, &labs);
    for (size_t i = 0; i < T->sig.params.n; i++) nvli_set(&vm, T->sig.params.v[i], strdup(call.args.v[i]));
    for (size_t i = 0; i < vals.n; i++) { struct nvtr_buf r = { 0 }; nvtr_printf(&r, "%%%s.%s", prefix, vals.v[i] + 1); nvli_set(&vm, vals.v[i], r.p); }
    for (size_t i = 0; i < T->sig.params.n; i++) nvli_set(&vm, T->sig.params.v[i], strdup(call.args.v[i]));
    if (leaf) {
        /* inline_single_block_leaf */
        struct nvlr_list repl = { 0 };
        char *returned = NULL; int have = 0;
        struct nvli_map none = { 0 };
        for (size_t i = 0; ok && i < T->body.n; i++) {
            struct nvtr_s bare;
            if (nvli_label(T->body.v[i], &bare)) continue;
            char *rv = NULL;
            const int r = nvli_ret(T->body.v[i], &rv);
            if (r) {
                free(returned);
                if (r == 2) { const char *m = nvli_get(&vm, nvlr_cs(rv)); returned = strdup(m ? m : rv); }
                else returned = strdup("");
                free(rv); have = 1;
                continue;
            }
            nvlr_add(&repl, nvli_rename(T->body.v[i], &vm, &none));
        }
        if (!have) ok = 0;
        if (ok) {
            for (size_t i = 0; i < idx; i++) nvlr_add(&nb, strdup(body->v[i]));
            for (size_t i = 0; i < repl.n; i++) nvlr_add(&nb, strdup(repl.v[i]));
            struct nvli_map rm = { 0 };
            if (call.result) {
                if (!returned[0]) ok = 0;
                else nvli_set(&rm, call.result, strdup(returned));
            }
            for (size_t i = idx + 1; ok && i < body->n; i++)
                nvlr_add(&nb, call.result ? nvli_rename(body->v[i], &rm, &none) : strdup(body->v[i]));
            nvli_map_free(&rm);
        }
        free(returned); nvlr_free(&repl);
    } else {
        char entry_label[96], cont_label[96];
        snprintf(entry_label, sizeof entry_label, "%s.entry", prefix);
        snprintf(cont_label, sizeof cont_label, "%s.cont", prefix);
        for (size_t i = 0; i < labs.n; i++) { struct nvtr_buf r = { 0 }; nvtr_printf(&r, "%s.%s", prefix, labs.v[i]); nvli_set(&lm, labs.v[i], r.p); }
        /* implicit_entry_block_id */
        {
            int labelled = 0, bad = 0;
            for (size_t i = 0; i < T->body.n; i++) {
                struct nvtr_s t = nvtr_trim(nvlr_cs(T->body.v[i]));
                if (!t.n || t.p[0] == ';') continue;
                struct nvtr_s bare;
                if (nvli_label(T->body.v[i], &bare)) labelled = 1;
                break;
            }
            uint32_t *ids = calloc(T->sig.params.n + 1, sizeof *ids); size_t nid = 0;
            for (size_t i = 0; !labelled && !bad && i < T->sig.params.n; i++) {
                const char *p = T->sig.params.v[i];
                if (p[0] != '%') { bad = 1; break; }
                uint32_t v;
                if (nvtr_u32(nvlr_cs(p + 1), &v)) ids[nid++] = v;
            }
            for (size_t i = 0; i < nid; i++) for (size_t j = i + 1; j < nid; j++) if (ids[j] < ids[i]) { uint32_t s = ids[i]; ids[i] = ids[j]; ids[j] = s; }
            for (size_t i = 0; i < nid; i++) if (ids[i] != i) bad = 1;
            if (!labelled && !bad) {
                char id[32]; snprintf(id, sizeof id, "%zu", nid);
                if (!nvli_get(&lm, nvlr_cs(id))) nvli_set(&lm, id, strdup(entry_label));
            }
            free(ids);
        }
        /* the callee's first line that is not empty or a comment: its own label, if it is one */
        struct nvtr_s explicit_entry = { 0 }; int has_explicit = 0;
        for (size_t i = 0; i < T->body.n; i++) {
            struct nvtr_s t = nvtr_trim(nvlr_cs(T->body.v[i]));
            if (!t.n || t.p[0] == ';') continue;
            has_explicit = nvli_label(T->body.v[i], &explicit_entry);
            break;
        }
        char *entry_target;
        if (has_explicit) { const char *m = nvli_get(&lm, explicit_entry); entry_target = m ? strdup(m) : nvlr_dup(explicit_entry); }
        else entry_target = strdup(entry_label);
        char *cur = strdup(entry_target);
        struct nvlr_list renamed = { 0 }, rvals = { 0 }, rblocks = { 0 };
        if (!has_explicit) { struct nvtr_buf r = { 0 }; nvtr_printf(&r, "%s:", entry_label); nvlr_add(&renamed, r.p); }
        for (size_t i = 0; i < T->body.n; i++) {
            const char *line = T->body.v[i];
            struct nvtr_s bare;
            if (nvli_label(line, &bare)) {
                const char *m = nvli_get(&lm, bare);
                free(cur); cur = m ? strdup(m) : nvlr_dup(bare);
                nvlr_add(&renamed, nvli_rename(line, &vm, &lm));
                continue;
            }
            char *rv = NULL;
            const int r = nvli_ret(line, &rv);
            if (r) {
                if (r == 2) { const char *m = nvli_get(&vm, nvlr_cs(rv)); nvlr_add(&rvals, strdup(m ? m : rv)); }
                else nvlr_add(&rvals, strdup(""));
                nvlr_add(&rblocks, strdup(cur));
                free(rv);
                struct nvtr_buf b = { 0 };
                nvtr_put(&b, line, nvli_lead(line)); nvtr_printf(&b, "br label %%%s", cont_label);
                nvlr_add(&renamed, b.p);
                continue;
            }
            nvlr_add(&renamed, nvli_rename(line, &vm, &lm));
        }
        /* enclosing_block_label of the lines before the call */
        char *bcall = NULL;
        for (size_t i = idx; i-- > 0;) { struct nvtr_s bare; if (nvli_label(body->v[i], &bare)) { bcall = nvlr_dup(bare); break; } }
        for (size_t i = 0; i < idx; i++)
            nvlr_add(&nb, bcall && nvli_is_phi(body->v[i]) ? nvli_phi_arms(body->v[i], bcall, cont_label, NULL) : strdup(body->v[i]));
        const char *call_line = body->v[idx];
        { struct nvtr_buf b = { 0 }; nvtr_put(&b, call_line, nvli_lead(call_line)); nvtr_printf(&b, "br label %%%s", entry_target); nvlr_add(&nb, b.p); }
        for (size_t i = 0; i < renamed.n; i++) nvlr_add(&nb, strdup(renamed.v[i]));
        { struct nvtr_buf b = { 0 }; nvtr_printf(&b, "%s:", cont_label); nvlr_add(&nb, b.p); }
        struct nvlr_list after = { 0 };
        for (size_t i = idx + 1; i < body->n; i++)
            nvlr_add(&after, bcall && nvli_is_phi(body->v[i]) ? nvli_phi_arms(body->v[i], bcall, cont_label, NULL) : strdup(body->v[i]));
        if (call.result) {
            size_t nonvoid = 0, first = 0;
            for (size_t i = 0; i < rvals.n; i++) if (rvals.v[i][0]) { if (!nonvoid) first = i; nonvoid++; }
            if (!nonvoid) ok = 0;
            else if (nonvoid == 1) {
                struct nvli_map rm = { 0 }, none = { 0 };
                nvli_set(&rm, call.result, strdup(rvals.v[first]));
                for (size_t i = 0; i < after.n; i++) { char *x = nvli_rename(after.v[i], &rm, &none); free(after.v[i]); after.v[i] = x; }
                nvli_map_free(&rm);
            } else {
                const char *ret_ty = call.ret_ty && call.ret_ty[0] ? call.ret_ty : T->sig.ret_ty;
                if (!ret_ty || !ret_ty[0]) ok = 0;
                else {
                    struct nvtr_buf b = { 0 };
                    nvtr_put(&b, call_line, nvli_lead(call_line));
                    nvtr_printf(&b, "%s = phi %s ", call.result, ret_ty);
                    int k = 0;
                    for (size_t i = 0; i < rvals.n; i++) if (rvals.v[i][0]) { nvtr_printf(&b, "%s[ %s, %%%s ]", k++ ? ", " : "", rvals.v[i], rblocks.v[i]); }
                    nvlr_add(&nb, b.p);
                }
            }
        }
        for (size_t i = 0; ok && i < after.n; i++) nvlr_add(&nb, strdup(after.v[i]));
        nvlr_free(&after); nvlr_free(&renamed); nvlr_free(&rvals); nvlr_free(&rblocks);
        free(bcall); free(cur); free(entry_target);
    }
    nvli_call_free(&call);
    nvli_map_free(&vm); nvli_map_free(&lm); nvlr_free(&vals); nvlr_free(&labs);
    if (nb.oom) X->oom = 1;
    if (!ok || nb.oom) { nvlr_free(&nb); return 0; }
    nvlr_free(body);
    *body = nb;
    return 1;
}

/* symbol_runs, is_run_symbol, lines_mention_symbol (ASCII lines) */
static int nvli_runs_contain(const struct nvlr_list *lines, const char *sym)
{
    const size_t sl = strlen(sym);
    for (size_t i = 0; i < lines->n; i++) {
        const char *l = lines->v[i];
        for (const char *p = strchr(l, '@'); p; ) {
            const char *e = p + 1;
            while (*e && nvli_namec(*e)) e++;
            if ((size_t)(e - p) == sl && !memcmp(p, sym, sl)) return 1;
            p = strchr(e, '@');
        }
    }
    return 0;
}
static int nvli_mentions(const struct nvlr_list *lines, const char *sym)
{
    const size_t sl = strlen(sym);
    for (size_t i = 0; i < lines->n; i++) {
        const char *l = lines->v[i];
        if (sym[0] == '@') {
            for (const char *p = strchr(l, '@'); p; p = strchr(p + 1, '@'))
                if (!strncmp(p, sym, sl) && !nvli_namec(p[sl])) return 1;
        } else {
            for (const char *p = strstr(l, sym); p; p = strstr(p + sl, sym))
                if (!nvli_namec(p[sl])) return 1;
        }
    }
    return 0;
}
static int nvli_run_symbol(const char *s) { if (s[0] != '@') return 0; for (const char *p = s + 1; *p; p++) if (!nvli_namec(*p)) return 0; return 1; }

/* drop_dead_internal_functions */
static void nvli_drop_dead(struct nvli_items *it)
{
    struct nvlr_list names = { 0 }, live = { 0 };
    for (size_t i = 0; i < it->n; i++) {
        struct nvli_sig s;
        if (it->v[i].func && nvli_def_header(it->v[i].header, &s)) { if (s.internal) nvlr_add(&names, strdup(s.name)); nvli_sig_free(&s); }
    }
    if (!names.n) { nvlr_free(&names); return; }
    for (int changed = 1; changed;) {
        changed = 0;
        for (size_t i = 0; i < it->n; i++) {
            char *self = NULL;
            if (it->v[i].func) {
                struct nvli_sig s;
                if (!nvli_def_header(it->v[i].header, &s)) continue;
                const int skip = s.internal && !s.static_init && !nvlr_has_s(&live, nvlr_cs(s.name));
                self = strdup(s.name);
                nvli_sig_free(&s);
                if (skip) { free(self); continue; }
            }
            for (size_t k = 0; k < names.n; k++) {
                if ((self && !strcmp(self, names.v[k])) || nvlr_has_s(&live, nvlr_cs(names.v[k]))) continue;
                const int m = nvli_run_symbol(names.v[k]) ? nvli_runs_contain(&it->v[i].body, names.v[k]) : nvli_mentions(&it->v[i].body, names.v[k]);
                if (m) { nvlr_add(&live, strdup(names.v[k])); changed = 1; }
            }
            free(self);
        }
    }
    size_t w = 0;
    for (size_t i = 0; i < it->n; i++) {
        int keep = 1;
        if (it->v[i].func) {
            struct nvli_sig s;
            if (nvli_def_header(it->v[i].header, &s)) { if (s.internal) keep = s.static_init || nvlr_has_s(&live, nvlr_cs(s.name)); nvli_sig_free(&s); }
        }
        if (keep) it->v[w++] = it->v[i];
        else { free(it->v[i].header); nvlr_free(&it->v[i].body); }
    }
    it->n = w;
    nvlr_free(&names); nvlr_free(&live);
}

/* next_inline_ordinal */
static size_t nvli_next_ordinal(const char *src)
{
    size_t next = 0;
    for (const char *p = strstr(src, ".inl"); p; p = strstr(p + 4, ".inl")) {
        const char *s = p + 4, *e = s;
        while (*e >= '0' && *e <= '9') e++;
        if (e > s && *e == '.') {
            size_t v = 0; int ok = 1;
            for (const char *q = s; q < e; q++) { if (v > (SIZE_MAX - 9) / 10) { ok = 0; break; } v = v * 10 + (size_t)(*q - '0'); }
            if (ok && v + 1 > next) next = v + 1;
        }
    }
    return next;
}

static char *nvli_render(const struct nvli_items *it, int trailing)
{
    struct nvtr_buf b = { 0 };
    int first = 1;
    for (size_t i = 0; i < it->n; i++) {
        if (it->v[i].func) { if (!first) nvtr_puts(&b, "\n"); nvtr_puts(&b, it->v[i].header); first = 0; }
        for (size_t k = 0; k < it->v[i].body.n; k++) { if (!first) nvtr_puts(&b, "\n"); nvtr_puts(&b, it->v[i].body.v[k]); first = 0; }
        if (it->v[i].func) { if (!first) nvtr_puts(&b, "\n"); nvtr_puts(&b, "}"); first = 0; }
    }
    if (trailing) nvtr_puts(&b, "\n");
    if (b.oom) { free(b.p); return NULL; }
    return b.p ? b.p : strdup("");
}

/* try_inline(source, Some(({consumer}, selected, None))): NULL when it gives None */
static char *nvli_try_inline(struct nvli *X, const char *src, const char *consumer, const char *selected)
{
    struct nvli_items it;
    if (!nvli_parse_items(src, &it)) return NULL;
    struct nvli_target T = { 0 };
    int have_func = 0, have_target = 0, fail = 0;
    for (size_t i = 0; i < it.n && !fail; i++) {
        if (!it.v[i].func) continue;
        have_func = 1;
        struct nvli_sig s;
        if (!nvli_def_header(it.v[i].header, &s)) { fail = 1; break; }
        int empty = 0;
        for (size_t k = 0; k < s.params.n; k++) if (!s.params.v[k][0]) empty = 1;
        if (s.internal && !strcmp(s.name, consumer) && !empty) {
            if (have_target) { nvli_sig_free(&T.sig); nvlr_free(&T.body); }
            T.sig = s; have_target = 1;
            for (size_t k = 0; k < it.v[i].body.n; k++) nvlr_add(&T.body, strdup(it.v[i].body.v[k]));
        } else nvli_sig_free(&s);
    }
    char *result = NULL;
    struct nvlr_list want = { 0 };
    if (!fail && have_func && have_target) nvlr_add(&want, strdup(consumer));
    if (want.n) {
        /* internal_callgraph_has_cycle: the target calling itself */
        int cycle = 0, any = 0;
        for (size_t k = 0; k < T.body.n && !cycle; k++) {
            struct nvli_call c;
            if (nvli_parse_call(X, T.body.v[k], &want, &c) && c.callee && !strcmp(c.callee, consumer)) cycle = 1;
            nvli_call_free(&c);
        }
        for (size_t i = 0; !cycle && i < it.n && !any; i++) {
            if (!it.v[i].func) continue;
            for (size_t k = 0; k < it.v[i].body.n && !any; k++) {
                struct nvli_call c;
                if (nvli_parse_call(X, it.v[i].body.v[k], &want, &c) && c.callee && !strcmp(c.callee, consumer)) any = 1;
                nvli_call_free(&c);
            }
        }
        if (!cycle && any && !X->decline) {
            size_t counter = nvli_next_ordinal(src);
            int none = 0;
            for (size_t i = 0; i < it.n && !none && !X->decline; i++) {
                if (!it.v[i].func) continue;
                struct nvli_sig s;
                if (!nvli_def_header(it.v[i].header, &s)) continue;   /* its body kept */
                nvli_sig_free(&s);
                /* inline_body_to_fixpoint with the selected pointer */
                for (size_t budget = 100000; !none && !X->decline;) {
                    size_t idx = (size_t)-1;
                    for (size_t k = 0; k < it.v[i].body.n && idx == (size_t)-1; k++) {
                        struct nvli_call c;
                        if (nvli_parse_call(X, it.v[i].body.v[k], &want, &c) && c.callee && !strcmp(c.callee, consumer) &&
                            nvlr_has_s(&c.args, nvlr_cs(selected)))
                            idx = k;
                        nvli_call_free(&c);
                    }
                    if (idx == (size_t)-1 || X->decline) break;
                    if (!nvli_inline_one(X, &it.v[i].body, idx, &T, &counter)) none = 1;
                    if (--budget == 0) none = 1;
                }
            }
            if (!none && !X->decline) {
                nvli_drop_dead(&it);
                const size_t sl = strlen(src);
                result = nvli_render(&it, sl && src[sl - 1] == '\n');
            }
        }
    }
    nvlr_free(&want);
    nvli_sig_free(&T.sig); nvlr_free(&T.body);
    nvli_free_items(&it);
    return result;
}

/* inline_direct_function_pointer_consumers: the text with every internal function a linked function is passed to
 * inlined, as the translator does; NULL with X->decline when this port does not follow it */
static char *nvli_inline_consumers(struct nvli *X, const char *text, const struct nvlr_list *direct)
{
    char *source = strdup(text);
    if (!source) { X->oom = 1; return NULL; }
    if (!direct->n) return source;
    for (unsigned round = 0; round < 10000; round++) {
        if (!nvli_ascii(source)) { X->decline = 1; free(source); return NULL; }
        struct nvli_items it;
        if (!nvli_parse_items(source, &it)) return source;
        struct nvlr_list internal = { 0 };
        for (size_t i = 0; i < it.n; i++) {
            struct nvli_sig s;
            if (it.v[i].func && nvli_def_header(it.v[i].header, &s)) { if (s.internal) nvlr_add(&internal, strdup(s.name)); nvli_sig_free(&s); }
        }
        char *consumer = NULL, *function = NULL;
        for (size_t i = 0; i < it.n && !consumer && !X->decline; i++) {
            if (!it.v[i].func) continue;
            for (size_t k = 0; k < it.v[i].body.n && !consumer && !X->decline; k++) {
                struct nvli_call c;
                if (nvli_parse_call(X, it.v[i].body.v[k], &internal, &c) && c.callee && nvlr_has_s(&internal, nvlr_cs(c.callee))) {
                    for (size_t a = 0; a < c.args.n && !function; a++)
                        if (nvlr_has_s(direct, nvlr_cs(c.args.v[a]))) function = strdup(c.args.v[a]);
                    if (function) consumer = strdup(c.callee);
                }
                nvli_call_free(&c);
            }
        }
        nvlr_free(&internal);
        nvli_free_items(&it);
        if (X->decline) { free(consumer); free(function); free(source); return NULL; }
        if (!consumer) return source;
        char *inlined = nvli_try_inline(X, source, consumer, function);
        free(consumer); free(function);
        if (X->decline) { free(inlined); free(source); return NULL; }
        if (!inlined) return source;
        if (!strcmp(inlined, source)) { free(inlined); return source; }
        free(source);
        source = inlined;
    }
    X->decline = 1;
    free(source);
    return NULL;
}

/* tools/test_link_refs.c only: link as if nothing were inlined, to see what the inliner changes */
static int nvlr_skip_inline_check;

/* meta::entry_name's test: the stage's root node names a function */
static int nvlr_has_entry(const char *ll, const char *stage)
{
    char needle[64];
    snprintf(needle, sizeof needle, "!air.%s = !{!", stage);
    uint64_t root = 0; int have_root = 0;
    struct nvlr_it it = nvlr_lines(ll, strlen(ll));
    struct nvtr_s line;
    while (!have_root && nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim(line);
        if (!nvtr_starts(t, needle)) continue;
        struct nvtr_s rest = nvlr_sub(t, strlen(needle));
        size_t d = 0;
        while (d < rest.n && rest.p[d] >= '0' && rest.p[d] <= '9') d++;
        if (!nvlr_u64(nvtr_mk(rest.p, d), &root) || root > UINT32_MAX) return 0;
        have_root = 1;
    }
    if (!have_root) return 0;
    /* collect_nodes: "!N = !{body}" or "!N = distinct !{body}", the last of an id kept */
    struct nvtr_s found = { 0 };
    int have = 0;
    it = nvlr_lines(ll, strlen(ll));
    while (nvlr_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim(line);
        if (!nvtr_starts(t, "!")) continue;
        struct nvtr_s rest = nvlr_sub(t, 1);
        long eq = nvtr_find(rest, " = !{");
        size_t pl = 5;
        if (eq < 0) { eq = nvtr_find(rest, " = distinct !{"); pl = 14; }
        uint64_t id;
        if (eq < 0 || !nvlr_u64(nvtr_mk(rest.p, (size_t)eq), &id) || id > UINT32_MAX || id != root) continue;
        found = nvlr_sub(rest, (size_t)eq + pl);
        if (found.n && found.p[found.n - 1] == '}') found.n--;
        have = 1;
    }
    if (!have) return 0;
    const long at = nvtr_chr(found, '@');
    if (at < 0) return 0;
    struct nvtr_s after = nvlr_sub(found, (size_t)at + 1);
    if (nvtr_starts(after, "\"")) {
        struct nvtr_s q;
        return nvlr_quoted(nvlr_sub(after, 1), &q) >= 0 && q.n > 0;
    }
    /* chars().take_while(alphanumeric (Unicode) or _ . $): an ASCII name byte or any non-ASCII byte starts one */
    return after.n && (nvlr_alnum((unsigned char)after.p[0]) || after.p[0] == '_' || after.p[0] == '.' || after.p[0] == '$' ||
                       (unsigned char)after.p[0] >= 0x80);
}

/* specialize_visible_function_references after its validate_linkage: the stubs rewritten, the modules the references
 * name appended (dedupe: append_dependency_module_dedupe, the runtime-table link's), then
 * inline_direct_function_pointer_consumers; *out (malloc'd), or the message (unprefixed) and NVMTL_LINK_REFS_ERROR, or
 * NVMTL_LINK_REFS_INLINE */
static int nvlr_refs_core(const char *ll, const struct nvlr_ref *refs, size_t n, int dedupe, char **out, struct nvtr_buf *msg)
{
    *out = NULL;
    /* authored: the map keeps the last reference of a symbol (validate_linkage refused a duplicate) */
    struct nvlr_link L = { .refs = refs, .nrefs = n };
    struct nvlr_list appended = { 0 };
    char *output = nvlr_rewrite_stubs(&L, ll, msg);
    while (output && L.npending) {
        const struct nvlr_ref *dep = L.pending[--L.npending];
        if (nvlr_has_s(&appended, nvlr_cs(dep->module))) continue;
        nvlr_add(&appended, strdup(dep->module));
        char *rew = nvlr_rewrite_stubs(&L, dep->module, msg);
        if (!rew) { free(output); output = NULL; break; }
        output = nvlr_append(output, rew, dedupe);
        free(rew);
    }
    int rc = NVMTL_LINK_REFS_OK;
    if (!output) {
        rc = NVMTL_LINK_REFS_ERROR;
    } else {
        struct nvlr_list direct = { 0 };
        for (size_t i = 0; i < L.used.n; i++) {
            struct nvtr_buf gm = { 0 };
            char *g = nvlr_llvm_global(nvlr_cs(L.used.v[i]), &gm);
            free(gm.p);
            nvlr_add(&direct, g);
        }
        if (direct.oom) rc = NVMTL_LINK_REFS_ERROR;
        else if (!nvlr_skip_inline_check) {
            struct nvli X = { 0 };
            char *inl = nvli_inline_consumers(&X, output, &direct);
            free(output);
            output = inl;
            if (X.decline) rc = NVMTL_LINK_REFS_INLINE;
            else if (!output || X.oom) rc = NVMTL_LINK_REFS_ERROR;
        }
        nvlr_free(&direct);
        if (rc == NVMTL_LINK_REFS_OK) *out = output;
        else free(output);
    }
    nvlr_free(&L.used); free(L.pending); nvlr_free(&appended);
    return rc;
}

/* specialize_linked_module with visible references only: the linked text (*out, malloc'd), or the translator's error
 * in err, or NVMTL_LINK_REFS_INLINE */
static int nvmtl_link_refs_text(const char *ll, const char *stage, const char *const *syms, const char *const *mods, size_t n,
                                char **out, char *err, size_t errlen)
{
    *out = NULL;
    struct nvtr_buf msg = { 0 };
    if (!nvlr_has_entry(ll, stage)) {
        nvtr_printf(&msg, "link: linked translation found no AIR %s entry", stage);
        nvlr_err(err, errlen, &msg);
        return NVMTL_LINK_REFS_ERROR;
    }
    struct nvlr_ref *refs = calloc(n ? n : 1, sizeof *refs);
    if (!refs) return NVMTL_LINK_REFS_ERROR;
    /* validate_linkage */
    for (size_t i = 0; i < n; i++) {
        refs[i].symbol = syms[i]; refs[i].module = mods[i];
        if (!nvlr_module_defines(mods[i], nvlr_cs(syms[i]))) {
            nvtr_puts(&msg, "link: linked module does not define authored visible function reference "); nvlr_debug(&msg, nvlr_cs(syms[i]));
            free(refs); nvlr_err(err, errlen, &msg); return NVMTL_LINK_REFS_ERROR;
        }
        for (size_t j = 0; j < i; j++)
            if (!strcmp(syms[j], syms[i])) {
                nvtr_puts(&msg, "link: duplicate authored visible function reference "); nvlr_debug(&msg, nvlr_cs(syms[i]));
                free(refs); nvlr_err(err, errlen, &msg); return NVMTL_LINK_REFS_ERROR;
            }
    }
    int rc = nvlr_refs_core(ll, refs, n, 0, out, &msg);
    if (rc == NVMTL_LINK_REFS_ERROR) {
        if (!msg.n) nvtr_puts(&msg, "link: out of memory");
        else {
            struct nvtr_buf m2 = { 0 };
            nvtr_puts(&m2, "link: "); nvtr_put(&m2, msg.p, msg.n);
            free(msg.p); msg = m2;
        }
        nvlr_err(err, errlen, &msg);
    } else {
        free(msg.p);
    }
    free(refs);
    return rc;
}

#endif
