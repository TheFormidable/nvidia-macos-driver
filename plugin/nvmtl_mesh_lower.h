/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * nvmtl_mesh_lower.h - mesh and object stages lowered to a kernel and a vertex function, in pure C (round 20): the
 * translator's mesh lowering (wrapper nvmtl_lower_mesh2: translator/src/mesh_lower.rs payload_len, record_stride,
 * lower_mesh_linked, lower_object, with round 20's named entry values) ported line for line, so a mesh pipeline's
 * kernels and vertex function are made without the translator on the AIR-to-NIR road. Its texts and layout are the
 * translator's byte for byte (tools/test_mesh_lower.c holds the two to that).
 *
 * Every error of the translator's, and where the translator would stop (a node it indexes and does not find), the port
 * declines (NVMTL_MESH_DECLINE: the plugin lowers with the translator, which gives its message), as it does a byte past
 * ASCII or a '\r'.
 */
#ifndef NVMTL_MESH_LOWER_H
#define NVMTL_MESH_LOWER_H
#include "nvmtl_tile_rewrite.h"   /* nvtr_buf, nvtr_s */
#include "nvmtl_fc_gates.h"       /* round 21: the gates of outputs a function constant decides */

#define NVMTL_MESH_OK 0
#define NVMTL_MESH_DECLINE 2
#define NVML_OUT_BUFFER 30u
#define NVML_PAYLOAD_BUFFER 29u
#define NVML_HEADER 64u
enum nvml_link { NVML_DIRECT, NVML_OBJECT, NVML_INDIRECT };

static uint32_t nvml_record_stride(uint32_t payload) { return 16 + ((payload + 15) & ~15u); }

/* ---- text helpers ---- */
static struct nvtr_s nvml_cs(const char *s) { return nvtr_mk(s, strlen(s)); }
static struct nvtr_s nvml_sub(struct nvtr_s s, size_t from) { return from <= s.n ? nvtr_mk(s.p + from, s.n - from) : nvtr_mk(s.p + s.n, 0); }
static struct nvtr_s nvml_trim_end(struct nvtr_s s) { while (s.n && nvtr_ws(s.p[s.n - 1])) s.n--; return s; }
static char *nvml_dup(struct nvtr_s s) { char *d = malloc(s.n + 1); if (d) { memcpy(d, s.p, s.n); d[s.n] = 0; } return d; }
static long nvml_find(struct nvtr_s s, const char *x) { return nvtr_find(s, x); }
static int nvml_digit(char c) { return c >= '0' && c <= '9'; }
/* str::parse::<u32> (an optional '+', digits, no overflow) */
static int nvml_u32(struct nvtr_s s, uint32_t *out)
{
    size_t i = s.n && s.p[0] == '+' ? 1 : 0;
    if (i >= s.n) return 0;
    uint64_t v = 0;
    for (; i < s.n; i++) { if (!nvml_digit(s.p[i])) return 0; v = v * 10 + (uint64_t)(s.p[i] - '0'); if (v > UINT32_MAX) return 0; }
    *out = (uint32_t)v; return 1;
}
/* Rust's str::lines */
struct nvml_it { const char *p, *end; };
static struct nvml_it nvml_lines(const char *s) { struct nvml_it it = { s, s + strlen(s) }; return it; }
static int nvml_next(struct nvml_it *it, struct nvtr_s *line)
{
    if (it->p >= it->end) return 0;
    const char *nl = memchr(it->p, '\n', (size_t)(it->end - it->p));
    const char *e = nl ? nl : it->end;
    line->p = it->p; line->n = (size_t)(e - it->p);
    if (nl && line->n && line->p[line->n - 1] == '\r') line->n--;
    it->p = nl ? nl + 1 : it->end;
    return 1;
}
/* str::replace (every occurrence, left to right) into a new string */
static char *nvml_replace(const char *text, const char *from, const char *to)
{
    struct nvtr_buf b = { 0 };
    const size_t fl = strlen(from);
    const char *p = text;
    for (;;) {
        const char *q = fl ? strstr(p, from) : NULL;
        if (!q) { nvtr_puts(&b, p); break; }
        nvtr_put(&b, p, (size_t)(q - p)); nvtr_puts(&b, to); p = q + fl;
    }
    if (b.oom) { free(b.p); return NULL; }
    return b.p ? b.p : strdup("");
}

/* ---- node_lines: "!N = body", the last of an id kept, sorted by id ---- */
struct nvml_node { uint32_t id; struct nvtr_s body; };
struct nvml_nodes { struct nvml_node *v; size_t n, cap; };
static const struct nvtr_s *nvml_node(const struct nvml_nodes *m, uint32_t id)
{
    for (size_t i = 0; i < m->n; i++) if (m->v[i].id == id) return &m->v[i].body;
    return NULL;
}
static int nvml_node_lines(const char *ll, struct nvml_nodes *m)
{
    struct nvml_it it = nvml_lines(ll);
    struct nvtr_s line;
    while (nvml_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        if (!t.n || t.p[0] != '!') continue;
        struct nvtr_s rest = nvml_sub(t, 1);
        const long eq = nvml_find(rest, " = ");
        if (eq < 0) continue;
        uint32_t id;
        if (!nvml_u32(nvtr_trim(nvtr_mk(rest.p, (size_t)eq)), &id)) continue;
        struct nvtr_s body = nvtr_trim(nvml_sub(rest, (size_t)eq + 3));
        size_t i = 0;
        while (i < m->n && m->v[i].id != id) i++;
        if (i == m->n) {
            if (m->n == m->cap) {
                size_t c = m->cap ? m->cap * 2 : 256;
                struct nvml_node *q = realloc(m->v, c * sizeof *q);
                if (!q) return 0;
                m->v = q; m->cap = c;
            }
            m->n++;
        }
        m->v[i].id = id; m->v[i].body = body;
    }
    return 1;
}
static uint32_t nvml_last_id(const struct nvml_nodes *m)
{
    uint32_t mx = 0; int any = 0;
    for (size_t i = 0; i < m->n; i++) if (!any || m->v[i].id > mx) { mx = m->v[i].id; any = 1; }
    return any ? mx : 0;
}
/* refs: every "!digits" (0 when a run does not fit u32: the translator's unwrap) */
static int nvml_refs(struct nvtr_s b, uint32_t *out, size_t cap, size_t *n)
{
    *n = 0;
    for (size_t i = 0; i < b.n;) {
        if (b.p[i] == '!' && i + 1 < b.n && nvml_digit(b.p[i + 1])) {
            size_t e = i + 1;
            while (e < b.n && nvml_digit(b.p[e])) e++;
            uint32_t v;
            if (!nvml_u32(nvtr_mk(b.p + i + 1, e - i - 1), &v)) return 0;
            if (*n < cap) out[*n] = v; else return 0;
            (*n)++;
            i = e;
        } else i++;
    }
    return 1;
}
/* quoted_after: the string after !"key", !" */
static int nvml_quoted_after(struct nvtr_s body, const char *key, struct nvtr_s *out)
{
    char pat[160];
    snprintf(pat, sizeof pat, "!\"%s\", !\"", key);
    const long at = nvml_find(body, pat);
    if (at < 0) return 0;
    struct nvtr_s rest = nvml_sub(body, (size_t)at + strlen(key) + 7);
    const long q = nvtr_chr(rest, '"');
    if (q < 0) return 0;
    *out = nvtr_mk(rest.p, (size_t)q);
    return 1;
}
/* first_int: the digits after the first "i32 " */
static int nvml_first_int(struct nvtr_s body, uint32_t *out)
{
    const long at = nvml_find(body, "i32 ");
    if (at < 0) return 0;
    struct nvtr_s r = nvml_sub(body, (size_t)at + 4);
    const long nx = nvml_find(r, "i32 ");
    if (nx >= 0) r.n = (size_t)nx;
    size_t d = 0;
    while (d < r.n && nvml_digit(r.p[d])) d++;
    return d > 0 && nvml_u32(nvtr_mk(r.p, d), out);
}
/* llvm_type: the LLVM type and byte size of a Metal attribute type name; 0 on its error */
static int nvml_llvm_type(struct nvtr_s name, struct nvtr_buf *ty, uint32_t *size)
{
    size_t i = 0;
    while (i < name.n && !nvml_digit(name.p[i])) i++;
    struct nvtr_s base = nvtr_mk(name.p, i);
    uint32_t n = 1;
    if (i < name.n && !nvml_u32(nvml_sub(name, i), &n)) return 0;
    const char *t; uint32_t sz;
    if (nvtr_eq(base, "float")) { t = "float"; sz = 4; }
    else if (nvtr_eq(base, "half")) { t = "half"; sz = 2; }
    else if (nvtr_eq(base, "int") || nvtr_eq(base, "uint")) { t = "i32"; sz = 4; }
    else if (nvtr_eq(base, "short") || nvtr_eq(base, "ushort")) { t = "i16"; sz = 2; }
    else if (nvtr_eq(base, "char") || nvtr_eq(base, "uchar")) { t = "i8"; sz = 1; }
    else return 0;
    if (n < 1 || n > 4 || n * sz > 16) return 0;
    if (ty) { if (n == 1) nvtr_puts(ty, t); else nvtr_printf(ty, "<%u x %s>", n, t); }
    if (size) *size = n * sz;
    return 1;
}
/* split_args: at depth-0 commas of ( [ < { , each part trimmed, an empty last part dropped */
struct nvml_parts { struct nvtr_s *v; size_t n, cap; int oom; };
static void nvml_parts_add(struct nvml_parts *p, struct nvtr_s s)
{
    if (p->n == p->cap) {
        size_t c = p->cap ? p->cap * 2 : 16;
        struct nvtr_s *q = realloc(p->v, c * sizeof *q);
        if (!q) { p->oom = 1; return; }
        p->v = q; p->cap = c;
    }
    p->v[p->n++] = s;
}
static void nvml_split_args(struct nvtr_s s, struct nvml_parts *out)
{
    out->n = 0;
    int d = 0;
    size_t start = 0;
    for (size_t i = 0; i < s.n; i++) {
        const char c = s.p[i];
        if (c == '(' || c == '[' || c == '<' || c == '{') d++;
        else if (c == ')' || c == ']' || c == '>' || c == '}') d--;
        if (c == ',' && d == 0) { nvml_parts_add(out, nvtr_trim(nvtr_mk(s.p + start, i - start))); start = i + 1; }
    }
    struct nvtr_s last = nvtr_trim(nvtr_mk(s.p + start, s.n - start));
    if (last.n) nvml_parts_add(out, last);
}
/* ty_val: an argument's type (its trailing noundef/nocapture/readonly/writeonly/nonnull dropped) and value (a splat
 * spelled out lane by lane); owned strings */
