/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * interlock_probe_win [RUN...] (round 24): the fragment-ordering test of tools/vk-interlock on NVIDIA's own driver,
 * through the Vulkan loader (vulkan-1.dll on Windows, libvulkan.so.1 elsewhere), with VK_EXT_fragment_shader_interlock as
 * that driver implements it. What it must find is in docs/notes/rog-design-windows.md: how NVIDIA's interlock orders
 * fragments (which primitives wait for which: pixel, quad, tile or sample), whether its order is primitive order, and
 * what it costs, so that the Mac's NVK can do the same with the same hardware.
 *
 * Every run is one draw of N primitives into a 64x64 target; every fragment does a read-modify-write of one counter word
 * (win_probe.frag) inside the critical section of the run's interlock mode, or bare. The word is the pixel's, or (the
 * granularity probes) one word shared by a 2x2 quad, by a t x t tile, or by a pixel's samples. Each run is checked
 * against the CPU's reference: "exact k/K" counts the words that hold what primitive order gives (the hash runs: only
 * primitive order gives it; the sum runs: any order without lost updates gives it). Each run is repeated (PROBE_REPEAT,
 * default 3) and timed: the GPU's time of the draw (timestamps) and the submission's wall time.
 *
 * The runs (their names on the command line pick some; none: all):
 *   none-sum, lock-sum, none-hash, lock-hash      N full-target triangles (PROBE_N, default 1000), pixel_interlock_ordered
 *   unord-sum, unord-hash                         the same, pixel_interlock_unordered: exclusion without order
 *   none-disjoint, lock-disjoint                  N one-pixel triangles, no two on one pixel: the lock's cost when nothing
 *                                                 conflicts (does it serialize different pixels?)
 *   order-rects, order-partial, order-wrap        tools/vk-interlock's plan-2 rectangles (1000 seeded, the partial-tile
 *                                                 set, 66,000 over one 8x8 tile), hash, with their CPU references
 *   order-msaa                                    full-target triangles on a 4x target, sample shading off
 *   rec-partial, rec-rects                        order-partial and order-rects with every fragment recorded (pixel,
 *                                                 primitive, the order it entered the section, gl_SampleMaskIn[0]): per
 *                                                 pixel the entries must be in primitive order
 *   gran-quad-{none,pixel,unord}                  the quad probe: 4 one-pixel triangles per 2x2 quad, each on another
 *                                                 pixel of it, all writing the quad's word: exact only if the interlock
 *                                                 makes fragments of different pixels of one quad wait for each other
 *   gran-tile8-*, gran-tile16-*                   the same over 8x8 and 16x16 tiles
 *   gran-sample-{none,pixel,sample}               4x target with sample shading; every sample enters the section, only
 *                                                 sample prim % 4 writes the pixel's word: exact under pixel_interlock
 *                                                 (samples of a pixel wait for each other), lost updates under
 *                                                 sample_interlock if it orders only the same sample
 *   gran-rate-pixel                               shading_rate_interlock_ordered, the quad probe (needs the feature)
 * A mode the device does not offer (fragmentShaderSampleInterlock, ...ShadingRateInterlock, sampleRateShading) is skipped.
 *
 * With VK_KHR_pipeline_executable_properties the statistics and internal representations NVIDIA's driver gives for each
 * pipeline's fragment stage are written to OUTDIR/exec-<pipeline>.txt (PROBE_OUT, default the current folder), and
 * vkGetPipelineCacheData of a cache holding only that pipeline to OUTDIR/cache-<pipeline>.bin: the files to look for
 * the interlock's instructions in (rog-design-windows.md says how).
 *
 * No run is a pass or a fail: the program prints what the card did. A fence that does not signal in 5 s stops all GPU
 * work (exit 3). Exit 2 if it could not start, 0 otherwise.
 *
 * Build (Windows, Visual Studio's x64 prompt, the Vulkan SDK installed): cl /O2 /I"%VULKAN_SDK%\Include"
 *   interlock_probe_win.c; (Linux) cc -O1 -I<vulkan headers> -o interlock_probe_win interlock_probe_win.c -ldl.
 * win_spv.h is generated from win_probe.vert and win_probe.frag by gen_win_spv.sh and committed.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#include <time.h>
#endif

#include "win_spv.h"

#define W 64u
#define H 64u
#define WRAP_N 66000u
#define REC_CAP (1u << 20)

#define INST_FUNCS(X)                                                                                            \
   X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceMemoryProperties)          \
   X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice)          \
   X(vkGetDeviceProcAddr) X(vkGetPhysicalDeviceFeatures2)
