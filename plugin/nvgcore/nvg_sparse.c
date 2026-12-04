/* SPDX-License-Identifier: Apache-2.0 */
/* F3 sparse logic of nvg-core: Metal tile regions, mip tail and sparse heap pages turned into vkQueueBindSparse binds.
 *
 * The driver owns the layout: granularity and the mip tail (first level, size, offset, stride) are copied from its
 * answers for the VkImage. Measured on the RTX 5050 (probe P1/P2, 2026-12-04): one tile is one 64 KiB block, tiles
 * of the levels before the tail sit in order (level, layer, z, y, x), and the tail comes after them. This file only
 * keeps track of which tile holds which heap page; it never assumes a layout the driver did not report.
 * Every file-scope name carries the nvg_ prefix: the Metal plugin compiles this file inside its single translation unit. */
#include <stdlib.h>
#include <string.h>
#include "nvg_core.h"

#define NVG_MARK_MAP (UINT32_MAX - 1u)   /* page table: chosen for mapping in the current call */
#define NVG_MARK_UNMAP 0x80000000u       /* page table: page | NVG_MARK_UNMAP, chosen for unmapping in the current call */
#define NVG_MAX_PAGES 0x7ffffffeu

struct nvg_sparse_heap {
    uint32_t pages, free, hint;
    uint8_t *used;
};

struct nvg_sparse_heap *nvg_sparse_heap_create(uint64_t size)
{
    uint64_t n = size / NVG_SPARSE_PAGE;
    if (!n || n > NVG_MAX_PAGES) return NULL;
    struct nvg_sparse_heap *h = calloc(1, sizeof(*h));
    if (!h) return NULL;
    h->used = calloc((size_t)n, 1);
    if (!h->used) { free(h); return NULL; }
    h->pages = h->free = (uint32_t)n;
    return h;
}
void nvg_sparse_heap_destroy(struct nvg_sparse_heap *h) { if (h) { free(h->used); free(h); } }
uint32_t nvg_sparse_heap_pages(const struct nvg_sparse_heap *h) { return h->pages; }
uint32_t nvg_sparse_heap_free_pages(const struct nvg_sparse_heap *h) { return h->free; }

/* First fit of a run of n contiguous pages; NVG_NO_PAGE when there is none. */
static uint32_t nvg_heap_alloc_(struct nvg_sparse_heap *h, uint32_t n)
{
    if (!n || n > h->free) return NVG_NO_PAGE;
    for (int pass = 0; pass < 2; pass++) {
        uint32_t start = pass ? 0 : h->hint, end = pass ? h->hint : h->pages, run = 0;
        for (uint32_t p = start; p < end; p++) {
            run = h->used[p] ? 0 : run + 1;
            if (run == n) {
                uint32_t first = p + 1 - n;
                memset(h->used + first, 1, n);
                h->free -= n;
                h->hint = p + 1 < h->pages ? p + 1 : 0;
                return first;
            }
        }
    }
    return NVG_NO_PAGE;
}
static void nvg_heap_free_(struct nvg_sparse_heap *h, uint32_t first, uint32_t n)
{
    memset(h->used + first, 0, n);
    h->free += n;
}

struct nvg_sparse_texture {
    struct nvg_sparse_heap *heap;
    struct nvg_sparse_layout l;
    uint32_t tail_lod;            /* first level of the tail, clamped to mipmaps */
    uint32_t ntails, tail_pages;
    uint64_t ntiles;              /* tiles of all the levels before the tail, all layers */
    uint64_t *mip_base;           /* index of (level, layer 0, tile 0) in pages[] */
    uint32_t *pages;              /* ntiles tile entries, then ntails tail entries (first page of the run) */
};

static uint32_t nvg_mip_dim(uint32_t d, uint32_t mip) { d >>= mip; return d ? d : 1; }
static uint32_t nvg_ceil_div(uint32_t a, uint32_t b) { return a / b + (a % b != 0); }