static int nvml_ty_val(struct nvtr_s arg, char **ty_out, char **val_out)
{
    arg = nvtr_trim(arg);
    long splat = nvml_find(arg, " splat (");
    if (splat >= 0 && !(arg.n && arg.p[arg.n - 1] == ')')) splat = -1;
    struct nvtr_s val;
    if (splat >= 0) val = nvml_sub(arg, (size_t)splat + 1);
    else if (arg.n && arg.p[arg.n - 1] == '>') {
        int d = 0; size_t start = 0;
        for (size_t i = arg.n; i-- > 0;) {
            if (arg.p[i] == '>') d++;
            else if (arg.p[i] == '<') { d--; if (d == 0) { start = i; break; } }
        }
        val = nvml_sub(arg, start);
    } else {
        const char *sp = NULL;
        for (size_t i = arg.n; i-- > 0;) if (arg.p[i] == ' ') { sp = arg.p + i; break; }
        val = sp ? nvtr_mk(sp + 1, (size_t)(arg.p + arg.n - sp - 1)) : arg;
    }
    struct nvtr_s ty = nvtr_trim(nvtr_mk(arg.p, arg.n - val.n));
    static const char *const attrs[5] = { "noundef", "nocapture", "readonly", "writeonly", "nonnull" };
    for (int a = 0; a < 5; a++) {
        const size_t k = strlen(attrs[a]);
        while (ty.n >= k && !memcmp(ty.p + ty.n - k, attrs[a], k)) ty = nvtr_trim(nvtr_mk(ty.p, ty.n - k));
    }
    if (splat >= 0 && ty.n && ty.p[0] == '<') {
        struct nvtr_s t1 = nvml_sub(ty, 1);
        const long x = nvml_find(t1, " x ");
        struct nvtr_s ns = nvtr_trim(x >= 0 ? nvtr_mk(t1.p, (size_t)x) : t1);
        /* usize parse: digits only (a '+' too) */
        uint32_t lanes;
        if (nvml_u32(ns, &lanes)) {
            struct nvtr_s inner = nvtr_trim(nvtr_mk(val.p + 7, val.n - 8));   /* "splat (" ... ")" */
            struct nvtr_buf v = { 0 };
            nvtr_puts(&v, "<");
            for (uint32_t i = 0; i < lanes; i++) { if (i) nvtr_puts(&v, ", "); nvtr_put(&v, inner.p, inner.n); }
            nvtr_puts(&v, ">");
            *ty_out = nvml_dup(ty); *val_out = v.oom ? NULL : (v.p ? v.p : strdup("<>"));
            if (v.oom) free(v.p);
            return *ty_out && *val_out;
        }
    }
    *ty_out = nvml_dup(ty); *val_out = nvml_dup(val);
    return *ty_out && *val_out;
}
/* bare_ptr_ty */
static char *nvml_bare_ptr_ty(const char *ty)
{
    const char *st = strchr(ty, '*');
    if (st) return nvml_dup(nvtr_mk(ty, (size_t)(st - ty) + 1));
    /* ty.split(' ').take(2).join(" ") */
    const char *sp1 = strchr(ty, ' ');
    if (!sp1) return strdup(ty);
    const char *sp2 = strchr(sp1 + 1, ' ');
    return nvml_dup(nvtr_mk(ty, sp2 ? (size_t)(sp2 - ty) : strlen(ty)));
}
/* paren_close */
static long nvml_paren_close(struct nvtr_s s, size_t open)
{
    int d = 0;
    for (size_t i = open; i < s.n; i++) {
        if (s.p[i] == '(') d++;
        else if (s.p[i] == ')') { d--; if (d == 0) return (long)i; }
    }
    return -1;
}
static void nvml_emit_load(struct nvtr_buf *o, int opaque, const char *name, const char *base, const char *off, const char *ty)
{
    if (opaque)
        nvtr_printf(o, "  %s.a = getelementptr inbounds i8, ptr addrspace(1) %s, i32 %s\n  %s = load %s, ptr addrspace(1) %s.a, align 4\n",
                    name, base, off, name, ty, name);
    else
        nvtr_printf(o, "  %s.a = getelementptr inbounds i8, i8 addrspace(1)* %s, i32 %s\n  %s.p = bitcast i8 addrspace(1)* %s.a to %s addrspace(1)*\n"
                       "  %s = load %s, %s addrspace(1)* %s.p, align 4\n", name, base, off, name, name, ty, name, ty, ty, name);
}
static void nvml_emit_atomic_max(struct nvtr_buf *o, int opaque, const char *ind, const char *name, const char *base, uint32_t off, const char *val)
{
    if (opaque)
        nvtr_printf(o, "%s%s.a = getelementptr inbounds i8, ptr addrspace(1) %s, i32 %u\n"
                       "%s%s = call i32 @air.atomic.global.max.u.i32(ptr addrspace(1) %s.a, i32 %s, i32 0, i32 2, i1 true)\n",
                    ind, name, base, off, ind, name, name, val);
    else
        nvtr_printf(o, "%s%s.a = getelementptr inbounds i8, i8 addrspace(1)* %s, i32 %u\n"
                       "%s%s.p = bitcast i8 addrspace(1)* %s.a to i32 addrspace(1)*\n"
                       "%s%s = call i32 @air.atomic.global.max.u.i32(i32 addrspace(1)* %s.p, i32 %s, i32 0, i32 2, i1 true)\n",
                    ind, name, base, off, ind, name, name, ind, name, name, val);
}
static const char *nvml_atomic_max_decl(int opaque)
{
    return opaque ? "declare i32 @air.atomic.global.max.u.i32(ptr addrspace(1) nocapture, i32, i32, i32, i1)\n"
                  : "declare i32 @air.atomic.global.max.u.i32(i32 addrspace(1)* nocapture, i32, i32, i32, i1)\n";
}
/* respell_object_barrier: flags with bit 16 (object data) take bit 1 (device) instead; owned, NULL on its error */
static char *nvml_respell_barrier(struct nvtr_s line)
{
    static const char *const callees[2] = { "@air.wg.barrier(i32 ", "@air.simdgroup.barrier(i32 " };
    for (int c = 0; c < 2; c++) {
        const long at = nvml_find(line, callees[c]);
        if (at < 0) continue;
        const size_t s = (size_t)at + strlen(callees[c]);
        const long cm = nvtr_chr(nvml_sub(line, s), ',');
        if (cm < 0) return NULL;
        const size_t e = s + (size_t)cm;
        uint32_t f;
        if (!nvml_u32(nvtr_trim(nvtr_mk(line.p + s, e - s)), &f)) return NULL;
        if (f & 16) {
            struct nvtr_buf b = { 0 };
            nvtr_put(&b, line.p, s); nvtr_printf(&b, "%u", (f & ~16u) | 1u); nvtr_put(&b, line.p + e, line.n - e);
            if (b.oom) { free(b.p); return NULL; }
            return b.p;
        }
    }
    return nvml_dup(line);
}
/* implicit_entry_label: how many parameters are numbered values */
static size_t nvml_implicit_entry_label(const struct nvml_parts *params)
{
    size_t n = 0;
    for (size_t i = 0; i < params->n; i++) {
        char *t = NULL, *v = NULL;
        if (!nvml_ty_val(params->v[i], &t, &v)) { free(t); free(v); continue; }
        int numbered = strlen(v) > 1 && v[0] == '%';
        for (const char *q = v + 1; numbered && *q; q++) if (!nvml_digit(*q)) numbered = 0;
        n += (size_t)numbered;
        free(t); free(v);
    }
    return n;
}

/* entry_arg_list_span: the second "!N" after "@entry," in the line, which must be the argument list */
static int nvml_arg_list_span(struct nvtr_s line, const char *entry, uint32_t arg_list, size_t *a0, size_t *a1)
{
    char at[512];
    if ((size_t)snprintf(at, sizeof at, "@%s,", entry) >= sizeof at) return 0;
    const long from = nvml_find(line, at);
    if (from < 0) return 0;
    int k = 0;
    for (size_t i = (size_t)from; i < line.n;) {
        if (line.p[i] == '!' && i + 1 < line.n && nvml_digit(line.p[i + 1])) {
            size_t e = i + 1;
            while (e < line.n && nvml_digit(line.p[e])) e++;
            if (k == 1) {
                uint32_t v;
                if (!nvml_u32(nvtr_mk(line.p + i + 1, e - i - 1), &v) || v != arg_list) return 0;
                *a0 = i; *a1 = e;
                return 1;
            }
            k++;
            i = e;
        } else i++;
    }
    return 0;
}
/* the stage list's node for the entry ("!air.mesh = ..." etc.), its body, and its argument list's id */
static int nvml_entry_node(const char *ll, const struct nvml_nodes *nodes, const char *list_prefix, const char *entry,
                           uint32_t *fnode, uint32_t *arg_list)
{
    char at[512];
    if ((size_t)snprintf(at, sizeof at, "@%s,", entry) >= sizeof at) return 0;
    struct nvml_it it = nvml_lines(ll);
    struct nvtr_s line;
    int found = 0;
    while (!found && nvml_next(&it, &line)) {
        if (!nvtr_starts(line, list_prefix)) continue;
        uint32_t r[256]; size_t nr;
        if (!nvml_refs(line, r, 256, &nr)) return 0;
        for (size_t i = 0; i < nr && !found; i++) {
            const struct nvtr_s *b = nvml_node(nodes, r[i]);
            if (b && nvml_find(*b, at) >= 0) { *fnode = r[i]; found = 1; }
        }
        break;   /* the first such line (find) */
    }
    if (!found) return 0;
    const struct nvtr_s *fb = nvml_node(nodes, *fnode);
    struct nvtr_s tail = nvml_sub(*fb, (size_t)nvml_find(*fb, at));
    uint32_t r[64]; size_t nr;
    if (!nvml_refs(tail, r, 64, &nr) || nr < 2) return 0;
    *arg_list = r[1];
    return 1;
}

/* payload_len: the [[payload]] argument's air.arg_type_size, 0 without one; 0 on its error */
static int nvml_payload_len(const char *ll, const char *entry, uint32_t *out)
{
    *out = 0;
    struct nvml_nodes nodes = { 0 };
    if (!nvml_node_lines(ll, &nodes)) return 0;
    char at[512];
    snprintf(at, sizeof at, "@%s,", entry);
    /* the lines that start "!air.mesh = " or "!air.object = ", their refs in order, the first naming the entry */
    uint32_t fnode = 0; int found = 0;
    struct nvml_it it = nvml_lines(ll);
    struct nvtr_s line;
    while (!found && nvml_next(&it, &line)) {
        if (!nvtr_starts(line, "!air.mesh = ") && !nvtr_starts(line, "!air.object = ")) continue;
        uint32_t r[256]; size_t nr;
        if (!nvml_refs(line, r, 256, &nr)) { free(nodes.v); return 0; }
        for (size_t i = 0; i < nr && !found; i++) {
            const struct nvtr_s *b = nvml_node(&nodes, r[i]);
            if (b && nvml_find(*b, at) >= 0) { fnode = r[i]; found = 1; }
        }
    }
    int ok = found;
    uint32_t arg_list = 0;
    if (ok) {
        const struct nvtr_s *fb = nvml_node(&nodes, fnode);
        uint32_t r[64]; size_t nr;
        ok = nvml_refs(nvml_sub(*fb, (size_t)nvml_find(*fb, at)), r, 64, &nr) && nr >= 2;
        if (ok) arg_list = r[1];
    }
    const struct nvtr_s *al = ok ? nvml_node(&nodes, arg_list) : NULL;
    uint32_t args[256]; size_t na = 0;
    if (!al || !nvml_refs(*al, args, 256, &na)) ok = 0;
    for (size_t i = 0; ok && i < na; i++) {
        const struct nvtr_s *b = nvml_node(&nodes, args[i]);
        if (!b) { ok = 0; break; }
        if (nvml_find(*b, "!\"air.payload\"") < 0) continue;
        const long k = nvml_find(*b, "!\"air.arg_type_size\", i32 ");
        if (k < 0) { ok = 0; break; }
        struct nvtr_s r = nvml_sub(*b, (size_t)k + strlen("!\"air.arg_type_size\", i32 "));
        const long nx = nvml_find(r, "!\"air.arg_type_size\", i32 ");
        if (nx >= 0) r.n = (size_t)nx;
        size_t d = 0;
        while (d < r.n && nvml_digit(r.p[d])) d++;
        ok = d > 0 && nvml_u32(nvtr_mk(r.p, d), out);
        break;
    }
    free(nodes.v);
    return ok;
}

/* the translator's format!: "{name}" by name, "{}" the positional arguments in order, "{{" and "}}" braces */
struct nvml_kv { const char *k, *v; };
static void nvml_fmt(struct nvtr_buf *o, const char *tpl, const struct nvml_kv *kv, const char *const *pos)
{
    size_t np = 0;
    for (const char *p = tpl; *p;) {
        if (p[0] == '{' && p[1] == '{') { nvtr_puts(o, "{"); p += 2; continue; }
        if (p[0] == '}' && p[1] == '}') { nvtr_puts(o, "}"); p += 2; continue; }
        if (p[0] == '{') {
            const char *e = strchr(p, '}');
            if (!e) { o->oom = 1; return; }
            const size_t n = (size_t)(e - p - 1);
            if (!n) { nvtr_puts(o, pos && pos[np] ? pos[np] : ""); if (!pos || !pos[np]) o->oom = 1; else np++; }
            else {
                int found = 0;
                for (const struct nvml_kv *a = kv; a && a->k; a++)
                    if (strlen(a->k) == n && !memcmp(a->k, p + 1, n)) { nvtr_puts(o, a->v); found = 1; break; }
                if (!found) o->oom = 1;
            }
            p = e + 1;
            continue;
        }
        const char *q = p;
        while (*q && *q != '{' && *q != '}') q++;
        if (q == p) { nvtr_put(o, p, 1); p++; continue; }
        nvtr_put(o, p, (size_t)(q - p));
        p = q;
    }
}
/* a number as text, in one of the caller's buffers */
#define NVML_U(buf, x) (snprintf((buf), sizeof (buf), "%u", (unsigned)(x)), (const char *)(buf))
#define NVML_Z(buf, x) (snprintf((buf), sizeof (buf), "%zu", (size_t)(x)), (const char *)(buf))

/* an attribute of the mesh vertex or primitive */
struct nvml_attr { char *generated, *type_name, *arg_name; uint32_t slot; };
static void nvml_attrs_free(struct nvml_attr *a, size_t n) { for (size_t i = 0; i < n; i++) { free(a[i].generated); free(a[i].type_name); free(a[i].arg_name); } free(a); }
/* the attribute lists' entries (vertex: kind "air.mesh_vertex_data", default name "attr"; primitive: ...) */
static int nvml_attr_of(struct nvtr_s b, const char *dflt, struct nvml_attr *a)
{
    memset(a, 0, sizeof *a);
    if (!nvml_first_int(b, &a->slot)) return 0;
    const long g = nvml_find(b, "!\"generated(");
    if (g < 0) return 0;
    struct nvtr_s r = nvml_sub(b, (size_t)g + strlen("!\"generated("));
    const long nx = nvml_find(r, "!\"generated(");
    if (nx >= 0) r.n = (size_t)nx;
    const long q = nvtr_chr(r, '"');
    struct nvtr_buf gb = { 0 };
    nvtr_puts(&gb, "generated("); nvtr_put(&gb, r.p, q >= 0 ? (size_t)q : 0);
    a->generated = gb.p;
    struct nvtr_s tn, an;
    if (!nvml_quoted_after(b, "air.arg_type_name", &tn)) return 0;
    a->type_name = nvml_dup(tn);
    a->arg_name = nvml_quoted_after(b, "air.arg_name", &an) ? nvml_dup(an) : strdup(dflt);
    return a->generated && a->type_name && a->arg_name;
}

struct nvml_layout { uint32_t nv, np, k, vs, ps, idx_off, block; };
struct nvml_held { int have; uint32_t node; size_t index; char *tn; };

/* Round 21 (lower_mesh_linked_fc): an output gated by a function constant, decided by the pipeline's constants as the
 * translator's specialize_air_function_constants_unfolded decides it (nvmtl_fc_gates.h): the disabled outputs' slots
 * (vertex and primitive data) and built-in roles, whose writes are dropped */
struct nvml_drops { uint32_t v[256], p[256]; size_t nv, np; struct nvtr_s role[512]; size_t nr; };
static int nvml_is_gated(struct nvtr_s b) { return nvtr_starts(b, "!{!\"air.function_constant\""); }
/* the body an output is lowered from: 1 and *out (*own malloc'd when rewritten), 0 disabled (recorded in d), -1 decline
 * (the translator's error) */