#define DEV_FUNCS(X)                                                                                             \
   X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory)                     \
   X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory)     \
   X(vkCreateImageView) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateDescriptorPool)        \
   X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateShaderModule) X(vkCreateGraphicsPipelines)     \
   X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer)               \
   X(vkResetCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdBeginRendering) X(vkCmdEndRendering)                    \
   X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdSetViewport) X(vkCmdSetScissor)    \
   X(vkCmdDraw) X(vkQueueSubmit) X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) X(vkCmdFillBuffer)          \
   X(vkCreateQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults)                    \
   X(vkCreatePipelineCache) X(vkGetPipelineCacheData) X(vkDestroyPipelineCache)

#define X(n) static PFN_##n n;
INST_FUNCS(X)
DEV_FUNCS(X)
#undef X
static PFN_vkGetPipelineExecutablePropertiesKHR get_exec_props;
static PFN_vkGetPipelineExecutableStatisticsKHR get_exec_stats;
static PFN_vkGetPipelineExecutableInternalRepresentationsKHR get_exec_irs;

static VkInstance inst;
static VkPhysicalDevice pdev;
static VkDevice dev;
static VkQueue queue;
static VkPhysicalDeviceMemoryProperties mem_props;
static const char *out_dir = ".";

#define CK(call)                                                                                                 \
   do {                                                                                                          \
      VkResult ck_ = (call);                                                                                     \
      if (ck_ != VK_SUCCESS) {                                                                                   \
         fprintf(stderr, "interlock_probe_win: %s = %d\n", #call, (int)ck_);                                     \
         exit(2);                                                                                                \
      }                                                                                                          \
   } while (0)

static double
now_ms(void)
{
#ifdef _WIN32
   LARGE_INTEGER f, c;
   QueryPerformanceFrequency(&f);
   QueryPerformanceCounter(&c);
   return (double)c.QuadPart * 1e3 / (double)f.QuadPart;
#else
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
#endif
}

static uint32_t
memory_type(uint32_t bits, VkMemoryPropertyFlags want)
{
   for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (mem_props.memoryTypes[i].propertyFlags & want) == want)
         return i;
   fprintf(stderr, "interlock_probe_win: no memory type for bits 0x%x, flags 0x%x\n", bits, (unsigned)want);
   exit(2);
}

static VkBuffer
make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, void **map)
{
   VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage };
   VkBuffer b;
   CK(vkCreateBuffer(dev, &bi, NULL, &b));
   VkMemoryRequirements mr;
   vkGetBufferMemoryRequirements(dev, b, &mr);
   VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                               .memoryTypeIndex = memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
   VkDeviceMemory m;
   CK(vkAllocateMemory(dev, &ai, NULL, &m));
   CK(vkBindBufferMemory(dev, b, m, 0));
   CK(vkMapMemory(dev, m, 0, VK_WHOLE_SIZE, 0, map));
   return b;
}

static VkImage
make_target(VkSampleCountFlagBits samples, VkImageView *view)
{
   VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = { W, H, 1 }, .mipLevels = 1, .arrayLayers = 1,
                            .samples = samples, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
   VkImage img;
   CK(vkCreateImage(dev, &ii, NULL, &img));
   VkMemoryRequirements mr;
   vkGetImageMemoryRequirements(dev, img, &mr);
   VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                               .memoryTypeIndex = memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
   VkDeviceMemory m;
   CK(vkAllocateMemory(dev, &ai, NULL, &m));
   CK(vkBindImageMemory(dev, img, m, 0));
   VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = VK_FORMAT_R8G8B8A8_UNORM, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   CK(vkCreateImageView(dev, &vi, NULL, view));
   return img;
}

static void
barrier_image(VkCommandBuffer cmd, VkImage img, VkImageLayout from, VkImageLayout to)
{
   VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                              .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
                              .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL,
                        1, &b);
}

static void
barrier_memory(VkCommandBuffer cmd)
{
   VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL,
                        0, NULL);
}

/* the fragment modules: index 0 bare, then each interlock mode */
enum { FS_NONE, FS_PIXEL, FS_PIXEL_UNORD, FS_SAMPLE, FS_SAMPLE_UNORD, FS_RATE, FS_COUNT };
static const char *const fs_names[FS_COUNT] = { "none", "pixel_interlock_ordered", "pixel_interlock_unordered",
                                                "sample_interlock_ordered", "sample_interlock_unordered",
                                                "shading_rate_interlock_ordered" };