struct nvg_size nvg_sparse_mip_tiles(const struct nvg_sparse_texture *t, uint32_t mip)
{
    struct nvg_size s = { 0, 0, 0 };
    if (mip >= t->tail_lod) return s;
    s.width = nvg_ceil_div(nvg_mip_dim(t->l.width, mip), t->l.gran_w);
    s.height = nvg_ceil_div(nvg_mip_dim(t->l.height, mip), t->l.gran_h);
    s.depth = nvg_ceil_div(nvg_mip_dim(t->l.depth, mip), t->l.gran_d);
    return s;
}
static uint64_t nvg_tiles_in(const struct nvg_sparse_texture *t, uint32_t mip)
{
    struct nvg_size s = nvg_sparse_mip_tiles(t, mip);
    return s.width * s.height * s.depth;
}

struct nvg_sparse_texture *nvg_sparse_texture_create(struct nvg_sparse_heap *heap, const struct nvg_sparse_layout *l,
                                                     const char **why)
{
    const char *w = NULL;
    if (!heap) w = "no sparse heap";
    else if (!l->width || !l->height || !l->depth || !l->mipmaps || !l->layers) w = "empty extent, mip count or layer count";
    else if (!l->gran_w || !l->gran_h || !l->gran_d) w = "zero sparse granularity";
    else if (l->mipmaps > 32) w = "more than 32 mip levels";
    else if (l->depth > 1 && l->layers > 1) w = "3D textures have one layer";
    else if (l->tail_first_lod < l->mipmaps &&
             (!l->tail_size || l->tail_size % NVG_SPARSE_PAGE || l->tail_offset % NVG_SPARSE_PAGE))
        w = "mip tail size or offset is not a whole number of 64 KiB pages";
    else if (l->tail_first_lod < l->mipmaps && !l->single_miptail && l->layers > 1 &&
             (l->tail_stride < l->tail_size || l->tail_stride % NVG_SPARSE_PAGE))
        w = "mip tail stride is smaller than the tail or not a whole number of pages";
    else if (l->tail_size / NVG_SPARSE_PAGE > heap->pages) w = "mip tail is larger than the heap";
    if (w) { if (why) *why = w; return NULL; }

    struct nvg_sparse_texture *t = calloc(1, sizeof(*t));
    if (!t) { if (why) *why = "out of memory"; return NULL; }
    t->heap = heap;
    t->l = *l;
    t->tail_lod = l->tail_first_lod < l->mipmaps ? l->tail_first_lod : l->mipmaps;
    t->ntails = t->tail_lod < l->mipmaps ? (l->single_miptail ? 1 : l->layers) : 0;
    t->tail_pages = (uint32_t)(l->tail_size / NVG_SPARSE_PAGE);
    t->mip_base = calloc(l->mipmaps + 1, sizeof(uint64_t));
    if (!t->mip_base) { free(t); if (why) *why = "out of memory"; return NULL; }
    for (uint32_t m = 0; m < t->tail_lod; m++) {
        t->mip_base[m] = t->ntiles;
        t->ntiles += nvg_tiles_in(t, m) * l->layers;
    }
    t->mip_base[t->tail_lod] = t->ntiles;
    if (t->ntiles + t->ntails > ((uint64_t)SIZE_MAX / sizeof(uint32_t)) ||
        !(t->pages = malloc((size_t)(t->ntiles + t->ntails) * sizeof(uint32_t) + 1))) {
        nvg_sparse_texture_destroy(t);
        if (why) *why = "out of memory";
        return NULL;
    }
    for (uint64_t i = 0; i < t->ntiles + t->ntails; i++) t->pages[i] = NVG_NO_PAGE;
    if (why) *why = "ok";
    return t;
}