static int nvml_gate_body(struct nvfg *g, struct nvtr_s orig, const char *data_role, int prim, struct nvml_drops *d, struct nvtr_s *out,
                          char **own)
{
    static const char marker[] = "!\"air.function_constant\"";
    *out = orig; *own = NULL;
    if (!nvml_is_gated(orig)) return 1;
    const int v = nvfg_gate(g, nvfg_mk(orig.p, orig.n));
    const long start = nvml_find(orig, marker);
    struct nvtr_s after = nvml_sub(orig, (size_t)start + strlen(marker));
    const long next = nvml_find(after, "!\"air.");
    if (v == 0) {
        /* specialize_function_constant_metadata: "air.function_constant_disabled"; its role, and a data output's slot */
        if (next < 0) return -1;
        struct nvtr_s role = nvml_sub(after, (size_t)next + 6);
        const long q = nvtr_chr(role, '"');
        if (q < 0) return -1;
        role.n = (size_t)q;
        if (nvtr_eq(role, data_role)) {
            uint32_t slot;
            if (!nvml_first_int(orig, &slot)) return -1;
            if (prim) { if (d->np == 256) return -1; d->p[d->np++] = slot; }
            else { if (d->nv == 256) return -1; d->v[d->nv++] = slot; }
        } else {
            if (d->nr == 512) return -1;
            d->role[d->nr++] = role;
        }
        return 0;
    }
    if (v == 1 && next >= 0) {
        /* the gate removed: the text before the marker, then from the next role on */
        struct nvtr_buf b = { 0 };
        nvtr_put(&b, orig.p, (size_t)start);
        nvtr_put(&b, after.p + next, after.n - (size_t)next);
        if (b.oom) { free(b.p); return -1; }
        *own = b.p;
        *out = nvtr_mk(b.p, b.n);
    }
    return 1;
}
/* the write of an output the constants disabled */
static int nvml_dropped(const struct nvml_drops *d, struct nvtr_s name, const char *slot_arg)
{
    uint32_t slot;
    if (nvtr_starts(name, "air.set_vertex_data_mesh") || nvtr_starts(name, "air.set_primitive_data_mesh")) {
        const int prim = nvtr_starts(name, "air.set_primitive_data_mesh");
        if (!slot_arg || !nvml_u32(nvml_cs(slot_arg), &slot)) return 0;
        for (size_t i = 0; i < (prim ? d->np : d->nv); i++) if ((prim ? d->p : d->v)[i] == slot) return 1;
        return 0;
    }
    for (size_t i = 0; i < d->nr; i++) {
        struct nvtr_s r = name;
        if (!nvtr_starts(r, "air.set_")) continue;
        r = nvml_sub(r, 8);
        if (r.n < d->role[i].n || memcmp(r.p, d->role[i].p, d->role[i].n)) continue;
        r = nvml_sub(r, d->role[i].n);
        if (!nvtr_starts(r, "_mesh")) continue;
        r = nvml_sub(r, 5);
        if (!r.n || r.p[0] == '.') return 1;
    }
    return 0;
}

/* round 20's name_numbered_values: the entry's numbered values and blocks named (%N -> %m2v.vN, N: -> m2v.vN:) */
static void nvml_rename_numbered(struct nvtr_buf *o, struct nvtr_s line)
{
    const size_t lead = line.n - nvtr_trim_start(line).n;
    size_t digits = 0;
    while (lead + digits < line.n && nvml_digit(line.p[lead + digits])) digits++;
    size_t i = 0, from = 0;
    if (digits > 0 && lead + digits < line.n && line.p[lead + digits] == ':') {
        nvtr_put(o, line.p, lead); nvtr_puts(o, "m2v.v");
        i = from = lead;
    }
    int quoted = 0;
    for (; i < line.n; i++) {
        const char c = line.p[i];
        if (c == '"') quoted = !quoted;
        else if (!quoted && c == '%' && i + 1 < line.n && nvml_digit(line.p[i + 1])) {
            const char b = i ? line.p[i - 1] : 0;
            if (i == 0 || !(nvml_digit(b) || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || b == '_' || b == '.' || b == '$' || b == '-' || b == '%')) {
                nvtr_put(o, line.p + from, i - from); nvtr_puts(o, "%m2v.v"); from = i + 1;
            }
        }
    }
    nvtr_put(o, line.p + from, line.n - from);
}
static char *nvml_name_numbered(const char *text, const char *entry)
{
    char head[600];
    snprintf(head, sizeof head, "@%s(", entry);
    struct nvtr_buf o = { 0 };
    int inside = 0;
    struct nvml_it it = nvml_lines(text);
    struct nvtr_s line;
    while (nvml_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        if (!inside && nvtr_starts(t, "define ") && nvml_find(t, head) >= 0) {
            inside = !(t.n && t.p[t.n - 1] == '}');
            nvml_rename_numbered(&o, line); nvtr_puts(&o, "\n");
            continue;
        }
        if (inside) { nvml_rename_numbered(&o, line); if (nvtr_eq(t, "}")) inside = 0; }
        else nvtr_put(&o, line.p, line.n);
        nvtr_puts(&o, "\n");
    }
    if (o.oom) { free(o.p); return NULL; }
    return o.p ? o.p : strdup("");
}

