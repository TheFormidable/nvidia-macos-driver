/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * nocheck NVK.dylib LLVM.dylib TRANSLATOR.dylib|- LIST OUTDIR (round 26): the validation without an oracle, its part
 * that needs the device. For each function of LIST (one per line: "path<TAB>entry", or "path<TAB>entry<TAB>index=hex,..."
 * with function-constant values; path the AIR as text, .ll, as the plugin's AIR cache keeps it, or as bitcode, .air,
 * which `xcrun metal -c` writes):
 *
 *   1. whether the translator judges it (TRANSLATOR.dylib's nvmtl_translate makes a module of it: "oracle"), and its
 *      reflection (nvmtl_reflect), which the frontend's is compared with where there is one;
 *   2. the frontend, asked as the plugin asks for a pipeline's stage (NVMTLAirNir.m nvmtl_air_nir_flags) with the mode
 *      NOCHECK_MODE gives: "no-oracle" (the default: NVMTL_AIR_NIR_NO_ORACLE, the experimental mode), "validate"
 *      (NVMTL_AIR_NIR_VALIDATE: the production rules, checked; the calibration on functions with an oracle) or
 *      "production" (neither); its reflection is asked as newFunctionWithName: asks it, in the same mode;
 *   3. its NIR compiled by NVK into a pipeline (NAK, for this device's SM): a compute pipeline for a kernel with the
 *      plugin's layout, a render pipeline for a vertex or fragment function with a stage of our own for the other
 *      (a SPIR-V vertex stage writing every Location the fragment reads, or an empty fragment stage), created with
 *      VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR: the NIR NVK hands NAK and NAK's assembly
 *      (VK_KHR_pipeline_executable_properties, the tree's way to read the machine code) are written out, with the
 *      executable's statistics. Nothing is dispatched or drawn.
 *
 * OUTDIR/<k>.json holds what each step gave (the frontend's report, result.no_oracle, its masks and reflection, the
 * translator's verdict and reflection, the pipeline's result and statistics); <k>.nak.txt and <k>.nvknir.txt the
 * internal representations; <k>.ll the text of an .air input. One line per function on stdout:
 * "NOC<TAB>k<TAB>file<TAB>function<TAB>stage<TAB>frontend status<TAB>pipeline VkResult or -<TAB>oracle". no_oracle.py
 * reads OUTDIR and makes the checks of the reflection, the bindings and the machine code.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "nvmtl_air_nir_abi.h"

#define STYPE_NIR ((VkStructureType)1000290001)   /* VkPipelineShaderStageNirCreateInfoMESA */
typedef struct {
   VkStructureType sType;
   const void *pNext;
   void *nir;
} NirInfo;

typedef struct o_ctx *Ctx;
typedef struct o_mod *Mod;
typedef struct o_val *Val;
typedef struct o_buf *Buf;
static Ctx (*ContextCreate)(void);
static void (*ContextDispose)(Ctx);
static Buf (*BufferCopy)(const char *, size_t, const char *);
static int (*ParseBitcode)(Ctx, Buf, Mod *);
static char *(*PrintModule)(Mod);
static void (*DisposeMessage)(char *);
static void (*DisposeModule)(Mod);
static void (*DisposeBuffer)(Buf);

typedef int (*xlate_fn)(const char *, const char *, uint8_t **, size_t *, char *, size_t);
typedef int (*xlate_fc_fn)(const char *, const char *, const uint32_t *, const uint32_t *, const uint8_t *const *, size_t,
                           uint8_t **, size_t *, char *, size_t);
typedef void (*xfree_fn)(uint8_t *, size_t);
typedef int (*lower_fn)(const uint8_t *, size_t, uint8_t **, size_t *, char *, size_t);
static lower_fn xlower;
static xlate_fn xrefl, xtrans;
static xlate_fc_fn xrefl_fc, xtrans_fc;
static xfree_fn xfree;

static nvmtl_air_to_nir_v1_fn to_nir;
static nvmtl_air_nir_free_v1_fn free_nir;
static VkDevice dev;
static PFN_vkCreateDescriptorSetLayout cdsl;
static PFN_vkDestroyDescriptorSetLayout ddsl;
static PFN_vkCreatePipelineLayout cpl;
static PFN_vkDestroyPipelineLayout dpl;
static PFN_vkCreateComputePipelines ccp;
static PFN_vkCreateGraphicsPipelines cgp;
static PFN_vkDestroyPipeline dp;
static PFN_vkCreateShaderModule csm;
static PFN_vkDestroyShaderModule dsm;
static PFN_vkGetPipelineExecutablePropertiesKHR gpep;
static PFN_vkGetPipelineExecutableInternalRepresentationsKHR gpeir;
static PFN_vkGetPipelineExecutableStatisticsKHR gpes;

static void *
slurp(const char *p, size_t *n)
{
   FILE *f = fopen(p, "rb");
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   long len = ftell(f);
   fseek(f, 0, SEEK_SET);
   char *b = len > 0 ? malloc((size_t)len + 1) : NULL;
   if (b && fread(b, 1, (size_t)len, f) != (size_t)len) {
      free(b);
      b = NULL;
   }
   fclose(f);
   if (b)
      b[len] = 0;
   *n = b ? (size_t)len : 0;
   return b;
}

/* s as a JSON string */
static void
jstr(FILE *f, const char *s, size_t n)
{
   fputc('"', f);
   for (size_t i = 0; s && i < n; i++) {
      const unsigned char c = (unsigned char)s[i];
      if (c == '"' || c == '\\')
         fprintf(f, "\\%c", c);
      else if (c < 0x20)
         fprintf(f, "\\u%04x", c);
      else
         fputc(c, f);
   }
   fputc('"', f);
}

static void
clean(char *s)
{
   for (; s && *s; s++)
      if (*s == '\t' || *s == '\n' || *s == '\r')
         *s = ' ';
}

/* whether entry is one of the text's kernels (!air.kernel's nodes, each !{ptr @entry, ...} or the typed-pointer form) */
static bool
is_kernel(const char *ll, const char *entry)
{
   const char *k = ll ? strstr(ll, "\n!air.kernel = !{") : NULL;
   if (!k)
      return false;
   const char *end = strchr(k + 1, '\n');
   for (const char *p = k; p && end && p < end && (p = strchr(p, '!')) && p < end; p++) {
      char want[64];
      const int id = atoi(p + 1);
      if (p[1] < '0' || p[1] > '9')
         continue;
      snprintf(want, sizeof want, "\n!%d = !{", id);
      const char *node = strstr(ll, want);
      if (!node)
         continue;
      const char *at = strchr(node + 1, '@'), *nl = strchr(node + 1, '\n');
      const size_t n = strlen(entry);
      if (at && nl && at < nl && !strncmp(at + 1, entry, n) && (at[1 + n] == ',' || at[1 + n] == ' '))
         return true;
   }
   return false;
}

/* ---- our own stages for the other half of a render pipeline (SPIR-V 1.0 words) ---- */

static uint32_t spv[256];
static unsigned nspv;
static void
op(unsigned opcode, unsigned n, const uint32_t *w)
{
   spv[nspv++] = (n + 1) << 16 | opcode;
   for (unsigned i = 0; i < n; i++)
      spv[nspv++] = w[i];
}
#define OP(code, ...) do { const uint32_t w_[] = { __VA_ARGS__ }; op(code, sizeof w_ / 4, w_); } while (0)

/* a vertex stage writing Position and a float4 0 at every Location of mask; or (fragment) an empty fragment stage */
static unsigned
our_stage(bool vertex, uint32_t mask)
{
   nspv = 0;
   uint32_t outs[32];
   unsigned no = 0;
   for (unsigned l = 0; vertex && l < 32; l++)
      if (mask >> l & 1)
         outs[no++] = 10 + l;
   const uint32_t bound = 10 + 32;
   spv[nspv++] = 0x07230203;
   spv[nspv++] = 0x00010000;
   spv[nspv++] = 0;
   spv[nspv++] = bound;
   spv[nspv++] = 0;
   OP(17, 1);                                   /* OpCapability Shader */
   OP(14, 0, 1);                                /* OpMemoryModel Logical GLSL450 */
   {
      uint32_t w[3 + 2 + 33];
      unsigned n = 0;
      w[n++] = vertex ? 0 : 4;                  /* Vertex, Fragment */
      w[n++] = 6;
      w[n++] = 0x6e69616d;                      /* "main" */
      w[n++] = 0;
      if (vertex) {
         w[n++] = 8;
         for (unsigned i = 0; i < no; i++)
            w[n++] = outs[i];
      }
      op(15, n, w);                             /* OpEntryPoint */
   }
   if (!vertex)
      OP(16, 6, 7);                             /* OpExecutionMode OriginUpperLeft */
   if (vertex) {
      OP(71, 8, 11, 0);                         /* OpDecorate BuiltIn Position */
      for (unsigned i = 0; i < no; i++)
         OP(71, outs[i], 30, outs[i] - 10);     /* OpDecorate Location */
   }
   OP(19, 1);                                   /* OpTypeVoid */
   OP(33, 2, 1);                                /* OpTypeFunction */
   if (vertex) {
      OP(22, 3, 32);                            /* OpTypeFloat 32 */
      OP(23, 4, 3, 4);                          /* OpTypeVector */
      OP(32, 5, 3, 4);                          /* OpTypePointer Output */
      OP(59, 5, 8, 3);                          /* OpVariable Output: Position */
      for (unsigned i = 0; i < no; i++)
         OP(59, 5, outs[i], 3);
      OP(46, 4, 9);                             /* OpConstantNull */
   }
   OP(54, 1, 6, 0, 2);                          /* OpFunction */
   OP(248, 7);                                  /* OpLabel */
   if (vertex) {
      OP(62, 8, 9);                             /* OpStore */
      for (unsigned i = 0; i < no; i++)
         OP(62, outs[i], 9);
   }
   op(253, 0, NULL);                            /* OpReturn */
   op(56, 0, NULL);                             /* OpFunctionEnd */
   return nspv;
}

/* ---- the plugin's layout for what the stage reads (the ABI's bands) ---- */

static VkDescriptorSetLayout
set_for(const struct nvmtl_air_nir_result *res, VkShaderStageFlags st, bool ssbo_table)
{
   static VkDescriptorSetLayoutBinding b[400];
   unsigned n = 0;
   if (res) {
      b[n++] = (VkDescriptorSetLayoutBinding){ NVMTL_AIR_NIR_TABLE_BINDING, ssbo_table ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC :
                                               VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, st, NULL };
      for (unsigned i = 0; i < 128; i++) {
         if ((res->texture_mask[i / 32] >> (i % 32)) & 1)
            b[n++] = (VkDescriptorSetLayoutBinding){ 32 + i, ((res->texbuf_mask[i / 32] >> (i % 32)) & 1) ?
                                                     VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                                     1, st, NULL };
         if ((res->storage_mask[i / 32] >> (i % 32)) & 1)
            b[n++] = (VkDescriptorSetLayoutBinding){ 480 + i, ((res->stexbuf_mask[i / 32] >> (i % 32)) & 1) ?
                                                     VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                                     1, st, NULL };
      }
      for (unsigned i = 0; i < 32; i++) {
         if ((res->sampler_mask >> i) & 1)
            b[n++] = (VkDescriptorSetLayoutBinding){ 160 + i, VK_DESCRIPTOR_TYPE_SAMPLER, 1, st, NULL };
         if ((res->descriptor_mask >> i) & 1)
            b[n++] = (VkDescriptorSetLayoutBinding){ i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, st, NULL };
      }
   }
   VkDescriptorSetLayoutCreateInfo dl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = n, .pBindings = b };
   VkDescriptorSetLayout sl = VK_NULL_HANDLE;
   cdsl(dev, &dl, NULL, &sl);
   return sl;
}

static VkDescriptorSetLayout
heap_set(VkShaderStageFlags st)
{
   const VkDescriptorType ty[5] = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                    VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER };
   VkDescriptorSetLayoutBinding b[5];
   for (unsigned i = 0; i < 5; i++)
      b[i] = (VkDescriptorSetLayoutBinding){ i, ty[i], i == 1 ? NVMTL_AIR_NIR_SAMPLER_SLOTS : 4096, st, NULL };
   VkDescriptorSetLayoutCreateInfo dl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 5, .pBindings = b };
   VkDescriptorSetLayout sl = VK_NULL_HANDLE;
   cdsl(dev, &dl, NULL, &sl);
   return sl;
}