void nvg_sparse_texture_destroy(struct nvg_sparse_texture *t)
{
    if (!t) return;
    if (t->pages) {               /* pages still mapped go back to the heap; the VkImage goes with the texture */
        for (uint64_t i = 0; i < t->ntiles; i++)
            if (t->pages[i] != NVG_NO_PAGE) nvg_heap_free_(t->heap, t->pages[i], 1);
        for (uint32_t i = 0; i < t->ntails; i++)
            if (t->pages[t->ntiles + i] != NVG_NO_PAGE) nvg_heap_free_(t->heap, t->pages[t->ntiles + i], t->tail_pages);
    }
    free(t->pages);
    free(t->mip_base);
    free(t);
}

uint32_t nvg_sparse_first_mip_in_tail(const struct nvg_sparse_texture *t) { return t->tail_lod; }
uint64_t nvg_sparse_tail_size(const struct nvg_sparse_texture *t) { return t->ntails ? t->l.tail_size : 0; }

static uint64_t nvg_tile_index(const struct nvg_sparse_texture *t, uint32_t mip, uint32_t layer, uint64_t x, uint64_t y, uint64_t z)
{
    struct nvg_size s = nvg_sparse_mip_tiles(t, mip);
    return t->mip_base[mip] + layer * s.width * s.height * s.depth + (z * s.height + y) * s.width + x;
}

int nvg_sparse_is_mapped(const struct nvg_sparse_texture *t, uint32_t mip, uint32_t slice, uint32_t tx, uint32_t ty, uint32_t tz)
{
    if (mip >= t->l.mipmaps || slice >= t->l.layers) return 0;
    if (mip >= t->tail_lod) return t->pages[t->ntiles + (t->l.single_miptail ? 0 : slice)] != NVG_NO_PAGE;
    struct nvg_size s = nvg_sparse_mip_tiles(t, mip);
    if (tx >= s.width || ty >= s.height || tz >= s.depth) return 0;
    return t->pages[nvg_tile_index(t, mip, slice, tx, ty, tz)] != NVG_NO_PAGE;
}

uint64_t nvg_sparse_mapped_bytes(const struct nvg_sparse_texture *t)
{
    uint64_t n = 0;
    for (uint64_t i = 0; i < t->ntiles; i++) n += t->pages[i] != NVG_NO_PAGE;
    for (uint32_t i = 0; i < t->ntails; i++) n += t->pages[t->ntiles + i] != NVG_NO_PAGE ? t->tail_pages : 0;
    return n * NVG_SPARSE_PAGE;
}

/* Metal tile regions <-> pixel regions. Outward covers every touched tile; inward keeps only whole tiles. */
void nvg_convert_sparse_pixel_regions(const struct nvg_region *px, struct nvg_region *tl, struct nvg_size ts,
                                      uint32_t mode, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        uint64_t o[3] = { px[i].origin.x, px[i].origin.y, px[i].origin.z };
        uint64_t e[3] = { o[0] + px[i].size.width, o[1] + px[i].size.height, o[2] + px[i].size.depth };
        uint64_t s[3] = { ts.width ? ts.width : 1, ts.height ? ts.height : 1, ts.depth ? ts.depth : 1 };
        uint64_t to[3], te[3];
        for (int k = 0; k < 3; k++) {
            if (mode == NVG_MTL_ALIGN_INWARD) { to[k] = (o[k] + s[k] - 1) / s[k]; te[k] = e[k] / s[k]; }
            else { to[k] = o[k] / s[k]; te[k] = (e[k] + s[k] - 1) / s[k]; }
            if (te[k] < to[k]) te[k] = to[k];
        }
        tl[i].origin.x = to[0]; tl[i].origin.y = to[1]; tl[i].origin.z = to[2];
        tl[i].size.width = te[0] - to[0]; tl[i].size.height = te[1] - to[1]; tl[i].size.depth = te[2] - to[2];
    }
}
void nvg_convert_sparse_tile_regions(const struct nvg_region *tl, struct nvg_region *px, struct nvg_size ts, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        px[i].origin.x = tl[i].origin.x * ts.width; px[i].origin.y = tl[i].origin.y * ts.height;
        px[i].origin.z = tl[i].origin.z * ts.depth;
        px[i].size.width = tl[i].size.width * ts.width; px[i].size.height = tl[i].size.height * ts.height;
        px[i].size.depth = tl[i].size.depth * ts.depth;
    }
}

