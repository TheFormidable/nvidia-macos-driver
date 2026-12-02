/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * nvmtl_air_nir.h - the parts of the plugin's AIR-to-NIR road for compute pipelines (NVMTLAirNir.m) that are pure C, so
 * tools/test_air_nir_plugin.c proves them without the plugin: the switch, the descriptor masks a result gives the
 * plugin's set-0 bands, the threadgroup sizes the road runs, the constexpr-sampler agreement with the translator, the
 * shader-cache entry, the per-process fallback list and WindowServer's crash marker.
 *
 * nvmtl_air_nir_abi.h beside it is a copy of nvk/air/nvmtl_air_nir_abi.h (the plugin is built from plugin/ alone);
 * tools/test_air_nir_plugin.py holds the two to the same bytes.
 */
#ifndef NVMTL_AIR_NIR_H
#define NVMTL_AIR_NIR_H
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "nvmtl_air_nir_abi.h"

/* NVMTL_AIR_NIR (environment or the settings file): the one exit. "0" keeps every pipeline on the SPIR-V road, as
 * before. Anything else, or unset, is on, WindowServer included since 3.0.24, which is guarded by its crash marker
 * (nvmtl_air_nir_ws_marker_name) besides the per-process fallback every process has. */
static inline int nvmtl_air_nir_switch(const char *value, const char *program)
{
    (void)program;
    if (value && value[0] == '0') return 0;
    return 1;
}

/* WindowServer's crash marker (NVMTLAirNir.m nvmtl_air_nir_ws_arm): written in its shader-cache folder before its
 * first pipeline on the road, removed after a clean minute; a start that finds it puts WindowServer on the fallback
 * list, so that start and the rest of the driver build stay on the SPIR-V road. Its name, for a build identity. */
static inline int nvmtl_air_nir_ws_marker_name(char *out, size_t cap, const char *build)
{
    const size_t n = build ? strlen(build) : 0;
    if (!n || n > 64) return -1;
    const int k = snprintf(out, cap, "airnir-ws-%s.marker", build);
    return k < 0 || (size_t)k >= cap ? -1 : 0;
}

/* The plugin's set-0 bands, by index into its binding table (plugin/nvmtl_vk.c NVMTL_NBUF, NVMTL_NTEX, NVMTL_NSAMP,
 * NVMTL_ADDRESS_BINDING): buffers 0-31, textures 32-159, samplers 160-191, the address table 192 (binding 640); the
 * storage textures (480 + n) are counted by stex_hi, not in the mask. */
#define NVMTL_AN_TEX0 32u
#define NVMTL_AN_SAMP0 160u
#define NVMTL_AN_TABLE 192u
#define NVMTL_AN_BIT(m, i) (((m)[(i) / 32] >> ((i) % 32)) & 1u)

/* What the dispatch writes for a kernel on this road, from its result: bmask (the bindings it reads: the table, each
 * sampled texture and sampler slot), stex_hi (one past its highest storage texture) and tbm (texel buffers: words 0-1
 * the texture band, 2-3 the storage band), as the SPIR-V road reads them from a module (nvmtl_spirv_bmask,
 * nvmtl_spirv_stex_hi, nvmtl_spirv_texel_mask). -1 for a result that names a texel buffer that is not a texture. */
