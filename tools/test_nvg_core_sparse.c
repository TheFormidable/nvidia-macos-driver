/* test_nvg_core_sparse.c - updateTextureMapping(s) as the plugin drives it (plugin/nvmtl_nvg_sparse.h over nvg-core's
   page table, plugin/nvgcore/nvg_sparse.c): regions in tiles, everything unmapped at first, the mip tail mapped through
   any region of a tail level (one per layer, or one for all), all or nothing, and what happens when the binds are not
   submitted or fail. The bind function here only records; on the Mac it is one vkQueueBindSparse.
   Build and run anywhere:  cc -std=c11 -Wall -Wextra -Werror -I plugin tools/test_nvg_core_sparse.c -o /tmp/t && /tmp/t */
#include <stdio.h>
#include <string.h>
#include "nvgcore/nvg_core.h"
#include "nvgcore/nvg_sparse.c"
#include "nvmtl_nvg_sparse.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

struct rec { int calls, map, rc; size_t n; struct nvg_sparse_bind b[256]; };
static int fake_bind(void *ctx, int map, const struct nvg_sparse_bind *b, size_t n)
{
    struct rec *r = ctx;
    r->calls++; r->map = map; r->n = n;
    memcpy(r->b, b, (n < 256 ? n : 256) * sizeof *b);
    return r->rc;
}
static struct nvg_region reg(uint64_t x, uint64_t y, uint64_t w, uint64_t h) { struct nvg_region r = { { x, y, 0 }, { w, h, 1 } }; return r; }
static const char *apply(struct nvg_sparse_texture *t, struct rec *r, uint32_t mode, struct nvg_region g, uint32_t mip, uint32_t slice)
{
    size_t changed;
    r->calls = 0;
    return nvmtl_nvg_sparse_apply(t, mode, &g, &mip, &slice, 1, fake_bind, r, &changed);
}

