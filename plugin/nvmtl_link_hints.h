/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

/* nvmtl_link_hints.h - round 31: a linked text's optimization hints dropped before the AIR-to-NIR frontend reads it.
   The link (nvmtl_link_refs.h, nvmtl_link_tables.h, or the translator's own) appends each linked module's functions to
   the entry's text as they are, instruction attachments included (", !tbaa !26"), numbered in their own module: in the
   linked text such a number names a node the text does not define, which LLVM's parser refuses ("use of undefined
   metadata", the function then took the SPIR-V road), or another node of the entry's, a wrong hint for LLVM's passes
   (a !range read from a node that is not one). The translator's text reader reads no attachment, so its link never had
   to carry them. Here, in every function body of a linked text, the hint attachments !tbaa, !tbaa.struct, !alias.scope,
   !noalias, !range and !llvm.loop (the only kinds of the AIR cache's 6,001 files surveyed in round 31) are dropped, and
   so is each call of llvm.experimental.noalias.scope.decl, whose operand is such a node. They are hints only: no value
   the function computes changes without them. Any other reference to a node stays (the parser judges it).
   nvmtl_link_hints_dropped: 1 and *out (malloc'd, NUL-terminated, *out_n bytes) when something was dropped (*dropped how
   many), 0 when nothing was (no copy), -1 without memory. Pure C: tools/test_link_hints.c holds it. */
#ifndef NVMTL_LINK_HINTS_H
#define NVMTL_LINK_HINTS_H

#include <stdlib.h>
#include <string.h>

static const char *const nvmtl_link_hint_kinds[] = { "tbaa", "tbaa.struct", "alias.scope", "noalias", "range", "llvm.loop" };

/* the length of ", !kind !N" at p (an attachment of a dropped kind), 0 if it is not one */
static inline size_t nvmtl_link_hint_at(const char *p, const char *end)
{
    if (end - p < 5 || p[0] != ',' || p[1] != ' ' || p[2] != '!') return 0;
    const char *k = p + 3, *q = k;
    while (q < end && ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '.' || *q == '_')) q++;
    const size_t kn = (size_t)(q - k);
    int known = 0;
    for (size_t i = 0; i < sizeof nvmtl_link_hint_kinds / sizeof nvmtl_link_hint_kinds[0] && !known; i++)
        known = strlen(nvmtl_link_hint_kinds[i]) == kn && !memcmp(nvmtl_link_hint_kinds[i], k, kn);
    if (!known || end - q < 3 || q[0] != ' ' || q[1] != '!' || q[2] < '0' || q[2] > '9') return 0;
    q += 2;
    while (q < end && *q >= '0' && *q <= '9') q++;
    if (q < end && *q != ',' && *q != ' ' && *q != '\n' && *q != '\r') return 0;   /* "!12abc": not a node number */
    return (size_t)(q - p);
}

static inline int nvmtl_link_hints_dropped(const char *text, size_t n, char **out, size_t *out_n, unsigned *dropped)
{
    *out = NULL; *out_n = 0; if (dropped) *dropped = 0;
    char *o = NULL; size_t w = 0; unsigned d = 0; int body = 0;
    for (size_t at = 0; at < n;) {
        const char *line = text + at, *nl = memchr(line, '\n', n - at);
        const size_t len = nl ? (size_t)(nl - line) : n - at, next = at + len + (nl ? 1 : 0);
        const char *end = line + len;
        if (!body && len > 7 && !memcmp(line, "define ", 7)) body = 1;
        else if (body && len >= 1 && line[0] == '}') body = 0;
        else if (body && len > 2 && line[0] == ' ') {
            /* a call of llvm.experimental.noalias.scope.decl: the whole line */
            const char *decl = "@llvm.experimental.noalias.scope.decl(";
            const size_t dl = strlen(decl);
            int scope = 0;
            for (const char *p = line; p + dl <= end && !scope; p++) scope = *p == '@' && !memcmp(p, decl, dl);
            size_t first = 0; const char *fp = NULL;
            for (const char *p = line; p < end && !scope && !first; p++) if (*p == ',' && (first = nvmtl_link_hint_at(p, end))) fp = p;
            if (scope || first) {
                if (!o) { o = malloc(n + 1); if (!o) return -1; memcpy(o, text, at); w = at; }
                if (scope) { d++; at = next; continue; }
                const char *p = line;
                while (p < end) {
                    const size_t h = (p == fp) ? first : (*p == ',' ? nvmtl_link_hint_at(p, end) : 0);
                    if (h) { p += h; d++; continue; }
                    o[w++] = *p++;
                }
                if (nl) o[w++] = '\n';
                at = next;
                continue;
            }
        }
        if (o) { memcpy(o + w, line, next - at); w += next - at; }
        at = next;
    }
    if (!o) return 0;
    o[w] = 0;
    *out = o; *out_n = w; if (dropped) *dropped = d;
    return 1;
}

#endif
