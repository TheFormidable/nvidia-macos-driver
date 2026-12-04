/* SPDX-License-Identifier: Apache-2.0 */
/* Formats and F0 rules of nvg-core: what NVGMetal answers for a descriptor before any driver call.
 * Every file-scope name carries the nvg_ prefix: the Metal plugin compiles this file inside its single translation unit. */
#include "nvg_core.h"

static const struct nvg_format nvg_format_rows[] = {
#include "nvg_format_table.h"
};
#define NVG_NFORMATS (sizeof(nvg_format_rows) / sizeof(nvg_format_rows[0]))

const struct nvg_format *nvg_format_lookup(uint32_t mtl)
{
    size_t lo = 0, hi = NVG_NFORMATS;
    while (lo < hi) {               /* the generator writes the table sorted by MTLPixelFormat */
        size_t mid = lo + (hi - lo) / 2;
        if (nvg_format_rows[mid].mtl == mtl) return &nvg_format_rows[mid];
        if (nvg_format_rows[mid].mtl < mtl) lo = mid + 1; else hi = mid;
    }
    return NULL;
}
size_t nvg_format_count(void) { return NVG_NFORMATS; }
const struct nvg_format *nvg_format_at(size_t i) { return i < NVG_NFORMATS ? &nvg_format_rows[i] : NULL; }

static struct nvg_check nvg_ok_(void) { struct nvg_check c = { NVG_OK, "ok" }; return c; }
static struct nvg_check nvg_verdict_(enum nvg_verdict v, const char *why) { struct nvg_check c = { v, why }; return c; }

int nvg_supports_astc(void) { return 0; }
int nvg_supports_memoryless(void) { return 0; }
int nvg_supports_tile_shaders(void) { return 0; }
uint64_t nvg_sparse_tile_size_in_bytes(void) { return NVG_SPARSE_PAGE; }
int nvg_supports_bc(void)
{
    int n = 0;
    for (size_t i = 0; i < NVG_NFORMATS; i++) {
        if (nvg_format_rows[i].cls != NVG_FMT_BC) continue;
        uint32_t need = NVG_VK_SAMPLED | NVG_VK_FILTER_LINEAR | NVG_VK_TRANSFER_SRC | NVG_VK_TRANSFER_DST;
        if (!nvg_format_rows[i].vk || (nvg_format_rows[i].vk_features & need) != need) return 0;
        n++;
    }
    return n > 0;
}

/* Why a format class has no texture on this GPU. Class-level reasons come first so that the answer names the real
 * cause, not only "the driver offers no features". */
static struct nvg_check nvg_format_class_check(const struct nvg_format *f)
{
    switch (f->cls) {
    case NVG_FMT_ASTC:
        return nvg_verdict_(NVG_UNSUPPORTED, "ASTC: the GPU has no ASTC decoder (textureCompressionASTC_LDR = 0); "
                                        "not emulated, decision of 2026-12-04; use BC1-BC7");
    case NVG_FMT_ETC:
        return nvg_verdict_(NVG_UNSUPPORTED, "ETC2/EAC: the GPU has no ETC2 decoder (textureCompressionETC2 = 0); not emulated");
    case NVG_FMT_PVRTC:
        return nvg_verdict_(NVG_UNSUPPORTED, "PVRTC: only Apple GPU families decode it; this device claims none");
    case NVG_FMT_APPLE:
        return nvg_verdict_(NVG_UNSUPPORTED, "format exists only on Apple GPU families (packed 16-bit, R8/RG8 sRGB, XR); "
                                        "this device claims none");
    case NVG_FMT_YUV:
        return nvg_verdict_(NVG_UNSUPPORTED, "GBGR422/BGRG422: no packed 422 format among those the driver reported (n8)");
    default:
        break;
    }
    if (f->mtl == 1)
        return nvg_verdict_(NVG_PENDING, "A8Unorm: R8_UNORM with a (0, 0, 0, R) component swizzle; not wired yet");
    if (!f->vk || !f->vk_features)
        return nvg_verdict_(NVG_UNSUPPORTED, "the proprietary driver offers no optimal-tiling image for this format");
    return nvg_ok_();
}

static int nvg_is_ms(uint32_t type) { return type == NVG_MTL_TEXTURE_2D_MS || type == NVG_MTL_TEXTURE_2D_MS_ARRAY; }

