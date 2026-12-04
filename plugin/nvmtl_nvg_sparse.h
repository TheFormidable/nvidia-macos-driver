/* nvmtl_nvg_sparse.h - updateTextureMapping(s) through nvg-core's sparse page table (nvgcore/nvg_sparse.c, xnu-nvg,
 * Apache-2.0), with Metal's meaning (Apple, "Assigning memory to sparse textures"; MTLTexture firstMipmapInTail):
 *   - regions are in tiles (convertSparsePixelRegions: gives them), not in pixels;
 *   - a texture made from a sparse heap starts with every region unmapped, its mip tail too;
 *   - any region in a level of the tail maps (or unmaps) that slice's whole tail, every slice's with a single tail;
 *   - one call is all or nothing: a region outside its level, or a heap without the pages, changes nothing.
 * nvg-core decides which tiles change and which heap page each one takes; the caller's bind function submits those
 * binds in one vkQueueBindSparse. If they were not submitted, nvg_sparse_revert() puts the page table back. If they
 * were submitted and failed (the queue is lost then), every tile they named stays recorded as mapped, so no page that
 * the GPU may still point at is handed to another texture.
 * Pure C: tools/test_nvg_core_sparse.c runs it on the host with a bind function that only records. */
#ifndef NVMTL_NVG_SPARSE_H
#define NVMTL_NVG_SPARSE_H
#include <stdlib.h>
#include "nvgcore/nvg_core.h"

/* What the bind function answers: the outcomes of nvmtl_vk_image_sparse_bind (NVMTL_SPARSE_OK / NOT_SUBMITTED / FAILED). */
enum { NVMTL_NVG_BIND_OK = 0, NVMTL_NVG_BIND_NOT_SUBMITTED = 1, NVMTL_NVG_BIND_FAILED = 2 };
/* map: 1 to bind b[i].page (memory offset page * NVG_SPARSE_PAGE), 0 to unbind. b[i].tail binds are opaque ranges
 * [resource_offset, resource_offset + size) of the image; the others are one tile each. */
typedef int (*nvmtl_nvg_bind_fn)(void *ctx, int map, const struct nvg_sparse_bind *b, size_t n);

/* NULL when the mapping changed as asked (*changed = binds submitted, 0 when every tile already was as asked), else the
 * reason nothing changed. The caller holds the heap's lock across the call. */
static const char *nvmtl_nvg_sparse_apply(struct nvg_sparse_texture *t, uint32_t mode, const struct nvg_region *r,
                                          const uint32_t *mips, const uint32_t *slices, size_t n,
                                          nvmtl_nvg_bind_fn bind, void *ctx, size_t *changed)
{
    if (changed) *changed = 0;
    if (!t) return "not a texture of a sparse heap";
    size_t need = 0, got = 0;
    struct nvg_check c = nvg_sparse_update(t, mode, r, mips, slices, n, NULL, 0, &need);
    if (c.verdict != NVG_OK) return c.why;
    if (!need) return NULL;
    struct nvg_sparse_bind *b = (struct nvg_sparse_bind *)calloc(need, sizeof *b);
    if (!b) return "out of memory";
    c = nvg_sparse_update(t, mode, r, mips, slices, n, b, need, &got);
    if (c.verdict != NVG_OK) { free(b); return c.why; }
    const char *why = NULL;
    const int rc = bind(ctx, mode == NVG_MTL_SPARSE_MAP, b, got);
    if (rc == NVMTL_NVG_BIND_OK) { if (changed) *changed = got; }
    else if (rc == NVMTL_NVG_BIND_NOT_SUBMITTED) {
        nvg_sparse_revert(t, b, got);
        why = "the binds were not submitted to the GPU; nothing changed";
    } else {
        if (mode == NVG_MTL_SPARSE_UNMAP) nvg_sparse_revert(t, b, got);
        why = "vkQueueBindSparse failed; the tiles it named stay recorded as mapped, so their pages are not reused";
    }
    free(b);
    return why;
}
#endif
