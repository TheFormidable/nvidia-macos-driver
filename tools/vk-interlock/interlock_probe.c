/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * interlock_probe NVK.dylib [RUN...]: the fragment-ordering test for raster order groups, in Vulkan, straight on NVK.
 *
 * One draw of N triangles; every fragment reads one texel of a storage image, changes it and writes it back
 * (probe.frag). Without ordering, fragments of different triangles on the same pixel race and updates are lost. With
 * per-pixel ordering every pixel ends with exactly the value N triangles in primitive order give. The runs:
 *
 *   none-sum, lock-sum        N triangles over the whole target, v + 1: right in any order, wrong when updates are lost
 *   none-hash, lock-hash      the same with v * 31 + prim + 1: right only in primitive order
 *   none-disjoint, lock-disjoint   N triangles of one pixel each, no two on the same pixel: the time of the lock run
 *                             against the none run says whether fragments of different pixels still run together
 *   none-tickets, lock-tickets     16 triangles over the whole target; gl_SampleMaskIn[0] of every fragment is stored
 *                             by pixel and primitive (with the probe build of NAK and NAK_PROBE_INTERLOCK=3 that is
 *                             the ordering ticket)
 *
 * Plan-2 runs (order.frag; need the probe build and NAK_PROBE_INTERLOCK=3, so the ticket is what gl_SampleMaskIn gives):
 *   rec-partial, rec-rects, rec-full, rec-wrap   every fragment recorded (pixel, primitive, ticket, warp, arrival order)
 *                             and the tickets analysed by quad (PROBE_TS=2) or by the coalescer's tile: partial coverage
 *                             of one tile (partial_rects), 1000 seeded rectangles (PROBE_SEED), 64 full-target triangles,
 *                             66,000 rectangles over one 8x8 tile (pixel (0,0) only: the 16-bit wrap)
 *   order-rects, order-partial, order-wrap, order-msaa   the same draws' read-modify-writes inside begin/end, no wait,
 *                             against their CPU references (rectangles cover pixel centres exactly)
 *   w1-full, w1-msaa          plan-1's per-pixel wait (serving[pixel] == ticket >> 16), where it can be exact; with the
 *                             words in device-local memory (PROBE_WORDS=host: host-visible). The same wait over 66,000
 *                             rectangles of one tile (past the 16-bit wrap) is not a run: with a 4096-spin bound a quarter
 *                             of its fragments gave up, with 2^22 it held the GPU past the 2 s fence and NVRM's watchdog
 *                             recovered the probe's channel after it exited (plan-2 notes). Do not add it back.
 *
 * "lock" runs use the module with beginInvocationInterlockARB/endInvocationInterlockARB (pixel_interlock_ordered) and
 * need VK_EXT_fragment_shader_interlock; where the device does not offer it they are skipped. No run is a pass or a
 * fail of the driver: the program prints what the card did, for a person to read. The numbers a driver that orders by
 * pixel must give: "exact W*H/W*H" on lock-sum and lock-hash, in every repetition.
 *
 * NVK is the library named on the command line, opened directly (vk_icdGetInstanceProcAddr), never through the Vulkan
 * loader. Before and after every submission it reads NVRM's fault counters (macOS); if one rises, or a fence does not
 * signal in 2 s, it says so, stops all GPU work and exits 3. Exit 2 if it could not start, 0 otherwise.
 *
 * Environment: PROBE_REPEAT=n (default 3) repetitions of each run; PROBE_N=n triangles (default 1000); PROBE_TS, PROBE_SEED,
 * PROBE_WORDS, PROBE_ANALYSE_ALL (plan-2, above and at their reads);
 * PROBE_ONLY_PIPELINES=1 stops after the pipelines are made (no card needed: the check a Linux build runs).
 *
 * Build (macOS): cc -O1 -g -I<vulkan headers> -o interlock_probe tools/vk-interlock/interlock_probe.c
 * probe_spv.h is generated from probe.vert and probe.frag by gen_spv.sh and committed.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

#include "probe_spv.h"

#define W 64u
#define H 64u
#define TICKET_N 16u

#define INST_FUNCS(X)                                                                                            \
   X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceMemoryProperties)          \
   X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice)          \
   X(vkGetDeviceProcAddr)
#define DEV_FUNCS(X)                                                                                             \
   X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory)                     \
   X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory)     \
   X(vkCreateImageView) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateDescriptorPool)        \
   X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateShaderModule) X(vkCreateGraphicsPipelines)     \
   X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer)               \
   X(vkResetCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdClearColorImage) X(vkCmdBeginRendering)                 \
   X(vkCmdEndRendering) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants)                     \
   X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdDraw) X(vkCmdCopyImageToBuffer) X(vkQueueSubmit)                 \
   X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) X(vkCmdFillBuffer)

#define X(n) static PFN_##n n;
INST_FUNCS(X)
DEV_FUNCS(X)
#undef X

static VkInstance inst;
static VkPhysicalDevice pdev;
static VkDevice dev;
static VkQueue queue;
static VkPhysicalDeviceMemoryProperties mem_props;