static void
dump_pipeline(VkPipeline p, const char *name)
{
   char path[1024];
   if (get_exec_props && get_exec_stats && get_exec_irs) {
      snprintf(path, sizeof path, "%s/exec-%s.txt", out_dir, name);
      FILE *f = fopen(path, "w");
      VkPipelineInfoKHR pi = { VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = p };
      uint32_t n = 0;
      get_exec_props(dev, &pi, &n, NULL);
      VkPipelineExecutablePropertiesKHR *props = calloc(n ? n : 1, sizeof *props);
      for (uint32_t i = 0; i < n; i++)
         props[i].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR;
      get_exec_props(dev, &pi, &n, props);
      for (uint32_t e = 0; f && e < n; e++) {
         fprintf(f, "== executable %u: %s (%s), stages 0x%x, subgroup %u\n", e, props[e].name, props[e].description,
                 (unsigned)props[e].stages, props[e].subgroupSize);
         VkPipelineExecutableInfoKHR ei = { VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, .pipeline = p, .executableIndex = e };
         uint32_t ns = 0;
         get_exec_stats(dev, &ei, &ns, NULL);
         VkPipelineExecutableStatisticKHR *st = calloc(ns ? ns : 1, sizeof *st);
         for (uint32_t i = 0; i < ns; i++)
            st[i].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR;
         get_exec_stats(dev, &ei, &ns, st);
         for (uint32_t i = 0; i < ns; i++) {
            fprintf(f, "statistic %s (%s): ", st[i].name, st[i].description);
            switch (st[i].format) {
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR: fprintf(f, "%u\n", st[i].value.b32); break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: fprintf(f, "%lld\n", (long long)st[i].value.i64); break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR: fprintf(f, "%llu\n", (unsigned long long)st[i].value.u64); break;
            default: fprintf(f, "%g\n", st[i].value.f64); break;
            }
         }
         free(st);
         uint32_t nr = 0;
         get_exec_irs(dev, &ei, &nr, NULL);
         VkPipelineExecutableInternalRepresentationKHR *ir = calloc(nr ? nr : 1, sizeof *ir);
         for (uint32_t i = 0; i < nr; i++)
            ir[i].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR;
         get_exec_irs(dev, &ei, &nr, ir);
         for (uint32_t i = 0; i < nr; i++) {
            ir[i].pData = calloc(ir[i].dataSize ? ir[i].dataSize : 1, 1);
         }
         get_exec_irs(dev, &ei, &nr, ir);
         for (uint32_t i = 0; i < nr; i++) {
            fprintf(f, "-- internal representation %s (%s), %s, %zu bytes\n", ir[i].name, ir[i].description,
                    ir[i].isText ? "text" : "binary", ir[i].dataSize);
            if (ir[i].isText)
               fprintf(f, "%s\n", (const char *)ir[i].pData);
            else
               for (size_t k = 0; k < ir[i].dataSize; k++)
                  fprintf(f, "%02x%s", ((const uint8_t *)ir[i].pData)[k], (k % 32) == 31 ? "\n" : "");
            free(ir[i].pData);
         }
         free(ir);
         fprintf(f, "\n");
      }
      if (f)
         fclose(f);
      free(props);
   }
}

static VkPipeline
make_pipeline(VkPipelineLayout layout, VkShaderModule vert, VkShaderModule frag, VkSampleCountFlagBits samples,
              bool sample_shading, bool exec_props, const char *name)
{
   VkPipelineShaderStageCreateInfo stages[2] = {
      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert, .pName = "main" },
      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag, .pName = "main" },
   };
   VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
   VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
   VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1,
                                            .scissorCount = 1 };
   VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                 .lineWidth = 1.0f };
   VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = samples, .sampleShadingEnable = sample_shading,
                                               .minSampleShading = sample_shading ? 1.0f : 0.0f };
   VkPipelineColorBlendAttachmentState att = { .colorWriteMask = 0xf };
   VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1, .pAttachments = &att };
   VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
   VkPipelineDynamicStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2,
                                           .pDynamicStates = dyn };
   VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
   VkPipelineRenderingCreateInfo ri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &color };
   VkGraphicsPipelineCreateInfo pi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                       .flags = exec_props ? VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR |
                                                                VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR : 0,
                                       .stageCount = 2, .pStages = stages, .pVertexInputState = &vin,
                                       .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
                                       .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &ds,
                                       .layout = layout };
   /* a cache of its own, so that its data holds only this pipeline's code */
   VkPipelineCacheCreateInfo pci = { VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
   VkPipelineCache cache;
   CK(vkCreatePipelineCache(dev, &pci, NULL, &cache));
   VkPipeline p;
   CK(vkCreateGraphicsPipelines(dev, cache, 1, &pi, NULL, &p));
   size_t n = 0;
   if (vkGetPipelineCacheData(dev, cache, &n, NULL) == VK_SUCCESS && n) {
      void *data = malloc(n);
      if (data && vkGetPipelineCacheData(dev, cache, &n, data) == VK_SUCCESS) {
         char path[1024];
         snprintf(path, sizeof path, "%s/cache-%s.bin", out_dir, name);
         FILE *f = fopen(path, "wb");
         if (f) {
            fwrite(data, 1, n, f);
            fclose(f);
         }
      }
      free(data);
   }
   vkDestroyPipelineCache(dev, cache, NULL);
   if (exec_props)
      dump_pipeline(p, name);
   return p;
}