static VkDescriptorSetLayout
fetch_set(uint32_t inputs, VkShaderStageFlags st)
{
   VkDescriptorSetLayoutBinding b[8];
   unsigned n = 0;
   for (unsigned i = 0; i < 8; i++)
      if (inputs >> i & 1)
         b[n++] = (VkDescriptorSetLayoutBinding){ NVMTL_AIR_NIR_FETCH_BINDING + i, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1, st, NULL };
   VkDescriptorSetLayoutCreateInfo dl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = n, .pBindings = b };
   VkDescriptorSetLayout sl = VK_NULL_HANDLE;
   cdsl(dev, &dl, NULL, &sl);
   return sl;
}

/* the executables' statistics and internal representations, into the record and OUTDIR/<k>.nak.txt, .nvknir.txt */
static void
capture(FILE *j, VkPipeline p, const char *out, unsigned k)
{
   VkPipelineInfoKHR pi = { VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, NULL, p };
   uint32_t ne = 0;
   if (!gpep || gpep(dev, &pi, &ne, NULL) != VK_SUCCESS || !ne) {
      fprintf(j, ",\"executables\":[]");
      return;
   }
   VkPipelineExecutablePropertiesKHR *props = calloc(ne, sizeof *props);
   for (uint32_t i = 0; i < ne; i++)
      props[i].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR;
   gpep(dev, &pi, &ne, props);
   fprintf(j, ",\"executables\":[");
   for (uint32_t e = 0; e < ne; e++) {
      fprintf(j, "%s{\"name\":", e ? "," : "");
      jstr(j, props[e].name, strlen(props[e].name));
      fprintf(j, ",\"stages\":%u,\"statistics\":{", props[e].stages);
      VkPipelineExecutableInfoKHR ei = { VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, NULL, p, e };
      uint32_t ns = 0;
      if (gpes && gpes(dev, &ei, &ns, NULL) == VK_SUCCESS && ns) {
         VkPipelineExecutableStatisticKHR *st = calloc(ns, sizeof *st);
         for (uint32_t i = 0; i < ns; i++)
            st[i].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR;
         gpes(dev, &ei, &ns, st);
         for (uint32_t i = 0; i < ns; i++) {
            fprintf(j, "%s", i ? "," : "");
            jstr(j, st[i].name, strlen(st[i].name));
            if (st[i].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR)
               fprintf(j, ":%llu", (unsigned long long)st[i].value.u64);
            else if (st[i].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR)
               fprintf(j, ":%lld", (long long)st[i].value.i64);
            else if (st[i].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR)
               fprintf(j, ":%g", st[i].value.f64);
            else
               fprintf(j, ":%s", st[i].value.b32 ? "true" : "false");
         }
         free(st);
      }
      fprintf(j, "},\"representations\":[");
      uint32_t nr = 0;
      if (gpeir && gpeir(dev, &ei, &nr, NULL) == VK_SUCCESS && nr) {
         VkPipelineExecutableInternalRepresentationKHR *ir = calloc(nr, sizeof *ir);
         for (uint32_t i = 0; i < nr; i++)
            ir[i].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR;
         gpeir(dev, &ei, &nr, ir);
         for (uint32_t i = 0; i < nr; i++)
            ir[i].pData = calloc(1, ir[i].dataSize + 1);
         gpeir(dev, &ei, &nr, ir);
         for (uint32_t i = 0; i < nr; i++) {
            const bool nak = strstr(ir[i].name, "NAK") != NULL;
            char path[2048];
            snprintf(path, sizeof path, "%s/%u.%s%s.txt", out, k, nak ? "nak" : "nvknir", ne > 1 ? props[e].name : "");
            for (char *c = path + strlen(out) + 1; *c; c++)
               if (*c == ' ' || *c == '/')
                  *c = '_';
            FILE *f = fopen(path, "w");
            if (f) {
               fwrite(ir[i].pData, 1, strnlen(ir[i].pData, ir[i].dataSize), f);
               fclose(f);
            }
            fprintf(j, "%s{\"name\":", i ? "," : "");
            jstr(j, ir[i].name, strlen(ir[i].name));
            fprintf(j, ",\"file\":");
            jstr(j, path, strlen(path));
            fprintf(j, ",\"bytes\":%zu}", ir[i].dataSize);
            free(ir[i].pData);
         }
         free(ir);
      }
      fprintf(j, "]}");
   }
   fprintf(j, "]");
   free(props);
}