#define CK(call)                                                                                                 \
   do {                                                                                                          \
      VkResult ck_ = (call);                                                                                     \
      if (ck_ != VK_SUCCESS) {                                                                                   \
         fprintf(stderr, "interlock_probe: %s = %d\n", #call, (int)ck_);                                         \
         exit(2);                                                                                                \
      }                                                                                                          \
   } while (0)

/* ---------------------------------------------------------------------------------------------------------------- */
/* NVRM's fault counters (as tools/air-nir/airrun.c reads them)                                                      */

static const char *const counter_names[] = {
   "debug.nvrm_xid_count", "debug.nvrm_chan_recovered", "debug.nvrm_chan_gave_up", "debug.nvrm_chan_dropped",
};
#define NCOUNTERS 4

static void
read_counters(int64_t *v)
{
   for (unsigned i = 0; i < NCOUNTERS; i++) {
      v[i] = -1;
#ifdef __APPLE__
      uint64_t raw = 0;
      size_t len = sizeof raw;
      if (sysctlbyname(counter_names[i], &raw, &len, NULL, 0) == 0)
         v[i] = len == 4 ? (int64_t)(int32_t)(uint32_t)raw : (int64_t)raw;
#endif
   }
}

static void
print_counters(const char *when, const int64_t *v)
{
   printf("counters %s:", when);
   for (unsigned i = 0; i < NCOUNTERS; i++)
      printf(" %s=%lld", counter_names[i] + 6, (long long)v[i]);
   printf("\n");
}

/* ---------------------------------------------------------------------------------------------------------------- */

static uint32_t
memory_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid)
{
   for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (mem_props.memoryTypes[i].propertyFlags & want) == want &&
          !(mem_props.memoryTypes[i].propertyFlags & avoid))
         return i;
   for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (mem_props.memoryTypes[i].propertyFlags & want) == want)
         return i;
   fprintf(stderr, "interlock_probe: no memory type for bits 0x%x, flags 0x%x\n", bits, (unsigned)want);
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
                               .memoryTypeIndex = memory_type(mr.memoryTypeBits,
                                                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                 VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
   VkDeviceMemory m;
   CK(vkAllocateMemory(dev, &ai, NULL, &m));
   CK(vkBindBufferMemory(dev, b, m, 0));
   CK(vkMapMemory(dev, m, 0, VK_WHOLE_SIZE, 0, map));
   return b;
}

/* plan-2: the wait's words in device-local memory (PROBE_WORDS=host: host-visible, as plan-1's) */
static VkBuffer
make_buffer_local(VkDeviceSize size, VkBufferUsageFlags usage)
{
   VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage };
   VkBuffer b;
   CK(vkCreateBuffer(dev, &bi, NULL, &b));
   VkMemoryRequirements mr;
   vkGetBufferMemoryRequirements(dev, b, &mr);
   VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                               .memoryTypeIndex = memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0) };
   VkDeviceMemory m;
   CK(vkAllocateMemory(dev, &ai, NULL, &m));
   CK(vkBindBufferMemory(dev, b, m, 0));
   return b;
}

static VkImage make_image_ms(VkFormat format, VkImageUsageFlags usage, VkSampleCountFlagBits samples, VkImageView *view);
static VkImage
make_image(VkFormat format, VkImageUsageFlags usage, VkImageView *view)
{
   return make_image_ms(format, usage, VK_SAMPLE_COUNT_1_BIT, view);
}
static VkImage
make_image_ms(VkFormat format, VkImageUsageFlags usage, VkSampleCountFlagBits samples, VkImageView *view)
{
   VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format,
                            .extent = { W, H, 1 }, .mipLevels = 1, .arrayLayers = 1,
                            .samples = samples, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
   VkImage img;
   CK(vkCreateImage(dev, &ii, NULL, &img));
   VkMemoryRequirements mr;
   vkGetImageMemoryRequirements(dev, img, &mr);
   VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                               .memoryTypeIndex =
                                  memory_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0) };
   VkDeviceMemory m;
   CK(vkAllocateMemory(dev, &ai, NULL, &m));
   CK(vkBindImageMemory(dev, img, m, 0));
   VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
                                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   CK(vkCreateImageView(dev, &vi, NULL, view));
   return img;
}

static void
barrier(VkCommandBuffer cmd, VkImage img, VkImageLayout from, VkImageLayout to)
{
   VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                              .oldLayout = from, .newLayout = to,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
                              .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                        NULL, 1, &b);
}

static VkPipeline
make_pipeline(VkPipelineLayout layout, VkShaderModule vert, VkShaderModule frag, VkSampleCountFlagBits samples)
{
   VkPipelineShaderStageCreateInfo stages[2] = {
      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert,
        .pName = "main" },
      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag,
        .pName = "main" },
   };
   VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
   VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
   VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                            .viewportCount = 1, .scissorCount = 1 };
   VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL,
                                                 .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1.0f };
   VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = samples };
   VkPipelineColorBlendAttachmentState att = { .colorWriteMask = 0xf };
   VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1, .pAttachments = &att };
   VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
   VkPipelineDynamicStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = 2, .pDynamicStates = dyn };
   VkFormat color = VK_FORMAT_R8G8B8A8_UNORM;
   VkPipelineRenderingCreateInfo ri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1, .pColorAttachmentFormats = &color };
   VkGraphicsPipelineCreateInfo pi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                       .stageCount = 2, .pStages = stages, .pVertexInputState = &vin,
                                       .pInputAssemblyState = &ia, .pViewportState = &vp,
                                       .pRasterizationState = &rs, .pMultisampleState = &ms,
                                       .pColorBlendState = &cb, .pDynamicState = &ds, .layout = layout };
   VkPipeline p;
   CK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &pi, NULL, &p));
   return p;
}