/* lower_mesh_linked; kernel and vertex text (malloc'd), or NVMTL_MESH_DECLINE */
static int nvml_lower_mesh(const char *ll, const char *entry, enum nvml_link link, uint32_t rs, uint32_t cap, const uint32_t *fc_index,
                           const uint32_t *fc_size, const uint8_t *const *fc_payload, size_t nfc, char **kout, char **vout,
                           struct nvml_layout *lay, uint32_t *tr_out)
{
    *kout = *vout = NULL;
    const int linked = link != NVML_DIRECT;
    if (linked && (rs < 16 || rs % 16 || cap == 0)) return NVMTL_MESH_DECLINE;
    struct nvfg gates;
    memset(&gates, 0, sizeof gates);
    struct nvml_drops *drops = calloc(1, sizeof *drops);
    if (!drops) return NVMTL_MESH_DECLINE;
    const int opaque = strstr(ll, "ptr addrspace(7)") != NULL;
    const char *mesh_ty = opaque ? "ptr addrspace(7)" : "%struct._mesh_t addrspace(7)*";
    const char *out_ty = opaque ? "ptr addrspace(1)" : "i8 addrspace(1)*";
    struct nvml_nodes nodes = { 0 };
    struct nvml_attr *vattrs = NULL, *pattrs = NULL; size_t nva = 0, npa = 0;
    struct nvml_held held[2] = { { 0 } };
    char *retyped = NULL, *mesh_value = NULL, *prologue = NULL;
    struct nvtr_buf out = { 0 }, kernel = { 0 }, v = { 0 };
    struct nvml_parts params = { 0 };
    int rc = NVMTL_MESH_DECLINE;
    char at[512];
    if ((size_t)snprintf(at, sizeof at, "@%s,", entry) >= sizeof at || !nvml_node_lines(ll, &nodes)) goto done;
    uint32_t fnode, arg_list;
    if (!nvml_entry_node(ll, &nodes, "!air.mesh = ", entry, &fnode, &arg_list)) goto done;
    const struct nvtr_s *al = nvml_node(&nodes, arg_list);
    uint32_t args[256]; size_t na;
    if (!al || !nvml_refs(*al, args, 256, &na)) goto done;
    int have_mesh = 0, have_payload = 0;
    uint32_t mesh_node = 0, mesh_index = 0, payload_node = 0; size_t payload_index = 0;
    struct nvtr_s mesh_body = { 0 };
    for (size_t i = 0; i < na; i++) {
        const struct nvtr_s *b = nvml_node(&nodes, args[i]);
        if (!b) goto done;
        if (nvml_find(*b, "!\"air.payload\"") >= 0) {
            uint32_t pi;
            if (link != NVML_OBJECT || !nvml_first_int(*b, &pi)) goto done;
            have_payload = 1; payload_node = args[i]; payload_index = pi;
        }
        if (linked && (nvml_find(*b, "!\"air.thread_position_in_grid\"") >= 0 || nvml_find(*b, "!\"air.threads_per_grid\"") >= 0)) goto done;
        if (nvml_find(*b, "!\"air.buffer\"") >= 0 && nvml_find(*b, "!\"air.location_index\"") >= 0) {
            const long k = nvml_find(*b, "!\"air.location_index\", i32 ");
            if (k >= 0) {
                struct nvtr_s r = nvml_sub(*b, (size_t)k + strlen("!\"air.location_index\", i32 "));
                const long nx = nvml_find(r, "!\"air.location_index\", i32 ");
                if (nx >= 0) r.n = (size_t)nx;
                uint32_t loc;
                if (nvml_u32(nvtr_trim(nvtr_first(r, ',')), &loc) && (loc == NVML_OUT_BUFFER || (linked && loc == NVML_PAYLOAD_BUFFER))) goto done;
            }
        }
        static const char *const gk[2] = { "!\"air.threadgroup_position_in_grid\"", "!\"air.threadgroups_per_grid\"" };
        for (int h = 0; h < 2; h++) {
            if (nvml_find(*b, gk[h]) < 0) continue;
            struct nvtr_s tn;
            uint32_t ix;
            if (!nvml_quoted_after(*b, "air.arg_type_name", &tn)) goto done;
            if (!nvtr_eq(tn, "uint") && !nvtr_eq(tn, "uint2") && !nvtr_eq(tn, "uint3")) goto done;
            if (!nvml_first_int(*b, &ix)) goto done;
            free(held[h].tn);
            held[h].have = 1; held[h].node = args[i]; held[h].index = ix; held[h].tn = nvml_dup(tn);
            if (!held[h].tn) goto done;
        }
        if (nvml_find(*b, "!\"air.mesh\"") >= 0) {
            if (!nvml_first_int(*b, &mesh_index)) goto done;
            have_mesh = 1; mesh_node = args[i]; mesh_body = *b;
        }
    }
    if (!have_mesh) goto done;
    uint32_t mrefs[64]; size_t nmr;
    if (!nvml_refs(mesh_body, mrefs, 64, &nmr) || !nmr) goto done;
    const struct nvtr_s *tb = nvml_node(&nodes, mrefs[0]);
    if (!tb || nvml_find(*tb, "!\"air.mesh_type_info\"") < 0) goto done;
    uint32_t tr2[64]; size_t ntr;
    if (!nvml_refs(*tb, tr2, 64, &ntr) || ntr < 2) goto done;
    const uint32_t vlist = tr2[0], plist = tr2[1];
    uint32_t ints[2]; size_t nints = 0;
    for (long at2 = nvml_find(*tb, "i32 "); at2 >= 0 && nints < 2;) {
        struct nvtr_s r = nvml_sub(*tb, (size_t)at2 + 4);
        size_t d = 0;
        while (d < r.n && nvml_digit(r.p[d])) d++;
        uint32_t x;
        if (d && nvml_u32(nvtr_mk(r.p, d), &x)) ints[nints++] = x;
        const long nx = nvml_find(r, "i32 ");
        at2 = nx < 0 ? -1 : (long)((size_t)(r.p - tb->p) + (size_t)nx);
    }
    if (nints < 2) goto done;
    const uint32_t nv = ints[0], np = ints[1];
    uint32_t k;
    if (nvml_find(*tb, "!\"air.triangle\"") >= 0) k = 3;
    else if (nvml_find(*tb, "!\"air.line\"") >= 0) k = 2;
    else if (nvml_find(*tb, "!\"air.point\"") >= 0) k = 1;
    else goto done;
    {
        const struct nvtr_s *vl = nvml_node(&nodes, vlist), *pl = nvml_node(&nodes, plist);
        uint32_t r[256]; size_t nr;
        /* round 21: a gated output reads the constants (the translator's specialization of ll; its error declines) */
        {
            uint32_t rv[256], rp[256]; size_t nrv = 0, nrp = 0;
            int gated = 0;
            if (vl && nvml_refs(*vl, rv, 256, &nrv))
                for (size_t i = 0; i < nrv; i++) { const struct nvtr_s *b = nvml_node(&nodes, rv[i]); gated |= b && nvml_is_gated(*b); }
            if (pl && nvml_refs(*pl, rp, 256, &nrp))
                for (size_t i = 0; i < nrp; i++) { const struct nvtr_s *b = nvml_node(&nodes, rp[i]); gated |= b && nvml_is_gated(*b); }
            if (gated) {
                nvfg_run(&gates, ll, fc_index, fc_size, fc_payload, nfc);
                if (!gates.run) goto done;
            }
        }
        if (!vl || !nvml_refs(*vl, r, 256, &nr)) goto done;
        vattrs = calloc(nr ? nr : 1, sizeof *vattrs);
        if (!vattrs) goto done;
        int have_pos = 0;
        for (size_t i = 0; i < nr; i++) {
            const struct nvtr_s *b0 = nvml_node(&nodes, r[i]);
            if (!b0) goto done;
            struct nvtr_s bb; char *own = NULL;
            const int gk = nvml_gate_body(&gates, *b0, "mesh_vertex_data", 0, drops, &bb, &own);
            if (gk < 0) goto done;
            if (gk == 0) continue;
            const struct nvtr_s *b = &bb;
            int ok = 1;
            if (nvtr_starts(*b, "!{!\"air.position\"")) have_pos = 1;
            else if (nvtr_starts(*b, "!{!\"air.mesh_vertex_data\"")) ok = nvml_attr_of(*b, "attr", &vattrs[nva++]);
            else ok = 0;
            free(own);
            if (!ok) goto done;
        }
        if (!have_pos) goto done;
        if (!pl || !nvml_refs(*pl, r, 256, &nr)) goto done;
        pattrs = calloc(nr ? nr : 1, sizeof *pattrs);
        if (!pattrs) goto done;
        for (size_t i = 0; i < nr; i++) {
            const struct nvtr_s *b0 = nvml_node(&nodes, r[i]);
            if (!b0) goto done;
            struct nvtr_s bb; char *own = NULL;
            const int gk = nvml_gate_body(&gates, *b0, "mesh_primitive_data", 1, drops, &bb, &own);
            if (gk < 0) goto done;
            if (gk == 0) continue;
            const struct nvtr_s *b = &bb;
            const int ok = nvtr_starts(*b, "!{!\"air.mesh_primitive_data\"") && nvml_attr_of(*b, "prim", &pattrs[npa++]);
            free(own);
            if (!ok) goto done;
        }
    }
    for (size_t i = 0; i < nva; i++) if (!nvml_llvm_type(nvml_cs(vattrs[i].type_name), NULL, NULL)) goto done;
    for (size_t i = 0; i < npa; i++) if (!nvml_llvm_type(nvml_cs(pattrs[i].type_name), NULL, NULL)) goto done;
    const uint32_t vs = 16 * (1 + (uint32_t)nva), ps = 16 * (uint32_t)npa;
    const uint32_t idx_off = 16 + nv * vs + np * ps;
    const uint32_t block = (idx_off + np * k * 4 + 15) & ~15u;
    *lay = (struct nvml_layout){ nv, np, k, vs, ps, idx_off, block };
    const uint32_t tr = linked ? NVML_HEADER + block : 0, pk = np * k;
    *tr_out = tr;
    {
        char *r1 = nvml_replace(ll, mesh_ty, out_ty);
        if (r1 && link == NVML_OBJECT) { retyped = nvml_replace(r1, "addrspace(6)", "addrspace(1)"); free(r1); }
        else retyped = r1;
        if (!retyped) goto done;
    }
    char nb[16][32];
    int in_entry = 0;
    size_t nparams = 0, entry_num = 0, c = 0;
    struct nvml_it it = nvml_lines(retyped);
    struct nvtr_s line;
    while (nvml_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        struct nvtr_s ind = nvtr_mk(line.p, line.n - t.n);
        if (prologue) {
            struct nvtr_s before = nvtr_first(t, ';');
            const int label = !(t.n && t.p[0] == ';') && nvml_trim_end(before).n && nvml_trim_end(before).p[nvml_trim_end(before).n - 1] == ':';
            char *pg = prologue; prologue = NULL;
            if (label) { nvtr_put(&out, line.p, line.n); nvtr_puts(&out, "\n"); nvtr_puts(&out, pg); free(pg); continue; }
            nvtr_printf(&out, "%zu:\n", entry_num); nvtr_puts(&out, pg); free(pg);
        }
        if (nvtr_starts(t, "declare ") && nvml_find(t, "@air.set_") >= 0 && (nvml_find(t, "_mesh(") >= 0 || nvml_find(t, "_mesh.") >= 0)) continue;
        char head[600];
        snprintf(head, sizeof head, "@%s(", entry);
        if (nvtr_starts(t, "define ") && nvml_find(t, head) >= 0) {
            const size_t open = (size_t)nvml_find(t, head) + strlen(entry) + 1;
            const long close = nvml_paren_close(t, open);
            if (close < 0) goto done;
            nvml_split_args(nvtr_mk(t.p + open + 1, (size_t)close - open - 1), &params);
            if (params.oom) goto done;
            nparams = params.n;
            entry_num = nvml_implicit_entry_label(&params);
            if (mesh_index >= params.n) goto done;
            char *mt = NULL;
            if (!nvml_ty_val(params.v[mesh_index], &mt, &mesh_value)) { free(mt); goto done; }
            free(mt);
            /* ps: the parameters as owned strings */
            size_t nps = params.n;
            char **psv = calloc(nps + 2, sizeof *psv);
            if (!psv) goto done;
            for (size_t i = 0; i < nps; i++) psv[i] = nvml_dup(params.v[i]);
            struct nvtr_buf narrow = { 0 };
            const char *utgp = link == NVML_OBJECT ? "%m2v.ltgp" : "%m2v.tgp";
            const char *untg = link == NVML_DIRECT ? "%m2v.ntg" : "%m2v.g";
            const char *names[2] = { "%m2v.tgp", "%m2v.ntg" }, *srcs[2] = { utgp, untg };
            int bad = 0;
            for (int h = 0; h < 2 && !bad; h++) {
                if (held[h].have) {
                    if (held[h].index >= nps) { bad = 1; break; }
                    char *ot = NULL, *orig = NULL;
                    if (!nvml_ty_val(nvml_cs(psv[held[h].index]), &ot, &orig)) { free(ot); free(orig); bad = 1; break; }
                    free(psv[held[h].index]);
                    struct nvtr_buf pb = { 0 }; nvtr_printf(&pb, "<3 x i32> noundef %s", names[h]); psv[held[h].index] = pb.p;
                    if (!strcmp(held[h].tn, "uint")) nvtr_printf(&narrow, "  %s = extractelement <3 x i32> %s, i32 0\n", orig, srcs[h]);
                    else if (!strcmp(held[h].tn, "uint2")) nvtr_printf(&narrow, "  %s = shufflevector <3 x i32> %s, <3 x i32> undef, <2 x i32> <i32 0, i32 1>\n", orig, srcs[h]);
                    else nvtr_printf(&narrow, "  %s = shufflevector <3 x i32> %s, <3 x i32> undef, <3 x i32> <i32 0, i32 1, i32 2>\n", orig, srcs[h]);
                    free(ot); free(orig);
                } else {
                    struct nvtr_buf pb = { 0 }; nvtr_printf(&pb, "<3 x i32> noundef %s", names[h]); psv[nps++] = pb.p;
                }
            }
            struct nvtr_buf pdef = { 0 };
            if (!bad && have_payload) {
                if (payload_index >= nps) bad = 1;
                else {
                    char *pty0 = NULL, *orig = NULL;
                    const char *p = psv[payload_index];
                    if (!nvml_ty_val(nvml_cs(p), &pty0, &orig) || strlen(orig) > strlen(p)) bad = 1;
                    else {
                        char *pty = nvml_bare_ptr_ty(pty0);
                        struct nvtr_buf pb = { 0 }; nvtr_put(&pb, p, strlen(p) - strlen(orig)); nvtr_puts(&pb, "%m2v.plraw");
                        free(psv[payload_index]); psv[payload_index] = pb.p;
                        if (opaque) nvtr_printf(&pdef, "  %s = getelementptr inbounds i8, ptr addrspace(1) %%m2v.plraw, i32 %%m2v.plo\n", orig);
                        else nvtr_printf(&pdef, "  %%m2v.plb = bitcast %s %%m2v.plraw to i8 addrspace(1)*\n  %%m2v.pla = getelementptr inbounds i8, i8 addrspace(1)* %%m2v.plb, i32 %%m2v.plo\n  %s = bitcast i8 addrspace(1)* %%m2v.pla to %s\n",
                                         pty ? pty : "", orig, pty ? pty : "");
                        free(pty);
                    }
                    free(pty0); free(orig);
                }
            }
            if (!bad) {
                nvtr_put(&out, ind.p, ind.n);
                nvtr_put(&out, t.p, open + 1);
                for (size_t i = 0; i < nps; i++) { if (i) nvtr_puts(&out, ", "); nvtr_puts(&out, psv[i] ? psv[i] : ""); if (!psv[i]) bad = 1; }
                nvtr_put(&out, t.p + close, t.n - (size_t)close);
                nvtr_puts(&out, "\n");
            }
            for (size_t i = 0; i < nps; i++) free(psv[i]);
            free(psv);
            if (bad) { free(narrow.p); free(pdef.p); goto done; }
            struct nvtr_buf gep = { 0 };
            if (opaque) nvtr_printf(&gep, "  %%m2v.mesh = getelementptr inbounds i8, ptr addrspace(1) %s, i32 %%m2v.boff\n", mesh_value);
            else nvtr_printf(&gep, "  %%m2v.mesh = getelementptr inbounds i8, i8 addrspace(1)* %s, i32 %%m2v.boff\n", mesh_value);
            static const char *const lin = "  %m2v.t0 = extractelement <3 x i32> %m2v.tgp, i32 0\n  %m2v.t1 = extractelement <3 x i32> %m2v.tgp, i32 1\n  %m2v.t2 = extractelement <3 x i32> %m2v.tgp, i32 2\n  %m2v.n0 = extractelement <3 x i32> GRID, i32 0\n  %m2v.n1 = extractelement <3 x i32> GRID, i32 1\n  %m2v.l0 = mul i32 %m2v.t2, %m2v.n1\n  %m2v.l1 = add i32 %m2v.l0, %m2v.t1\n  %m2v.l2 = mul i32 %m2v.l1, %m2v.n0\n  %m2v.lin = add i32 %m2v.l2, %m2v.t0\n";
            struct nvtr_buf pr = { 0 };
            const char *gs = gep.p ? gep.p : "", *ns = narrow.p ? narrow.p : "", *pds = pdef.p ? pdef.p : "";
            if (link == NVML_DIRECT) {
                char *l2 = nvml_replace(lin, "GRID", "%m2v.ntg");
                const struct nvml_kv kv[] = { { "narrow", ns }, { "block", NVML_U(nb[0], block) }, { "gep", gs }, { NULL, NULL } };
                const char *pos[] = { l2 ? l2 : "", NULL };
                nvml_fmt(&pr, "{narrow}{}  %m2v.boff = mul i32 %m2v.lin, {block}\n{gep}", kv, pos);
                if (!l2) pr.oom = 1;
                free(l2);
            } else if (link == NVML_OBJECT) {
                struct nvtr_buf l1 = { 0 }, l2 = { 0 }, l3 = { 0 };
                nvml_emit_load(&l1, opaque, "%m2v.mx0", mesh_value, "0", "i32");
                nvml_emit_load(&l2, opaque, "%m2v.no", mesh_value, "4", "i32");
                nvml_emit_load(&l3, opaque, "%m2v.g", mesh_value, "%m2v.rec", "<3 x i32>");
                const struct nvml_kv kv[] = { { "cap", NVML_U(nb[0], cap) }, { "rs", NVML_U(nb[1], rs) }, { "tr", NVML_U(nb[2], tr) },
                                              { "block", NVML_U(nb[3], block) }, { "HEADER_BYTES", NVML_U(nb[4], NVML_HEADER) },
                                              { "gep", gs }, { "pdef", pds }, { "narrow", ns }, { NULL, NULL } };
                const char *pos[] = { l1.p ? l1.p : "", l2.p ? l2.p : "", l3.p ? l3.p : "", NULL };
                nvml_fmt(&pr, "  %m2v.j = extractelement <3 x i32> %m2v.tgp, i32 0\n  %m2v.o = extractelement <3 x i32> %m2v.tgp, i32 1\n{}{}  %m2v.big = icmp ugt i32 %m2v.mx0, {cap}\n  %m2v.mx = select i1 %m2v.big, i32 {cap}, i32 %m2v.mx0\n  %m2v.r0 = mul i32 %m2v.o, {rs}\n  %m2v.rec = add i32 %m2v.r0, {tr}\n  %m2v.plo = add i32 %m2v.rec, 16\n{}  %m2v.gx = extractelement <3 x i32> %m2v.g, i32 0\n  %m2v.gy = extractelement <3 x i32> %m2v.g, i32 1\n  %m2v.gz = extractelement <3 x i32> %m2v.g, i32 2\n  %m2v.pr0 = mul i32 %m2v.gx, %m2v.gy\n  %m2v.prod = mul i32 %m2v.pr0, %m2v.gz\n  %m2v.dd0 = icmp uge i32 %m2v.j, %m2v.prod\n  %m2v.dd1 = icmp uge i32 %m2v.j, %m2v.mx\n  %m2v.dead = or i1 %m2v.dd0, %m2v.dd1\n  %m2v.gx0 = icmp eq i32 %m2v.gx, 0\n  %m2v.gx1 = select i1 %m2v.gx0, i32 1, i32 %m2v.gx\n  %m2v.gy0 = icmp eq i32 %m2v.gy, 0\n  %m2v.gy1 = select i1 %m2v.gy0, i32 1, i32 %m2v.gy\n  %m2v.jj = select i1 %m2v.dead, i32 0, i32 %m2v.j\n  %m2v.lx = urem i32 %m2v.jj, %m2v.gx1\n  %m2v.q = udiv i32 %m2v.jj, %m2v.gx1\n  %m2v.ly = urem i32 %m2v.q, %m2v.gy1\n  %m2v.lz = udiv i32 %m2v.q, %m2v.gy1\n  %m2v.lt0 = insertelement <3 x i32> undef, i32 %m2v.lx, i32 0\n  %m2v.lt1 = insertelement <3 x i32> %m2v.lt0, i32 %m2v.ly, i32 1\n  %m2v.ltgp = insertelement <3 x i32> %m2v.lt1, i32 %m2v.lz, i32 2\n  %m2v.m0 = mul i32 %m2v.no, {rs}\n  %m2v.moff = add i32 %m2v.m0, {tr}\n  %m2v.tt0 = mul i32 %m2v.o, %m2v.mx\n  %m2v.tt = add i32 %m2v.tt0, %m2v.j\n  %m2v.bo0 = mul i32 %m2v.tt, {block}\n  %m2v.bo = add i32 %m2v.bo0, %m2v.moff\n  %m2v.boff = select i1 %m2v.dead, i32 {HEADER_BYTES}, i32 %m2v.bo\n{gep}{pdef}{narrow}", kv, pos);
                free(l1.p); free(l2.p); free(l3.p);
            } else {
                struct nvtr_buf l1 = { 0 }, a1 = { 0 }, a2 = { 0 };
                nvml_emit_load(&l1, opaque, "%m2v.g", mesh_value, NVML_U(nb[5], tr), "<3 x i32>");
                nvml_emit_atomic_max(&a1, opaque, "  ", "%m2v.ax", mesh_value, 0, "%m2v.lp");
                nvml_emit_atomic_max(&a2, opaque, "  ", "%m2v.av", mesh_value, 16, "%m2v.vc");
                char *l2 = nvml_replace(lin, "GRID", "%m2v.g");
                const struct nvml_kv kv[] = { { "cap", NVML_U(nb[0], cap) }, { "block", NVML_U(nb[1], block) },
                                              { "HEADER_BYTES", NVML_U(nb[2], NVML_HEADER) }, { "pk", NVML_U(nb[3], pk) },
                                              { "gep", gs }, { "narrow", ns }, { NULL, NULL } };
                const char *pos[] = { l1.p ? l1.p : "", l2 ? l2 : "", NVML_U(nb[4], tr + rs), a1.p ? a1.p : "", a2.p ? a2.p : "", NULL };
                nvml_fmt(&pr, "{}{}  %m2v.dead = icmp uge i32 %m2v.lin, {cap}\n  %m2v.bo0 = mul i32 %m2v.lin, {block}\n  %m2v.bo = add i32 %m2v.bo0, {}\n  %m2v.boff = select i1 %m2v.dead, i32 {HEADER_BYTES}, i32 %m2v.bo\n  %m2v.lp0 = add i32 %m2v.lin, 1\n  %m2v.lp = select i1 %m2v.dead, i32 0, i32 %m2v.lp0\n  %m2v.vc = mul i32 %m2v.lp, {pk}\n{}{}{gep}{narrow}", kv, pos);
                if (!l2) pr.oom = 1;
                free(l1.p); free(a1.p); free(a2.p); free(l2);
            }
            free(gep.p); free(narrow.p); free(pdef.p);
            if (pr.oom) { free(pr.p); goto done; }
            prologue = pr.p ? pr.p : strdup("");
            in_entry = 1;
            continue;
        }
        char *lo = NULL;
        if (linked && (nvml_find(t, "@air.wg.barrier(") >= 0 || nvml_find(t, "@air.simdgroup.barrier(") >= 0)) {
            lo = nvml_respell_barrier(line);
            if (!lo) goto done;
        } else lo = nvml_dup(line);
        if (!lo) goto done;
        t = nvtr_trim_start(nvml_cs(lo));
        char *l = lo;
        if (in_entry) {
            if (nvtr_eq(t, "}")) in_entry = 0;
            else {
                /* round 21: "captures(none)" too (opaque-pointer text, as the driver hands AIR over) */
                for (int f = 0; f < 3 && l; f++)
                    for (int e = 0; e < 2 && l; e++) {
                        char from[1024], to[1024];
                        snprintf(from, sizeof from, f == 2 ? "%s captures(none) %s%s" : f ? "%s nocapture %s%s" : "%s %s%s", out_ty, mesh_value,
                                 e ? ")" : ",");
                        snprintf(to, sizeof to, "%s %%m2v.mesh%s", out_ty, e ? ")" : ",");
                        char *l2 = nvml_replace(l, from, to);
                        free(l); l = l2;
                    }
                if (!l) goto done;
            }
        }
        struct nvtr_s lt = nvtr_trim_start(nvml_cs(l));
        const long sopen = nvml_find(lt, "@air.set_");
        if (sopen >= 0 && nvml_find(lt, "call ") >= 0 && nvml_find(lt, "_mesh") >= 0 &&
            nvml_find(lt, "@air.set_threadgroups_per_grid_mesh_properties(") < 0) {
            const long pe = nvtr_chr(nvml_sub(lt, (size_t)sopen), '(');
            if (pe < 0) { free(l); goto done; }
            const size_t name_end = (size_t)sopen + (size_t)pe;
            struct nvtr_s name = nvtr_mk(lt.p + sopen + 1, name_end - (size_t)sopen - 1);
            const long close = nvml_paren_close(lt, name_end);
            if (close < 0) { free(l); goto done; }
            struct nml_tv { char *ty, *val; } a[8];
            struct nvml_parts ap = { 0 };
            nvml_split_args(nvtr_mk(lt.p + name_end + 1, (size_t)close - name_end - 1), &ap);
            size_t nap = ap.n > 8 ? 8 : ap.n;
            int bad = ap.oom || ap.n > 8 || ap.n < 1;
            for (size_t i = 0; i < nap; i++) { a[i].ty = a[i].val = NULL; if (!nvml_ty_val(ap.v[i], &a[i].ty, &a[i].val)) bad = 1; }
            free(ap.v);
            /* round 21: the write of an output the pipeline's constants disabled */
            if (!bad && nvml_dropped(drops, name, nap >= 2 ? a[1].val : NULL)) {
                for (size_t i = 0; i < nap; i++) { free(a[i].ty); free(a[i].val); }
                free(l);
                continue;
            }
            c++;
            char cs[32]; snprintf(cs, sizeof cs, "%zu", c);
            char mq[64]; snprintf(mq, sizeof mq, "%%m2v.mq%zu", c);
            const char *h = !bad ? a[0].val : "";
            #define NVML_STORE(OFF, TY, VAL) do { if (opaque) { nvtr_printf(&out, "%.*s%%m2v.ma%zu = getelementptr inbounds i8, ptr addrspace(1) %s, i32 %s\n", (int)ind.n, ind.p, c, h, (OFF)); \
                    nvtr_printf(&out, "%.*sstore %s %s, ptr addrspace(1) %%m2v.ma%zu, align 4\n", (int)ind.n, ind.p, (TY), (VAL), c); } else { \
                    nvtr_printf(&out, "%.*s%%m2v.ma%zu = getelementptr inbounds i8, i8 addrspace(1)* %s, i32 %s\n", (int)ind.n, ind.p, c, h, (OFF)); \
                    nvtr_printf(&out, "%.*s%%m2v.mp%zu = bitcast i8 addrspace(1)* %%m2v.ma%zu to %s addrspace(1)*\n", (int)ind.n, ind.p, c, c, (TY)); \
                    nvtr_printf(&out, "%.*sstore %s %s, %s addrspace(1)* %%m2v.mp%zu, align 4\n", (int)ind.n, ind.p, (TY), (VAL), (TY), c); } } while (0)
            uint32_t slot;
            if (bad) ;
            else if (nvtr_eq(name, "air.set_position_mesh") && nap >= 3) {
                nvtr_printf(&out, "%.*s%%m2v.mo%zu = mul i32 %s, %u\n%.*s%%m2v.mq%zu = add i32 %%m2v.mo%zu, 16\n", (int)ind.n, ind.p, c, a[1].val, vs, (int)ind.n, ind.p, c, c);
                NVML_STORE(mq, a[2].ty, a[2].val);
            } else if (nvtr_starts(name, "air.set_vertex_data_mesh") && nap >= 4 && nvml_u32(nvml_cs(a[1].val), &slot)) {
                long off = -1;
                for (size_t q = 0; q < nva; q++) if (vattrs[q].slot == slot) { off = (long)(16 * (1 + q)); break; }
                if (off < 0) bad = 1;
                else {
                    nvtr_printf(&out, "%.*s%%m2v.mo%zu = mul i32 %s, %u\n%.*s%%m2v.mq%zu = add i32 %%m2v.mo%zu, %u\n", (int)ind.n, ind.p, c, a[2].val, vs, (int)ind.n, ind.p, c, c, (unsigned)(16 + off));
                    NVML_STORE(mq, a[3].ty, a[3].val);
                }
            } else if (nvtr_starts(name, "air.set_primitive_data_mesh") && nap >= 4 && nvml_u32(nvml_cs(a[1].val), &slot)) {
                long off = -1;
                for (size_t q = 0; q < npa; q++) if (pattrs[q].slot == slot) { off = (long)(16 * q); break; }
                if (off < 0) bad = 1;
                else {
                    nvtr_printf(&out, "%.*s%%m2v.mo%zu = mul i32 %s, %u\n%.*s%%m2v.mq%zu = add i32 %%m2v.mo%zu, %u\n", (int)ind.n, ind.p, c, a[2].val, ps, (int)ind.n, ind.p, c, c, (unsigned)(16 + nv * vs + (uint32_t)off));
                    NVML_STORE(mq, a[3].ty, a[3].val);
                }
            } else if (nvtr_eq(name, "air.set_index_mesh") && nap >= 3) {
                struct nvtr_buf wide = { 0 };
                if (!strcmp(a[2].ty, "i32")) nvtr_puts(&wide, a[2].val);
                else { nvtr_printf(&out, "%.*s%%m2v.mx%zu = zext %s %s to i32\n", (int)ind.n, ind.p, c, a[2].ty, a[2].val); nvtr_printf(&wide, "%%m2v.mx%zu", c); }
                nvtr_printf(&out, "%.*s%%m2v.mo%zu = mul i32 %s, 4\n%.*s%%m2v.mq%zu = add i32 %%m2v.mo%zu, %u\n", (int)ind.n, ind.p, c, a[1].val, (int)ind.n, ind.p, c, c, idx_off);
                NVML_STORE(mq, "i32", wide.p ? wide.p : "");
                if (wide.oom) bad = 1;
                free(wide.p);
            } else if (nvtr_eq(name, "air.set_primitive_count_mesh") && nap >= 2) {
                NVML_STORE("0", "i32", a[1].val);
            } else bad = 1;
            #undef NVML_STORE
            for (size_t i = 0; i < nap; i++) { free(a[i].ty); free(a[i].val); }
            (void)cs;
            free(l);
            if (bad) goto done;
            continue;
        }
        nvtr_puts(&out, l); nvtr_puts(&out, "\n");
        free(l);
    }
    if (prologue || out.oom || !mesh_value || !*mesh_value) goto done;
    /* a mesh handle or an unlowered mesh intrinsic left */
    it = nvml_lines(out.p ? out.p : "");
    while (nvml_next(&it, &line)) {   /* the first line naming addrspace(7) outside a type or metadata */
        struct nvtr_s t = nvtr_trim_start(line);
        if (nvml_find(line, "addrspace(7)") >= 0 && !(t.n && t.p[0] == '%') && !(t.n && t.p[0] == '!')) {
            if (nvml_find(line, "type opaque") < 0) goto done;
            break;
        }
    }
    it = nvml_lines(out.p ? out.p : "");
    while (nvml_next(&it, &line))
        if (nvml_find(line, "_mesh(") >= 0 && nvml_find(line, "@air.") >= 0) goto done;

    {
        /* the kernel's metadata: the mesh argument a buffer, the grid builtins, the argument list */
        const uint32_t next = nvml_last_id(&nodes) + 1;
        const uint32_t buf_n = next, tgp_n = next + 1, ntg_n = next + 2, list_n = next + 3, pay_n = next + 4;
        const uint32_t grid_nodes[2] = { tgp_n, ntg_n };
        size_t added = 0, grid_index[2];
        for (int h = 0; h < 2; h++) grid_index[h] = held[h].have ? held[h].index : nparams + (++added) - 1;
        struct nvtr_buf newargs = { 0 };
        size_t nnew = 0;
        for (size_t i = 0; i < na; i++) {
            if (nnew++) nvtr_puts(&newargs, ", ");
            if (args[i] == mesh_node) nvtr_printf(&newargs, "!%u", buf_n);
            else if (have_payload && payload_node == args[i]) nvtr_printf(&newargs, "!%u", pay_n);
            else if (held[0].have && held[0].node == args[i]) nvtr_printf(&newargs, "!%u", grid_nodes[0]);
            else if (held[1].have && held[1].node == args[i]) nvtr_printf(&newargs, "!%u", grid_nodes[1]);
            else nvtr_printf(&newargs, "!%u", args[i]);
        }
        for (int h = 0; h < 2; h++) if (!held[h].have) { if (nnew++) nvtr_puts(&newargs, ", "); nvtr_printf(&newargs, "!%u", grid_nodes[h]); }
        char fpre[32];
        snprintf(fpre, sizeof fpre, "!%u = ", fnode);
        it = nvml_lines(out.p ? out.p : "");
        int bad = 0;
        while (!bad && nvml_next(&it, &line)) {
            if (nvtr_starts(line, "!air.mesh = ")) continue;
            if (nvtr_starts(line, fpre)) {
                struct nvtr_buf lb = { 0 };
                nvtr_put(&lb, line.p, line.n);
                if (!opaque) {
                    char fp[600];
                    snprintf(fp, sizeof fp, ")* @%s,", entry);
                    const long f = lb.p ? nvml_find(nvtr_mk(lb.p, lb.n), fp) : -1;
                    long ft_open = -1;
                    for (long q = f - 2; f >= 0 && q >= 0; q--) if (lb.p[q] == ' ' && lb.p[q + 1] == '(') { ft_open = q + 1; break; }
                    if (f < 0 || ft_open < 0) { free(lb.p); bad = 1; break; }
                    struct nvml_parts tys = { 0 };
                    nvml_split_args(nvtr_mk(lb.p + ft_open + 1, (size_t)(f - ft_open - 1)), &tys);
                    char **tv = calloc(tys.n + 2, sizeof *tv);
                    size_t ntv = tys.n;
                    for (size_t i = 0; tv && i < tys.n; i++) tv[i] = nvml_dup(tys.v[i]);
                    free(tys.v);
                    for (int h = 0; tv && h < 2 && !bad; h++) {
                        if (held[h].have) { if (held[h].index >= ntv) { bad = 1; break; } free(tv[held[h].index]); tv[held[h].index] = strdup("<3 x i32>"); }
                        else tv[ntv++] = strdup("<3 x i32>");
                    }
                    struct nvtr_buf nl = { 0 };
                    nvtr_put(&nl, lb.p, (size_t)ft_open + 1);
                    for (size_t i = 0; tv && i < ntv; i++) { if (i) nvtr_puts(&nl, ", "); nvtr_puts(&nl, tv[i] ? tv[i] : ""); }
                    nvtr_put(&nl, lb.p + f, lb.n - (size_t)f);
                    for (size_t i = 0; tv && i < ntv; i++) free(tv[i]);
                    if (!tv) bad = 1;
                    free(tv); free(lb.p); lb = nl;
                    if (bad) { free(lb.p); break; }
                }
                size_t a0, a1;
                if (!lb.p || !nvml_arg_list_span(nvtr_mk(lb.p, lb.n), entry, arg_list, &a0, &a1)) { free(lb.p); bad = 1; break; }
                nvtr_put(&kernel, lb.p, a0); nvtr_printf(&kernel, "!%u", list_n); nvtr_put(&kernel, lb.p + a1, lb.n - a1); nvtr_puts(&kernel, "\n");
                free(lb.p);
                continue;
            }
            nvtr_put(&kernel, line.p, line.n); nvtr_puts(&kernel, "\n");
        }
        if (bad || newargs.oom || kernel.oom) { free(newargs.p); goto done; }
        const char *kl = kernel.p ? strstr(kernel.p, "\n!air.kernel = !{") : NULL;
        if (kl) {
            const size_t atk = (size_t)(kl - kernel.p) + strlen("\n!air.kernel = !{");
            struct nvtr_buf kb = { 0 };
            nvtr_put(&kb, kernel.p, atk); nvtr_printf(&kb, "!%u, ", fnode); nvtr_puts(&kb, kernel.p + atk);
            free(kernel.p); kernel = kb;
        } else nvtr_printf(&kernel, "!air.kernel = !{!%u}\n", fnode);
        nvtr_printf(&kernel, "!%u = !{i32 %u, !\"air.buffer\", !\"air.location_index\", i32 %u, i32 1, !\"air.read_write\", !\"air.address_space\", i32 1, !\"air.arg_type_size\", i32 1, !\"air.arg_type_align_size\", i32 1, !\"air.arg_type_name\", !\"uchar\", !\"air.arg_name\", !\"m2v_mesh_out\"}\n"
                             "!%u = !{i32 %zu, !\"air.threadgroup_position_in_grid\", !\"air.arg_type_name\", !\"uint3\", !\"air.arg_name\", !\"m2v_tgp\"}\n"
                             "!%u = !{i32 %zu, !\"air.threadgroups_per_grid\", !\"air.arg_type_name\", !\"uint3\", !\"air.arg_name\", !\"m2v_ntg\"}\n"
                             "!%u = !{%s}\n", buf_n, mesh_index, NVML_OUT_BUFFER, tgp_n, grid_index[0], ntg_n, grid_index[1], list_n, newargs.p ? newargs.p : "");
        free(newargs.p);
        if (have_payload)
            nvtr_printf(&kernel, "!%u = !{i32 %zu, !\"air.buffer\", !\"air.location_index\", i32 %u, i32 1, !\"air.read\", !\"air.address_space\", i32 1, !\"air.arg_type_size\", i32 1, !\"air.arg_type_align_size\", i32 1, !\"air.arg_type_name\", !\"uchar\", !\"air.arg_name\", !\"m2v_payload\"}\n",
                        pay_n, payload_index, NVML_PAYLOAD_BUFFER);
        if (link == NVML_INDIRECT && kernel.p && !strstr(kernel.p, "declare i32 @air.atomic.global.max.u.i32(")) {
            const char *nlb = strstr(kernel.p, "\n!");
            const size_t atk = nlb ? (size_t)(nlb - kernel.p) + 1 : kernel.n;
            struct nvtr_buf kb = { 0 };
            nvtr_put(&kb, kernel.p, atk); nvtr_puts(&kb, nvml_atomic_max_decl(opaque)); nvtr_put(&kb, kernel.p + atk, kernel.n - atk);
            free(kernel.p); kernel = kb;
        }
        if (kernel.oom) goto done;
    }
    {
        /* the vertex function that reads the blocks back */
        struct nvtr_buf header = { 0 }, ret = { 0 };
        struct nvml_it it2 = nvml_lines(ll);
        while (nvml_next(&it2, &line))
            if (nvtr_starts(line, "target datalayout") || nvtr_starts(line, "target triple")) { nvtr_put(&header, line.p, line.n); nvtr_puts(&header, "\n"); }
        nvtr_puts(&ret, "<{ <4 x float>");
        for (size_t i = 0; i < nva + npa; i++) {
            const struct nvml_attr *a = i < nva ? &vattrs[i] : &pattrs[i - nva];
            nvtr_puts(&ret, ", ");
            if (!nvml_llvm_type(nvml_cs(a->type_name), &ret, NULL)) { free(header.p); free(ret.p); goto done; }
        }
        nvtr_puts(&ret, " }>");
        const char *R = ret.p ? ret.p : "";
        const char *hb = linked ? "%2" : "%1";
        #define NVML_VLOAD(NAME, OFF, TY) do { nvtr_printf(&v, "  %%%s.a = getelementptr inbounds i8, i8 addrspace(1)* %s, i32 %s\n", (NAME), hb, (OFF)); \
            nvtr_printf(&v, "  %%%s.p = bitcast i8 addrspace(1)* %%%s.a to %s addrspace(1)*\n", (NAME), (NAME), (TY)); \
            nvtr_printf(&v, "  %%%s = load %s, %s addrspace(1)* %%%s.p, align 4\n", (NAME), (TY), (TY), (NAME)); } while (0)
        nvtr_puts(&v, header.p ? header.p : "");
        if (linked) nvtr_printf(&v, "\ndefine %s @m2v_mesh_vs(i32 noundef %%0, i32 noundef %%1, i8 addrspace(1)* noundef readonly %%2) {\n", R);
        else nvtr_printf(&v, "\ndefine %s @m2v_mesh_vs(i32 noundef %%0, i8 addrspace(1)* noundef readonly %%1) {\n", R);
        if (linked) {
            NVML_VLOAD("m.mx0", "0", "i32");
            NVML_VLOAD("m.no", "4", "i32");
            nvtr_printf(&v, "  %%m.big = icmp ugt i32 %%m.mx0, %u\n  %%m.mx = select i1 %%m.big, i32 %u, i32 %%m.mx0\n  %%m.j = udiv i32 %%0, %u\n  %%m.r = urem i32 %%0, %u\n  %%m.p = udiv i32 %%m.r, %u\n  %%m.jok = icmp ult i32 %%m.j, %%m.mx\n  %%m.t0 = mul i32 %%1, %%m.mx\n  %%m.t = add i32 %%m.t0, %%m.j\n  %%m.mo0 = mul i32 %%m.no, %u\n  %%m.mo = add i32 %%m.mo0, %u\n  %%m.bk0 = mul i32 %%m.t, %u\n  %%m.bk1 = add i32 %%m.bk0, %%m.mo\n  %%m.blk = select i1 %%m.jok, i32 %%m.bk1, i32 %u\n",
                        cap, cap, pk, pk, k, rs, tr, block, NVML_HEADER);
            NVML_VLOAD("m.cnt", "%m.blk", "i32");
            nvtr_puts(&v, "  %m.live0 = icmp ult i32 %m.p, %m.cnt\n  %m.live = and i1 %m.live0, %m.jok\n");
        } else {
            nvtr_printf(&v, "  %%m.t = udiv i32 %%0, %u\n  %%m.r = urem i32 %%0, %u\n  %%m.p = udiv i32 %%m.r, %u\n  %%m.blk = mul i32 %%m.t, %u\n", pk, pk, k, block);
            NVML_VLOAD("m.cnt", "%m.blk", "i32");
            nvtr_puts(&v, "  %m.live = icmp ult i32 %m.p, %m.cnt\n");
        }
        nvtr_printf(&v, "  %%m.io = mul i32 %%m.r, 4\n  %%m.io2 = add i32 %%m.io, %u\n  %%m.io3 = add i32 %%m.io2, %%m.blk\n", idx_off);
        NVML_VLOAD("m.idx", "%m.io3", "i32");
        nvtr_printf(&v, "  %%m.iok = icmp ult i32 %%m.idx, %u\n  %%m.ok = and i1 %%m.live, %%m.iok\n  %%m.lv = select i1 %%m.ok, i32 %%m.idx, i32 0\n  %%m.vo = mul i32 %%m.lv, %u\n  %%m.vb = add i32 %%m.vo, 16\n  %%m.vb2 = add i32 %%m.vb, %%m.blk\n  %%m.po = mul i32 %%m.p, %u\n  %%m.pb = add i32 %%m.po, %u\n  %%m.pb2 = add i32 %%m.pb, %%m.blk\n",
                    nv, vs, ps, 16 + nv * vs);
        NVML_VLOAD("m.pos0", "%m.vb2", "<4 x float>");
        nvtr_puts(&v, "  %m.pos = select i1 %m.ok, <4 x float> %m.pos0, <4 x float> <float 2.000000e+00, float 2.000000e+00, float 2.000000e+00, float 1.000000e+00>\n");
        /* the values, then the struct they make */
        struct nvtr_buf vals = { 0 };   /* "type\tvalue\n" each */
        nvtr_puts(&vals, "<4 x float>\t%m.pos\n");
        for (size_t j = 0; j < nva + npa; j++) {
            const int prim = j >= nva;
            const size_t q = prim ? j - nva : j;
            const struct nvml_attr *a = prim ? &pattrs[q] : &vattrs[q];
            struct nvtr_buf ty = { 0 };
            nvml_llvm_type(nvml_cs(a->type_name), &ty, NULL);
            char nm[48], off[48];
            snprintf(nm, sizeof nm, prim ? "m.pa%zu" : "m.va%zu", q);
            snprintf(off, sizeof off, prim ? "%%m.pa%zuo" : "%%m.va%zuo", q);
            nvtr_printf(&v, prim ? "  %%m.pa%zuo = add i32 %%m.pb2, %zu\n" : "  %%m.va%zuo = add i32 %%m.vb2, %zu\n", q, prim ? 16 * q : 16 * (1 + q));
            NVML_VLOAD(nm, off, ty.p ? ty.p : "");
            nvtr_printf(&vals, "%s\t%%%s\n", ty.p ? ty.p : "", nm);
            free(ty.p);
        }
        #undef NVML_VLOAD
        char prev[48] = "undef";
        struct nvml_it vi = nvml_lines(vals.p ? vals.p : "");
        size_t j = 0;
        while (nvml_next(&vi, &line)) {
            const long tab = nvtr_chr(line, '\t');
            nvtr_printf(&v, "  %%m.s%zu = insertvalue %s %s, %.*s %.*s, %zu\n", j, R, prev, (int)tab, line.p, (int)(line.n - (size_t)tab - 1), line.p + tab + 1, j);
            snprintf(prev, sizeof prev, "%%m.s%zu", j);
            j++;
        }
        free(vals.p);
        nvtr_printf(&v, "  ret %s %s\n}\n\n", R, prev);
        nvtr_puts(&v, "!air.vertex = !{!0}\n");
        /* the metadata */
        struct nvtr_buf md = { 0 };
        const size_t nouts = 1 + nva + npa;
        const uint32_t first_out = 6;
        if (linked) {
            nvtr_printf(&md, "!0 = !{%s (i32, i32, i8 addrspace(1)*)* @m2v_mesh_vs, !1, !2}\n", R);
            nvtr_puts(&md, "!2 = !{!3, !5, !4}\n");
            nvtr_puts(&md, "!5 = !{i32 1, !\"air.instance_id\", !\"air.arg_type_name\", !\"uint\", !\"air.arg_name\", !\"iid\"}\n");
        } else {
            nvtr_printf(&md, "!0 = !{%s (i32, i8 addrspace(1)*)* @m2v_mesh_vs, !1, !2}\n", R);
            nvtr_puts(&md, "!2 = !{!3, !4}\n");
            nvtr_puts(&md, "!5 = !{}\n");
        }
        nvtr_puts(&md, "!1 = !{");
        for (size_t i = 0; i < nouts; i++) { if (i) nvtr_puts(&md, ", "); nvtr_printf(&md, "!%u", first_out + (uint32_t)i); }
        nvtr_puts(&md, "}\n");
        nvtr_puts(&md, "!3 = !{i32 0, !\"air.vertex_id\", !\"air.arg_type_name\", !\"uint\", !\"air.arg_name\", !\"vid\"}\n");
        nvtr_printf(&md, "!4 = !{i32 %u, !\"air.buffer\", !\"air.location_index\", i32 %u, i32 1, !\"air.read\", !\"air.address_space\", i32 1, !\"air.arg_type_size\", i32 1, !\"air.arg_type_align_size\", i32 1, !\"air.arg_type_name\", !\"uchar\", !\"air.arg_name\", !\"m2v_mesh_in\"}\n",
                    linked ? 2u : 1u, NVML_OUT_BUFFER);
        nvtr_printf(&md, "!%u = !{!\"air.position\", !\"air.arg_type_name\", !\"float4\", !\"air.arg_name\", !\"pos\"}\n", first_out);
        for (size_t i = 0; i < nva + npa; i++) {
            const struct nvml_attr *a = i < nva ? &vattrs[i] : &pattrs[i - nva];
            nvtr_printf(&md, "!%u = !{!\"air.vertex_output\", !\"%s\", !\"air.arg_type_name\", !\"%s\", !\"air.arg_name\", !\"%s\"}\n",
                        first_out + 1 + (uint32_t)i, a->generated, a->type_name, a->arg_name);
        }
        uint32_t n = first_out + (uint32_t)nouts;
        static const char *const copied[2] = { "air.version", "air.language_version" };
        for (int q = 0; q < 2; q++) {
            /* copy_named: the line "!name = ", its first ref's node */
            char pre[64];
            snprintf(pre, sizeof pre, "!%s = ", copied[q]);
            struct nvml_it ci = nvml_lines(ll);
            const struct nvtr_s *body = NULL;
            while (nvml_next(&ci, &line)) {
                if (!nvtr_starts(line, pre)) continue;
                uint32_t r[64]; size_t nr;
                if (nvml_refs(line, r, 64, &nr) && nr) body = nvml_node(&nodes, r[0]);
                break;
            }
            if (!body) continue;
            nvtr_printf(&v, "!%s = !{!%u}\n", copied[q], n);
            nvtr_printf(&md, "!%u = %.*s\n", n, (int)body->n, body->p);
            n++;
        }
        nvtr_puts(&v, "\n");
        nvtr_put(&v, md.p ? md.p : "", md.n);
        free(md.p); free(header.p); free(ret.p);
        if (v.oom || md.oom) goto done;
    }
    *kout = nvml_name_numbered(kernel.p ? kernel.p : "", entry);
    *vout = v.p; v.p = NULL;
    rc = *kout && *vout ? NVMTL_MESH_OK : NVMTL_MESH_DECLINE;
