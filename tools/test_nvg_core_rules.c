/* test_nvg_core_rules.c - NVGMetal's capability rules as the plugin uses them (plugin/nvmtl_nvg_core.h): what the GPU
   lacks is UNSUPPORTED with nvg-core's reason, what it has is not touched. plugin/nvgcore/ is a copy of xnu-nvg
   metal/core (Apache-2.0); its full tests live there (metal/core/test_core.sh), this one checks the plugin's cases.
   Build and run anywhere:  cc -std=c11 -Wall -Wextra -Werror -I plugin tools/test_nvg_core_rules.c -o /tmp/t && /tmp/t */
#include <stdio.h>
#include <string.h>
#include "nvgcore/nvg_core.h"
#include "nvgcore/nvg_rules.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static struct nvg_check tex(uint32_t type, uint32_t fmt, uint32_t storage, uint32_t usage, uint64_t samples)
{
    struct nvg_texture_desc d = { type, fmt, storage, usage, 32, 32, 1, 1, 1, samples, 0, 0 };
    return nvg_check_texture(&d);
}

int main(void)
{
    /* MetalTest extra_astc_textures: ASTC 4x4 LDR, 8x8, shared, shader read */
    struct nvg_check c = tex(NVG_MTL_TEXTURE_2D, 204, NVG_MTL_STORAGE_SHARED, NVG_MTL_USAGE_SHADER_READ, 1);
    CHECK(c.verdict == NVG_UNSUPPORTED && strstr(c.why, "ASTC") && strstr(c.why, "BC1-BC7"), "ASTC: %d %s", c.verdict, c.why);
    for (uint32_t f = 186; f <= 235; f++) {   /* every ASTC value the table has is refused */
        const struct nvg_format *fm = nvg_format_lookup(f);
        if (fm && fm->cls == NVG_FMT_ASTC) CHECK(tex(NVG_MTL_TEXTURE_2D, f, 0, 1, 1).verdict == NVG_UNSUPPORTED, "ASTC %u", f);
    }
    c = tex(NVG_MTL_TEXTURE_2D, 180, NVG_MTL_STORAGE_PRIVATE, NVG_MTL_USAGE_SHADER_READ, 1);   /* ETC2_RGB8 */
    CHECK(c.verdict == NVG_UNSUPPORTED && strstr(c.why, "ETC2"), "ETC2: %s", c.why);
    c = tex(NVG_MTL_TEXTURE_2D, 166, NVG_MTL_STORAGE_PRIVATE, NVG_MTL_USAGE_SHADER_READ, 1);   /* PVRTC_RGBA_4BPP */
    CHECK(c.verdict == NVG_UNSUPPORTED && strstr(c.why, "PVRTC"), "PVRTC: %s", c.why);
    /* MetalTest extra_memoryless: RGBA8 4x MSAA render target; and the usual memoryless depth buffer */
    c = tex(NVG_MTL_TEXTURE_2D_MS, 70, NVG_MTL_STORAGE_MEMORYLESS, NVG_MTL_USAGE_RENDER_TARGET, 4);
    CHECK(c.verdict == NVG_UNSUPPORTED && strstr(c.why, "Memoryless"), "memoryless MSAA: %d %s", c.verdict, c.why);
    c = tex(NVG_MTL_TEXTURE_2D, 252, NVG_MTL_STORAGE_MEMORYLESS, NVG_MTL_USAGE_RENDER_TARGET, 1);
    CHECK(c.verdict == NVG_UNSUPPORTED && strstr(c.why, "Memoryless"), "memoryless depth: %d %s", c.verdict, c.why);
    /* what the GPU has stays OK: BC7, RGBA8 MSAA private, depth */
    CHECK(tex(NVG_MTL_TEXTURE_2D, 152, NVG_MTL_STORAGE_PRIVATE, NVG_MTL_USAGE_SHADER_READ, 1).verdict == NVG_OK, "BC7");
    CHECK(tex(NVG_MTL_TEXTURE_2D_MS, 70, NVG_MTL_STORAGE_PRIVATE, NVG_MTL_USAGE_RENDER_TARGET, 4).verdict == NVG_OK, "RGBA8 MSAA");
    CHECK(tex(NVG_MTL_TEXTURE_2D, 252, NVG_MTL_STORAGE_PRIVATE, NVG_MTL_USAGE_RENDER_TARGET, 1).verdict == NVG_OK, "D32F");
    /* MetalTest extra_imageblocks: imageblockSampleLength 16 */
    struct nvg_render_pass_tile rp = { 0, 0, 16, 0 };
    c = nvg_check_render_pass_tile(&rp);
    CHECK(c.verdict == NVG_UNSUPPORTED && strstr(c.why, "imageblock"), "imageblocks: %d %s", c.verdict, c.why);
    struct nvg_render_pass_tile tw = { 32, 32, 0, 0 }, tg = { 0, 0, 0, 1024 }, none = { 0, 0, 0, 0 };
    CHECK(nvg_check_render_pass_tile(&tw).verdict == NVG_UNSUPPORTED, "tile size");
    CHECK(nvg_check_render_pass_tile(&tg).verdict == NVG_UNSUPPORTED, "tile threadgroup memory");
    CHECK(nvg_check_render_pass_tile(&none).verdict == NVG_OK, "an ordinary render pass");
    /* MetalTest's regex: the selector is "[^)]+", the reason anything after "): " */
    printf("%s\n", fails ? "NVG_CORE_RULES FAIL" : "NVG_CORE_RULES PASS");
    return fails != 0;
}