struct run {
   const char *name;
   int lock;      /* 0 probe.frag bare, 1 probe.frag with the interlock, 2 order.frag (plan-2) */
   uint32_t mode; /* probe.frag: 1 the ordered hash, 2 store gl_SampleMaskIn, 8 one pixel per triangle;
                     order.frag: its own bits (order.frag's header) */
   uint32_t n;    /* 0: PROBE_N */
   int rects;     /* plan-2: the primitives are rectangles (two triangles each): RECTS_* */
   int samples;   /* plan-2: a 4x multisampled target (sample shading off: one fragment per pixel) */
};
enum { RECTS_NONE, RECTS_PARTIAL, RECTS_RANDOM, RECTS_WRAP };
/* plan-2: partial coverage of one tile, rectangle by rectangle (pixel coordinates); in 8x8 tiles tile 0 is [0,8)^2:
 *   0 (0,0)   1 (1,0)   2 (0,0)+(1,0)   3 a sliver of tile 0 covering no pixel centre   4 (20,20), another tile only
 *   5 (2,0), the first of its pixel   6 (0,0)   7 all of tile 0   8 (2,0)   9 (9,0): another 8x8 tile, the same 16x16 one
 * so (0,0) sees 0 2 6 7, (1,0) sees 1 2 7, (2,0) sees 5 7 8: two pixels of one tile with different subsets, and a pixel
 * whose first primitive is not the tile's first. */
static const float partial_rects[10][4] = {
   { 0, 0, 1, 1 }, { 1, 0, 2, 1 }, { 0, 0, 2, 1 }, { 3.6f, 0, 3.9f, 8 }, { 20, 20, 21, 21 },
   { 2, 0, 3, 1 }, { 0, 0, 1, 1 }, { 0, 0, 8, 8 }, { 2, 0, 3, 1 }, { 9, 0, 10, 1 },
};
#define WRAP_N 66000u   /* past the 16-bit ticket's 65536, by 464 */
static const struct run runs[] = {
   { "none-sum", 0, 0, 0 },      { "lock-sum", 1, 0, 0 },      { "none-hash", 0, 1, 0 },
   { "lock-hash", 1, 1, 0 },     { "none-disjoint", 0, 8, 0 }, { "lock-disjoint", 1, 8, 0 },
   { "none-tickets", 0, 2, TICKET_N }, { "lock-tickets", 1, 2, TICKET_N },
   /* plan-2 (order.frag, the probe NAK's ticket). rec-*: every fragment recorded (no wait), the tickets analysed by
    * quad (PROBE_TS=2) or tile; order-*: the runs an ordering must pass, with their CPU references, read-modify-writes
    * inside begin/end and no wait (what the card does unordered); w1-*: plan-1's per-pixel wait, only on draws where it
    * can be exact (every primitive over every pixel it draws; w1-msaa on a 4x target, one fragment per pixel). No wait is
    * run on the partial, rectangle and wrap runs: the ticket gives no exact one there (progress notes), and a wait that is not
    * exact spins to its bound on every fragment. */
   { "rec-partial", 2, 2 | 1, 10, RECTS_PARTIAL },        { "rec-rects", 2, 2 | 1, 1000, RECTS_RANDOM },
   { "rec-full", 2, 2 | 1, 64, RECTS_NONE },              { "rec-wrap", 2, 4 | 2 | 1, WRAP_N, RECTS_WRAP },
   { "order-rects", 2, 1, 1000, RECTS_RANDOM },            { "order-partial", 2, 1, 10, RECTS_PARTIAL },
   { "order-wrap", 2, 1, WRAP_N, RECTS_WRAP },             { "order-msaa", 2, 1, 0, RECTS_NONE, 4 },
   { "w1-full", 2, 1 | 32, 0, RECTS_NONE },                { "w1-msaa", 2, 1 | 32, 0, RECTS_NONE, 4 },
};
#define NRUNS (sizeof runs / sizeof runs[0])