/* Entries chosen in the current call, so that a refusal can restore them. */
struct nvg_pick { uint64_t idx; uint32_t mip, layer, x, y, z; int tail; };
struct nvg_picks { struct nvg_pick *v; size_t n, cap; };
static int nvg_picks_push(struct nvg_picks *p, struct nvg_pick k)
{
    if (p->n == p->cap) {
        size_t c = p->cap ? p->cap * 2 : 64;
        struct nvg_pick *v = realloc(p->v, c * sizeof(*v));
        if (!v) return 0;
        p->v = v; p->cap = c;
    }
    p->v[p->n++] = k;
    return 1;
}
static void nvg_picks_restore(struct nvg_sparse_texture *t, struct nvg_picks *p, uint32_t mode)
{
    for (size_t i = 0; i < p->n; i++) {
        uint32_t *e = &t->pages[p->v[i].idx];
        *e = mode == NVG_MTL_SPARSE_MAP ? NVG_NO_PAGE : (*e & ~NVG_MARK_UNMAP);
    }
}
static struct nvg_check nvg_sparse_fail(const char *why) { struct nvg_check c = { NVG_INVALID, why }; return c; }

/* Marks one entry if the call changes it. */
static int nvg_pick(struct nvg_sparse_texture *t, struct nvg_picks *p, uint32_t mode, struct nvg_pick k)
{
    uint32_t *e = &t->pages[k.idx];
    if (mode == NVG_MTL_SPARSE_MAP ? *e != NVG_NO_PAGE        /* mapped already, or picked by an earlier region */
                                   : (*e == NVG_NO_PAGE || (*e & NVG_MARK_UNMAP)))
        return 1;
    if (!nvg_picks_push(p, k)) return 0;
    *e = mode == NVG_MTL_SPARSE_MAP ? NVG_MARK_MAP : (*e | NVG_MARK_UNMAP);
    return 1;
}

static void nvg_fill_bind(const struct nvg_sparse_texture *t, const struct nvg_pick *k, uint32_t page, uint32_t prev,
                          struct nvg_sparse_bind *b)
{
    memset(b, 0, sizeof(*b));
    b->mip = k->mip; b->layer = k->layer; b->page = page; b->prev_page = prev; b->tail = k->tail;
    if (k->tail) {
        b->resource_offset = t->l.tail_offset + (t->l.single_miptail ? 0 : (uint64_t)k->layer * t->l.tail_stride);
        b->size = t->l.tail_size;
        return;
    }
    uint32_t mw = nvg_mip_dim(t->l.width, k->mip), mh = nvg_mip_dim(t->l.height, k->mip), md = nvg_mip_dim(t->l.depth, k->mip);
    b->x = k->x * t->l.gran_w; b->y = k->y * t->l.gran_h; b->z = k->z * t->l.gran_d;
    b->w = mw - b->x < t->l.gran_w ? mw - b->x : t->l.gran_w;  /* the last tile of a level ends at the level's edge */
    b->h = mh - b->y < t->l.gran_h ? mh - b->y : t->l.gran_h;
    b->d = md - b->z < t->l.gran_d ? md - b->z : t->l.gran_d;
    b->size = NVG_SPARSE_PAGE;
}