enum { RECTS_NONE, RECTS_PARTIAL, RECTS_RANDOM, RECTS_WRAP };
/* tools/vk-interlock's plan-2 partial coverage of tile 0 (interlock_probe.c partial_rects) */
static const float partial_rects[10][4] = {
   { 0, 0, 1, 1 }, { 1, 0, 2, 1 }, { 0, 0, 2, 1 }, { 3.6f, 0, 3.9f, 8 }, { 20, 20, 21, 21 },
   { 2, 0, 3, 1 }, { 0, 0, 1, 1 }, { 0, 0, 8, 8 }, { 2, 0, 3, 1 }, { 9, 0, 10, 1 },
};

/* mode bits as win_probe.vert and win_probe.frag read them */
#define M_HASH 1u
#define M_REC 2u
#define M_ONE 8u
#define M_RECTS 16u
#define M_QUAD 64u
#define M_TILE 128u
#define M_SAMPLE 256u

struct run {
   const char *name;
   int fs;         /* FS_* */
   uint32_t mode;  /* M_* (M_RECTS from rects) */
   uint32_t n;     /* 0: PROBE_N */
   int rects;      /* RECTS_* */
   int samples;    /* 4: a 4x target */
   bool sample_shading;
   uint32_t tile;  /* the tile probe's t */
};
static const struct run runs[] = {
   { "none-sum", FS_NONE, 0, 0 },                     { "lock-sum", FS_PIXEL, 0, 0 },
   { "none-hash", FS_NONE, M_HASH, 0 },               { "lock-hash", FS_PIXEL, M_HASH, 0 },
   { "unord-sum", FS_PIXEL_UNORD, 0, 0 },             { "unord-hash", FS_PIXEL_UNORD, M_HASH, 0 },
   { "none-disjoint", FS_NONE, M_ONE, 0 },            { "lock-disjoint", FS_PIXEL, M_ONE, 0 },
   { "order-rects", FS_PIXEL, M_HASH, 1000, RECTS_RANDOM },
   { "order-partial", FS_PIXEL, M_HASH, 10, RECTS_PARTIAL },
   { "order-wrap", FS_PIXEL, M_HASH, WRAP_N, RECTS_WRAP },
   { "order-msaa", FS_PIXEL, M_HASH, 0, RECTS_NONE, 4 },
   { "rec-partial", FS_PIXEL, M_HASH | M_REC, 10, RECTS_PARTIAL },
   { "rec-rects", FS_PIXEL, M_HASH | M_REC, 1000, RECTS_RANDOM },
   { "gran-quad-none", FS_NONE, M_HASH | M_QUAD, 4096 },
   { "gran-quad-pixel", FS_PIXEL, M_HASH | M_QUAD, 4096 },
   { "gran-quad-unord", FS_PIXEL_UNORD, M_QUAD, 4096 },
   { "gran-tile8-none", FS_NONE, M_HASH | M_TILE, 4096, RECTS_NONE, 0, false, 8 },
   { "gran-tile8-pixel", FS_PIXEL, M_HASH | M_TILE, 4096, RECTS_NONE, 0, false, 8 },
   { "gran-tile16-pixel", FS_PIXEL, M_HASH | M_TILE, 4096, RECTS_NONE, 0, false, 16 },
   { "gran-sample-none", FS_NONE, M_HASH | M_SAMPLE, 0, RECTS_NONE, 4, true },
   { "gran-sample-pixel", FS_PIXEL, M_HASH | M_SAMPLE, 0, RECTS_NONE, 4, true },
   { "gran-sample-sample", FS_SAMPLE, M_HASH | M_SAMPLE, 0, RECTS_NONE, 4, true },
   { "gran-sample-sunord", FS_SAMPLE_UNORD, M_SAMPLE, 0, RECTS_NONE, 4, true },
   { "gran-rate-pixel", FS_RATE, M_HASH | M_QUAD, 4096 },
};
#define NRUNS (sizeof runs / sizeof runs[0])

static uint32_t
fill_rects(int kind, uint32_t n, float *map)
{
   if (kind == RECTS_PARTIAL) {
      memcpy(map, partial_rects, sizeof partial_rects);
      return 10;
   }
   uint32_t seed = getenv("PROBE_SEED") ? (uint32_t)strtoul(getenv("PROBE_SEED"), NULL, 0) : 12345u;
   for (uint32_t i = 0; i < n; i++) {
      if (kind == RECTS_WRAP) {
         map[i * 4 + 0] = 0; map[i * 4 + 1] = 0; map[i * 4 + 2] = 8; map[i * 4 + 3] = 8;
         continue;
      }
      uint32_t r[4];
      for (int k = 0; k < 4; k++) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; r[k] = seed; }
      const uint32_t w = 1 + r[0] % 24, h = 1 + r[1] % 24, x = r[2] % (W - w + 1), y = r[3] % (H - h + 1);
      map[i * 4 + 0] = (float)x; map[i * 4 + 1] = (float)y; map[i * 4 + 2] = (float)(x + w); map[i * 4 + 3] = (float)(y + h);
   }
   return n;
}