/* plan-2: the rectangles of a run, and what every pixel must end with in primitive order */
static uint32_t
fill_rects(int kind, uint32_t n, float *map)
{
   if (kind == RECTS_PARTIAL) {
      memcpy(map, partial_rects, sizeof partial_rects);
      return 10;
   }
   uint32_t seed = getenv("PROBE_SEED") ? (uint32_t)strtoul(getenv("PROBE_SEED"), NULL, 0) : 12345u;
   for (uint32_t i = 0; i < n; i++) {
      if (kind == RECTS_WRAP) {   /* every one all of 8x8 tile 0 */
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
static bool
rect_overlaps_tile(const float *q, uint32_t tx, uint32_t ty, uint32_t ts)
{
   return q[0] < (tx + 1) * ts && q[2] > tx * ts && q[1] < (ty + 1) * ts && q[3] > ty * ts;
}

typedef struct { uint32_t key, pid; } kp;
static int
kp_cmp(const void *a, const void *b)
{
   const kp *x = a, *y = b;
   return x->key != y->key ? (x->key < y->key ? -1 : 1) : (x->pid < y->pid ? -1 : x->pid > y->pid);
}
/* plan-2: what the recorded fragments say about the ticket (order.frag mode bit 1). rec: nrec records of
   (pixel | lane << 16, prim, ticket, warp serial), in arrival order. rects: the run's rectangles (NULL: every primitive
   covers the whole target). ts: the tile coalescer's tile size the control value asked for. */
static void
analyse_records(const char *name, const uint32_t *rec, uint32_t nrec, uint32_t nprim, const float *rects, uint32_t ts,
                bool partial)
{
   const uint32_t tw = W / ts, nt = tw * (H / ts);
   /* per (tile, prim): the ticket (upper 16 bits) and how many distinct ones; per (tile, prim) the warps */
   uint32_t *tk = malloc((size_t)nt * nprim * 4), *tkn = calloc((size_t)nt * nprim, 4), *wa = malloc((size_t)nt * nprim * 4),
            *wan = calloc((size_t)nt * nprim, 4), *frag = calloc((size_t)nt * nprim, 4);
   uint32_t multi_ticket = 0, low_ids = 0, inversions = 0, tiles_inverted = 0;
   uint32_t *maxt = calloc(nt, 4), *low = malloc(nt * 4), *lown = calloc(nt, 4);
   bool *inv = calloc(nt, 1);
   for (uint32_t i = 0; i < nrec; i++) {
      const uint32_t pix = rec[i * 4] & 0xffff, prim = rec[i * 4 + 1], t = rec[i * 4 + 2] >> 16, lo = rec[i * 4 + 2] & 0xffff;
      const uint32_t warp = rec[i * 4 + 3] & 0xfff;
      if (prim >= nprim || pix >= W * H) continue;
      const uint32_t tile = (pix / W / ts) * tw + (pix % W) / ts, k = tile * nprim + prim;
      if (!frag[k]++) { tk[k] = t; tkn[k] = 1; wa[k] = warp; wan[k] = 1; }
      else {
         if (tk[k] != t) { if (tkn[k] == 1) multi_ticket++; tkn[k]++; }
         if (wa[k] != warp && wan[k] == 1) wan[k] = 2, wa[k] = warp;   /* at least two warps */
         else if (wa[k] != warp && wan[k] >= 2) wan[k]++;
      }
      if (!lown[tile]) { low[tile] = lo; lown[tile] = 1; } else if (low[tile] != lo) lown[tile]++;
      if (t + 1 < maxt[tile]) { inversions++; if (!inv[tile]) { inv[tile] = true; tiles_inverted++; } }
      if (t + 1 > maxt[tile]) maxt[tile] = t + 1;
   }
   for (uint32_t tile = 0; tile < nt; tile++) low_ids += lown[tile] == 1;
   /* per (tile, ticket): the hardware primitives (gl_PrimitiveID) in it: one, or several (a batch of primitives that do
      not touch the same pixel) */
   uint32_t batches = 0, batches_multi = 0;
   {
      kp *v = malloc((size_t)(nrec ? nrec : 1) * sizeof *v);
      uint32_t m = 0;
      for (uint32_t i = 0; i < nrec; i++) {
         const uint32_t pix = rec[i * 4] & 0xffff;
         if (pix >= W * H) continue;
         const uint32_t tile = (pix / W / ts) * tw + (pix % W) / ts;
         v[m++] = (kp){ tile << 16 | (rec[i * 4 + 2] >> 16), rec[i * 4 + 3] >> 12 };
      }
      qsort(v, m, sizeof *v, kp_cmp);
      for (uint32_t i = 0; i < m;) {
         uint32_t j = i, distinct = 0;
         while (j < m && v[j].key == v[i].key) { if (j == i || v[j].pid != v[j - 1].pid) distinct++; j++; }
         batches++; batches_multi += distinct > 1; i = j;
      }
      free(v);
   }
   printf("%-14s   (tile, ticket) batches %u, of more than one primitive %u\n", name, batches, batches_multi);
   /* consecutive primitives of a tile: is the step 1 per primitive with fragments there, per primitive overlapping the
      tile (pixel centre or not), or per primitive of the draw? */
   uint32_t pairs = 0, by_frag = 0, by_overlap = 0, by_all = 0, decreasing = 0, one_warp = 0, two_warps = 0, more_warps = 0;
   uint32_t first_min = ~0u, first_max = 0;
   for (uint32_t tile = 0; tile < nt; tile++) {
      int64_t prev = -1;
      uint32_t prev_t = 0, overlap_between = 0;
      for (uint32_t p = 0; p < nprim; p++) {
         const uint32_t k = tile * nprim + p;
         const bool ov = !rects || rect_overlaps_tile(rects + p * 4, tile % tw, tile / tw, ts);
         if (!frag[k]) { if (prev >= 0 && ov) overlap_between++; continue; }
         wan[k] == 1 ? one_warp++ : wan[k] == 2 ? two_warps++ : more_warps++;
         if (prev < 0) { first_min = tk[k] < first_min ? tk[k] : first_min; first_max = tk[k] > first_max ? tk[k] : first_max; }
         else {
            const uint32_t d = (tk[k] - prev_t) & 0xffff;
            pairs++;
            if (d == 0 || d > 0x8000) decreasing++;
            if (d == 1) by_frag++;
            if (d == 1 + overlap_between) by_overlap++;
            if (d == p - (uint32_t)prev) by_all++;
         }
         prev = p; prev_t = tk[k]; overlap_between = 0;
      }
   }
   printf("%-14s   %u fragments recorded, %u-pixel tiles: (tile, primitive) pairs with fragments: one warp %u, two %u, "
          "more %u; with more than one ticket %u\n", name, nrec, ts, one_warp, two_warps, more_warps, multi_ticket);
   printf("%-14s   consecutive primitives of a tile %u: ticket step 1 per primitive with fragments there %u, per primitive "
          "overlapping the tile %u, per primitive of the draw %u, not rising %u\n", name, pairs, by_frag, by_overlap, by_all, decreasing);
   printf("%-14s   tiles whose low 16 bits are one value %u/%u; first ticket of a tile %x..%x; arrivals before a lower "
          "ticket of the same tile %u (in %u tiles)\n", name, low_ids, nt, first_min, first_max, inversions, tiles_inverted);
   if (partial) {
      static const uint32_t px[6][2] = { { 0, 0 }, { 1, 0 }, { 2, 0 }, { 5, 5 }, { 9, 0 }, { 20, 20 } };
      for (unsigned q = 0; q < 6; q++) {
         printf("%-14s   pixel (%u,%u):", name, px[q][0], px[q][1]);
         for (uint32_t p = 0; p < nprim; p++)
            for (uint32_t i = 0; i < nrec; i++)
               if ((rec[i * 4] & 0xffff) == px[q][1] * W + px[q][0] && rec[i * 4 + 1] == p) {
                  printf(" %u:%08x", p, rec[i * 4 + 2]);
                  break;
               }
         printf("\n");
      }
   }
   free(tk); free(tkn); free(wa); free(wan); free(frag); free(maxt); free(low); free(lown); free(inv);
}

int
main(int argc, char **argv)
{
   if (argc < 2) {
      fprintf(stderr, "usage: interlock_probe NVK.dylib [RUN...]\n");
      return 2;
   }
   setvbuf(stdout, NULL, _IOLBF, 0);
   const bool only_pipelines = getenv("PROBE_ONLY_PIPELINES") && atoi(getenv("PROBE_ONLY_PIPELINES"));
   const unsigned repeat = getenv("PROBE_REPEAT") ? (unsigned)atoi(getenv("PROBE_REPEAT")) : 3u;
   uint32_t prims = getenv("PROBE_N") ? (uint32_t)atoi(getenv("PROBE_N")) : 1000u;
   if (prims < 1 || prims > W * H) {
      fprintf(stderr, "interlock_probe: PROBE_N must be 1..%u\n", W * H);
      return 2;
   }

   void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
   if (!lib) {
      fprintf(stderr, "interlock_probe: %s\n", dlerror());
      return 2;
   }
   PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
   if (!gipa) {
      fprintf(stderr, "interlock_probe: %s lacks vk_icdGetInstanceProcAddr\n", argv[1]);
      return 2;
   }
   PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "interlock_probe",
                             .apiVersion = VK_API_VERSION_1_3 };
   VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   CK(create_instance(&ici, NULL, &inst));
#define X(n)                                                                                                     \
   n = (PFN_##n)gipa(inst, #n);                                                                                  \
   if (!n) {                                                                                                     \
      fprintf(stderr, "interlock_probe: no %s\n", #n);                                                           \
      return 2;                                                                                                  \
   }
   INST_FUNCS(X)
#undef X
   uint32_t count = 1;
   vkEnumeratePhysicalDevices(inst, &count, &pdev);
   if (!count) {
      fprintf(stderr, "interlock_probe: NVK sees no card\n");
      return 2;
   }
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pdev, &props);
   vkGetPhysicalDeviceMemoryProperties(pdev, &mem_props);
   uint32_t nq = 16;
   VkQueueFamilyProperties qp[16];
   vkGetPhysicalDeviceQueueFamilyProperties(pdev, &nq, qp);
   uint32_t qf = 0;
   while (qf < nq && !(qp[qf].queueFlags & VK_QUEUE_GRAPHICS_BIT))
      qf++;
   if (qf == nq) {
      fprintf(stderr, "interlock_probe: no graphics queue\n");
      return 2;
   }
   bool has_interlock = false;
   {
      uint32_t ne = 0;
      vkEnumerateDeviceExtensionProperties(pdev, NULL, &ne, NULL);
      VkExtensionProperties *ep = calloc(ne ? ne : 1, sizeof *ep);
      vkEnumerateDeviceExtensionProperties(pdev, NULL, &ne, ep);
      for (uint32_t i = 0; i < ne; i++)
         has_interlock |= !strcmp(ep[i].extensionName, VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME);
      free(ep);
   }
   printf("device %s, queue family %u, VK_EXT_fragment_shader_interlock %s\n", props.deviceName, qf,
          has_interlock ? "offered" : "NOT offered (lock runs are skipped)");
   printf("environment: NVK_PROBE_INTERLOCK=%s NVK_PROBE_INTERLOCK_CTRL=%s NVK_PROBE_TICKET=%s NAK_PROBE_INTERLOCK=%s\n",
          getenv("NVK_PROBE_INTERLOCK") ? getenv("NVK_PROBE_INTERLOCK") : "-",
          getenv("NVK_PROBE_INTERLOCK_CTRL") ? getenv("NVK_PROBE_INTERLOCK_CTRL") : "-",
          getenv("NVK_PROBE_TICKET") ? getenv("NVK_PROBE_TICKET") : "-",
          getenv("NAK_PROBE_INTERLOCK") ? getenv("NAK_PROBE_INTERLOCK") : "-");

   float prio = 1.0f;
   VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qf,
                                  .queueCount = 1, .pQueuePriorities = &prio };
   VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT il = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT, .fragmentShaderPixelInterlock = VK_TRUE
   };
   VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .pNext = has_interlock ? &il : NULL, .dynamicRendering = VK_TRUE };
   VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f13,
                                    .features = { .fragmentStoresAndAtomics = VK_TRUE } };
   const char *ext[] = { VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME };
   VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f2, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qi, .enabledExtensionCount = has_interlock ? 1u : 0u,
                              .ppEnabledExtensionNames = ext };
   CK(vkCreateDevice(pdev, &dci, NULL, &dev));