static inline int nvmtl_air_nir_masks(const struct nvmtl_air_nir_result *r, uint64_t bmask[4], uint32_t *stex_hi, uint64_t tbm[4])
{
    memset(bmask, 0, 4 * sizeof *bmask); memset(tbm, 0, 4 * sizeof *tbm); *stex_hi = 0;
    bmask[NVMTL_AN_TABLE >> 6] |= 1ull << (NVMTL_AN_TABLE & 63);
    for (uint32_t i = 0; i < 128; i++) {
        if ((NVMTL_AN_BIT(r->texbuf_mask, i) && !NVMTL_AN_BIT(r->texture_mask, i)) ||
            (NVMTL_AN_BIT(r->stexbuf_mask, i) && !NVMTL_AN_BIT(r->storage_mask, i))) return -1;
        if (NVMTL_AN_BIT(r->texture_mask, i)) {
            const uint32_t k = NVMTL_AN_TEX0 + i;
            bmask[k >> 6] |= 1ull << (k & 63);
            if (NVMTL_AN_BIT(r->texbuf_mask, i)) tbm[i >> 6] |= 1ull << (i & 63);
        }
        if (NVMTL_AN_BIT(r->storage_mask, i)) {
            *stex_hi = i + 1;
            if (NVMTL_AN_BIT(r->stexbuf_mask, i)) tbm[2 + (i >> 6)] |= 1ull << (i & 63);
        }
    }
    for (uint32_t i = 0; i < 32; i++)
        if ((r->sampler_mask >> i) & 1u) { const uint32_t k = NVMTL_AN_SAMP0 + i; bmask[k >> 6] |= 1ull << (k & 63); }
    /* version 7: the buffers read through their storage-buffer descriptors, at bindings 0-31 as the SPIR-V road's
     * module declares them (nvmtl_air_nir_kept_buffers) */
    if (r->size >= offsetof(struct nvmtl_air_nir_result, descriptor_mask) + sizeof r->descriptor_mask)
        bmask[0] |= (uint64_t)r->descriptor_mask;
    return 0;
}

/* The [[buffer(n)]] arguments a module keeps as storage-buffer descriptors once the SPIR-V road's pipeline has lowered its
 * buffer addresses (the translator's wrapper, buffer_addresses.rs kept_roots: every one, when it lowered nothing): bit
 * n for each StorageBuffer variable at set 0, binding n below 32 (the buffer band; the table is at 640). The road hands
 * them to the frontend (NVMTL_AIR_NIR_DESCRIPTORS), which reads each through its descriptor as that module does. -1 for
 * a module this does not read, or one with a Uniform block in the band (a form of buffer the frontend does not make). */
static inline int nvmtl_air_nir_kept_buffers(const uint32_t *w, size_t nw, uint32_t *mask)
{
    *mask = 0;
    if (!w || nw < 5 || w[0] != 0x07230203u) return -1;
    const uint32_t bound = w[3];
    if (!bound || bound > (1u << 22)) return -1;
    /* per id: its set + 1, its binding + 1, and for a variable its storage class + 1 */
    uint32_t *set = (uint32_t *)calloc(bound, sizeof *set), *bind = (uint32_t *)calloc(bound, sizeof *bind);
    uint32_t *sc = (uint32_t *)calloc(bound, sizeof *sc);
    int rc = set && bind && sc ? 0 : -1;
    for (size_t i = 5; rc == 0 && i < nw; ) {
        const uint32_t n = w[i] >> 16, op = w[i] & 0xffffu;
        if (!n || i + n > nw) { rc = -1; break; }
        if (op == 71 && n >= 4 && w[i + 1] < bound && w[i + 2] == 34) set[w[i + 1]] = w[i + 3] + 1;      /* DescriptorSet */
        if (op == 71 && n >= 4 && w[i + 1] < bound && w[i + 2] == 33) bind[w[i + 1]] = w[i + 3] + 1;     /* Binding */
        if (op == 59 && n >= 4 && w[i + 2] < bound) sc[w[i + 2]] = w[i + 3] + 1;                          /* OpVariable */
        i += n;
    }
    for (uint32_t v = 0; rc == 0 && v < bound; v++) {
        if (set[v] != 1 || !bind[v] || bind[v] > 32) continue;
        if (sc[v] == 12 + 1) *mask |= 1u << (bind[v] - 1);        /* StorageBuffer */
        else if (sc[v] == 2 + 1) rc = -1;                          /* Uniform */
    }
    free(set); free(bind); free(sc);
    if (rc) *mask = 0;
    return rc;
}