static bool
rect_covers(const float *q, uint32_t x, uint32_t y)
{
   const float cx = x + 0.5f, cy = y + 0.5f;
   return cx > q[0] && cx < q[2] && cy > q[1] && cy < q[3];
}

/* the words the run must leave in primitive order, and how many words it has */
static uint32_t
reference(const struct run *t, uint32_t n, const float *rects, uint32_t *want)
{
   const bool hash = (t->mode & M_HASH) != 0;
#define STEP(v, p) ((v) = hash ? (v) * 31u + (p) + 1u : (v) + 1u)
   if (t->mode & M_QUAD) {
      const uint32_t nq = (W / 2) * (H / 2);
      memset(want, 0, nq * 4);
      for (uint32_t i = 0; i < n; i++)
         STEP(want[(i / 4) % nq], i);
      return nq;
   }
   if (t->mode & M_TILE) {
      const uint32_t tt = t->tile * t->tile, nt = (W / t->tile) * (H / t->tile);
      memset(want, 0, nt * 4);
      for (uint32_t i = 0; i < n; i++)
         STEP(want[(i / tt) % nt], i);
      return nt;
   }
   if (t->mode & M_ONE) {
      for (uint32_t i = 0; i < W * H; i++)
         want[i] = i < n ? (hash ? i + 1u : 1u) : 0u;
      return W * H;
   }
   for (uint32_t px = 0; px < W * H; px++) {
      uint32_t v = 0;
      for (uint32_t q = 0; q < n; q++)
         if (!t->rects || rect_covers(rects + q * 4, px % W, px / W))
            STEP(v, q);
      want[px] = v;   /* the sample probe: every primitive writes once per pixel (its sample prim % 4) */
   }
   return W * H;
#undef STEP
}