struct nvg_check nvg_sparse_update(struct nvg_sparse_texture *t, uint32_t mode, const struct nvg_region *r,
                                   const uint32_t *mips, const uint32_t *slices, size_t n,
                                   struct nvg_sparse_bind *out, size_t cap, size_t *n_out)
{
    if (n_out) *n_out = 0;
    if (mode != NVG_MTL_SPARSE_MAP && mode != NVG_MTL_SPARSE_UNMAP) return nvg_sparse_fail("unknown MTLSparseTextureMappingMode");
    /* Every region is checked before anything changes. */
    for (size_t i = 0; i < n; i++) {
        if (mips[i] >= t->l.mipmaps) return nvg_sparse_fail("mipmap level outside the texture");
        if (slices[i] >= t->l.layers) return nvg_sparse_fail("slice outside the texture");
        if (mips[i] >= t->tail_lod) continue;   /* any region of a tail level names the whole tail */
        struct nvg_size s = nvg_sparse_mip_tiles(t, mips[i]);
        if (r[i].origin.x > s.width || r[i].size.width > s.width - r[i].origin.x ||
            r[i].origin.y > s.height || r[i].size.height > s.height - r[i].origin.y ||
            r[i].origin.z > s.depth || r[i].size.depth > s.depth - r[i].origin.z)
            return nvg_sparse_fail("tile region outside the mipmap level");
    }

    struct nvg_picks p = { 0 };
    for (size_t i = 0; i < n; i++) {
        uint32_t m = mips[i], L = slices[i];
        if (m >= t->tail_lod) {
            uint32_t ti = t->l.single_miptail ? 0 : L;
            struct nvg_pick k = { t->ntiles + ti, t->tail_lod, ti, 0, 0, 0, 1 };
            if (!nvg_pick(t, &p, mode, k)) goto oom;
            continue;
        }
        for (uint64_t z = r[i].origin.z; z < r[i].origin.z + r[i].size.depth; z++)
            for (uint64_t y = r[i].origin.y; y < r[i].origin.y + r[i].size.height; y++)
                for (uint64_t x = r[i].origin.x; x < r[i].origin.x + r[i].size.width; x++) {
                    struct nvg_pick k = { nvg_tile_index(t, m, L, x, y, z), m, L, (uint32_t)x, (uint32_t)y, (uint32_t)z, 0 };
                    if (!nvg_pick(t, &p, mode, k)) goto oom;
                }
    }
    if (n_out) *n_out = p.n;
    if (!out || cap < p.n) {
        nvg_picks_restore(t, &p, mode);
        free(p.v);
        struct nvg_check c = { out ? NVG_INVALID : NVG_OK, out ? "bind array too small" : "count only" };
        return c;
    }

    if (mode == NVG_MTL_SPARSE_MAP) {
        uint64_t need = 0;
        for (size_t i = 0; i < p.n; i++) need += p.v[i].tail ? t->tail_pages : 1;
        if (need > t->heap->free) { nvg_picks_restore(t, &p, mode); free(p.v); if (n_out) *n_out = 0; return nvg_sparse_fail("sparse heap is full"); }
        for (size_t i = 0; i < p.n; i++) {
            uint32_t pg = nvg_heap_alloc_(t->heap, p.v[i].tail ? t->tail_pages : 1);
            if (pg == NVG_NO_PAGE) {      /* free pages exist but no contiguous run for the tail: undo the call */
                for (size_t j = 0; j < i; j++) {
                    uint32_t *e = &t->pages[p.v[j].idx];
                    nvg_heap_free_(t->heap, *e, p.v[j].tail ? t->tail_pages : 1);
                }
                nvg_picks_restore(t, &p, mode);
                free(p.v);
                if (n_out) *n_out = 0;
                return nvg_sparse_fail("sparse heap has no contiguous run for the mip tail");
            }
            t->pages[p.v[i].idx] = pg;
        }
        for (size_t i = 0; i < p.n; i++) nvg_fill_bind(t, &p.v[i], t->pages[p.v[i].idx], NVG_NO_PAGE, &out[i]);
    } else {
        for (size_t i = 0; i < p.n; i++) {
            uint32_t *e = &t->pages[p.v[i].idx], prev = *e & ~NVG_MARK_UNMAP;
            nvg_heap_free_(t->heap, prev, p.v[i].tail ? t->tail_pages : 1);
            *e = NVG_NO_PAGE;
            nvg_fill_bind(t, &p.v[i], NVG_NO_PAGE, prev, &out[i]);
        }
    }
    free(p.v);
    { struct nvg_check c = { NVG_OK, "ok" }; return c; }
oom:
    nvg_picks_restore(t, &p, mode);
    free(p.v);
    return nvg_sparse_fail("out of memory");
}