#define X(n)                                                                                                     \
   n = (PFN_##n)vkGetDeviceProcAddr(dev, #n);                                                                    \
   if (!n) {                                                                                                     \
      fprintf(stderr, "interlock_probe: no %s\n", #n);                                                           \
      return 2;                                                                                                  \
   }
   DEV_FUNCS(X)
#undef X
   vkGetDeviceQueue(dev, qf, 0, &queue);

   /* objects */
   VkImageView color_view, counter_view;
   VkImage color = make_image(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &color_view);
   VkImageView color_ms_view;
   VkImage color_ms = make_image_ms(VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_SAMPLE_COUNT_4_BIT,
                                    &color_ms_view);
   /* plan-2: the rectangles, the fragment records (header nrec, warps, giveups, cap; then uvec4 each) and the waits'
      words (device-local unless PROBE_WORDS=host) */
   float *rect_map;
   VkBuffer rect_buf = make_buffer((VkDeviceSize)WRAP_N * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, (void **)&rect_map);
   uint32_t *rec_map;
   const uint32_t rec_cap = 1u << 20;
   VkBuffer rec_buf = make_buffer(16 + (VkDeviceSize)rec_cap * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, (void **)&rec_map);
   const VkDeviceSize word_bytes = (VkDeviceSize)64 * 65536 * 4 * 2;   /* per pixel or per tile x ticket, two kinds */
   const bool words_host = getenv("PROBE_WORDS") && !strcmp(getenv("PROBE_WORDS"), "host");
   void *word_map = NULL;
   VkBuffer word_buf = words_host ? make_buffer(word_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &word_map)
                                  : make_buffer_local(word_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
   printf("wait words: %s memory\n", words_host ? "host-visible" : "device-local");
   VkImage counter = make_image(VK_FORMAT_R32_UINT,
                                VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                &counter_view);
   uint32_t *tickets, *readback;
   const VkDeviceSize ticket_bytes = (VkDeviceSize)W * H * TICKET_N * 4;
   VkBuffer ticket_buf = make_buffer(ticket_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, (void **)&tickets);
   VkBuffer read_buf = make_buffer((VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, (void **)&readback);

   VkDescriptorSetLayoutBinding lb[5] = {
      { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
      { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
      { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL },
      { 3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
      { 4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
   };
   VkDescriptorSetLayoutCreateInfo li = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 5,
                                          .pBindings = lb };
   VkDescriptorSetLayout set_layout;
   CK(vkCreateDescriptorSetLayout(dev, &li, NULL, &set_layout));
   VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16 };
   VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                      .pSetLayouts = &set_layout, .pushConstantRangeCount = 1,
                                      .pPushConstantRanges = &pcr };
   VkPipelineLayout layout;
   CK(vkCreatePipelineLayout(dev, &pli, NULL, &layout));
   VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4 } };
   VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                      .poolSizeCount = 2, .pPoolSizes = ps };
   VkDescriptorPool pool;
   CK(vkCreateDescriptorPool(dev, &dpi, NULL, &pool));
   VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pool,
                                       .descriptorSetCount = 1, .pSetLayouts = &set_layout };
   VkDescriptorSet set;
   CK(vkAllocateDescriptorSets(dev, &dai, &set));
   VkDescriptorImageInfo dii = { VK_NULL_HANDLE, counter_view, VK_IMAGE_LAYOUT_GENERAL };
   VkDescriptorBufferInfo dbi[4] = { { ticket_buf, 0, VK_WHOLE_SIZE }, { rect_buf, 0, VK_WHOLE_SIZE },
                                     { rec_buf, 0, VK_WHOLE_SIZE }, { word_buf, 0, VK_WHOLE_SIZE } };
   VkWriteDescriptorSet wr[5] = {
      { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &dii },
   };
   for (unsigned k = 0; k < 4; k++)
      wr[k + 1] = (VkWriteDescriptorSet){ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = k + 1,
                                          .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                          .pBufferInfo = &dbi[k] };
   vkUpdateDescriptorSets(dev, 5, wr, 0, NULL);

   VkShaderModule vert, frag[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
   VkShaderModuleCreateInfo smi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof probe_vert_spv,
                                    .pCode = probe_vert_spv };
   CK(vkCreateShaderModule(dev, &smi, NULL, &vert));
   smi.codeSize = sizeof probe_frag_none_spv;
   smi.pCode = probe_frag_none_spv;
   CK(vkCreateShaderModule(dev, &smi, NULL, &frag[0]));
   VkPipeline pipe[3] = { make_pipeline(layout, vert, frag[0], VK_SAMPLE_COUNT_1_BIT), VK_NULL_HANDLE, VK_NULL_HANDLE };
   VkPipeline pipe_order_ms = VK_NULL_HANDLE;
   if (has_interlock) {
      smi.codeSize = sizeof probe_frag_lock_spv;
      smi.pCode = probe_frag_lock_spv;
      CK(vkCreateShaderModule(dev, &smi, NULL, &frag[1]));
      pipe[1] = make_pipeline(layout, vert, frag[1], VK_SAMPLE_COUNT_1_BIT);
      VkShaderModule fo;
      smi.codeSize = sizeof probe_frag_order_spv;
      smi.pCode = probe_frag_order_spv;
      CK(vkCreateShaderModule(dev, &smi, NULL, &fo));
      pipe[2] = make_pipeline(layout, vert, fo, VK_SAMPLE_COUNT_1_BIT);
      pipe_order_ms = make_pipeline(layout, vert, fo, VK_SAMPLE_COUNT_4_BIT);
   }
   printf("pipelines made: none%s\n", has_interlock ? ", lock, order (1 and 4 samples)" : "");
   if (only_pipelines)
      return 0;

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

   bool first = true, first_ms = true;
   uint32_t *expect_px = malloc((size_t)W * H * 4);
   const char *ctrl_env = getenv("NVK_PROBE_INTERLOCK_CTRL");
   /* the analysis's tile: the coalescer's (8x8 or 16x16 as the control value says) unless PROBE_TS names another
      (2: the quad, which the tickets turned out to count in) */
   const uint32_t tile_size = getenv("PROBE_TS") ? (uint32_t)atoi(getenv("PROBE_TS"))
                              : ctrl_env && (strtoul(ctrl_env, NULL, 0) & 4) ? 8u : 16u;
   for (unsigned r = 0; r < NRUNS; r++) {
      const struct run *t = &runs[r];
      if (argc > 2) {
         bool named = false;
         for (int a = 2; a < argc; a++)
            named |= !strcmp(argv[a], t->name);
         if (!named)
            continue;
      }
      if (t->lock && !has_interlock) {
         printf("%-14s SKIPPED  no VK_EXT_fragment_shader_interlock\n", t->name);
         continue;
      }
      const uint32_t n = t->n ? t->n : prims;
      const bool order = t->lock == 2;
      const bool disjoint = !order && (t->mode & 8) != 0, hash = (t->mode & 1) != 0, dump = !order && (t->mode & 2) != 0;
      uint32_t want = 0;
      for (uint32_t i = 0; i < n; i++)
         want = hash ? want * 31u + i + 1u : want + 1u;
      /* plan-2: what each pixel must hold (rectangles: the ones covering it, in order) */
      for (uint32_t i = 0; i < W * H; i++)
         expect_px[i] = disjoint ? (i < n ? 1u : 0u) : want;
      if (t->rects) {
         fill_rects(t->rects, n, rect_map);
         for (uint32_t i = 0; i < W * H; i++) {
            uint32_t v = 0;
            for (uint32_t q = 0; q < n; q++)
               if (rect_covers(rect_map + q * 4, i % W, i / W))
                  v = hash ? v * 31u + q + 1u : v + 1u;
            expect_px[i] = v;
         }
      }
      const uint32_t order_mode = t->mode | (t->rects ? 16u : 0u);

      for (unsigned rep = 0; rep < (repeat ? repeat : 1u); rep++) {
         memset(tickets, 0xee, (size_t)ticket_bytes);
         memset(readback, 0xee, (size_t)W * H * 4);
         CK(vkResetCommandBuffer(cmd, 0));
         VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                         .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
         CK(vkBeginCommandBuffer(cmd, &bi));
         barrier(cmd, counter, first ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
         barrier(cmd, color, first ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                 VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
         first = false;
         if (t->samples) {
            barrier(cmd, color_ms, first_ms ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            first_ms = false;
         }
         if (order) {   /* the waits' words unset, the records empty */
            vkCmdFillBuffer(cmd, word_buf, 0, VK_WHOLE_SIZE, 0xffffffffu);
            VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT };
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0,
                                 NULL, 0, NULL);
            rec_map[0] = rec_map[1] = rec_map[2] = 0;
            rec_map[3] = rec_cap;
         }
         VkClearColorValue zero;
         memset(&zero, 0, sizeof zero);
         VkImageSubresourceRange whole = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
         vkCmdClearColorImage(cmd, counter, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &whole);
         barrier(cmd, counter, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
         VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                          .imageView = t->samples ? color_ms_view : color_view,
                                          .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                          .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
         VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { W, H } },
                                .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca };
         vkCmdBeginRendering(cmd, &ri);
         vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, t->samples ? pipe_order_ms : pipe[t->lock]);
         vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, NULL);
         const uint32_t pc[4] = { order ? order_mode : t->mode, n, W, H };
         vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, pc);
         VkViewport vp = { 0, 0, (float)W, (float)H, 0, 1 };
         VkRect2D sc = { { 0, 0 }, { W, H } };
         vkCmdSetViewport(cmd, 0, 1, &vp);
         vkCmdSetScissor(cmd, 0, 1, &sc);
         vkCmdDraw(cmd, (t->rects ? 6 : 3) * n, 1, 0, 0);
         vkCmdEndRendering(cmd);
         barrier(cmd, counter, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
         VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                      .imageExtent = { W, H, 1 } };
         vkCmdCopyImageToBuffer(cmd, counter, VK_IMAGE_LAYOUT_GENERAL, read_buf, 1, &region);
         CK(vkEndCommandBuffer(cmd));

         int64_t before[NCOUNTERS], after[NCOUNTERS];
         read_counters(before);
         CK(vkResetFences(dev, 1, &fence));
         VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd };
         struct timespec t0, t1;
         clock_gettime(CLOCK_MONOTONIC, &t0);
         CK(vkQueueSubmit(queue, 1, &si, fence));
         VkResult vr = vkWaitForFences(dev, 1, &fence, VK_TRUE, 2000000000ull);
         clock_gettime(CLOCK_MONOTONIC, &t1);
         read_counters(after);
         bool rose = false;
         for (unsigned i = 0; i < NCOUNTERS; i++)
            rose |= after[i] != before[i];
         if (vr != VK_SUCCESS || rose) {
            printf("%-14s STOP     %s; no more GPU work\n", t->name,
                   vr == VK_TIMEOUT ? "the fence did not signal in 2 s" :
                   vr != VK_SUCCESS ? "the fence wait failed" : "a fault counter rose");
            print_counters("before", before);
            print_counters("after", after);
            fflush(stdout);
            _exit(3);
         }
         const double ms = (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;

         uint32_t exact = 0, lo = ~0u, hi = 0, first_bad = ~0u;
         for (uint32_t i = 0; i < W * H; i++) {
            const uint32_t expect = expect_px[i];
            const uint32_t got = readback[i];
            if (got == expect)
               exact++;
            else if (first_bad == ~0u)
               first_bad = i;
            if (!disjoint || i < n) {
               lo = got < lo ? got : lo;
               hi = got > hi ? got : hi;
            }
         }
         printf("%-14s rep %u  n %u  exact %u/%u  min %u max %u want %u  %.2f ms", t->name, rep, n, exact, W * H, lo,
                hi, disjoint ? 1u : want, ms);
         if (first_bad != ~0u)
            printf("  first wrong (%u,%u) = %u want %u", first_bad % W, first_bad / W, readback[first_bad], expect_px[first_bad]);
         if (order)
            printf("  gave up spinning %u", rec_map[2]);
         printf("\n");
         if (order && (t->mode & 2) && t->rects == RECTS_WRAP && rep == 0) {
            /* the 16-bit wrap: pixel (0,0)'s recorded fragments by primitive; consecutive recorded ones must differ by
               the primitives between them, modulo 65536 */
            const uint32_t nr = rec_map[0] < rec_cap ? rec_map[0] : rec_cap, *rc = rec_map + 4;
            uint32_t *tk = malloc((size_t)n * 4); uint8_t *seen = calloc(n, 1);
            for (uint32_t i = 0; i < nr; i++)
               if ((rc[i * 4] & 0xffff) == 0 && rc[i * 4 + 1] < n) { tk[rc[i * 4 + 1]] = rc[i * 4 + 2] >> 16; seen[rc[i * 4 + 1]] = 1; }
            uint32_t ok = 0, bad = 0, prev = ~0u, nseen = 0, wraps = 0;
            for (uint32_t p = 0; p < n; p++) {
               if (!seen[p]) continue;
               nseen++;
               if (prev != ~0u) { ((tk[p] - tk[prev]) & 0xffff) == ((p - prev) & 0xffff) ? ok++ : bad++; wraps += tk[p] < tk[prev]; }
               prev = p;
            }
            printf("%-14s   pixel (0,0): %u of %u primitives recorded; consecutive recorded ones %u right modulo 65536, "
                   "%u not; the 16-bit value went round %u time(s)\n", t->name, nseen, n, ok, bad, wraps);
            free(tk); free(seen);
         } else if (order && (t->mode & 2) && (rep == 0 || getenv("PROBE_ANALYSE_ALL")))
            analyse_records(t->name, rec_map + 4, rec_map[0] < rec_cap ? rec_map[0] : rec_cap, n,
                            t->rects ? rect_map : NULL, tile_size, t->rects == RECTS_PARTIAL);

         if (dump && rep == 0) {
            /* what every fragment saw in gl_SampleMaskIn[0]: four pixels in full, then whether it depends on the
             * pixel and on the primitive */
            static const uint32_t px[4][2] = { { 0, 0 }, { 1, 0 }, { 17, 9 }, { W - 1, H - 1 } };
            for (unsigned k = 0; k < 4; k++) {
               printf("%-14s   pixel (%u,%u):", t->name, px[k][0], px[k][1]);
               for (uint32_t p = 0; p < n; p++)
                  printf(" %x", tickets[(px[k][1] * W + px[k][0]) * n + p]);
               printf("\n");
            }
            uint32_t same_as_first_pixel = 0, rising = 0, unwritten = 0, vmin = ~0u, vmax = 0;
            for (uint32_t i = 0; i < W * H; i++) {
               bool same = true, up = true;
               for (uint32_t p = 0; p < n; p++) {
                  const uint32_t v = tickets[i * n + p];
                  same &= v == tickets[p];
                  up &= p == 0 || v > tickets[i * n + p - 1];
                  unwritten += v == 0xeeeeeeeeu;
                  vmin = v < vmin ? v : vmin;
                  vmax = v > vmax ? v : vmax;
               }
               same_as_first_pixel += same;
               rising += up;
            }
            printf("%-14s   values %x..%x; pixels whose row equals pixel (0,0)'s %u/%u; pixels whose values rise with "
                   "the primitive %u/%u; cells never written %u\n",
                   t->name, vmin, vmax, same_as_first_pixel, W * H, rising, W * H, unwritten);
         }
      }
   }
   printf("done\n");
   return 0;
}