/* How the module reads and writes each buffer nvmtl_air_nir_kept_buffers names (round 10, request descriptor_elem_bits and
 * descriptor_store_guarded): bits[n], the width every scalar of its runtime array's element has (NVMTL_AIR_NIR_ELEM_MIXED:
 * integer and float scalars of more than one width, round 11; 0: a member of another type, or no runtime array), and bit n
 * of *guarded when a store through it sits under the branch of a 64-bit unsigned compare (the
 * translator's raw store, emit_raw_store: byte offset <= UINT32_MAX - (size - 1)). 0, or -1 for a module this does not
 * read. */
static inline unsigned nvmtl_air_nir_leaf_bits(const uint32_t *op, const uint32_t *a0, const uint32_t *a1,
                                               const uint32_t *nm, const uint32_t *mem, uint32_t bound, uint32_t ty, int depth)
{
    if (ty >= bound || depth > 8) return 0;
    switch (op[ty]) {
    case 21: case 22: return a0[ty];                                            /* OpTypeInt, OpTypeFloat: width */
    case 23: case 28: return nvmtl_air_nir_leaf_bits(op, a0, a1, nm, mem, bound, a0[ty], depth + 1);   /* vector, array */
    case 30: {                                                                   /* OpTypeStruct */
        /* every member alike: their width; integer and float scalars of more than one width (round 11): mixed, which
         * the translator's module types member by member (NVMTL_AIR_NIR_ELEM_MIXED); a member of any other type: 0 */
        unsigned w = 0; int mixed = 0;
        for (uint32_t k = 0; k < nm[ty]; k++) {
            const unsigned m = nvmtl_air_nir_leaf_bits(op, a0, a1, nm, mem, bound, mem[a1[ty] + k], depth + 1);
            if (!m) return 0;
            if (m == NVMTL_AIR_NIR_ELEM_MIXED || (w && m != w)) mixed = 1;
            else w = m;
        }
        return mixed ? NVMTL_AIR_NIR_ELEM_MIXED : w;
    }
    default: return 0;
    }
}
static inline int nvmtl_air_nir_kept_forms(const uint32_t *w, size_t nw, uint8_t bits[32], uint32_t *guarded)
{
    memset(bits, 0, 32); *guarded = 0;
    if (!w || nw < 5 || w[0] != 0x07230203u) return -1;
    const uint32_t bound = w[3];
    if (!bound || bound > (1u << 22)) return -1;
    /* per id: its type op and first operands (a type), a struct's member list (into mem), the variable's decorations, a
     * value's type, an access chain's base, a label's guard */
    uint32_t *op = (uint32_t *)calloc(bound, 4), *a0 = (uint32_t *)calloc(bound, 4), *a1 = (uint32_t *)calloc(bound, 4);
    uint32_t *nm = (uint32_t *)calloc(bound, 4), *set = (uint32_t *)calloc(bound, 4), *bind = (uint32_t *)calloc(bound, 4);
    uint32_t *sc = (uint32_t *)calloc(bound, 4), *vty = (uint32_t *)calloc(bound, 4), *base = (uint32_t *)calloc(bound, 4);
    uint8_t *ule = (uint8_t *)calloc(bound, 1), *gl = (uint8_t *)calloc(bound, 1);
    uint32_t *mem = (uint32_t *)calloc(nw, 4);
    int rc = op && a0 && a1 && nm && set && bind && sc && vty && base && ule && gl && mem ? 0 : -1;
    uint32_t nmem = 0, cur = 0;
    for (size_t i = 5; rc == 0 && i < nw; ) {
        const uint32_t n = w[i] >> 16, o = w[i] & 0xffffu;
        if (!n || i + n > nw) { rc = -1; break; }
        const uint32_t *a = w + i + 1;
        if ((o == 21 || o == 22) && n >= 3 && a[0] < bound) { op[a[0]] = o; a0[a[0]] = a[1]; }
        else if ((o == 23 || o == 28 || o == 29) && n >= 3 && a[0] < bound) { op[a[0]] = o; a0[a[0]] = a[1]; }
        else if (o == 30 && n >= 2 && a[0] < bound) { op[a[0]] = o; a1[a[0]] = nmem; nm[a[0]] = n - 2; for (uint32_t k = 2; k < n; k++) mem[nmem++] = a[k - 1]; }
        else if (o == 32 && n >= 4 && a[0] < bound) { op[a[0]] = o; a0[a[0]] = a[2]; }                  /* pointer -> pointee */
        else if (o == 71 && n >= 4 && a[0] < bound && a[1] == 34) set[a[0]] = a[2] + 1;
        else if (o == 71 && n >= 4 && a[0] < bound && a[1] == 33) bind[a[0]] = a[2] + 1;
        else if (o == 59 && n >= 4 && a[1] < bound) { sc[a[1]] = a[2] + 1; vty[a[1]] = a[0]; base[a[1]] = a[1]; }
        else if ((o == 65 || o == 66 || o == 67 || o == 70) && n >= 4 && a[1] < bound && a[2] < bound) base[a[1]] = base[a[2]] ? base[a[2]] : a[2];
        else if (o == 178 && n >= 5 && a[1] < bound && a[2] < bound && vty[a[2]] < bound && op[vty[a[2]]] == 21 && a0[vty[a[2]]] == 64) ule[a[1]] = 1;
        else if (o == 250 && n >= 4 && a[0] < bound && a[1] < bound && ule[a[0]]) gl[a[1]] = 1;
        else if (o == 248 && n >= 2 && a[0] < bound) cur = a[0];
        else if (o == 62 && n >= 3 && a[0] < bound && gl[cur] && base[a[0]] < bound && bind[base[a[0]]] && bind[base[a[0]]] <= 32 &&
                 set[base[a[0]]] == 1 && sc[base[a[0]]] == 12 + 1)
            *guarded |= 1u << (bind[base[a[0]]] - 1);
        /* a value's type, for the compares above: every instruction whose first operand is a type and second its result */
        if (n >= 3 && a[0] < bound && a[1] < bound && op[a[0]] && o != 71 && o != 59 && o != 32 && !(o >= 19 && o <= 39)) vty[a[1]] = a[0];
        i += n;
    }
    for (uint32_t v = 0; rc == 0 && v < bound; v++) {
        if (set[v] != 1 || !bind[v] || bind[v] > 32 || sc[v] != 12 + 1) continue;
        const uint32_t pt = vty[v] < bound ? vty[v] : 0, blk = pt && op[pt] == 32 ? a0[pt] : 0;
        if (!blk || blk >= bound || op[blk] != 30 || !nm[blk]) continue;
        const uint32_t m0 = mem[a1[blk]];
        if (m0 < bound && (op[m0] == 29 || op[m0] == 28))
            bits[bind[v] - 1] = (uint8_t)nvmtl_air_nir_leaf_bits(op, a0, a1, nm, mem, bound, a0[m0], 0);
    }
    free(op); free(a0); free(a1); free(nm); free(set); free(bind); free(sc); free(vty); free(base); free(ule); free(gl); free(mem);
    if (rc) { memset(bits, 0, 32); *guarded = 0; }
    return rc;
}