static struct nvg_check nvg_sparse_page_check(uint32_t page)
{
    if (page == NVG_MTL_SPARSE_PAGE_64) return nvg_ok_();
    if (page == NVG_MTL_SPARSE_PAGE_16)
        return nvg_verdict_(NVG_UNSUPPORTED, "MTLSparsePageSize16: the GMMU binds sparse memory in 64 KiB big pages only");
    if (page == NVG_MTL_SPARSE_PAGE_256)
        return nvg_verdict_(NVG_PENDING, "MTLSparsePageSize256: would be four 64 KiB binds per tile; not implemented yet");
    return nvg_verdict_(NVG_INVALID, "unknown MTLSparsePageSize");
}

struct nvg_check nvg_check_texture(const struct nvg_texture_desc *d)
{
    const struct nvg_format *f = nvg_format_lookup(d->pixel_format);
    if (!f) return nvg_verdict_(NVG_INVALID, "MTLPixelFormatInvalid or unknown pixel format");
    if (d->type > NVG_MTL_TEXTURE_BUFFER) return nvg_verdict_(NVG_INVALID, "unknown MTLTextureType");
    if (d->storage > NVG_MTL_STORAGE_MEMORYLESS) return nvg_verdict_(NVG_INVALID, "unknown MTLStorageMode");
    if (!d->width || !d->height || !d->depth || !d->mipmaps || !d->array_length || !d->samples)
        return nvg_verdict_(NVG_INVALID, "zero width, height, depth, mipmap count, array length or sample count");

    struct nvg_check c = nvg_format_class_check(f);
    if (c.verdict != NVG_OK) return c;

    if (d->storage == NVG_MTL_STORAGE_MEMORYLESS)
        return nvg_verdict_(NVG_UNSUPPORTED, "MTLStorageModeMemoryless: needs tile memory, which this GPU does not have");

    /* Metal's own validation, the same on every GPU. */
    if (d->samples != 1 && d->samples != 2 && d->samples != 4 && d->samples != 8)
        return nvg_verdict_(NVG_INVALID, "sample count must be 1, 2, 4 or 8");
    if (nvg_is_ms(d->type) != (d->samples > 1))
        return nvg_verdict_(NVG_INVALID, "multisample texture types need a sample count above 1, and only they take one");
    if (d->samples > 1 && d->mipmaps != 1) return nvg_verdict_(NVG_INVALID, "multisample textures have one mipmap level");
    if (d->type == NVG_MTL_TEXTURE_CUBE || d->type == NVG_MTL_TEXTURE_CUBE_ARRAY)
        if (d->width != d->height) return nvg_verdict_(NVG_INVALID, "cube textures are square");
    if (d->type != NVG_MTL_TEXTURE_3D && d->depth != 1) return nvg_verdict_(NVG_INVALID, "depth above 1 needs MTLTextureType3D");
    if (d->type != NVG_MTL_TEXTURE_1D_ARRAY && d->type != NVG_MTL_TEXTURE_2D_ARRAY && d->type != NVG_MTL_TEXTURE_CUBE_ARRAY &&
        d->type != NVG_MTL_TEXTURE_2D_MS_ARRAY && d->array_length != 1)
        return nvg_verdict_(NVG_INVALID, "array length above 1 needs an array texture type");
    if ((d->type == NVG_MTL_TEXTURE_1D || d->type == NVG_MTL_TEXTURE_1D_ARRAY || d->type == NVG_MTL_TEXTURE_BUFFER) && d->height != 1)
        return nvg_verdict_(NVG_INVALID, "1D and buffer textures have height 1");
    {
        uint64_t m = d->width > d->height ? d->width : d->height;
        if (d->type == NVG_MTL_TEXTURE_3D && d->depth > m) m = d->depth;
        uint64_t levels = 1;
        while (m > 1) { m >>= 1; levels++; }
        if (d->mipmaps > levels) return nvg_verdict_(NVG_INVALID, "more mipmap levels than the size allows");
    }
    if (f->cls == NVG_FMT_BC) {
        if (d->usage & (NVG_MTL_USAGE_SHADER_WRITE | NVG_MTL_USAGE_RENDER_TARGET))
            return nvg_verdict_(NVG_INVALID, "block-compressed textures cannot be render targets or shader-written");
        if (d->samples > 1) return nvg_verdict_(NVG_INVALID, "block-compressed textures cannot be multisampled");
        if (d->type == NVG_MTL_TEXTURE_1D || d->type == NVG_MTL_TEXTURE_1D_ARRAY || d->type == NVG_MTL_TEXTURE_BUFFER)
            return nvg_verdict_(NVG_INVALID, "block-compressed textures cannot be 1D or buffer textures");
    }
    if (f->cls == NVG_FMT_DEPTH && (d->type == NVG_MTL_TEXTURE_3D || d->type == NVG_MTL_TEXTURE_BUFFER ||
                                    d->type == NVG_MTL_TEXTURE_1D || d->type == NVG_MTL_TEXTURE_1D_ARRAY))
        return nvg_verdict_(NVG_INVALID, "depth and stencil nvg_format_rows need a 2D, cube or multisample texture type");