int
main(int argc, char **argv)
{
   setvbuf(stdout, NULL, _IOLBF, 0);
   const unsigned repeat = getenv("PROBE_REPEAT") ? (unsigned)atoi(getenv("PROBE_REPEAT")) : 3u;
   const uint32_t prims = getenv("PROBE_N") ? (uint32_t)atoi(getenv("PROBE_N")) : 1000u;
   if (getenv("PROBE_OUT"))
      out_dir = getenv("PROBE_OUT");
   if (prims < 1 || prims > W * H) {
      fprintf(stderr, "interlock_probe_win: PROBE_N must be 1..%u\n", W * H);
      return 2;
   }
#ifdef _WIN32
   HMODULE lib = LoadLibraryA("vulkan-1.dll");
   PFN_vkGetInstanceProcAddr gipa = lib ? (PFN_vkGetInstanceProcAddr)(void (*)(void))GetProcAddress(lib, "vkGetInstanceProcAddr") : NULL;
#else
   void *lib = dlopen(getenv("PROBE_LOADER") ? getenv("PROBE_LOADER") : "libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
   PFN_vkGetInstanceProcAddr gipa = lib ? (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr") : NULL;
#endif
   if (!gipa) {
      fprintf(stderr, "interlock_probe_win: no Vulkan loader (vulkan-1.dll / libvulkan.so.1)\n");
      return 2;
   }
   PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "interlock_probe_win",
                             .apiVersion = VK_API_VERSION_1_3 };
   VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   CK(create_instance(&ici, NULL, &inst));
#define X(n)                                                                                                     \
   n = (PFN_##n)gipa(inst, #n);                                                                                  \
   if (!n) {                                                                                                     \
      fprintf(stderr, "interlock_probe_win: no %s\n", #n);                                                       \
      return 2;                                                                                                  \
   }
   INST_FUNCS(X)
#undef X
   /* NVIDIA's card (vendor 0x10de); PROBE_DEVICE=k takes the k-th device instead */
   uint32_t count = 0;
   vkEnumeratePhysicalDevices(inst, &count, NULL);
   VkPhysicalDevice *devs = calloc(count ? count : 1, sizeof *devs);
   vkEnumeratePhysicalDevices(inst, &count, devs);
   VkPhysicalDeviceProperties props;
   for (uint32_t i = 0; i < count && !pdev; i++) {
      vkGetPhysicalDeviceProperties(devs[i], &props);
      if (getenv("PROBE_DEVICE") ? (uint32_t)atoi(getenv("PROBE_DEVICE")) == i : props.vendorID == 0x10de)
         pdev = devs[i];
   }
   if (!pdev) {
      fprintf(stderr, "interlock_probe_win: no NVIDIA device among %u\n", count);
      return 2;
   }
   vkGetPhysicalDeviceProperties(pdev, &props);
   vkGetPhysicalDeviceMemoryProperties(pdev, &mem_props);
   uint32_t nq = 16;
   VkQueueFamilyProperties qp[16];
   vkGetPhysicalDeviceQueueFamilyProperties(pdev, &nq, qp);
   uint32_t qf = 0;
   while (qf < nq && !(qp[qf].queueFlags & VK_QUEUE_GRAPHICS_BIT))
      qf++;
   if (qf == nq) {
      fprintf(stderr, "interlock_probe_win: no graphics queue\n");
      return 2;
   }
   bool has_interlock = false, has_exec = false;
   {
      uint32_t ne = 0;
      vkEnumerateDeviceExtensionProperties(pdev, NULL, &ne, NULL);
      VkExtensionProperties *ep = calloc(ne ? ne : 1, sizeof *ep);
      vkEnumerateDeviceExtensionProperties(pdev, NULL, &ne, ep);
      for (uint32_t i = 0; i < ne; i++) {
         has_interlock |= !strcmp(ep[i].extensionName, VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME);
         has_exec |= !strcmp(ep[i].extensionName, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
      }
      free(ep);
   }
   VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT ilq = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT };
   VkPhysicalDeviceFeatures2 fq = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = has_interlock ? &ilq : NULL };
   vkGetPhysicalDeviceFeatures2(pdev, &fq);
   const bool f_pixel = has_interlock && ilq.fragmentShaderPixelInterlock, f_sample = has_interlock && ilq.fragmentShaderSampleInterlock,
              f_rate = has_interlock && ilq.fragmentShaderShadingRateInterlock, f_ss = fq.features.sampleRateShading;
   printf("device %s (vendor %04x, device %04x, driver version %08x, API %u.%u.%u), queue family %u\n", props.deviceName,
          props.vendorID, props.deviceID, props.driverVersion, VK_API_VERSION_MAJOR(props.apiVersion),
          VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion), qf);
   printf("VK_EXT_fragment_shader_interlock %s: pixel %u, sample %u, shading rate %u; sampleRateShading %u; "
          "VK_KHR_pipeline_executable_properties %s; timestamp period %.3f ns\n",
          has_interlock ? "offered" : "NOT offered", f_pixel, f_sample, f_rate, f_ss, has_exec ? "offered" : "not offered",
          props.limits.timestampPeriod);

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qf, .queueCount = 1,
                                  .pQueuePriorities = &prio };
   VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pef = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR, .pipelineExecutableInfo = VK_TRUE };
   VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT il = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT, .pNext = has_exec ? &pef : NULL,
      .fragmentShaderSampleInterlock = f_sample, .fragmentShaderPixelInterlock = f_pixel,
      .fragmentShaderShadingRateInterlock = f_rate };
   VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .pNext = has_interlock ? (void *)&il : has_exec ? (void *)&pef : NULL,
                                            .dynamicRendering = VK_TRUE };
   VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f13,
                                    .features = { .fragmentStoresAndAtomics = VK_TRUE, .sampleRateShading = f_ss } };
   const char *ext[2];
   uint32_t next = 0;
   if (has_interlock)
      ext[next++] = VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME;
   if (has_exec)
      ext[next++] = VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
   VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f2, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qi, .enabledExtensionCount = next, .ppEnabledExtensionNames = ext };
   CK(vkCreateDevice(pdev, &dci, NULL, &dev));