/* A threadgroup size the road compiles: every dimension from 1 to the device's per-dimension limit w and at most
 * max_inv (and the frontend's 1024) invocations. Any other size (one the SPIR-V road linearizes) runs that road. */
static inline int nvmtl_air_nir_size_ok(const uint32_t l[3], const uint32_t w[3], uint32_t max_inv)
{
    for (int d = 0; d < 3; d++) if (!l[d] || l[d] > w[d]) return 0;
    const uint64_t n = (uint64_t)l[0] * l[1] * l[2];
    return n <= max_inv && n <= 1024;
}

/* The constexpr samplers are bound by the translator's reflection (StaticSampler entries, nvmtl_static_samplers): the
 * road is taken only when the result puts them at exactly the slots that reflection names. slots[] needs no order. */
static inline int nvmtl_air_nir_statics_match(const struct nvmtl_air_nir_result *r, const uint32_t *slots, unsigned n)
{
    uint64_t a = 0, b = 0;
    if (r->static_sampler_count > 32 || n > 32) return 0;
    for (unsigned k = 0; k < r->static_sampler_count; k++) { if (r->static_samplers[k].slot >= 32) return 0; a |= 1ull << r->static_samplers[k].slot; }
    for (unsigned k = 0; k < n; k++) { if (slots[k] >= 32) return 0; b |= 1ull << slots[k]; }
    return a == b && __builtin_popcountll(a) == (int)r->static_sampler_count && __builtin_popcountll(b) == (int)n;
}