int main(void)
{
    struct rec r; memset(&r, 0, sizeof r);
    /* 1024x1024 RGBA8 2D array of 2 layers, 128x128 tiles (64 KiB): levels 0..2 are 8x8, 4x4, 2x2 tiles, the tail
       starts at level 3, one 64 KiB tail per layer after the 2 x 84 tiles, stride 64 KiB (as the RTX 5050 reports a
       per-layer tail). */
    struct nvg_sparse_heap *h = nvg_sparse_heap_create(32 * NVG_SPARSE_PAGE);
    struct nvg_sparse_layout l = { 1024, 1024, 1, 11, 2, 128, 128, 1, 3, 65536, 168 * 65536ull, 65536, 0 };
    const char *why = NULL;
    struct nvg_sparse_texture *t = nvg_sparse_texture_create(h, &l, &why);
    CHECK(t != NULL, "create: %s", why);
    if (!t) return 1;

    /* Metal: "Initially, all of the texture's regions are unmapped", the tail too. */
    CHECK(!nvg_sparse_is_mapped(t, 0, 0, 0, 0, 0) && !nvg_sparse_is_mapped(t, 3, 0, 0, 0, 0) && nvg_sparse_heap_free_pages(h) == 32, "all unmapped at first");
    CHECK(nvg_sparse_first_mip_in_tail(t) == 3 && nvg_sparse_tail_size(t) == 65536, "firstMipmapInTail 3, tailSizeInBytes 64 KiB");

    /* Regions are in tiles: (0,0) 2x2 is four tiles, one bind call with four tile binds. */
    CHECK(apply(t, &r, NVG_MTL_SPARSE_MAP, reg(0, 0, 2, 2), 0, 0) == NULL && r.calls == 1 && r.map && r.n == 4 && !r.b[0].tail, "map 2x2 tiles");
    CHECK(r.b[3].x == 128 && r.b[3].y == 128 && r.b[3].w == 128 && r.b[3].page != NVG_NO_PAGE && nvg_sparse_heap_free_pages(h) == 28, "tile 3 at texel (128,128)");
    /* A region given in pixels is outside level 0 (8x8 tiles) and changes nothing. */
    CHECK(apply(t, &r, NVG_MTL_SPARSE_MAP, reg(0, 0, 128, 128), 0, 0) != NULL && r.calls == 0 && nvg_sparse_heap_free_pages(h) == 28, "pixel-sized region refused");
    /* Mapping again binds nothing. */
    CHECK(apply(t, &r, NVG_MTL_SPARSE_MAP, reg(0, 0, 2, 2), 0, 0) == NULL && r.calls == 0, "map again is a no-op");

    /* The tail: any region in a tail level maps that layer's tail, as an opaque range of the image. */
    CHECK(apply(t, &r, NVG_MTL_SPARSE_MAP, reg(0, 0, 1, 1), 5, 1) == NULL && r.calls == 1 && r.n == 1 && r.b[0].tail, "map tail of layer 1");
    CHECK(r.b[0].resource_offset == 169 * 65536ull && r.b[0].size == 65536, "layer 1 tail at offset + stride: %llu", (unsigned long long)r.b[0].resource_offset);
    CHECK(nvg_sparse_is_mapped(t, 10, 1, 0, 0, 0) && !nvg_sparse_is_mapped(t, 3, 0, 0, 0, 0), "layer 1 tail only");

    /* All or nothing: one bad region in a batch changes nothing. */
    {
        struct nvg_region g[2] = { reg(4, 4, 1, 1), reg(7, 7, 2, 1) };
        uint32_t m[2] = { 0, 0 }, s[2] = { 0, 0 }; size_t c;
        r.calls = 0;
        CHECK(nvmtl_nvg_sparse_apply(t, NVG_MTL_SPARSE_MAP, g, m, s, 2, fake_bind, &r, &c) != NULL && r.calls == 0 && !nvg_sparse_is_mapped(t, 0, 0, 4, 4, 0),
              "batch with a region past the edge");
        /* Several good regions go in one bind call. */
        g[1] = reg(0, 0, 1, 1); m[1] = 4; s[1] = 0;
        CHECK(nvmtl_nvg_sparse_apply(t, NVG_MTL_SPARSE_MAP, g, m, s, 2, fake_bind, &r, &c) == NULL && r.calls == 1 && r.n == 2 && c == 2 && r.b[1].tail,
              "tile and layer 0 tail in one call");
    }
    uint32_t free_now = nvg_sparse_heap_free_pages(h);   /* 4 + 1 + 1 + 1 = 7 pages out */
    CHECK(free_now == 25, "free pages %u", free_now);

    /* Not enough pages: nothing changes, nothing is bound. */
    CHECK(apply(t, &r, NVG_MTL_SPARSE_MAP, reg(0, 0, 8, 4), 0, 1) != NULL && r.calls == 0 && nvg_sparse_heap_free_pages(h) == free_now, "heap full");

    /* Binds that were not submitted: the page table goes back, for a map and for an unmap. */
    r.rc = NVMTL_NVG_BIND_NOT_SUBMITTED;
    CHECK(apply(t, &r, NVG_MTL_SPARSE_MAP, reg(2, 0, 2, 1), 0, 0) != NULL && r.calls == 1 && !nvg_sparse_is_mapped(t, 0, 0, 2, 0, 0) &&
          nvg_sparse_heap_free_pages(h) == free_now, "map not submitted: undone");
    const uint32_t page00 = t->pages[0];   /* tile (0,0) of level 0, layer 0 */
    CHECK(apply(t, &r, NVG_MTL_SPARSE_UNMAP, reg(0, 0, 1, 1), 0, 0) != NULL && r.calls == 1 && !r.map && nvg_sparse_is_mapped(t, 0, 0, 0, 0, 0) &&
          t->pages[0] == page00 && nvg_sparse_heap_free_pages(h) == free_now, "unmap not submitted: same page kept");

    /* Binds that were submitted and failed: every tile they named stays recorded as mapped, so no page the GPU may
       still use is handed out again. */
    r.rc = NVMTL_NVG_BIND_FAILED;
    CHECK(apply(t, &r, NVG_MTL_SPARSE_MAP, reg(2, 0, 1, 1), 0, 0) != NULL && nvg_sparse_is_mapped(t, 0, 0, 2, 0, 0) && nvg_sparse_heap_free_pages(h) == free_now - 1,
          "failed map keeps its page");
    CHECK(apply(t, &r, NVG_MTL_SPARSE_UNMAP, reg(0, 0, 1, 1), 0, 0) != NULL && nvg_sparse_is_mapped(t, 0, 0, 0, 0, 0) && nvg_sparse_heap_free_pages(h) == free_now - 1,
          "failed unmap keeps its page");

    /* Unmap: tiles and a tail level, binds without memory, pages back. */
    r.rc = NVMTL_NVG_BIND_OK;
    CHECK(apply(t, &r, NVG_MTL_SPARSE_UNMAP, reg(0, 0, 3, 2), 0, 0) == NULL && r.calls == 1 && !r.map && r.n == 5 && r.b[0].page == NVG_NO_PAGE, "unmap 5 tiles");
    CHECK(apply(t, &r, NVG_MTL_SPARSE_UNMAP, reg(0, 0, 1, 1), 3, 0) == NULL && r.n == 1 && r.b[0].tail && r.b[0].resource_offset == 168 * 65536ull, "unmap layer 0 tail");
    CHECK(nvg_sparse_heap_free_pages(h) == 32 - 2, "tile (4,4) and the layer 1 tail remain: free %u", nvg_sparse_heap_free_pages(h));

    /* A format with a single tail: any layer's tail level maps the one tail. */
    struct nvg_sparse_layout l1 = l; l1.single_miptail = 1; l1.tail_stride = 0;
    struct nvg_sparse_texture *t1 = nvg_sparse_texture_create(h, &l1, &why);
    CHECK(t1 && apply(t1, &r, NVG_MTL_SPARSE_MAP, reg(0, 0, 1, 1), 7, 1) == NULL && r.n == 1 && r.b[0].resource_offset == 168 * 65536ull &&
          nvg_sparse_is_mapped(t1, 3, 0, 0, 0, 0), "single tail covers both layers");
    nvg_sparse_texture_destroy(t1);

    /* No texture: refused with a reason. */
    CHECK(apply(NULL, &r, NVG_MTL_SPARSE_MAP, reg(0, 0, 1, 1), 0, 0) != NULL && r.calls == 0, "not a sparse texture");

    nvg_sparse_texture_destroy(t);
    CHECK(nvg_sparse_heap_free_pages(h) == 32, "destroy gives every page back");
    nvg_sparse_heap_destroy(h);
    printf("NVG_CORE_SPARSE %s %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails != 0;
}