size_t nvg_sparse_texture_release(struct nvg_sparse_texture *t, struct nvg_sparse_bind *out, size_t cap)
{
    size_t n = 0;
    for (uint64_t i = 0; i < t->ntiles + t->ntails; i++) n += t->pages[i] != NVG_NO_PAGE;
    if (!out || cap < n) return n;
    size_t j = 0;
    for (uint32_t m = 0; m < t->tail_lod; m++) {
        struct nvg_size s = nvg_sparse_mip_tiles(t, m);
        for (uint32_t L = 0; L < t->l.layers; L++)
            for (uint32_t z = 0; z < s.depth; z++)
                for (uint32_t y = 0; y < s.height; y++)
                    for (uint32_t x = 0; x < s.width; x++) {
                        uint64_t idx = nvg_tile_index(t, m, L, x, y, z);
                        if (t->pages[idx] == NVG_NO_PAGE) continue;
                        struct nvg_pick k = { idx, m, L, x, y, z, 0 };
                        uint32_t prev = t->pages[idx];
                        nvg_heap_free_(t->heap, prev, 1);
                        t->pages[idx] = NVG_NO_PAGE;
                        nvg_fill_bind(t, &k, NVG_NO_PAGE, prev, &out[j++]);
                    }
    }
    for (uint32_t i = 0; i < t->ntails; i++) {
        uint64_t idx = t->ntiles + i;
        if (t->pages[idx] == NVG_NO_PAGE) continue;
        struct nvg_pick k = { idx, t->tail_lod, i, 0, 0, 0, 1 };
        uint32_t prev = t->pages[idx];
        nvg_heap_free_(t->heap, prev, t->tail_pages);
        t->pages[idx] = NVG_NO_PAGE;
        nvg_fill_bind(t, &k, NVG_NO_PAGE, prev, &out[j++]);
    }
    return j;
}

/* The page-table entry a bind came from. */
static uint64_t nvg_bind_index(const struct nvg_sparse_texture *t, const struct nvg_sparse_bind *b)
{
    if (b->tail) return t->ntiles + (t->l.single_miptail ? 0 : b->layer);
    return nvg_tile_index(t, b->mip, b->layer, b->x / t->l.gran_w, b->y / t->l.gran_h, b->z / t->l.gran_d);
}
static int nvg_heap_claim_(struct nvg_sparse_heap *h, uint32_t first, uint32_t n)
{
    if (first > h->pages || n > h->pages - first) return 0;
    for (uint32_t p = first; p < first + n; p++) if (h->used[p]) return 0;
    memset(h->used + first, 1, n);
    h->free -= n;
    return 1;
}

size_t nvg_sparse_revert(struct nvg_sparse_texture *t, const struct nvg_sparse_bind *b, size_t n)
{
    size_t failed = 0;
    for (size_t i = n; i-- > 0;) {    /* newest first, so that a tile named twice ends as it was */
        uint32_t pages = b[i].tail ? t->tail_pages : 1;
        uint32_t *e = &t->pages[nvg_bind_index(t, &b[i])];
        if (b[i].page != NVG_NO_PAGE) {             /* a map: the page goes back */
            if (*e == b[i].page) { nvg_heap_free_(t->heap, b[i].page, pages); *e = NVG_NO_PAGE; }
            else failed++;
        } else if (b[i].prev_page != NVG_NO_PAGE) { /* an unmap: the previous page comes back */
            if (*e == NVG_NO_PAGE && nvg_heap_claim_(t->heap, b[i].prev_page, pages)) *e = b[i].prev_page;
            else failed++;
        }
    }
    return failed;
}