/* A shader-cache entry (the plugin's spvcache folder, stage "nir1"): this header, the result as the frontend wrote it
 * (its nir pointer zero), then the serialized shader. A refusal is kept too, with its status and message and no
 * shader, so a process does not translate a kernel the frontend refused again. A refusal of the plugin's own (NVK
 * would not create the pipeline) has status NVMTL_AN_NO_PIPELINE. */
#define NVMTL_AN_ENTRY_MAGIC 0x31524e41u   /* "ANR1" */
#define NVMTL_AN_NO_PIPELINE 100
struct nvmtl_air_nir_entry_head {
    uint32_t magic;
    uint32_t result_size;   /* NVMTL_AN_RESULT_CACHED of the writer: another size is a miss */
    int32_t status;
    uint32_t blob_size;
};
/* Round 26: the part of the result an entry keeps, the result up to the validation report (version 15's no_oracle, a
 * pointer of the process that asked, never cached): the entries keep the form and size they had before version 15 */
#define NVMTL_AN_RESULT_CACHED ((size_t)NVMTL_AIR_NIR_RESULT_V14_SIZE)
_Static_assert(NVMTL_AIR_NIR_RESULT_V14_SIZE == offsetof(struct nvmtl_air_nir_result, no_oracle), "the cached result ends at no_oracle");
static inline size_t nvmtl_air_nir_entry_size(size_t blob_size)
{
    return sizeof(struct nvmtl_air_nir_entry_head) + NVMTL_AN_RESULT_CACHED + blob_size;
}
/* out holds nvmtl_air_nir_entry_size(blob_size) bytes; returns that size */
static inline size_t nvmtl_air_nir_entry_pack(uint8_t *out, int32_t status, const struct nvmtl_air_nir_result *r,
                                              const void *blob, size_t blob_size)
{
    struct nvmtl_air_nir_entry_head h = { NVMTL_AN_ENTRY_MAGIC, (uint32_t)NVMTL_AN_RESULT_CACHED, status, (uint32_t)blob_size };
    struct nvmtl_air_nir_result copy = *r;
    copy.nir = NULL;
    copy.size = (uint32_t)NVMTL_AN_RESULT_CACHED;
    memcpy(out, &h, sizeof h);
    memcpy(out + sizeof h, &copy, NVMTL_AN_RESULT_CACHED);
    if (blob_size) memcpy(out + sizeof h + NVMTL_AN_RESULT_CACHED, blob, blob_size);
    return nvmtl_air_nir_entry_size(blob_size);
}
/* 0 and the parts for an entry this build wrote (a shader for status OK, none for a refusal), -1 for anything else */
static inline int nvmtl_air_nir_entry_unpack(const uint8_t *in, size_t n, int32_t *status, struct nvmtl_air_nir_result *r,
                                             const uint8_t **blob, size_t *blob_size)
{
    struct nvmtl_air_nir_entry_head h;
    if (!in || n < sizeof h + NVMTL_AN_RESULT_CACHED) return -1;
    memcpy(&h, in, sizeof h);
    if (h.magic != NVMTL_AN_ENTRY_MAGIC || h.result_size != NVMTL_AN_RESULT_CACHED || n != nvmtl_air_nir_entry_size(h.blob_size)) return -1;
    if ((h.status == NVMTL_AIR_NIR_OK) != (h.blob_size != 0)) return -1;
    memset(r, 0, sizeof *r);
    memcpy(r, in + sizeof h, NVMTL_AN_RESULT_CACHED);
    if (r->size != NVMTL_AN_RESULT_CACHED) return -1;
    r->size = sizeof *r;
    r->nir = NULL;
    r->message[sizeof r->message - 1] = 0;
    *status = h.status;
    *blob = h.blob_size ? in + sizeof h + NVMTL_AN_RESULT_CACHED : NULL;
    *blob_size = h.blob_size;
    return 0;
}