/* the frontend's NIR as NVK's pipeline: 0 and the VkResult in *vr, or -1 (not made: why in the record) */
static void
pipeline(FILE *j, const struct nvmtl_air_nir_result *res, uint32_t flags, const char *out, unsigned k)
{
   const VkPipelineCreateFlags cf = VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR |
                                    VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
   const bool ssbo_table = (flags & NVMTL_AIR_NIR_TABLE_SSBO) != 0;
   NirInfo ni = { STYPE_NIR, NULL, res->nir };
   VkPipeline p = VK_NULL_HANDLE;
   VkResult r;
   VkDescriptorSetLayout sets[4] = { 0 };
   unsigned nsets = 0;
   VkShaderModule m = VK_NULL_HANDLE;
   if (res->stage == NVMTL_AIR_NIR_STAGE_KERNEL) {
      sets[nsets++] = set_for(res, VK_SHADER_STAGE_COMPUTE_BIT, ssbo_table);
      if (res->resource_flags & NVMTL_AIR_NIR_RES_HEAP) {
         sets[nsets++] = set_for(NULL, VK_SHADER_STAGE_COMPUTE_BIT, false);
         sets[nsets++] = heap_set(VK_SHADER_STAGE_COMPUTE_BIT);
      }
      VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, NVMTL_AIR_NIR_PUSH_BYTES };
      VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = nsets, .pSetLayouts = sets,
                                        .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
      VkPipelineLayout layout;
      cpl(dev, &pl, NULL, &layout);
      /* without buffer robustness, as the plugin makes a kernel's pipeline (NVMTL_AIR_NIR_UNCHECKED in the request) */
      VkPipelineRobustnessCreateInfoEXT unchecked = { VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT, NULL,
                                                      VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
                                                      VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
                                                      VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DEVICE_DEFAULT_EXT,
                                                      VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DEVICE_DEFAULT_EXT };
      VkComputePipelineCreateInfo cpi = {
         VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, (flags & NVMTL_AIR_NIR_UNCHECKED) ? &unchecked : NULL, .flags = cf,
         .stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &ni, 0, VK_SHADER_STAGE_COMPUTE_BIT, VK_NULL_HANDLE, "main", NULL },
         .layout = layout,
      };
      r = ccp(dev, VK_NULL_HANDLE, 1, &cpi, NULL, &p);
      dpl(dev, layout, NULL);
   } else {
      const bool frag = res->stage == NVMTL_AIR_NIR_STAGE_FRAGMENT;
      const unsigned words = our_stage(frag, res->varyings);
      VkShaderModuleCreateInfo mi = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = words * 4, .pCode = spv };
      csm(dev, &mi, NULL, &m);
      /* set 0 the vertex stage's, set 1 the fragment's, set 2 the heap, set 3 the colour inputs */
      sets[nsets++] = set_for(frag ? NULL : res, VK_SHADER_STAGE_VERTEX_BIT, ssbo_table);
      sets[nsets++] = set_for(frag ? res : NULL, VK_SHADER_STAGE_FRAGMENT_BIT, ssbo_table);
      const VkShaderStageFlags rst = frag ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
      if ((res->resource_flags & NVMTL_AIR_NIR_RES_HEAP) || res->color_inputs)
         sets[nsets++] = (res->resource_flags & NVMTL_AIR_NIR_RES_HEAP) ? heap_set(rst) : set_for(NULL, rst, false);
      if (res->color_inputs)
         sets[nsets++] = fetch_set(res->color_inputs, rst);
      VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = nsets, .pSetLayouts = sets };
      VkPipelineLayout layout;
      cpl(dev, &pl, NULL, &layout);
      VkPipelineShaderStageCreateInfo st[2] = {
         { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, frag ? NULL : &ni, 0, VK_SHADER_STAGE_VERTEX_BIT,
           frag ? m : VK_NULL_HANDLE, "main", NULL },
         { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, frag ? &ni : NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
           frag ? VK_NULL_HANDLE : m, "main", NULL },
      };
      VkVertexInputAttributeDescription va[32];
      unsigned nva = 0;
      for (unsigned l = 0; !frag && l < 32; l++)
         if (res->vertex_inputs >> l & 1)
            va[nva++] = (VkVertexInputAttributeDescription){ l, 0, res->vertex_input_kind[l] == 2 ? VK_FORMAT_R32G32B32A32_SINT :
                                                             res->vertex_input_kind[l] == 3 ? VK_FORMAT_R32G32B32A32_UINT :
                                                             VK_FORMAT_R32G32B32A32_SFLOAT, 0 };
      VkVertexInputBindingDescription vb = { 0, 16, VK_VERTEX_INPUT_RATE_VERTEX };
      VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                  .vertexBindingDescriptionCount = nva ? 1 : 0, .pVertexBindingDescriptions = &vb,
                                                  .vertexAttributeDescriptionCount = nva, .pVertexAttributeDescriptions = va };
      VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                    .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
      VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
      VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                    .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                    .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1 };
      VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                  .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
      VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                                   .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE,
                                                   .depthCompareOp = VK_COMPARE_OP_ALWAYS };
      VkPipelineColorBlendAttachmentState ca[8];
      VkFormat cfmt[8];
      unsigned ncol = 0;
      for (unsigned c = 0; frag && c < 8; c++)
         if (res->color_outputs >> c & 1)
            ncol = c + 1;
      for (unsigned c = 0; c < ncol; c++) {
         ca[c] = (VkPipelineColorBlendAttachmentState){ .colorWriteMask = 0xf };
         cfmt[c] = (res->color_outputs >> c & 1) ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_UNDEFINED;
      }
      VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                 .attachmentCount = ncol, .pAttachments = ca };
      const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
      VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2,
                                              .pDynamicStates = dyn };
      const bool depth = frag && (res->fragment_flags & NVMTL_AIR_NIR_FS_DEPTH);
      VkPipelineRenderingCreateInfo ri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = ncol,
                                           .pColorAttachmentFormats = cfmt,
                                           .depthAttachmentFormat = depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED };
      VkGraphicsPipelineCreateInfo gpi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, cf, 2, st, &vi, &ia, NULL, &vp,
                                           &rs, &ms, depth ? &ds : NULL, &cb, &dy, layout, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1 };
      r = cgp(dev, VK_NULL_HANDLE, 1, &gpi, NULL, &p);
      dpl(dev, layout, NULL);
   }
   fprintf(j, ",\"pipeline\":{\"result\":%d", r);
   if (r == VK_SUCCESS && p) {
      capture(j, p, out, k);
      dp(dev, p, NULL);
   }
   fprintf(j, "}");
   if (m)
      dsm(dev, m, NULL);
   for (unsigned i = 0; i < nsets; i++)
      if (sets[i])
         ddsl(dev, sets[i], NULL);
   printf("%d", r);
}

