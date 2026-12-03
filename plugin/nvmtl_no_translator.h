/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

/* nvmtl_no_translator.h - round 29: the measure of the AIR-to-NIR road's independence from the AIR-to-SPIR-V translator.
   NVMTL_AIR_NIR_NO_TRANSLATOR=1 (development plugins only: a release plugin compiles the switch out, nvmtl_ntx_on is 0)
   blocks every entry into the translator that a function can cause: making its SPIR-V (at newFunctionWithName:, at a
   pipeline that takes the SPIR-V road, for a variant, a stage-in layout, a linked or a lowered stage), the road's
   descriptor retry (the translator's module asked for the buffers it keeps), the translator's reflection, its link of
   visible functions or of dynamic libraries, its tile rewrite, its mesh lowering and the address lowering of a module.
   A blocked entry fails as the translator's refusal would, and the log says once per function and entry which entry was
   called and why: "NO-TRANSLATOR<TAB>entry<TAB>stage<TAB>function<TAB>why" (tools/air-nir/independence.py counts them).
   The translator's library is still opened once per process (the cache tag the shader caches and the library index are
   named by): that is said once too, as the entry "load" of function "-", and not blocked.
   The entries' names and the once-per-function rule are here, pure, so tools/test_no_translator.c holds them without
   Metal. */
#ifndef NVMTL_NO_TRANSLATOR_H
#define NVMTL_NO_TRANSLATOR_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The entries, as the log names them (the table groups by them) */
#define NVMTL_NTX_SPIRV       "spirv"             /* a function's SPIR-V (any path), its cache entry included */
#define NVMTL_NTX_DESCRIPTORS "descriptor-retry"  /* the road asks the translator's module which buffers it keeps */
#define NVMTL_NTX_REFLECT     "reflection"        /* the translator's reflection of a function */
#define NVMTL_NTX_LINK        "link"              /* the translator links visible functions, a table or dynamic libraries */
#define NVMTL_NTX_TILE        "tile-rewrite"      /* the translator's rewrite of a tile function */
#define NVMTL_NTX_MESH        "mesh-lowering"     /* the translator lowers a mesh pipeline's stages */
#define NVMTL_NTX_LOWER       "address-lowering"  /* the translator lowers a module's buffer addresses */
#define NVMTL_NTX_LOAD        "load"              /* the translator's library opened (process-wide, not blocked) */

/* The switch's value: on only for a value that starts with 1 */
static inline int nvmtl_ntx_env_on(const char *value) { return value && value[0] == '1'; }

/* Once per function and entry: a set of 64-bit keys (FNV-1a of entry, a separator, stage, a separator, name), open
   addressing, NVMTL_NTX_SEEN_MAX slots. nvmtl_ntx_first answers 1 the first time a key is seen and 0 after; once the set
   is full every call answers 1 (a line too many, never one missing). */
#define NVMTL_NTX_SEEN_MAX 8192u
struct nvmtl_ntx_seen { uint64_t key[NVMTL_NTX_SEEN_MAX]; unsigned count; };

static inline uint64_t nvmtl_ntx_key(const char *entry, const char *stage, const char *name)
{
    uint64_t h = 1469598103934665603ull;
    const char *parts[3] = { entry ? entry : "", stage ? stage : "", name ? name : "" };
    for (int p = 0; p < 3; p++) {
        for (const unsigned char *c = (const unsigned char *)parts[p]; *c; c++) { h ^= *c; h *= 1099511628211ull; }
        h ^= 0x1f; h *= 1099511628211ull;
    }
    return h ? h : 1;   /* 0 marks an empty slot */
}

static inline int nvmtl_ntx_first(struct nvmtl_ntx_seen *s, const char *entry, const char *stage, const char *name)
{
    const uint64_t k = nvmtl_ntx_key(entry, stage, name);
    if (s->count >= NVMTL_NTX_SEEN_MAX - NVMTL_NTX_SEEN_MAX / 8) return 1;
    for (unsigned i = (unsigned)(k % NVMTL_NTX_SEEN_MAX), n = 0; n < NVMTL_NTX_SEEN_MAX; i = (i + 1) % NVMTL_NTX_SEEN_MAX, n++) {
        if (s->key[i] == k) return 0;
        if (!s->key[i]) { s->key[i] = k; s->count++; return 1; }
    }
    return 1;
}

/* The log line: tabs and newlines in a field become spaces so a line is always five fields. Round 31: the production
   path's measure (the switch off) says each entry into the translator actually called, once per function and entry, as
   "TRANSLATOR-CALL<TAB>entry<TAB>stage<TAB>function<TAB>why" (nvmtl_ntx_line_tag with that tag). */
#define NVMTL_NTX_TAG_BLOCKED "NO-TRANSLATOR"
#define NVMTL_NTX_TAG_CALLED  "TRANSLATOR-CALL"
static inline size_t nvmtl_ntx_line_tag(char *out, size_t cap, const char *tag, const char *entry, const char *stage,
                                        const char *name, const char *why)
{
    if (!cap) return 0;
    const char *f[5] = { tag ? tag : NVMTL_NTX_TAG_BLOCKED, entry ? entry : "?", stage && *stage ? stage : "-",
                         name && *name ? name : "?", why && *why ? why : "no reason given" };
    size_t at = 0;
    for (int i = 0; i < 5; i++) {
        if (i && at + 1 < cap) out[at++] = '\t';
        for (const char *c = f[i]; *c && at + 1 < cap; c++) out[at++] = (*c == '\t' || *c == '\n' || *c == '\r') ? ' ' : *c;
    }
    out[at] = 0;
    return at;
}
static inline size_t nvmtl_ntx_line(char *out, size_t cap, const char *entry, const char *stage, const char *name, const char *why)
{
    return nvmtl_ntx_line_tag(out, cap, NVMTL_NTX_TAG_BLOCKED, entry, stage, name, why);
}

#endif