done:
    if (rc != NVMTL_MESH_OK) { free(*kout); free(*vout); *kout = *vout = NULL; }
    free(nodes.v); nvml_attrs_free(vattrs, nva); nvml_attrs_free(pattrs, npa);
    for (int h = 0; h < 2; h++) free(held[h].tn);
    free(retyped); free(mesh_value); free(prologue); free(out.p); free(kernel.p); free(v.p); free(params.v);
    nvfg_free(&gates); free(drops);
    return rc;
}

/* lower_object: the object kernel (malloc'd), or NVMTL_MESH_DECLINE */
static int nvml_lower_object(const char *ll, const char *entry, const struct nvml_layout *mesh, uint32_t tr, uint32_t rs, char **kout)
{
    *kout = NULL;
    const int opaque = strstr(ll, "%struct._mesh_grid_properties_t addrspace(3)*") == NULL;
    const char *mgp_ty = opaque ? "ptr addrspace(3)" : "%struct._mesh_grid_properties_t addrspace(3)*";
    const char *out_ty = opaque ? "ptr addrspace(1)" : "i8 addrspace(1)*";
    const uint32_t pk = mesh->np * mesh->k;
    struct nvml_nodes nodes = { 0 };
    struct nml_h { int have; uint32_t node; size_t index; char *tn; } held[2] = { { 0 } };
    char *retyped = NULL, *mgp_value = NULL, *prologue = NULL;
    struct nvtr_buf out = { 0 }, kernel = { 0 };
    struct nvml_parts params = { 0 };
    int rc = NVMTL_MESH_DECLINE;
    char at[512];
    if ((size_t)snprintf(at, sizeof at, "@%s,", entry) >= sizeof at || !nvml_node_lines(ll, &nodes)) goto done;
    uint32_t fnode, arg_list;
    if (!nvml_entry_node(ll, &nodes, "!air.object = ", entry, &fnode, &arg_list)) goto done;
    const struct nvtr_s *al = nvml_node(&nodes, arg_list);
    uint32_t args[256]; size_t na;
    if (!al || !nvml_refs(*al, args, 256, &na)) goto done;
    int have_payload = 0, have_mgp = 0;
    uint32_t payload_node = 0, mgp_node = 0; size_t payload_index = 0, mgp_index = 0;
    for (size_t i = 0; i < na; i++) {
        const struct nvtr_s *b = nvml_node(&nodes, args[i]);
        if (!b) goto done;
        uint32_t ix;
        if (nvml_find(*b, "!\"air.payload\"") >= 0) {
            if (!nvml_first_int(*b, &ix)) goto done;
            have_payload = 1; payload_node = args[i]; payload_index = ix;
        } else if (nvml_find(*b, "!\"air.mesh_grid_properties\"") >= 0) {
            if (!nvml_first_int(*b, &ix)) goto done;
            have_mgp = 1; mgp_node = args[i]; mgp_index = ix;
        } else if (nvml_find(*b, "!\"air.buffer\"") >= 0 && nvml_find(*b, "!\"air.location_index\"") >= 0) {
            const long k = nvml_find(*b, "!\"air.location_index\", i32 ");
            if (k >= 0) {
                struct nvtr_s r = nvml_sub(*b, (size_t)k + strlen("!\"air.location_index\", i32 "));
                const long nx = nvml_find(r, "!\"air.location_index\", i32 ");
                if (nx >= 0) r.n = (size_t)nx;
                uint32_t loc;
                if (nvml_u32(nvtr_trim(nvtr_first(r, ',')), &loc) && (loc == NVML_OUT_BUFFER || loc == NVML_PAYLOAD_BUFFER)) goto done;
            }
        }
        static const char *const gk[2] = { "!\"air.threadgroup_position_in_grid\"", "!\"air.threadgroups_per_grid\"" };
        for (int h = 0; h < 2; h++) {
            if (nvml_find(*b, gk[h]) < 0) continue;
            struct nvtr_s tn;
            if (!nvml_quoted_after(*b, "air.arg_type_name", &tn)) goto done;
            if (!nvtr_eq(tn, "uint") && !nvtr_eq(tn, "uint2") && !nvtr_eq(tn, "uint3")) goto done;
            if (!nvml_first_int(*b, &ix)) goto done;
            free(held[h].tn);
            held[h].have = 1; held[h].node = args[i]; held[h].index = ix; held[h].tn = nvml_dup(tn);
            if (!held[h].tn) goto done;
        }
    }
    if (!have_mgp) goto done;
    if (opaque) retyped = nvml_replace(ll, "addrspace(6)", "addrspace(1)");
    else { char *r1 = nvml_replace(ll, mgp_ty, out_ty); retyped = r1 ? nvml_replace(r1, "addrspace(6)", "addrspace(1)") : NULL; free(r1); }
    if (!retyped) goto done;
    int in_entry = 0;
    size_t nparams = 0, entry_num = 0, c = 0;
    char head[600];
    snprintf(head, sizeof head, "@%s(", entry);
    struct nvml_it it = nvml_lines(retyped);
    struct nvtr_s line;
    while (nvml_next(&it, &line)) {
        struct nvtr_s t = nvtr_trim_start(line);
        struct nvtr_s ind = nvtr_mk(line.p, line.n - t.n);
        if (prologue) {
            struct nvtr_s before = nvml_trim_end(nvtr_first(t, ';'));
            const int label = !(t.n && t.p[0] == ';') && before.n && before.p[before.n - 1] == ':';
            char *pg = prologue; prologue = NULL;
            if (label) { nvtr_put(&out, line.p, line.n); nvtr_puts(&out, "\n"); nvtr_puts(&out, pg); free(pg); continue; }
            nvtr_printf(&out, "%zu:\n", entry_num); nvtr_puts(&out, pg); free(pg);
        }
        if (nvtr_starts(t, "declare ") && nvml_find(t, "@air.set_threadgroups_per_grid_mesh_properties(") >= 0) continue;
        if (nvtr_starts(t, "define ") && nvml_find(t, head) >= 0) {
            const size_t open = (size_t)nvml_find(t, head) + strlen(entry) + 1;
            const long close = nvml_paren_close(t, open);
            if (close < 0) goto done;
            nvml_split_args(nvtr_mk(t.p + open + 1, (size_t)close - open - 1), &params);
            if (params.oom) goto done;
            nparams = params.n;
            entry_num = nvml_implicit_entry_label(&params);
            size_t nps = params.n;
            char **psv = calloc(nps + 2, sizeof *psv);
            if (!psv) goto done;
            for (size_t i = 0; i < nps; i++) psv[i] = nvml_dup(params.v[i]);
            int bad = mgp_index >= nps;
            if (!bad) {
                char *mt = NULL;
                if (!nvml_ty_val(nvml_cs(psv[mgp_index]), &mt, &mgp_value)) bad = 1;
                free(mt);
                if (!bad && opaque) {
                    struct nvtr_buf pb = { 0 }; nvtr_printf(&pb, "%s %s", out_ty, mgp_value);
                    free(psv[mgp_index]); psv[mgp_index] = pb.p;
                }
            }
            struct nvtr_buf narrow = { 0 }, pdef = { 0 };
            const char *names[2] = { "%m2v.tgp", "%m2v.ntg" };
            for (int h = 0; h < 2 && !bad; h++) {
                if (held[h].have) {
                    if (held[h].index >= nps) { bad = 1; break; }
                    char *ot = NULL, *orig = NULL;
                    if (!nvml_ty_val(nvml_cs(psv[held[h].index]), &ot, &orig)) { free(ot); free(orig); bad = 1; break; }
                    free(psv[held[h].index]);
                    struct nvtr_buf pb = { 0 }; nvtr_printf(&pb, "<3 x i32> noundef %s", names[h]); psv[held[h].index] = pb.p;
                    if (!strcmp(held[h].tn, "uint")) nvtr_printf(&narrow, "  %s = extractelement <3 x i32> %s, i32 0\n", orig, names[h]);
                    else if (!strcmp(held[h].tn, "uint2")) nvtr_printf(&narrow, "  %s = shufflevector <3 x i32> %s, <3 x i32> undef, <2 x i32> <i32 0, i32 1>\n", orig, names[h]);
                    else nvtr_printf(&narrow, "  %s = shufflevector <3 x i32> %s, <3 x i32> undef, <3 x i32> <i32 0, i32 1, i32 2>\n", orig, names[h]);
                    free(ot); free(orig);
                } else {
                    struct nvtr_buf pb = { 0 }; nvtr_printf(&pb, "<3 x i32> noundef %s", names[h]); psv[nps++] = pb.p;
                }
            }
            if (!bad && have_payload) {
                if (payload_index >= nps) bad = 1;
                else {
                    char *pty0 = NULL, *orig = NULL;
                    const char *p = psv[payload_index];
                    if (!nvml_ty_val(nvml_cs(p), &pty0, &orig) || strlen(orig) > strlen(p)) bad = 1;
                    else {
                        char *pty = nvml_bare_ptr_ty(pty0);
                        struct nvtr_buf pb = { 0 }; nvtr_put(&pb, p, strlen(p) - strlen(orig)); nvtr_puts(&pb, "%m2v.plraw");
                        free(psv[payload_index]); psv[payload_index] = pb.p;
                        if (opaque) nvtr_printf(&pdef, "  %s = getelementptr inbounds i8, ptr addrspace(1) %%m2v.plraw, i32 %%m2v.plo\n", orig);
                        else nvtr_printf(&pdef, "  %%m2v.plb = bitcast %s %%m2v.plraw to i8 addrspace(1)*\n  %%m2v.pla = getelementptr inbounds i8, i8 addrspace(1)* %%m2v.plb, i32 %%m2v.plo\n  %s = bitcast i8 addrspace(1)* %%m2v.pla to %s\n",
                                         pty ? pty : "", orig, pty ? pty : "");
                        free(pty);
                    }
                    free(pty0); free(orig);
                }
            }
            if (!bad) {
                nvtr_put(&out, ind.p, ind.n); nvtr_put(&out, t.p, open + 1);
                for (size_t i = 0; i < nps; i++) { if (i) nvtr_puts(&out, ", "); nvtr_puts(&out, psv[i] ? psv[i] : ""); if (!psv[i]) bad = 1; }
                nvtr_put(&out, t.p + close, t.n - (size_t)close); nvtr_puts(&out, "\n");
            }
            for (size_t i = 0; i < nps; i++) free(psv[i]);
            free(psv);
            if (bad) { free(narrow.p); free(pdef.p); goto done; }
            struct nvtr_buf pr = { 0 };
            char rsb[16], trb[16];
            const struct nvml_kv kv[] = { { "narrow", narrow.p ? narrow.p : "" }, { "rs", NVML_U(rsb, rs) }, { "tr", NVML_U(trb, tr) },
                                          { "pdef", pdef.p ? pdef.p : "" }, { NULL, NULL } };
            nvml_fmt(&pr, "{narrow}  %m2v.t0 = extractelement <3 x i32> %m2v.tgp, i32 0\n  %m2v.t1 = extractelement <3 x i32> %m2v.tgp, i32 1\n  %m2v.t2 = extractelement <3 x i32> %m2v.tgp, i32 2\n  %m2v.n0 = extractelement <3 x i32> %m2v.ntg, i32 0\n  %m2v.n1 = extractelement <3 x i32> %m2v.ntg, i32 1\n  %m2v.l0 = mul i32 %m2v.t2, %m2v.n1\n  %m2v.l1 = add i32 %m2v.l0, %m2v.t1\n  %m2v.l2 = mul i32 %m2v.l1, %m2v.n0\n  %m2v.lin = add i32 %m2v.l2, %m2v.t0\n  %m2v.r0 = mul i32 %m2v.lin, {rs}\n  %m2v.rec = add i32 %m2v.r0, {tr}\n  %m2v.plo = add i32 %m2v.rec, 16\n{pdef}", kv, NULL);
            free(narrow.p); free(pdef.p);
            if (pr.oom) { free(pr.p); goto done; }
            prologue = pr.p ? pr.p : strdup("");
            in_entry = 1;
            continue;
        }
        if (in_entry && nvtr_eq(t, "}")) in_entry = 0;
        char *l = (nvml_find(t, "@air.wg.barrier(") >= 0 || nvml_find(t, "@air.simdgroup.barrier(") >= 0) ? nvml_respell_barrier(line) : nvml_dup(line);
        if (!l) goto done;
        struct nvtr_s lt = nvtr_trim_start(nvml_cs(l));
        const long sopen = nvml_find(lt, "@air.set_threadgroups_per_grid_mesh_properties(");
        if (sopen >= 0 && nvml_find(lt, "call ") >= 0) {
            if (!in_entry) { free(l); goto done; }
            const size_t name_end = (size_t)sopen + strlen("@air.set_threadgroups_per_grid_mesh_properties");
            const long close = nvml_paren_close(lt, name_end);
            if (close < 0) { free(l); goto done; }
            struct nvml_parts ap = { 0 };
            nvml_split_args(nvtr_mk(lt.p + name_end + 1, (size_t)close - name_end - 1), &ap);
            char *t0 = NULL, *h = NULL, *t1 = NULL, *g = NULL;
            int bad = ap.oom || ap.n != 2 || !nvml_ty_val(ap.v[0], &t0, &h) || !nvml_ty_val(ap.v[1], &t1, &g) || strcmp(t1, "<3 x i32>") || strcmp(h, mgp_value);
            free(ap.v);
            if (!bad) {
                c++;
                if (opaque)
                    nvtr_printf(&out, "%.*s%%m2v.ga%zu = getelementptr inbounds i8, ptr addrspace(1) %s, i32 %%m2v.rec\n%.*sstore <3 x i32> %s, ptr addrspace(1) %%m2v.ga%zu, align 4\n",
                                (int)ind.n, ind.p, c, h, (int)ind.n, ind.p, g, c);
                else
                    nvtr_printf(&out, "%.*s%%m2v.ga%zu = getelementptr inbounds i8, i8 addrspace(1)* %s, i32 %%m2v.rec\n%.*s%%m2v.gp%zu = bitcast i8 addrspace(1)* %%m2v.ga%zu to <3 x i32> addrspace(1)*\n%.*sstore <3 x i32> %s, <3 x i32> addrspace(1)* %%m2v.gp%zu, align 4\n",
                                (int)ind.n, ind.p, c, h, (int)ind.n, ind.p, c, c, (int)ind.n, ind.p, g, c);
                nvtr_printf(&out, "%.*s%%m2v.gx%zu = extractelement <3 x i32> %s, i32 0\n%.*s%%m2v.gy%zu = extractelement <3 x i32> %s, i32 1\n%.*s%%m2v.gz%zu = extractelement <3 x i32> %s, i32 2\n%.*s%%m2v.gq%zu = mul i32 %%m2v.gx%zu, %%m2v.gy%zu\n%.*s%%m2v.gr%zu = mul i32 %%m2v.gq%zu, %%m2v.gz%zu\n%.*s%%m2v.gv%zu = mul i32 %%m2v.gr%zu, %u\n",
                            (int)ind.n, ind.p, c, g, (int)ind.n, ind.p, c, g, (int)ind.n, ind.p, c, g, (int)ind.n, ind.p, c, c, c, (int)ind.n, ind.p, c, c, c, (int)ind.n, ind.p, c, c, pk);
                char iv[300], nm[64], vv[64];
                snprintf(iv, sizeof iv, "%.*s", (int)ind.n, ind.p);
                snprintf(nm, sizeof nm, "%%m2v.gm%zu", c); snprintf(vv, sizeof vv, "%%m2v.gr%zu", c);
                nvml_emit_atomic_max(&out, opaque, iv, nm, h, 0, vv);
                snprintf(nm, sizeof nm, "%%m2v.gn%zu", c); snprintf(vv, sizeof vv, "%%m2v.gv%zu", c);
                nvml_emit_atomic_max(&out, opaque, iv, nm, h, 16, vv);
            }
            free(t0); free(h); free(t1); free(g); free(l);
            if (bad) goto done;
            continue;
        }
        nvtr_puts(&out, l); nvtr_puts(&out, "\n");
        free(l);
    }
    if (prologue || out.oom || !mgp_value || !*mgp_value || !c) goto done;
    if (out.p && strstr(out.p, "@air.set_threadgroups_per_grid_mesh_properties(")) goto done;
    {
        const uint32_t next = nvml_last_id(&nodes) + 1;
        const uint32_t buf_n = next, pay_n = next + 1, tgp_n = next + 2, ntg_n = next + 3, list_n = next + 4;
        const uint32_t grid_nodes[2] = { tgp_n, ntg_n };
        size_t added = 0, grid_index[2];
        for (int h = 0; h < 2; h++) grid_index[h] = held[h].have ? held[h].index : nparams + (++added) - 1;
        struct nvtr_buf newargs = { 0 };
        size_t nnew = 0;
        for (size_t i = 0; i < na; i++) {
            if (nnew++) nvtr_puts(&newargs, ", ");
            if (args[i] == mgp_node) nvtr_printf(&newargs, "!%u", buf_n);
            else if (have_payload && payload_node == args[i]) nvtr_printf(&newargs, "!%u", pay_n);
            else if (held[0].have && held[0].node == args[i]) nvtr_printf(&newargs, "!%u", grid_nodes[0]);
            else if (held[1].have && held[1].node == args[i]) nvtr_printf(&newargs, "!%u", grid_nodes[1]);
            else nvtr_printf(&newargs, "!%u", args[i]);
        }
        for (int h = 0; h < 2; h++) if (!held[h].have) { if (nnew++) nvtr_puts(&newargs, ", "); nvtr_printf(&newargs, "!%u", grid_nodes[h]); }
        char fpre[32];
        snprintf(fpre, sizeof fpre, "!%u = ", fnode);
        int bad = 0;
        it = nvml_lines(out.p ? out.p : "");
        while (!bad && nvml_next(&it, &line)) {
            if (nvtr_starts(line, "!air.object = ")) continue;
            if (nvtr_starts(line, fpre)) {
                struct nvtr_buf lb = { 0 };
                nvtr_put(&lb, line.p, line.n);
                if (!opaque) {
                    char fp[600];
                    snprintf(fp, sizeof fp, ")* @%s,", entry);
                    const long f = lb.p ? nvml_find(nvtr_mk(lb.p, lb.n), fp) : -1;
                    long ft_open = -1;
                    for (long q = f - 2; f >= 0 && q >= 0; q--) if (lb.p[q] == ' ' && lb.p[q + 1] == '(') { ft_open = q + 1; break; }
                    if (f < 0 || ft_open < 0) { free(lb.p); bad = 1; break; }
                    struct nvml_parts tys = { 0 };
                    nvml_split_args(nvtr_mk(lb.p + ft_open + 1, (size_t)(f - ft_open - 1)), &tys);
                    char **tv = calloc(tys.n + 2, sizeof *tv);
                    size_t ntv = tys.n;
                    for (size_t i = 0; tv && i < tys.n; i++) tv[i] = nvml_dup(tys.v[i]);
                    free(tys.v);
                    for (int h = 0; tv && h < 2 && !bad; h++) {
                        if (held[h].have) { if (held[h].index >= ntv) { bad = 1; break; } free(tv[held[h].index]); tv[held[h].index] = strdup("<3 x i32>"); }
                        else tv[ntv++] = strdup("<3 x i32>");
                    }
                    struct nvtr_buf nl = { 0 };
                    nvtr_put(&nl, lb.p, (size_t)ft_open + 1);
                    for (size_t i = 0; tv && i < ntv; i++) { if (i) nvtr_puts(&nl, ", "); nvtr_puts(&nl, tv[i] ? tv[i] : ""); }
                    nvtr_put(&nl, lb.p + f, lb.n - (size_t)f);
                    for (size_t i = 0; tv && i < ntv; i++) free(tv[i]);
                    if (!tv) bad = 1;
                    free(tv); free(lb.p); lb = nl;
                    if (bad) { free(lb.p); break; }
                }
                size_t a0, a1;
                if (!lb.p || !nvml_arg_list_span(nvtr_mk(lb.p, lb.n), entry, arg_list, &a0, &a1)) { free(lb.p); bad = 1; break; }
                nvtr_put(&kernel, lb.p, a0); nvtr_printf(&kernel, "!%u", list_n); nvtr_put(&kernel, lb.p + a1, lb.n - a1); nvtr_puts(&kernel, "\n");
                free(lb.p);
                continue;
            }
            nvtr_put(&kernel, line.p, line.n); nvtr_puts(&kernel, "\n");
        }
        if (bad || newargs.oom || kernel.oom) { free(newargs.p); goto done; }
        const char *kl = kernel.p ? strstr(kernel.p, "\n!air.kernel = !{") : NULL;
        if (kl) {
            const size_t atk = (size_t)(kl - kernel.p) + strlen("\n!air.kernel = !{");
            struct nvtr_buf kb = { 0 };
            nvtr_put(&kb, kernel.p, atk); nvtr_printf(&kb, "!%u, ", fnode); nvtr_puts(&kb, kernel.p + atk);
            free(kernel.p); kernel = kb;
        } else nvtr_printf(&kernel, "!air.kernel = !{!%u}\n", fnode);
        nvtr_printf(&kernel, "!%u = !{i32 %zu, !\"air.buffer\", !\"air.location_index\", i32 %u, i32 1, !\"air.read_write\", !\"air.address_space\", i32 1, !\"air.arg_type_size\", i32 1, !\"air.arg_type_align_size\", i32 1, !\"air.arg_type_name\", !\"uchar\", !\"air.arg_name\", !\"m2v_mesh_grid\"}\n"
                             "!%u = !{i32 %zu, !\"air.threadgroup_position_in_grid\", !\"air.arg_type_name\", !\"uint3\", !\"air.arg_name\", !\"m2v_tgp\"}\n"
                             "!%u = !{i32 %zu, !\"air.threadgroups_per_grid\", !\"air.arg_type_name\", !\"uint3\", !\"air.arg_name\", !\"m2v_ntg\"}\n"
                             "!%u = !{%s}\n", buf_n, mgp_index, NVML_OUT_BUFFER, tgp_n, grid_index[0], ntg_n, grid_index[1], list_n, newargs.p ? newargs.p : "");
        free(newargs.p);
        if (have_payload)
            nvtr_printf(&kernel, "!%u = !{i32 %zu, !\"air.buffer\", !\"air.location_index\", i32 %u, i32 1, !\"air.read_write\", !\"air.address_space\", i32 1, !\"air.arg_type_size\", i32 1, !\"air.arg_type_align_size\", i32 1, !\"air.arg_type_name\", !\"uchar\", !\"air.arg_name\", !\"m2v_payload\"}\n",
                        pay_n, payload_index, NVML_PAYLOAD_BUFFER);
        if (kernel.p && !strstr(kernel.p, "declare i32 @air.atomic.global.max.u.i32(")) {
            const char *nlb = strstr(kernel.p, "\n!");
            const size_t atk = nlb ? (size_t)(nlb - kernel.p) + 1 : kernel.n;
            struct nvtr_buf kb = { 0 };
            nvtr_put(&kb, kernel.p, atk); nvtr_puts(&kb, nvml_atomic_max_decl(opaque)); nvtr_put(&kb, kernel.p + atk, kernel.n - atk);
            free(kernel.p); kernel = kb;
        }
        if (kernel.oom) goto done;
    }
    *kout = nvml_name_numbered(kernel.p ? kernel.p : "", entry);
    rc = *kout ? NVMTL_MESH_OK : NVMTL_MESH_DECLINE;
done:
    free(nodes.v);
    for (int h = 0; h < 2; h++) free(held[h].tn);
    free(retyped); free(mgp_value); free(prologue); free(out.p); free(kernel.p); free(params.v);
    return rc;
}