int
main(int argc, char **argv)
{
   if (argc != 6) {
      fprintf(stderr, "usage: nocheck NVK.dylib LLVM.dylib TRANSLATOR.dylib|- LIST OUTDIR\n");
      return 2;
   }
   const char *nvk_path = argv[1], *llvm_path = argv[2], *xpath = argv[3], *list_path = argv[4], *out = argv[5];
   const char *mode = getenv("NOCHECK_MODE") ? getenv("NOCHECK_MODE") : "no-oracle";
   /* round 29: the experimental mode with the development's full validation (NVMTL_AIR_NIR_VALIDATE: nir_validate after
    * each stage), which NVMTL_AIR_NIR_NO_ORACLE alone no longer implies */
   const uint32_t mode_flags = !strcmp(mode, "no-oracle") ? NVMTL_AIR_NIR_NO_ORACLE | NVMTL_AIR_NIR_VALIDATE :
                               !strcmp(mode, "validate") ? NVMTL_AIR_NIR_VALIDATE : 0;
   if (strcmp(xpath, "-")) {
      void *x = dlopen(xpath, RTLD_NOW | RTLD_LOCAL);
      xrefl = x ? (xlate_fn)dlsym(x, "nvmtl_reflect") : NULL;
      xrefl_fc = x ? (xlate_fc_fn)dlsym(x, "nvmtl_reflect_fc") : NULL;
      xtrans = x ? (xlate_fn)dlsym(x, "nvmtl_translate") : NULL;
      xtrans_fc = x ? (xlate_fc_fn)dlsym(x, "nvmtl_translate_fc") : NULL;
      xfree = x ? (xfree_fn)dlsym(x, "nvmtl_translate_free") : NULL;
      xlower = x ? (lower_fn)dlsym(x, "nvmtl_lower_buffer_addresses") : NULL;
      void (*caps)(uint32_t) = x ? (void (*)(uint32_t))dlsym(x, "nvmtl_translate_set_caps") : NULL;
      if (caps)
         caps(3u | 4u | 8u | 16u | 64u);   /* as airsweep.c sets them (the plugin's, NVMTLLibraryLoad.m) */
      if (!xtrans || !xrefl) {
         fprintf(stderr, "nocheck: %s has no nvmtl_translate or nvmtl_reflect\n", xpath);
         return 2;
      }
   }
   void *lib = dlopen(nvk_path, RTLD_NOW | RTLD_LOCAL);
   void *llvm = dlopen(llvm_path, RTLD_NOW | RTLD_LOCAL);
   if (!lib || !llvm) {
      fprintf(stderr, "nocheck: %s\n", dlerror());
      return 2;
   }
#define SYM(h, var, name)                                                                                        \
   *(void **)&var = dlsym(h, name);                                                                              \
   if (!var) {                                                                                                   \
      fprintf(stderr, "nocheck: no %s\n", name);                                                                 \
      return 2;                                                                                                  \
   }
   SYM(llvm, ContextCreate, "LLVMContextCreate");
   SYM(llvm, ContextDispose, "LLVMContextDispose");
   SYM(llvm, BufferCopy, "LLVMCreateMemoryBufferWithMemoryRangeCopy");
   SYM(llvm, ParseBitcode, "LLVMParseBitcodeInContext2");
   SYM(llvm, PrintModule, "LLVMPrintModuleToString");
   SYM(llvm, DisposeMessage, "LLVMDisposeMessage");
   SYM(llvm, DisposeModule, "LLVMDisposeModule");
   SYM(llvm, DisposeBuffer, "LLVMDisposeMemoryBuffer");
   SYM(lib, to_nir, "nvmtl_air_to_nir_v1");
   SYM(lib, free_nir, "nvmtl_air_nir_free_v1");
   int (*version)(void) = (int (*)(void))dlsym(lib, "nvmtl_air_nir_version_v1");
   if (!version || version() < 15) {
      fprintf(stderr, "nocheck: %s is version %d, not 15 or newer (no validation without an oracle)\n", nvk_path,
              version ? version() : 0);
      return 2;
   }
   PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
   PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "nocheck", .apiVersion = VK_API_VERSION_1_3 };
   VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   VkInstance inst;
   if (create_instance(&ici, NULL, &inst) != VK_SUCCESS)
      return 2;
   PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
   PFN_vkCreateDevice create_device = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
   PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
   PFN_vkGetPhysicalDeviceProperties gpdp = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
   uint32_t count = 1;
   VkPhysicalDevice pd;
   enumerate(inst, &count, &pd);
   if (!count)
      return 2;
   VkPhysicalDeviceProperties pp;
   gpdp(pd, &pp);
   float prio = 1;
   VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1,
                                   .pQueuePriorities = &prio };
   VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pef = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR, NULL, VK_TRUE };
   /* as the plugin's device (nvmtl_vk.c): robustBufferAccess for render pipelines, compute pipelines without buffer
    * robustness (VK_EXT_pipeline_robustness), null descriptors */
   VkPhysicalDevicePipelineRobustnessFeaturesEXT prf = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES_EXT, &pef,
                                                         VK_TRUE };
   VkPhysicalDeviceVulkan13Features v13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &prf };
   v13.dynamicRendering = VK_TRUE;
   VkPhysicalDeviceFeatures feat = { .robustBufferAccess = VK_TRUE };
   const char *ext[] = { VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME, VK_EXT_PIPELINE_ROBUSTNESS_EXTENSION_NAME };
   VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &v13, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
                              .enabledExtensionCount = 2, .ppEnabledExtensionNames = ext, .pEnabledFeatures = &feat };
   if (create_device(pd, &dci, NULL, &dev) != VK_SUCCESS) {
      fprintf(stderr, "nocheck: no device with VK_KHR_pipeline_executable_properties and dynamic rendering\n");
      return 2;
   }
   cdsl = (PFN_vkCreateDescriptorSetLayout)gdpa(dev, "vkCreateDescriptorSetLayout");
   ddsl = (PFN_vkDestroyDescriptorSetLayout)gdpa(dev, "vkDestroyDescriptorSetLayout");
   cpl = (PFN_vkCreatePipelineLayout)gdpa(dev, "vkCreatePipelineLayout");
   dpl = (PFN_vkDestroyPipelineLayout)gdpa(dev, "vkDestroyPipelineLayout");
   ccp = (PFN_vkCreateComputePipelines)gdpa(dev, "vkCreateComputePipelines");
   cgp = (PFN_vkCreateGraphicsPipelines)gdpa(dev, "vkCreateGraphicsPipelines");
   dp = (PFN_vkDestroyPipeline)gdpa(dev, "vkDestroyPipeline");
   csm = (PFN_vkCreateShaderModule)gdpa(dev, "vkCreateShaderModule");
   dsm = (PFN_vkDestroyShaderModule)gdpa(dev, "vkDestroyShaderModule");
   gpep = (PFN_vkGetPipelineExecutablePropertiesKHR)gdpa(dev, "vkGetPipelineExecutablePropertiesKHR");
   gpeir = (PFN_vkGetPipelineExecutableInternalRepresentationsKHR)gdpa(dev, "vkGetPipelineExecutableInternalRepresentationsKHR");
   gpes = (PFN_vkGetPipelineExecutableStatisticsKHR)gdpa(dev, "vkGetPipelineExecutableStatisticsKHR");
   PFN_vkDestroyDevice dd = (PFN_vkDestroyDevice)gdpa(dev, "vkDestroyDevice");

   FILE *list = fopen(list_path, "r");
   if (!list)
      return 2;
   char line[16384];
   unsigned k = 0;
   while (fgets(line, sizeof line, list)) {
      line[strcspn(line, "\r\n")] = 0;
      if (!line[0] || line[0] == '#')
         continue;
      char *entry = strchr(line, '\t'), *fcs = NULL;
      if (!entry) {
         fprintf(stderr, "nocheck: a line without its function: %s\n", line);
         continue;
      }
      *entry++ = 0;
      if ((fcs = strchr(entry, '\t')))
         *fcs++ = 0;
      static uint32_t fc_idx[1024], fc_sz[1024];
      static uint8_t fc_bytes[1024][64];
      static const uint8_t *fc_pay[1024];
      uint32_t nfc = 0;
      for (char *tok = fcs ? strtok(fcs, ",") : NULL; tok && nfc < 1024; tok = strtok(NULL, ",")) {
         char *eq = strchr(tok, '=');
         if (!eq)
            continue;
         fc_idx[nfc] = (uint32_t)strtoul(tok, NULL, 10);
         size_t len = strlen(eq + 1) / 2;
         if (len > 64)
            len = 64;
         for (size_t b = 0; b < len; b++) {
            unsigned v = 0;
            sscanf(eq + 1 + 2 * b, "%2x", &v);
            fc_bytes[nfc][b] = (uint8_t)v;
         }
         fc_sz[nfc] = (uint32_t)len;
         fc_pay[nfc] = fc_bytes[nfc];
         nfc++;
      }
      size_t size = 0;
      char *data = slurp(line, &size);
      if (!data) {
         printf("NOC\t%u\t%s\t%s\t-\tunreadable\t-\t-\n", k++, line, entry);
         continue;
      }
      const size_t pn = strlen(line);
      const bool text = pn > 3 && !strcmp(line + pn - 3, ".ll");
      char *ll = text ? data : NULL;
      if (!text) {
         /* bitcode: the translator reads text; the frontend is handed the bitcode itself */
         Ctx ctx = ContextCreate();
         Buf b = BufferCopy(data, size, "air");
         Mod mod = NULL;
         if (!ParseBitcode(ctx, b, &mod)) {
            char *s = PrintModule(mod);
            ll = strdup(s);
            DisposeMessage(s);
            DisposeModule(mod);
            char p[2048];
            snprintf(p, sizeof p, "%s/%u.ll", out, k);
            FILE *f = fopen(p, "w");
            if (f) {
               fputs(ll, f);
               fclose(f);
            }
         }
         DisposeBuffer(b);
         ContextDispose(ctx);
      }
      char jp[2048];
      snprintf(jp, sizeof jp, "%s/%u.json", out, k);
      FILE *j = fopen(jp, "w");
      if (!j)
         return 2;
      fprintf(j, "{\"file\":");
      jstr(j, line, strlen(line));
      fprintf(j, ",\"function\":");
      jstr(j, entry, strlen(entry));
      fprintf(j, ",\"mode\":\"%s\",\"device\":", mode);
      jstr(j, pp.deviceName, strlen(pp.deviceName));
      alarm(120);
      /* the frontend, as the plugin asks a pipeline's stage (no varyings: each takes the translator's own Locations) */
      const uint32_t base = NVMTL_AIR_NIR_TG_DEFAULT | NVMTL_AIR_NIR_COLOR_INPUTS | NVMTL_AIR_NIR_TEXTURE_ARRAYS |
                            NVMTL_AIR_NIR_HEAP | NVMTL_AIR_NIR_ARGBUF | NVMTL_AIR_NIR_TYPED_DUMMIES | NVMTL_AIR_NIR_MIN_LOD |
                            NVMTL_AIR_NIR_NULL_TEXTURES | NVMTL_AIR_NIR_KEPT_SELF | NVMTL_AIR_NIR_CUBE_READ |
                            NVMTL_AIR_NIR_LEVEL_VIEWS | (text ? NVMTL_AIR_NIR_TEXT_IR : 0) |
                            (fcs || getenv("NOCHECK_PLUGIN_FC") ? NVMTL_AIR_NIR_FC_VALUES : 0);
      /* a kernel as the plugin makes one (without buffer robustness), a render stage with its stage's flags */
      const bool kernel = is_kernel(ll, entry);
      const uint32_t stage_flags = kernel ? NVMTL_AIR_NIR_UNCHECKED : NVMTL_AIR_NIR_TESS | NVMTL_AIR_NIR_STENCIL_EMU;
      struct nvmtl_air_nir_request req = { sizeof req, base | mode_flags | stage_flags | NVMTL_AIR_NIR_REFLECT |
                                           NVMTL_AIR_NIR_REFLECT_ONLY, llvm_path, data, size, entry, { 64, 1, 1 } };
      if (fcs) {
         req.fc_count = nfc;
         req.fc_indices = fc_idx;
         req.fc_sizes = fc_sz;
         req.fc_payloads = fc_pay;
      }
      /* the reflection, as newFunctionWithName: asks it */
      struct nvmtl_air_nir_result rr = { sizeof rr };
      const int rst = to_nir(dev, &req, &rr);
      if (rr.nir)
         free_nir(rr.nir);
      fprintf(j, ",\"reflect_status\":%d,\"reflect_message\":", rst);
      jstr(j, rr.message, strlen(rr.message));
      fprintf(j, ",\"reflection\":");
      if (rr.reflection)
         fwrite(rr.reflection, 1, rr.reflection_size, j);
      else
         fputs("null", j);
      free(rr.reflection);
      free(rr.no_oracle);
      /* the stage, as a pipeline asks it (with the stage's flags) */
      const bool render = !kernel;
      req.flags = base | mode_flags | stage_flags;
      struct nvmtl_air_nir_result res = { sizeof res };
      const int st = to_nir(dev, &req, &res);
      const char *stage = res.stage == NVMTL_AIR_NIR_STAGE_VERTEX ? "vertex" : res.stage == NVMTL_AIR_NIR_STAGE_FRAGMENT ? "fragment" :
                          !st ? "kernel" : render ? (strstr(data, "!air.fragment") ? "fragment" : "vertex") : "kernel";
      fprintf(j, ",\"stage\":\"%s\",\"status\":%d,\"message\":", stage, st);
      jstr(j, res.message, strlen(res.message));
      fprintf(j, ",\"masks\":{\"buffers\":%u,\"textures\":[%u,%u,%u,%u],\"storage\":[%u,%u,%u,%u],\"texbuf\":[%u,%u,%u,%u],"
                 "\"stexbuf\":[%u,%u,%u,%u],\"samplers\":%u,\"descriptors\":%u,\"descriptor_wanted\":%u,\"resource_flags\":%u,"
                 "\"varyings\":%u,\"color_outputs\":%u,\"vertex_inputs\":%u,\"color_inputs\":%u,\"fragment_flags\":%u,"
                 "\"shared_bytes\":%u,\"scratch_bytes\":%u,\"static_samplers\":[",
              res.buffer_mask, res.texture_mask[0], res.texture_mask[1], res.texture_mask[2], res.texture_mask[3],
              res.storage_mask[0], res.storage_mask[1], res.storage_mask[2], res.storage_mask[3], res.texbuf_mask[0],
              res.texbuf_mask[1], res.texbuf_mask[2], res.texbuf_mask[3], res.stexbuf_mask[0], res.stexbuf_mask[1],
              res.stexbuf_mask[2], res.stexbuf_mask[3], res.sampler_mask, res.descriptor_mask, res.descriptor_wanted,
              res.resource_flags, res.varyings, res.color_outputs, res.vertex_inputs, res.color_inputs, res.fragment_flags,
              res.shared_bytes, res.scratch_bytes);
      for (unsigned i = 0; i < res.static_sampler_count && i < 32; i++)
         fprintf(j, "%s%u", i ? "," : "", res.static_samplers[i].slot);
      fprintf(j, "]},\"report\":");
      if (res.no_oracle)
         fwrite(res.no_oracle, 1, res.no_oracle_size, j);
      else
         fputs("null", j);
      free(res.no_oracle);
      clean(res.message);
      printf("NOC\t%u\t%s\t%s\t%s\t%d\t", k, line, entry, stage, st);
      if (!st && res.nir)
         pipeline(j, &res, req.flags, out, k);
      else
         printf("-");
      if (res.nir)
         free_nir(res.nir);
      /* the translator: whether it makes a module of the function (whether there is an oracle), and its reflection */
      fprintf(j, ",\"oracle\":");
      if (xtrans && ll) {
         uint8_t *m = NULL;
         size_t mn = 0;
         char e[512] = { 0 };
         const int mr = nfc ? xtrans_fc(ll, stage, fc_idx, fc_sz, fc_pay, nfc, &m, &mn, e, sizeof e)
                            : xtrans(ll, stage, &m, &mn, e, sizeof e);
         fprintf(j, "{\"module\":");
         if (!mr && m)
            fprintf(j, "\"made\",\"words\":%zu", mn / 4);
         else
            jstr(j, e, strlen(e));
         /* the plugin's lowering of the module's buffer addresses (nvmtl_lower_buffer_addresses): the SPIR-V road's
          * pipeline and the kept-buffer oracle are the lowered module, so a module that does not lower is no oracle */
         int lr = -1;
         char le[512] = { 0 };
         if (!mr && m && xlower) {
            uint8_t *low = NULL;
            size_t ln = 0;
            lr = xlower(m, mn, &low, &ln, le, sizeof le);
            fprintf(j, ",\"lowered\":");
            if (!lr)
               fprintf(j, "\"made\"");
            else
               jstr(j, le, strlen(le));
            if (low && xfree)
               xfree(low, ln);
         }
         if (m && xfree)
            xfree(m, mn);
         uint8_t *r = NULL;
         size_t rn = 0;
         char re[512] = { 0 };
         const int rc = nfc ? xrefl_fc(ll, stage, fc_idx, fc_sz, fc_pay, nfc, &r, &rn, re, sizeof re)
                            : xrefl(ll, stage, &r, &rn, re, sizeof re);
         fprintf(j, ",\"reflection\":");
         if (!rc && r)
            fwrite(r, 1, rn, j);
         else {
            fputs("null,\"reflection_error\":", j);
            jstr(j, re, strlen(re));
         }
         if (r && xfree)
            xfree(r, rn);
         fprintf(j, "}");
         clean(e);
         clean(le);
         printf("\t%s\n", mr ? e : lr ? le : "module, lowered");
      } else {
         fprintf(j, "null");
         printf("\t-\n");
      }
      alarm(0);
      fprintf(j, "}\n");
      fclose(j);
      fflush(stdout);
      if (!text)
         free(ll);
      free(data);
      k++;
   }
   fclose(list);
   dd(dev, NULL);
   return 0;
}
