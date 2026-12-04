/* NVGMetal's capability rules (nvg-core, xnu-nvg metal/core/nvg_rules.c, Apache-2.0, copied into nvgcore/) applied
 * where Metal creates the objects that need hardware this GPU does not have. What it lacks is refused with nil and
 * one log line with nvg-core's own reason, never emulated in silence:
 *     nvg-core: UNSUPPORTED (SELECTOR): REASON
 * (MetalTest reads that line: src/driver_log.h of TheFormidable/metaltest.)
 *   - newTextureWithDescriptor: ASTC, ETC2/EAC and PVRTC formats (no decoder on an NVIDIA desktop GPU), and
 *     MTLStorageModeMemoryless (tile memory). Memoryless was backed by ordinary VRAM before, which is simulating it.
 *     WindowServer keeps that old behaviour for now (one notice line, no refusal): the desktop is not changed until a
 *     run shows whether its CoreAnimation asks for memoryless here at all.
 *   - renderCommandEncoderWithDescriptor: and parallelRenderCommandEncoderWithDescriptor: imageblockSampleLength, tileWidth/tileHeight and threadgroupMemoryLength,
 *     which only tile memory gives. With NVMTL_TILE_SHADING=1 (the per-process, off by default tile-shading path of
 *     this plugin) tileWidth/Height and threadgroupMemoryLength go on to it as before; imageblocks are refused always.
 * Only these verdicts act here: nvg-core's usage checks against the driver's feature bits are not wired into this plugin.
 * Its sparse page table (nvgcore/nvg_sparse.c) is: the sparse heap's tiles and mip tails go through nvmtl_nvg_sparse.h. */
#ifndef NVMTL_NVG_CORE_H
#define NVMTL_NVG_CORE_H
#include "nvgcore/nvg_core.h"
#include "nvgcore/nvg_rules.c"
#include "nvgcore/nvg_sparse.c"
#include "nvmtl_nvg_sparse.h"

int nvmtl_tile_on(void);

/* The plugin's log file only, as nvmtl_air_nir_line: a release plugin writes it for a process that set
 * NVMTL_PROCESS_ENV=1 and sends nothing to the system log (the reasons hold words its failure filter matches). */
static void nvmtl_nvg_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void nvmtl_nvg_line(const char *fmt, ...)
{
    char t[640]; va_list a; va_start(a, fmt); vsnprintf(t, sizeof t, fmt, a); va_end(a);
#if NVMTL_RELEASE
    if (!nvmtl_process_env_on()) return;
#else
    syslog(LOG_NOTICE, "NVMTL: %s", t);
#endif
    FILE *f = fopen(nvmtl_log_path(), "a"); if (f) { fprintf(f, "pid %d NVMTL: %s\n", getpid(), t); fclose(f); }
}
/* Every refusal is written while there are few (a test asks once); an app asking in a loop gets the 64 first ones and
   then the powers of two, with the count. */
static void nvmtl_nvg_refusal(const char *selector, const char *why)
{
    static _Atomic unsigned long n;
    const unsigned long k = atomic_fetch_add(&n, 1) + 1;
    if (k <= 64) nvmtl_nvg_line("nvg-core: UNSUPPORTED (%s): %s", selector, why);
    else if (!(k & (k - 1))) nvmtl_nvg_line("nvg-core: UNSUPPORTED (%s): %s   [%lu refusals in this process]", selector, why, k);
}
static int nvmtl_nvg_is_windowserver(void)
{
    static int ws = -1;
    if (ws < 0) { const char *me = getprogname(); ws = me && !strcmp(me, "WindowServer"); }
    return ws;
}

/* 1: refused (the line is written, the caller returns nil). */
static int nvmtl_nvg_refuse_texture(MTLTextureDescriptor *d)
{
    const struct nvg_format *f = nvg_format_lookup((uint32_t)d.pixelFormat);
    const int lacking_format = f && (f->cls == NVG_FMT_ASTC || f->cls == NVG_FMT_ETC || f->cls == NVG_FMT_PVRTC);
    const int memoryless = d.storageMode == MTLStorageModeMemoryless;
    if (!lacking_format && !memoryless) return 0;
    struct nvg_texture_desc td = {
        (uint32_t)d.textureType, (uint32_t)d.pixelFormat, (uint32_t)d.storageMode, (uint32_t)d.usage,
        d.width, d.height, d.depth, d.mipmapLevelCount, d.arrayLength, d.sampleCount, 0, 0 };
    struct nvg_check c = nvg_check_texture(&td);
    if (c.verdict != NVG_UNSUPPORTED) return 0;   /* Metal misuse (INVALID) keeps the plugin's own handling */
    if (memoryless && !lacking_format && nvmtl_nvg_is_windowserver()) {
        static _Atomic int said;
        if (!atomic_exchange(&said, 1))
            nvlog_notice("nvg-core: WindowServer asked for a memoryless texture (%lux%lu, format %lu): kept on ordinary VRAM as before, not refused",
                         (unsigned long)d.width, (unsigned long)d.height, (unsigned long)d.pixelFormat);
        return 0;
    }
    nvmtl_nvg_refusal("newTextureWithDescriptor:", c.why);
    return 1;
}

static int nvmtl_nvg_refuse_render_pass(MTLRenderPassDescriptor *d, const char *selector)
{
    struct nvg_render_pass_tile rt = { 0, 0, 0, 0 };
    if (!nvmtl_tile_on()) {
        rt.tile_width = NVMTL_SINCE(11.0, NSUInteger, d.tileWidth, 0);
        rt.tile_height = NVMTL_SINCE(11.0, NSUInteger, d.tileHeight, 0);
        rt.threadgroup_memory_length = NVMTL_SINCE(11.0, NSUInteger, d.threadgroupMemoryLength, 0);
    }
    rt.imageblock_sample_length = NVMTL_SINCE(11.0, NSUInteger, d.imageblockSampleLength, 0);
    struct nvg_check c = nvg_check_render_pass_tile(&rt);
    if (c.verdict != NVG_UNSUPPORTED) return 0;
    nvmtl_nvg_refusal(selector, c.why);
    return 1;
}
#endif