/* the text has a byte past ASCII or a '\r' (declined) */
static int nvml_plain(const char *s) { for (; s && *s; s++) if ((unsigned char)*s >= 0x80 || *s == '\r') return 0; return 1; }

/* nvmtl_lower_mesh2: mode 0 direct, 1 behind an object stage, 2 an indirect draw; the object kernel (mode 1), the mesh
 * kernel and the vertex function (malloc'd), and the layout the translator gives (nv, np, k, vs, ps, idx_off, block, tr,
 * rs), or NVMTL_MESH_DECLINE */
static int nvmtl_mesh_lower_text_fc(const char *obj_ll, const char *obj_entry, const char *ll, const char *entry, uint32_t mode, uint32_t cap,
                                    const uint32_t *fc_index, const uint32_t *fc_size, const uint8_t *const *fc_payload, size_t nfc,
                                    char **oout, char **kout, char **vout, uint32_t lay[9]);
static inline int nvmtl_mesh_lower_text(const char *obj_ll, const char *obj_entry, const char *ll, const char *entry, uint32_t mode, uint32_t cap,
                                 char **oout, char **kout, char **vout, uint32_t lay[9])
{
    return nvmtl_mesh_lower_text_fc(obj_ll, obj_entry, ll, entry, mode, cap, NULL, NULL, NULL, 0, oout, kout, vout, lay);
}
/* round 21 (nvmtl_lower_mesh3): with the mesh function's constants, which decide its gated outputs */
static int nvmtl_mesh_lower_text_fc(const char *obj_ll, const char *obj_entry, const char *ll, const char *entry, uint32_t mode, uint32_t cap,
                                    const uint32_t *fc_index, const uint32_t *fc_size, const uint8_t *const *fc_payload, size_t nfc,
                                    char **oout, char **kout, char **vout, uint32_t lay[9])
{
    *oout = *kout = *vout = NULL;
    if (!ll || !entry || !nvml_plain(ll) || !nvml_plain(entry) || mode > 2) return NVMTL_MESH_DECLINE;
    const enum nvml_link link = mode == 0 ? NVML_DIRECT : mode == 1 ? NVML_OBJECT : NVML_INDIRECT;
    if (link != NVML_DIRECT && cap == 0) return NVMTL_MESH_DECLINE;
    uint32_t rs = 0;
    if (link == NVML_INDIRECT) {
        uint32_t n;
        if (!nvml_payload_len(ll, entry, &n) || n) return NVMTL_MESH_DECLINE;
        rs = nvml_record_stride(0);
    } else if (link == NVML_OBJECT) {
        if (!obj_ll || !obj_entry || !nvml_plain(obj_ll) || !nvml_plain(obj_entry)) return NVMTL_MESH_DECLINE;
        uint32_t op, mp;
        if (!nvml_payload_len(obj_ll, obj_entry, &op) || !nvml_payload_len(ll, entry, &mp) || mp > op) return NVMTL_MESH_DECLINE;
        rs = nvml_record_stride(op);
    }
    struct nvml_layout L;
    uint32_t tr = 0;
    if (nfc && (!fc_index || !fc_size || !fc_payload)) return NVMTL_MESH_DECLINE;
    if (nvml_lower_mesh(ll, entry, link, rs, cap, fc_index, fc_size, fc_payload, nfc, kout, vout, &L, &tr) != NVMTL_MESH_OK) return NVMTL_MESH_DECLINE;
    if (link == NVML_OBJECT && nvml_lower_object(obj_ll, obj_entry, &L, tr, rs, oout) != NVMTL_MESH_OK) {
        free(*kout); free(*vout); *kout = *vout = NULL;
        return NVMTL_MESH_DECLINE;
    }
    const uint32_t v[9] = { L.nv, L.np, L.k, L.vs, L.ps, L.idx_off, L.block, tr, rs };
    memcpy(lay, v, sizeof v);
    return NVMTL_MESH_OK;
}
#endif