/* The per-process fallback list (NVMTLAirNir.m nvmtl_air_nir_gpu_fault): a process whose GPU channel faulted while it
 * had pipelines on the road is written to "airnir-off-<build>.txt" in the plugin's shader-cache folder, one name per
 * line, and starts on the SPIR-V road while that driver build (this plugin and this NVK) is installed. A list of
 * another build is removed, so a new build tries the road again. */
#define NVMTL_AN_OFF_PREFIX "airnir-off-"
#define NVMTL_AN_OFF_SUFFIX ".txt"
/* The list's file name for a build identity (hex digits); -1 for an identity that is empty, not hex, or too long */
static inline int nvmtl_air_nir_off_name(char *out, size_t cap, const char *build)
{
    const size_t n = build ? strlen(build) : 0;
    if (!n || n > 64) return -1;
    for (size_t i = 0; i < n; i++)
        if (!((build[i] >= '0' && build[i] <= '9') || (build[i] >= 'a' && build[i] <= 'f'))) return -1;
    const int k = snprintf(out, cap, "%s%s%s", NVMTL_AN_OFF_PREFIX, build, NVMTL_AN_OFF_SUFFIX);
    return k < 0 || (size_t)k >= cap ? -1 : 0;
}
/* 1 when file (a name in the folder) is the list of a build other than build's */
static inline int nvmtl_air_nir_off_stale(const char *file, const char *build)
{
    const size_t lp = sizeof NVMTL_AN_OFF_PREFIX - 1, ls = sizeof NVMTL_AN_OFF_SUFFIX - 1, n = file ? strlen(file) : 0;
    if (n <= lp + ls || strncmp(file, NVMTL_AN_OFF_PREFIX, lp) || strcmp(file + n - ls, NVMTL_AN_OFF_SUFFIX)) return 0;
    const size_t bn = build ? strlen(build) : 0;
    return !(n - lp - ls == bn && !strncmp(file + lp, build, bn));
}
/* The line a process name is written as: the name with any byte below 0x20 as '?', and a newline; 0 when it does not
 * fit or the name is empty */
static inline size_t nvmtl_air_nir_off_line(char *out, size_t cap, const char *name)
{
    const size_t n = name ? strlen(name) : 0;
    if (!n || n + 2 > cap) return 0;
    for (size_t i = 0; i < n; i++) out[i] = (unsigned char)name[i] < 0x20 ? '?' : name[i];
    out[n] = '\n'; out[n + 1] = 0;
    return n + 1;
}
/* 1 when the list's text (n bytes, not terminated) holds name as a whole line */
static inline int nvmtl_air_nir_off_listed(const char *text, size_t n, const char *name)
{
    char want[256];
    const size_t k = nvmtl_air_nir_off_line(want, sizeof want, name);
    if (!text || !k) return 0;
    for (size_t at = 0; at < n;) {
        const char *nl = memchr(text + at, '\n', n - at);
        const size_t len = (nl ? (size_t)(nl - text) : n) - at;
        if (len == k - 1 && !memcmp(text + at, want, k - 1)) return 1;
        at += len + 1;
    }
    return 0;
}
#endif