    /* What the proprietary driver offers for the format (optimalTilingFeatures, RTX 5050, 620.70.06). */
    if ((d->usage & NVG_MTL_USAGE_SHADER_READ) && !(f->vk_features & NVG_VK_SAMPLED))
        return nvg_verdict_(NVG_UNSUPPORTED, "the driver cannot sample this format (no SAMPLED_IMAGE feature)");
    if ((d->usage & (NVG_MTL_USAGE_SHADER_WRITE | NVG_MTL_USAGE_SHADER_ATOMIC)) && !(f->vk_features & NVG_VK_STORAGE))
        return nvg_verdict_(NVG_UNSUPPORTED, "the driver cannot write this format from a shader (no STORAGE_IMAGE feature)");
    if (d->usage & NVG_MTL_USAGE_RENDER_TARGET) {
        uint32_t need = f->cls == NVG_FMT_DEPTH ? NVG_VK_DEPTH_STENCIL : NVG_VK_COLOR_ATTACHMENT;
        if (!(f->vk_features & need))
            return nvg_verdict_(NVG_UNSUPPORTED, "the driver cannot render to this format (no attachment feature)");
    }

    if (d->sparse) {
        c = nvg_sparse_page_check(d->sparse_page_size);
        if (c.verdict != NVG_OK) return c;
        if (d->storage != NVG_MTL_STORAGE_PRIVATE) return nvg_verdict_(NVG_INVALID, "sparse textures use MTLStorageModePrivate");
        if (d->type == NVG_MTL_TEXTURE_BUFFER) return nvg_verdict_(NVG_INVALID, "a texture buffer cannot be sparse");
        if (d->type == NVG_MTL_TEXTURE_1D || d->type == NVG_MTL_TEXTURE_1D_ARRAY)
            return nvg_verdict_(NVG_UNSUPPORTED, "the driver has no sparse residency for 1D images");
        if (f->cls == NVG_FMT_DEPTH && d->samples > 1)
            return nvg_verdict_(NVG_UNSUPPORTED, "the driver reports no sparse aspects for multisample depth/stencil (probe P1)");
        if ((f->flags & (NVG_FMT_HAS_DEPTH | NVG_FMT_HAS_STENCIL)) == (NVG_FMT_HAS_DEPTH | NVG_FMT_HAS_STENCIL) ||
            (f->flags & NVG_FMT_STENCIL_VIEW))
            return nvg_verdict_(NVG_PENDING, "sparse depth+stencil: two aspects with different tile sizes; not implemented yet");
    }
    return nvg_ok_();
}

struct nvg_check nvg_check_heap(const struct nvg_heap_desc *d)
{
    if (d->type > NVG_MTL_HEAP_SPARSE) return nvg_verdict_(NVG_INVALID, "unknown MTLHeapType");
    if (d->storage > NVG_MTL_STORAGE_MEMORYLESS) return nvg_verdict_(NVG_INVALID, "unknown MTLStorageMode");
    if (!d->size) return nvg_verdict_(NVG_INVALID, "heap size is zero");
    if (d->storage == NVG_MTL_STORAGE_MEMORYLESS)
        return nvg_verdict_(NVG_UNSUPPORTED, "MTLStorageModeMemoryless: needs tile memory, which this GPU does not have");
    if (d->type == NVG_MTL_HEAP_SPARSE) {
        struct nvg_check c = nvg_sparse_page_check(d->sparse_page_size);
        if (c.verdict != NVG_OK) return c;
        if (d->storage != NVG_MTL_STORAGE_PRIVATE) return nvg_verdict_(NVG_INVALID, "sparse heaps use MTLStorageModePrivate");
    }
    return nvg_ok_();
}

struct nvg_check nvg_check_render_pass_tile(const struct nvg_render_pass_tile *d)
{
    if (d->tile_width || d->tile_height)
        return nvg_verdict_(NVG_UNSUPPORTED, "tileWidth/tileHeight: tile-based deferred rendering is an Apple GPU feature; "
                                        "this GPU renders in immediate mode");
    if (d->imageblock_sample_length)
        return nvg_verdict_(NVG_UNSUPPORTED, "imageblocks need tile memory (MTLGPUFamilyApple4+), which this GPU does not have");
    if (d->threadgroup_memory_length)
        return nvg_verdict_(NVG_UNSUPPORTED, "threadgroup memory in a render pass belongs to tile shaders, which need tile memory");
    return nvg_ok_();
}
