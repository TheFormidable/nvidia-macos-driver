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
 * "lock" runs use the module with beginInvocationInterlockARB/endInvocationInterlockARB (pixel_interlock_ordered) and
 * need VK_EXT_fragment_shader_interlock; where the device does not offer it they are skipped. No run is a pass or a
 * fail of the driver: the program prints what the card did, for a person to read. The numbers a driver that orders by
 * pixel must give: "exact W*H/W*H" on lock-sum and lock-hash, in every repetition.
 *
 * NVK is the library named on the command line, opened directly (vk_icdGetInstanceProcAddr), never through the Vulkan
 * loader. Before and after every submission it reads NVRM's fault counters (macOS); if one rises, or a fence does not
 * signal in 2 s, it says so, stops all GPU work and exits 3. Exit 2 if it could not start, 0 otherwise.
 *
 * Environment: PROBE_REPEAT=n (default 3) repetitions of each run; PROBE_N=n triangles (default 1000);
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
   X(vkCreateFence) X(vkWaitForFences) X(vkResetFences)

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

static VkImage
make_image(VkFormat format, VkImageUsageFlags usage, VkImageView *view)
{
   VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format,
                            .extent = { W, H, 1 }, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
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
make_pipeline(VkPipelineLayout layout, VkShaderModule vert, VkShaderModule frag)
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
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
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
   int lock;
   uint32_t mode; /* probe.frag: 1 the ordered hash, 2 store gl_SampleMaskIn, 8 one pixel per triangle */
   uint32_t n;    /* 0: PROBE_N */
};
static const struct run runs[] = {
   { "none-sum", 0, 0, 0 },      { "lock-sum", 1, 0, 0 },      { "none-hash", 0, 1, 0 },
   { "lock-hash", 1, 1, 0 },     { "none-disjoint", 0, 8, 0 }, { "lock-disjoint", 1, 8, 0 },
   { "none-tickets", 0, 2, TICKET_N }, { "lock-tickets", 1, 2, TICKET_N },
};
#define NRUNS (sizeof runs / sizeof runs[0])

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
   VkImage counter = make_image(VK_FORMAT_R32_UINT,
                                VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                &counter_view);
   uint32_t *tickets, *readback;
   const VkDeviceSize ticket_bytes = (VkDeviceSize)W * H * TICKET_N * 4;
   VkBuffer ticket_buf = make_buffer(ticket_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, (void **)&tickets);
   VkBuffer read_buf = make_buffer((VkDeviceSize)W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, (void **)&readback);

   VkDescriptorSetLayoutBinding lb[2] = {
      { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
      { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
   };
   VkDescriptorSetLayoutCreateInfo li = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2,
                                          .pBindings = lb };
   VkDescriptorSetLayout set_layout;
   CK(vkCreateDescriptorSetLayout(dev, &li, NULL, &set_layout));
   VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16 };
   VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                      .pSetLayouts = &set_layout, .pushConstantRangeCount = 1,
                                      .pPushConstantRanges = &pcr };
   VkPipelineLayout layout;
   CK(vkCreatePipelineLayout(dev, &pli, NULL, &layout));
   VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 } };
   VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                      .poolSizeCount = 2, .pPoolSizes = ps };
   VkDescriptorPool pool;
   CK(vkCreateDescriptorPool(dev, &dpi, NULL, &pool));
   VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pool,
                                       .descriptorSetCount = 1, .pSetLayouts = &set_layout };
   VkDescriptorSet set;
   CK(vkAllocateDescriptorSets(dev, &dai, &set));
   VkDescriptorImageInfo dii = { VK_NULL_HANDLE, counter_view, VK_IMAGE_LAYOUT_GENERAL };
   VkDescriptorBufferInfo dbi = { ticket_buf, 0, VK_WHOLE_SIZE };
   VkWriteDescriptorSet wr[2] = {
      { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &dii },
      { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi },
   };
   vkUpdateDescriptorSets(dev, 2, wr, 0, NULL);

   VkShaderModule vert, frag[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
   VkShaderModuleCreateInfo smi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof probe_vert_spv,
                                    .pCode = probe_vert_spv };
   CK(vkCreateShaderModule(dev, &smi, NULL, &vert));
   smi.codeSize = sizeof probe_frag_none_spv;
   smi.pCode = probe_frag_none_spv;
   CK(vkCreateShaderModule(dev, &smi, NULL, &frag[0]));
   VkPipeline pipe[2] = { make_pipeline(layout, vert, frag[0]), VK_NULL_HANDLE };
   if (has_interlock) {
      smi.codeSize = sizeof probe_frag_lock_spv;
      smi.pCode = probe_frag_lock_spv;
      CK(vkCreateShaderModule(dev, &smi, NULL, &frag[1]));
      pipe[1] = make_pipeline(layout, vert, frag[1]);
   }
   printf("pipelines made: none%s\n", has_interlock ? ", lock" : "");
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

   bool first = true;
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
      const bool disjoint = (t->mode & 8) != 0, hash = (t->mode & 1) != 0, dump = (t->mode & 2) != 0;
      uint32_t want = 0;
      for (uint32_t i = 0; i < n; i++)
         want = hash ? want * 31u + i + 1u : want + 1u;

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
         VkClearColorValue zero;
         memset(&zero, 0, sizeof zero);
         VkImageSubresourceRange whole = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
         vkCmdClearColorImage(cmd, counter, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &whole);
         barrier(cmd, counter, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
         VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = color_view,
                                          .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                          .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
         VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { W, H } },
                                .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca };
         vkCmdBeginRendering(cmd, &ri);
         vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe[t->lock]);
         vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, NULL);
         const uint32_t pc[4] = { t->mode, n, W, H };
         vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, pc);
         VkViewport vp = { 0, 0, (float)W, (float)H, 0, 1 };
         VkRect2D sc = { { 0, 0 }, { W, H } };
         vkCmdSetViewport(cmd, 0, 1, &vp);
         vkCmdSetScissor(cmd, 0, 1, &sc);
         vkCmdDraw(cmd, 3 * n, 1, 0, 0);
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
            const uint32_t expect = disjoint ? (i < n ? 1u : 0u) : want;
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
            printf("  first wrong (%u,%u) = %u", first_bad % W, first_bad / W, readback[first_bad]);
         printf("\n");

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