#define X(n)                                                                                                     \
   n = (PFN_##n)vkGetDeviceProcAddr(dev, #n);                                                                    \
   if (!n) {                                                                                                     \
      fprintf(stderr, "interlock_probe_win: no %s\n", #n);                                                       \
      return 2;                                                                                                  \
   }
   DEV_FUNCS(X)
#undef X
   if (has_exec) {
      get_exec_props = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(dev, "vkGetPipelineExecutablePropertiesKHR");
      get_exec_stats = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(dev, "vkGetPipelineExecutableStatisticsKHR");
      get_exec_irs = (PFN_vkGetPipelineExecutableInternalRepresentationsKHR)vkGetDeviceProcAddr(dev, "vkGetPipelineExecutableInternalRepresentationsKHR");
   }
   vkGetDeviceQueue(dev, qf, 0, &queue);

   VkImageView view1, view4;
   VkImage target1 = make_target(VK_SAMPLE_COUNT_1_BIT, &view1), target4 = make_target(VK_SAMPLE_COUNT_4_BIT, &view4);
   uint32_t *words, *recs;
   float *rect_map;
   VkBuffer word_buf = make_buffer((VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                   (void **)&words);
   VkBuffer rect_buf = make_buffer((VkDeviceSize)WRAP_N * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, (void **)&rect_map);
   VkBuffer rec_buf = make_buffer(16 + (VkDeviceSize)REC_CAP * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, (void **)&recs);

   VkDescriptorSetLayoutBinding lb[3] = {
      { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
      { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL },
      { 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
   };
   VkDescriptorSetLayoutCreateInfo li = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = lb };
   VkDescriptorSetLayout set_layout;
   CK(vkCreateDescriptorSetLayout(dev, &li, NULL, &set_layout));
   VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 20 };
   VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                      .pSetLayouts = &set_layout, .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr };
   VkPipelineLayout layout;
   CK(vkCreatePipelineLayout(dev, &pli, NULL, &layout));
   VkDescriptorPoolSize psz = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 };
   VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1,
                                      .pPoolSizes = &psz };
   VkDescriptorPool pool;
   CK(vkCreateDescriptorPool(dev, &dpi, NULL, &pool));
   VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pool,
                                       .descriptorSetCount = 1, .pSetLayouts = &set_layout };
   VkDescriptorSet set;
   CK(vkAllocateDescriptorSets(dev, &dai, &set));
   VkDescriptorBufferInfo dbi[3] = { { word_buf, 0, VK_WHOLE_SIZE }, { rect_buf, 0, VK_WHOLE_SIZE }, { rec_buf, 0, VK_WHOLE_SIZE } };
   VkWriteDescriptorSet wr[3];
   static const uint32_t bindings[3] = { 0, 2, 3 };
   for (unsigned k = 0; k < 3; k++)
      wr[k] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = bindings[k],
                                      .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                      .pBufferInfo = &dbi[k] };
   vkUpdateDescriptorSets(dev, 3, wr, 0, NULL);

   static const uint32_t *const fs_code[FS_COUNT] = { win_frag_none_spv, win_frag_pixel_interlock_ordered_spv,
                                                      win_frag_pixel_interlock_unordered_spv, win_frag_sample_interlock_ordered_spv,
                                                      win_frag_sample_interlock_unordered_spv, win_frag_shading_rate_interlock_ordered_spv };
   static const size_t fs_size[FS_COUNT] = { sizeof win_frag_none_spv, sizeof win_frag_pixel_interlock_ordered_spv,
                                             sizeof win_frag_pixel_interlock_unordered_spv, sizeof win_frag_sample_interlock_ordered_spv,
                                             sizeof win_frag_sample_interlock_unordered_spv, sizeof win_frag_shading_rate_interlock_ordered_spv };
   const bool fs_ok[FS_COUNT] = { true, f_pixel, f_pixel, f_sample, f_sample, f_rate };
   VkShaderModule vert, frag[FS_COUNT] = { 0 };
   VkShaderModuleCreateInfo smi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof win_vert_spv, .pCode = win_vert_spv };
   CK(vkCreateShaderModule(dev, &smi, NULL, &vert));
   for (int k = 0; k < FS_COUNT; k++) {
      if (!fs_ok[k])
         continue;
      smi.codeSize = fs_size[k];
      smi.pCode = fs_code[k];
      CK(vkCreateShaderModule(dev, &smi, NULL, &frag[k]));
   }

   VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qf };
   VkCommandPool cpool;
   CK(vkCreateCommandPool(dev, &cpi, NULL, &cpool));
   VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
   VkCommandBuffer cmd;
   CK(vkAllocateCommandBuffers(dev, &cai, &cmd));
   VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
   VkFence fence;
   CK(vkCreateFence(dev, &fi, NULL, &fence));
   VkQueryPoolCreateInfo qpi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 };
   VkQueryPool qpool;
   CK(vkCreateQueryPool(dev, &qpi, NULL, &qpool));

   uint32_t *want = malloc((size_t)W * H * 4);
   bool first1 = true, first4 = true;
   for (unsigned r = 0; r < NRUNS; r++) {
      const struct run *t = &runs[r];
      if (argc > 1) {
         bool named = false;
         for (int a = 1; a < argc; a++)
            named |= !strcmp(argv[a], t->name);
         if (!named)
            continue;
      }
      if (!fs_ok[t->fs] || (t->sample_shading && !f_ss)) {
         printf("%-20s SKIPPED  the device does not offer %s\n", t->name, t->sample_shading && !f_ss ? "sampleRateShading" : fs_names[t->fs]);
         continue;
      }
      const uint32_t n = t->n ? t->n : prims;
      if (t->rects)
         fill_rects(t->rects, n, rect_map);
      const uint32_t nwords = reference(t, n, rect_map, want);
      char pname[96];
      snprintf(pname, sizeof pname, "%s-%ux%s", fs_names[t->fs], t->samples ? t->samples : 1, t->sample_shading ? "-ss" : "");
      VkPipeline pipe = make_pipeline(layout, vert, frag[t->fs], t->samples ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT,
                                      t->sample_shading, has_exec, pname);
      const uint32_t mode = t->mode | (t->rects ? M_RECTS : 0u);
      for (unsigned rep = 0; rep < (repeat ? repeat : 1u); rep++) {
         memset(words, 0, (size_t)W * H * 4);
         recs[0] = recs[1] = recs[2] = 0;
         recs[3] = REC_CAP;
         CK(vkResetCommandBuffer(cmd, 0));
         VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                         .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
         CK(vkBeginCommandBuffer(cmd, &bi));
         VkImage target = t->samples ? target4 : target1;
         bool *first = t->samples ? &first4 : &first1;
         barrier_image(cmd, target, *first ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
         *first = false;
         barrier_memory(cmd);
         vkCmdResetQueryPool(cmd, qpool, 0, 2);
         VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = t->samples ? view4 : view1,
                                          .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
         VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { W, H } }, .layerCount = 1,
                                .colorAttachmentCount = 1, .pColorAttachments = &ca };
         vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qpool, 0);
         vkCmdBeginRendering(cmd, &ri);
         vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
         vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, NULL);
         const uint32_t pc[5] = { mode, n, W, H, t->tile ? t->tile : 8u };
         vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 20, pc);
         VkViewport vp = { 0, 0, (float)W, (float)H, 0, 1 };
         VkRect2D sc = { { 0, 0 }, { W, H } };
         vkCmdSetViewport(cmd, 0, 1, &vp);
         vkCmdSetScissor(cmd, 0, 1, &sc);
         vkCmdDraw(cmd, (t->rects ? 6 : 3) * n, 1, 0, 0);
         vkCmdEndRendering(cmd);
         vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qpool, 1);
         barrier_memory(cmd);
         CK(vkEndCommandBuffer(cmd));
         CK(vkResetFences(dev, 1, &fence));
         VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
         const double t0 = now_ms();
         CK(vkQueueSubmit(queue, 1, &si, fence));
         const VkResult vr = vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ull);
         const double wall = now_ms() - t0;
         if (vr != VK_SUCCESS) {
            printf("%-20s STOP     %s; no more GPU work\n", t->name,
                   vr == VK_TIMEOUT ? "the fence did not signal in 5 s" : "the fence wait failed");
            fflush(stdout);
            exit(3);
         }
         uint64_t ts[2] = { 0, 0 };
         const bool have_ts = vkGetQueryPoolResults(dev, qpool, 0, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS;
         const double gpu = have_ts ? (double)(ts[1] - ts[0]) * props.limits.timestampPeriod / 1e6 : -1.0;
         uint32_t exact = 0, first_bad = ~0u;
         for (uint32_t i = 0; i < nwords; i++) {
            if (words[i] == want[i])
               exact++;
            else if (first_bad == ~0u)
               first_bad = i;
         }
         printf("%-20s rep %u  n %u  exact %u/%u  GPU %.3f ms  wall %.2f ms", t->name, rep, n, exact, nwords, gpu, wall);
         if (first_bad != ~0u)
            printf("  first wrong word %u = %u want %u", first_bad, words[first_bad], want[first_bad]);
         printf("\n");
         if ((mode & M_REC) && rep == 0) {
            /* per pixel, the primitives in the order they entered the section: count the pixels whose order is not
             * primitive order */
            const uint32_t nr = recs[0] < REC_CAP ? recs[0] : REC_CAP;
            const uint32_t *rc = recs + 4;
            uint32_t *last = malloc((size_t)W * H * 4), out_of_order = 0, pixels_bad = 0;
            uint8_t *bad = calloc(W * H, 1);
            for (uint32_t i = 0; i < W * H; i++)
               last[i] = ~0u;
            /* the records are in arrival order by their slot (rc[i * 4 + 2] == i when nothing was lost) */
            for (uint32_t i = 0; i < nr; i++) {
               const uint32_t px = rc[i * 4] & 0xffff, p = rc[i * 4 + 1];
               if (px >= W * H)
                  continue;
               if (last[px] != ~0u && p < last[px]) {
                  out_of_order++;
                  if (!bad[px]) { bad[px] = 1; pixels_bad++; }
               }
               last[px] = p;
            }
            printf("%-20s   %u fragments recorded; entries out of primitive order %u, in %u pixels; masks of pixel (0,0):",
                   t->name, nr, out_of_order, pixels_bad);
            for (uint32_t i = 0, k = 0; i < nr && k < 12; i++)
               if ((rc[i * 4] & 0xffff) == 0) { printf(" %u:%x", rc[i * 4 + 1], rc[i * 4 + 3]); k++; }
            printf("\n");
            free(last);
            free(bad);
         }
      }
   }
   printf("done\n");
   return 0;
}
