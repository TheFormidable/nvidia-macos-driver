/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * airsweep NVK.dylib LLVM.dylib LIST: every compute kernel of the AIR files named in LIST (one path per line: text IR
 * as the plugin's AIR cache keeps it, .ll, or bitcode, .air or .bc) through NVK's AIR-to-NIR export and
 * vkCreateComputePipelines with the plugin's layout, as NAK compiles it. Nothing is dispatched (macOS only).
 *
 * Text IR is parsed with the LLVM library named (the plugin's air-runtime, which wrote the cache) and handed to the
 * export as bitcode it writes. Each kernel of a module is translated on its own (request.entry), for threadgroups of
 * 64 threads, with 1024 bytes for each [[threadgroup(n)]] argument.
 *
 * A line of LIST may name one kernel and its function-constant values: "path<TAB>entry<TAB>index=hexbytes,index=hexbytes"
 * (the request then carries them, NVMTL_AIR_NIR_FC_VALUES, as the plugin would for that function); a line with only a
 * path translates every kernel of the file without function-constant values.
 *
 * One line per kernel on stdout, tab-separated: "BEGIN<TAB>file" before a file is read (so a caller can tell which file
 * a crash was in), then "<status><TAB>file<TAB>kernel<TAB>message", status OK, REFUSED<n> or PIPELINE<vkresult>, and
 * "NOTEXT<TAB>file<TAB>-<TAB>reason" for a file that does not parse. tools/air-nir/sweep.py runs it and counts.
 *
 * airsweep --reflect NVK.dylib LLVM.dylib TRANSLATOR.dylib LIST (round 5): every kernel, vertex and fragment function
 * of the files through the frontend as the plugin asks it at newFunctionWithName: (the text IR, its function-constant
 * values, NVMTL_AIR_NIR_REFLECT; translation only, no pipeline), and through the translator's reflection
 * (nvmtl_reflect, or nvmtl_reflect_fc with the values), one line each:
 * "RFL<TAB>status<TAB>file<TAB>function<TAB>stage<TAB>message<TAB>frontend JSON or -<TAB>translator JSON or ERR:why",
 * status the frontend's (0 translated). sweep.py --reflect compares the two.
 *
 * Round 9: a function the frontend refuses for want of the buffers the translator keeps as storage-buffer descriptors
 * (result.descriptor_wanted) is asked again as the plugin asks it (NVMTLAirNir.m nvmtl_air_nir_shader): the translator's
 * module (nvmtl_translate or nvmtl_translate_fc, the plugin's capabilities), lowered by nvmtl_lower_buffer_addresses, and
 * its set-0 storage buffers below 32 (nvmtl_air_nir_kept_buffers) handed over with NVMTL_AIR_NIR_DESCRIPTORS; a line
 * "DSC<TAB>file<TAB>function<TAB>stage<TAB>wanted<TAB>kept or ERR<TAB>status" comes before its RFL line, which is then
 * the second answer's. AIRSWEEP_KEPT_ALL=1 does the same for every vertex and fragment function the frontend
 * translates without asking, so a function the translator keeps a buffer of that the frontend did not ask about shows
 * (DSC with wanted 0 and kept not 0).
 *
 * Round 29, AIRSWEEP_NO_TRANSLATOR=1 (the plugin's NVMTL_AIR_NIR_NO_TRANSLATOR for a sweep): the translator is not
 * opened (its argument may be "-") and nothing asks it; each function's first request is the plugin's, and the line
 * "NTX<TAB>file<TAB>function<TAB>stage<TAB>entry<TAB>why<TAB>constants as listed or -" says which entry into the translator the plugin would take
 * for it at newFunctionWithName: and its pipeline: "none" (the road makes it and reflects it alone), "deferred-link" (it
 * names visible functions or a table: the plugin makes it at its pipeline's link, not measured here), "descriptor-retry"
 * (it asks the buffers the translator's module keeps), "reflection" (it takes the translator's reflection) or "spirv"
 * (the road refuses it: the SPIR-V road makes it); no DSC, KSELF or RFL line follows (tools/air-nir/independence.py).
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include <dlfcn.h>
#include <stdbool.h>
#include <unistd.h>
#include <time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvmtl_air_nir_abi.h"
#include "nvmtl_air_nir.h"   /* plugin/: nvmtl_air_nir_kept_buffers */

#define STYPE_NIR ((VkStructureType)1000290001)
typedef struct {
   VkStructureType sType;
   const void *pNext;
   void *nir;
} NirInfo;

typedef struct sweep_ctx *Ctx;
typedef struct sweep_mod *Mod;
typedef struct sweep_val *Val;
typedef struct sweep_buf *Buf;
static Ctx (*ContextCreate)(void);
static void (*ContextDispose)(Ctx);
static Buf (*BufferCopy)(const char *, size_t, const char *);
static int (*ParseIR)(Ctx, Buf, Mod *, char **);
static int (*ParseBitcode)(Ctx, Buf, Mod *);
static Buf (*WriteBitcode)(Mod);
static const char *(*BufferStart)(Buf);
static size_t (*BufferSize)(Buf);
static void (*DisposeBuffer)(Buf);
static void (*DisposeModule)(Mod);
static void (*DisposeMessage)(char *);
static unsigned (*NamedMDCount)(Mod, const char *);
static void (*NamedMDOps)(Mod, const char *, Val *);
static unsigned (*MDCount)(Val);
static void (*MDOps)(Val, Val *);
static Val (*IsAFunction)(Val);
static const char *(*ValueName)(Val, size_t *);
static void (*SetDiagHandler)(Ctx, void (*)(void *, void *), void *);

static void
quiet(void *info, void *data)
{
   (void)info;
   (void)data;
}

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

static void
clean(char *s)
{
   for (; *s; s++) {
      if (*s == '\t' || *s == '\n' || *s == '\r')
         *s = ' ';
   }
}

/* The set layout the plugin's would hold for what the kernel reads: binding 640 and each texture, storage texture and
 * sampler binding the result's masks name, with the descriptor types the plugin's set layout gives those bands. */
static PFN_vkCreateDescriptorSetLayout cdsl;
static PFN_vkCreatePipelineLayout cpl;
static PFN_vkDestroyDescriptorSetLayout ddsl;
static PFN_vkDestroyPipelineLayout dpl;

static VkPipelineLayout
layout_for(VkDevice dev, const struct nvmtl_air_nir_result *res, VkDescriptorSetLayout *sl)
{
   VkDescriptorSetLayoutBinding b[300];
   unsigned n = 0;
   b[n++] = (VkDescriptorSetLayoutBinding){ NVMTL_AIR_NIR_TABLE_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
                                            VK_SHADER_STAGE_COMPUTE_BIT, NULL };
   for (unsigned i = 0; i < 128; i++) {
      if ((res->texture_mask[i / 32] >> (i % 32)) & 1)
         b[n++] = (VkDescriptorSetLayoutBinding){ 32 + i, ((res->texbuf_mask[i / 32] >> (i % 32)) & 1) ?
                                                  VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                                  1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
      if ((res->storage_mask[i / 32] >> (i % 32)) & 1)
         b[n++] = (VkDescriptorSetLayoutBinding){ 480 + i, ((res->stexbuf_mask[i / 32] >> (i % 32)) & 1) ?
                                                  VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                                  1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
   }
   for (unsigned i = 0; i < 32; i++) {
      if ((res->sampler_mask >> i) & 1)
         b[n++] = (VkDescriptorSetLayoutBinding){ 160 + i, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
   }
   VkDescriptorSetLayoutCreateInfo dl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = n, .pBindings = b };
   cdsl(dev, &dl, NULL, sl);
   VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, NVMTL_AIR_NIR_PUSH_BYTES };
   VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                     .pSetLayouts = sl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
   VkPipelineLayout layout;
   cpl(dev, &pl, NULL, &layout);
   return layout;
}

typedef int (*refl_fn)(const char *, const char *, uint8_t **, size_t *, char *, size_t);
typedef int (*refl_fc_fn)(const char *, const char *, const uint32_t *, const uint32_t *, const uint8_t *const *, size_t,
                          uint8_t **, size_t *, char *, size_t);
typedef void (*xfree_fn)(uint8_t *, size_t);
typedef int (*lower_fn)(const uint8_t *, size_t, uint8_t **, size_t *, char *, size_t);
static refl_fn xrefl, xtrans;
static refl_fc_fn xrefl_fc, xtrans_fc;
static lower_fn xlower;
static xfree_fn xfree;

/* the buffers the translator's module of the function keeps as storage-buffer descriptors once lowered, as the plugin
 * finds them (nvmtl_vk_descriptor_buffers): 0, or -1 and why */
static int
kept_buffers(const char *text, const char *stage, const uint32_t *fi, const uint32_t *fs, const uint8_t *const *fp, size_t nfc,
             uint32_t *mask, uint8_t bits[32], uint32_t *guarded, char *e, size_t en)
{
   uint8_t *spv = NULL, *low = NULL;
   size_t n = 0, ln = 0;
   *mask = 0;
   if (!xtrans || !xtrans_fc || !xlower) {
      snprintf(e, en, "the translator has no nvmtl_translate or nvmtl_lower_buffer_addresses");
      return -1;
   }
   if (nfc ? xtrans_fc(text, stage, fi, fs, fp, nfc, &spv, &n, e, en) : xtrans(text, stage, &spv, &n, e, en))
      return -1;
   /* round 15: AIRSWEEP_SPV_DIR=<dir>: the translator's module as the plugin gets it (before the lowering), one file a
    * function, named on a SPV line, for reading what decided its kept set offline (tools/air-nir/kept_facts.py) */
   const char *sd = getenv("AIRSWEEP_SPV_DIR");
   if (sd && *sd) {
      static unsigned nspv;
      char sp[1024];
      snprintf(sp, sizeof sp, "%s/%06u.spv", sd, nspv++);
      FILE *f = fopen(sp, "wb");
      if (f) {
         fwrite(spv, 1, n, f);
         fclose(f);
         printf("SPV\t%s\n", sp);
      }
   }
   int rc = xlower(spv, n, &low, &ln, e, en) ? -1 : 0;
   if (!rc && (nvmtl_air_nir_kept_buffers((const uint32_t *)low, ln / 4, mask) ||
               nvmtl_air_nir_kept_forms((const uint32_t *)low, ln / 4, bits, guarded))) {
      snprintf(e, en, "the lowered module has a buffer of another form");
      rc = -1;
   }
   if (xfree) {
      xfree(spv, n);
      if (low)
         xfree(low, ln);
   }
   return rc;
}

int
main(int argc, char **argv)
{
   const bool reflect = argc == 6 && !strcmp(argv[1], "--reflect");
   const bool ntx = getenv("AIRSWEEP_NO_TRANSLATOR") && getenv("AIRSWEEP_NO_TRANSLATOR")[0] == '1';
   if (reflect && !ntx) {
      void *x = dlopen(argv[4], RTLD_NOW | RTLD_LOCAL);
      xrefl = x ? (refl_fn)dlsym(x, "nvmtl_reflect") : NULL;
      xrefl_fc = x ? (refl_fc_fn)dlsym(x, "nvmtl_reflect_fc") : NULL;
      xfree = x ? (xfree_fn)dlsym(x, "nvmtl_translate_free") : NULL;
      xtrans = x ? (refl_fn)dlsym(x, "nvmtl_translate") : NULL;
      xtrans_fc = x ? (refl_fc_fn)dlsym(x, "nvmtl_translate_fc") : NULL;
      xlower = x ? (lower_fn)dlsym(x, "nvmtl_lower_buffer_addresses") : NULL;
      void (*caps)(uint32_t) = x ? (void (*)(uint32_t))dlsym(x, "nvmtl_translate_set_caps") : NULL;
      if (caps)
         caps(3u | 4u | 8u | 16u | 64u);   /* as the plugin sets them (NVMTLLibraryLoad.m), typed dummies on, the
                                             * device's minimum-LOD clamp (this machine's has it), the level views
                                             * (round 20) */
      if (!xrefl || !xrefl_fc) {
         fprintf(stderr, "airsweep: %s has no nvmtl_reflect\n", argv[4]);
         return 2;
      }
   }
   if (!reflect && argc != 4) {
      fprintf(stderr, "usage: airsweep NVK.dylib LLVM.dylib LIST | airsweep --reflect NVK.dylib LLVM.dylib TRANSLATOR.dylib LIST\n");
      return 2;
   }
   const char *nvk_path = argv[reflect ? 2 : 1], *llvm_path = argv[reflect ? 3 : 2], *list_path = argv[reflect ? 5 : 3];
   void *lib = dlopen(nvk_path, RTLD_NOW | RTLD_LOCAL);
   void *llvm = dlopen(llvm_path, RTLD_NOW | RTLD_LOCAL);
   if (!lib || !llvm) {
      fprintf(stderr, "airsweep: %s\n", dlerror());
      return 2;
   }
#define SYM(var, name)                                                                                           \
   *(void **)&var = dlsym(llvm, name);                                                                           \
   if (!var) {                                                                                                   \
      fprintf(stderr, "airsweep: %s has no %s\n", llvm_path, name);                                              \
      return 2;                                                                                                  \
   }
   SYM(ContextCreate, "LLVMContextCreate");
   SYM(ContextDispose, "LLVMContextDispose");
   SYM(BufferCopy, "LLVMCreateMemoryBufferWithMemoryRangeCopy");
   SYM(ParseIR, "LLVMParseIRInContext");
   SYM(ParseBitcode, "LLVMParseBitcodeInContext2");
   SYM(WriteBitcode, "LLVMWriteBitcodeToMemoryBuffer");
   SYM(BufferStart, "LLVMGetBufferStart");
   SYM(BufferSize, "LLVMGetBufferSize");
   SYM(DisposeBuffer, "LLVMDisposeMemoryBuffer");
   SYM(DisposeModule, "LLVMDisposeModule");
   SYM(DisposeMessage, "LLVMDisposeMessage");
   SYM(NamedMDCount, "LLVMGetNamedMetadataNumOperands");
   SYM(NamedMDOps, "LLVMGetNamedMetadataOperands");
   SYM(MDCount, "LLVMGetMDNodeNumOperands");
   SYM(MDOps, "LLVMGetMDNodeOperands");
   SYM(IsAFunction, "LLVMIsAFunction");
   SYM(ValueName, "LLVMGetValueName2");
   SYM(SetDiagHandler, "LLVMContextSetDiagnosticHandler");
#undef SYM

   PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
   nvmtl_air_to_nir_v1_fn to_nir = (nvmtl_air_to_nir_v1_fn)dlsym(lib, "nvmtl_air_to_nir_v1");
   nvmtl_air_nir_free_v1_fn free_nir = (nvmtl_air_nir_free_v1_fn)dlsym(lib, "nvmtl_air_nir_free_v1");
   if (!gipa || !to_nir || !free_nir) {
      fprintf(stderr, "airsweep: %s lacks the exports\n", nvk_path);
      return 2;
   }
   PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
   VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "airsweep",
                             .apiVersion = VK_API_VERSION_1_3 };
   VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   VkInstance inst;
   if (create_instance(&ici, NULL, &inst) != VK_SUCCESS)
      return 2;
   PFN_vkEnumeratePhysicalDevices enumerate = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
   PFN_vkCreateDevice create_device = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
   PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
   uint32_t count = 1;
   VkPhysicalDevice pd;
   enumerate(inst, &count, &pd);
   if (!count)
      return 2;
   float prio = 1;
   VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1,
                                   .pQueuePriorities = &prio };
   VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci };
   VkDevice dev;
   if (create_device(pd, &dci, NULL, &dev) != VK_SUCCESS)
      return 2;
   cdsl = (PFN_vkCreateDescriptorSetLayout)gdpa(dev, "vkCreateDescriptorSetLayout");
   cpl = (PFN_vkCreatePipelineLayout)gdpa(dev, "vkCreatePipelineLayout");
   ddsl = (PFN_vkDestroyDescriptorSetLayout)gdpa(dev, "vkDestroyDescriptorSetLayout");
   dpl = (PFN_vkDestroyPipelineLayout)gdpa(dev, "vkDestroyPipelineLayout");
   PFN_vkCreateComputePipelines ccp = (PFN_vkCreateComputePipelines)gdpa(dev, "vkCreateComputePipelines");
   PFN_vkDestroyPipeline dp = (PFN_vkDestroyPipeline)gdpa(dev, "vkDestroyPipeline");
   PFN_vkDestroyDevice dd = (PFN_vkDestroyDevice)gdpa(dev, "vkDestroyDevice");

   FILE *list = fopen(list_path, "r");
   if (!list)
      return 2;
   char path[16384];
   while (fgets(path, sizeof path, list)) {
      path[strcspn(path, "\r\n")] = 0;
      if (!path[0])
         continue;
      /* path [TAB entry [TAB index=hex,...]] */
      char *only = NULL, *fcs = NULL;
      static char fcs_text[2048];   /* round 29: the list line's values as given, for the NTX line's last field */
      fcs_text[0] = 0;
      if ((only = strchr(path, '\t'))) {
         *only++ = 0;
         if ((fcs = strchr(only, '\t'))) {
            *fcs++ = 0;
            snprintf(fcs_text, sizeof fcs_text, "%s", fcs);
         }
      }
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
         for (size_t k = 0; k < len; k++) {
            unsigned v = 0;
            sscanf(eq + 1 + 2 * k, "%2x", &v);
            fc_bytes[nfc][k] = (uint8_t)v;
         }
         fc_sz[nfc] = (uint32_t)len;
         fc_pay[nfc] = fc_bytes[nfc];
         nfc++;
      }
      printf("BEGIN\t%s\n", path);
      fflush(stdout);
      size_t size;
      char *data = slurp(path, &size);
      if (!data) {
         printf("NOTEXT\t%s\t-\tcannot read\n", path);
         continue;
      }
      const size_t n = strlen(path);
      bool text = n > 3 && !strcmp(path + n - 3, ".ll");
      Ctx ctx = ContextCreate();
      SetDiagHandler(ctx, quiet, NULL);
      Mod mod = NULL;
      char *err = NULL;
      Buf in = BufferCopy(data, size, "air");   /* LLVM's copy ends in the 0 its text parser wants */
      int bad = text ? ParseIR(ctx, in, &mod, &err) : ParseBitcode(ctx, in, &mod);
      if (bad && text && reflect) {
         /* round 15: a linked text that gives @llvm.global_ctors twice (the translator's linker appends a linked
          * module's): its functions are found in the text without the four globals the translator never reads (the
          * frontend leaves them out the same way, air_translator_ignored_global); the frontend and the translator are
          * still handed the text as it is */
         char *clean_text = malloc(size + 1);
         static char *seen[8192];
         size_t w = 0, nseen = 0;
         for (size_t at = 0; clean_text && at < size;) {
            const char *line = data + at, *nl = memchr(line, '\n', size - at);
            const size_t len = nl ? (size_t)(nl - line) + 1 : size - at;
            size_t i = 0;
            while (i < len && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r' || line[i] == '\v' || line[i] == '\f'))
               i++;
            static const char *const ignored[] = { "@llvm.global_ctors", "@llvm.global_dtors", "@llvm.used",
                                                   "@llvm.compiler.used" };
            bool drop = false;
            for (unsigned k = 0; k < 4 && !drop; k++)
               drop = len - i >= strlen(ignored[k]) && !strncmp(line + i, ignored[k], strlen(ignored[k]));
            /* and, for finding the functions only, what the frontend's air_dedupe_globals leaves out: a declaration of
             * a function the text defines, a function declared again, a global defined again (the first is kept) */
            const bool decl = len > 8 && !strncmp(line, "declare ", 8);
            const char *nm = NULL, *nme = NULL;
            if (!drop && decl) {
               nm = memchr(line, '@', len);
               nme = nm ? memchr(nm, '(', len - (size_t)(nm - line)) : NULL;
            } else if (!drop && len > 1 && line[0] == '@') {
               nm = line;
               nme = memchr(line, ' ', len);
            }
            if (!drop && nm && nme) {
               char key[520];
               snprintf(key, sizeof key, "%c%.*s", decl ? 'f' : 'g', (int)(nme - nm), nm);
               if (decl) {
                  for (const char *q = data; !drop && (q = strstr(q, key + 1)); q += strlen(key + 1)) {
                     const char *bol = q;
                     while (bol > data && bol[-1] != '\n')
                        bol--;
                     drop = !strncmp(bol, "define ", 7) && q[strlen(key + 1)] == '(';
                  }
               }
               for (size_t k = 0; !drop && k < nseen; k++)
                  drop = !strcmp(seen[k], key);
               if (!drop && nseen < 8192)
                  seen[nseen++] = strdup(key);
            }
            if (!drop) {
               memcpy(clean_text + w, line, len);
               w += len;
            }
            at += len;
         }
         if (clean_text && w < size) {
            if (err)
               DisposeMessage(err);
            err = NULL;
            ContextDispose(ctx);
            ctx = ContextCreate();
            SetDiagHandler(ctx, quiet, NULL);
            in = BufferCopy(clean_text, w, "air");
            bad = ParseIR(ctx, in, &mod, &err);
            if (!bad)
               printf("UNIGNORED\t%s\t-\tits functions found without the globals the translator never reads\n", path);
         }
         free(clean_text);
         for (size_t k = 0; k < nseen; k++)
            free(seen[k]);
      }
      if (bad) {
         char why[200];
         snprintf(why, sizeof why, "%s", err ? err : "does not parse");
         clean(why);
         printf("NOTEXT\t%s\t-\t%s\n", path, why);
         if (text && only) {
            /* a text this LLVM refuses whose list line names its kernel: the frontend's own verdict on the text, as
             * the plugin hands it over (NVMTL_AIR_NIR_TEXT_IR), no pipeline (round 6: a global defined twice) */
            struct nvmtl_air_nir_request req = { sizeof req, NVMTL_AIR_NIR_TEXT_IR, llvm_path, data, size, only,
                                                 { 64, 1, 1 } };
            struct nvmtl_air_nir_result res = { sizeof res };
            int st = to_nir(dev, &req, &res);
            clean(res.message);
            printf("%s%d\t%s\t%s\t%s\n", st ? "TEXTREFUSED" : "TEXTOK", st, path, only, res.message);
            if (res.nir)
               free_nir(res.nir);
         }
         if (err)
            DisposeMessage(err);
         if (!text)
            DisposeBuffer(in);
         ContextDispose(ctx);
         free(data);
         continue;
      }
      if (!text)
         DisposeBuffer(in);   /* LLVMParseIRInContext took its buffer; the bitcode reader did not */
      if (reflect) {
         static const char *const lists[3][2] = { { "air.kernel", "kernel" }, { "air.vertex", "vertex" },
                                                  { "air.fragment", "fragment" } };
         for (unsigned l = 0; l < 3; l++) {
            unsigned nf = NamedMDCount(mod, lists[l][0]);
            Val *fns = calloc(nf + 1, sizeof *fns);
            NamedMDOps(mod, lists[l][0], fns);
            for (unsigned k = 0; k < nf; k++) {
               unsigned c = MDCount(fns[k]);
               Val *ops = calloc(c + 1, sizeof *ops);
               MDOps(fns[k], ops);
               if (!c || !ops[0] || !IsAFunction(ops[0])) {
                  free(ops);
                  continue;
               }
               size_t len = 0;
               const char *nm = ValueName(ops[0], &len);
               char name[512];
               snprintf(name, sizeof name, "%.*s", (int)len, nm ? nm : "");
               free(ops);
               if (only && strcmp(name, only))
                  continue;
               /* a function the translator's reflection or the frontend works on for over 60 s ends the process
                * (SIGALRM): sweep.py records the file as a crash and goes on after it */
               alarm(60);
               /* as the plugin asks at newFunctionWithName: (NVMTLAirNir.m nvmtl_air_nir_flags, no varyings), with a
                * version-9 NVK and the bindless heap with its typed dummies: [[color(n)]] inputs, arrays of textures
                * (round 8), argument buffers (round 9), a vertex function's post-tessellation form (round 10), null
                * textures (round 11) */
               struct nvmtl_air_nir_request req = { sizeof req, NVMTL_AIR_NIR_TEXT_IR | NVMTL_AIR_NIR_TG_DEFAULT |
                                                    NVMTL_AIR_NIR_REFLECT | NVMTL_AIR_NIR_COLOR_INPUTS |
                                                    NVMTL_AIR_NIR_TEXTURE_ARRAYS | NVMTL_AIR_NIR_HEAP |
                                                    NVMTL_AIR_NIR_ARGBUF | NVMTL_AIR_NIR_TYPED_DUMMIES |
                                                    (l > 0 ? NVMTL_AIR_NIR_TESS : 0) | NVMTL_AIR_NIR_MIN_LOD |
                                                    NVMTL_AIR_NIR_NULL_TEXTURES |
                                                    /* round 12: kept buffers the frontend is sure of (AIRSWEEP_NO_KEPT_SELF=1:
                                                     * always the translator's module, as before) */
                                                    (getenv("AIRSWEEP_NO_KEPT_SELF") ? 0 : NVMTL_AIR_NIR_KEPT_SELF) |
                                                    /* round 13: a fragment's [[stencil]] export emulated, as the plugin
                                                     * asks with a version-11 NVK */
                                                    (l > 0 ? NVMTL_AIR_NIR_STENCIL_EMU : 0) |
                                                    /* round 13: for the reflection only, a kernel's [[stage_in]]
                                                     * members (no layout at newFunctionWithName:) read 0 */
                                                    NVMTL_AIR_NIR_REFLECT_ONLY |
                                                    /* round 14: a sampled cube read by texel through the heap's read
                                                     * sampler, as the plugin asks with a version-12 NVK */
                                                    NVMTL_AIR_NIR_CUBE_READ |
                                                    /* round 20: writes at a level other than 0 through the level views,
                                                     * as the plugin asks with a version-13 NVK */
                                                    NVMTL_AIR_NIR_LEVEL_VIEWS |
                                                    /* round 19, AIRSWEEP_PLUGIN_FC=1: a line with only a path as the
                                                     * plugin asks a function made without constants (the request
                                                     * says it gives every constant: none), the translator's reflection
                                                     * of it without constants (nvmtl_reflect), as the plugin's */
                                                    (fcs || getenv("AIRSWEEP_PLUGIN_FC") ? NVMTL_AIR_NIR_FC_VALUES : 0) |
                                                    /* a kernel as the plugin's compute pipelines are made by default,
                                                     * without buffer robustness (AIRSWEEP_ROBUST_COMPUTE=1: with it) */
                                                    (l == 0 && !getenv("AIRSWEEP_ROBUST_COMPUTE") ? NVMTL_AIR_NIR_UNCHECKED : 0),
                                                    llvm_path, data, size, name, { 64, 1, 1 } };
               /* round 24, AIRSWEEP_TG_LEN=n: every [[threadgroup(i)]] argument n bytes long, as the plugin asks for a
                * threadgroup-memory variant at a dispatch (a void threadgroup pointer needs no typing then) */
               if (getenv("AIRSWEEP_TG_LEN"))
                  for (unsigned i = 0; i < NVMTL_AIR_NIR_MAX_BUFFERS; i++)
                     req.threadgroup_lengths[i] = (uint32_t)strtoul(getenv("AIRSWEEP_TG_LEN"), NULL, 0);
               if (fcs) {
                  req.fc_count = nfc;
                  req.fc_indices = fc_idx;
                  req.fc_sizes = fc_sz;
                  req.fc_payloads = fc_pay;
               }
               /* round 30: as the plugin asks a version-16 NVK, the descriptor retry's doubts decided by the frontend
                * (NVMTL_AIR_NIR2_OWN_DOUBTS; AIRSWEEP_NO_OWN_DOUBTS=1: round 29's request) */
               if ((req.flags & NVMTL_AIR_NIR_KEPT_SELF) && !getenv("AIRSWEEP_NO_OWN_DOUBTS"))
                  req.flags2 |= NVMTL_AIR_NIR2_OWN_DOUBTS;
               struct nvmtl_air_nir_result res = { sizeof res };
               /* round 29: the measure without the translator: the first answer decides the entry */
               if (ntx) {
                  int nst = to_nir(dev, &req, &res);
                  if (res.nir)
                     free_nir(res.nir);
                  /* round 30: a pointer into a kept buffer used as a value (NVMTL_AIR_NIR_RES_ADDRESSES): the plugin asks
                   * again with every buffer at its address (NVMTL_AIR_NIR_NO_ORACLE), not the translator: that answer
                   * decides the entry */
                  if (nst && (res.resource_flags & NVMTL_AIR_NIR_RES_ADDRESSES)) {
                     struct nvmtl_air_nir_request ar = req;
                     ar.flags |= NVMTL_AIR_NIR_NO_ORACLE;
                     free(res.reflection);
                     free(res.no_oracle);
                     memset(&res, 0, sizeof res);
                     res.size = sizeof res;
                     nst = to_nir(dev, &ar, &res);
                     if (res.nir)
                        free_nir(res.nir);
                  }
                  const bool nasked = (nst && res.descriptor_wanted) ||
                                      (!nst && (res.resource_flags & NVMTL_AIR_NIR_RES_NO_PIPELINE) && res.descriptor_wanted);
                  /* made without a reflection: newFunctionWithName: makes it with the translator (nvmtl_air_nir_lazy) */
                  /* a function that names visible functions or a table: the plugin defers it to its pipeline's link
                   * (nvmtl_needs_visible_link), whose linked text a sweep does not have: "deferred-link", not measured */
                  const bool nlink = nst && (strstr(res.message, "visible_function_table") || strstr(res.message, "MTL_VISIBLE_FN_REF") ||
                                             strstr(res.message, "intersection_function_table") ||
                                             (data && (strstr((const char *)data, "air.visible_function_reference") ||
                                                       strstr((const char *)data, "MTL_VISIBLE_FN_REF"))));
                  const char *entry = nasked ? "descriptor-retry" : nlink ? "deferred-link" : nst || !res.reflection ? "spirv" :
                                      (res.resource_flags & NVMTL_AIR_NIR_RES_REFLECT_ACCESS) ? "reflection" : "none";
                  clean(name);
                  clean(res.message);
                  clean(res.reflection_why);
                  printf("NTX\t%s\t%s\t%s\t%s\t", path, name, lists[l][1], entry);
                  if (nasked)
                     printf("buffers %#x indexed with data, not decided by the frontend: %s", res.descriptor_wanted,
                            res.message[0] ? res.message : "-");
                  else
                     printf("%s%s", nst ? res.message : !res.reflection ? "not reflected by the frontend: " : "",
                            nst ? "" : !res.reflection ? res.reflection_why : !strcmp(entry, "reflection") ? "REFLECT_ACCESS" : "-");
                  printf("\t%s\n", fcs_text[0] ? fcs_text : "-");   /* the constants as listed (a function's variant) */
                  free(res.reflection);
                  free(res.no_oracle);
                  alarm(0);
                  continue;
               }
               /* round 12, AIRSWEEP_TIME=1: the time of the first request, and of the descriptor retry (the translator's
                * module, its lowering and the second request) when one follows: "TIME<TAB>function<TAB>first ms<TAB>retry ms" */
               struct timespec t0, t1, t2;
               clock_gettime(CLOCK_MONOTONIC, &t0);
               int st = to_nir(dev, &req, &res);
               clock_gettime(CLOCK_MONOTONIC, &t1);
               t2 = t1;
               if (res.nir)
                  free_nir(res.nir);
               const bool render = l > 0;
               /* round 30: a pointer into a kept buffer used as a value (NVMTL_AIR_NIR_RES_ADDRESSES): the plugin asks again
                * with every buffer at its address (NVMTL_AIR_NIR_NO_ORACLE; with AIRSWEEP_NO_ORACLE=1 validated without an
                * oracle too), and that answer, its reflection included, is production's: "ADDR<TAB>file<TAB>function<TAB>
                * stage<TAB>status<TAB>PASS|FAIL|-<TAB>the report's checks<TAB>the translator's kept buffers (its lowered
                * module: the oracle) or ERR:why"; the RFL line that follows is the second answer's */
               if (st && (res.resource_flags & NVMTL_AIR_NIR_RES_ADDRESSES) && !getenv("AIRSWEEP_NO_OWN_DOUBTS")) {
                  struct nvmtl_air_nir_request ar = req;
                  ar.flags |= NVMTL_AIR_NIR_NO_ORACLE | (getenv("AIRSWEEP_NO_ORACLE") ? NVMTL_AIR_NIR_VALIDATE : 0);
                  free(res.reflection);
                  free(res.no_oracle);
                  memset(&res, 0, sizeof res);
                  res.size = sizeof res;
                  st = to_nir(dev, &ar, &res);
                  if (res.nir)
                     free_nir(res.nir);
                  const char *rep = res.no_oracle ? res.no_oracle : "";
                  const char *checks = strstr(rep, "\"checks\":");
                  char cbuf[96] = "-";
                  if (checks)
                     snprintf(cbuf, sizeof cbuf, "%.*s", (int)strcspn(checks, "}") + 1, checks);
                  uint32_t akept = 0, aguarded = 0;
                  uint8_t abits[32];
                  char ake[512] = { 0 };
                  const int ak = kept_buffers(data, lists[l][1], fc_idx, fc_sz, (const uint8_t *const *)fc_pay, fcs ? nfc : 0,
                                              &akept, abits, &aguarded, ake, sizeof ake);
                  clean(name);
                  clean(ake);
                  printf("ADDR\t%s\t%s\t%s\t%d\t%s\t%s\t", path, name, lists[l][1], st,
                         !st && (ar.flags & NVMTL_AIR_NIR_VALIDATE) ? (strstr(rep, "\"pass\":true") ? "PASS" : "FAIL") : "-", cbuf);
                  if (ak)
                     printf("ERR:%s\n", ake);
                  else
                     printf("%#x\n", akept);
               }
               /* round 13, AIRSWEEP_GL=1: a GL program's stage (its text names vs_uniform_buffer or fs_uniform_buffer at
                * a [[buffer(n)]]) asked again as the plugin asks for its GL uniform-buffer variant (NVMTL_AIR_NIR_GL_UNIFORM,
                * ALIGN4, no reflection): "GLU<TAB>file<TAB>function<TAB>stage<TAB>slot<TAB>OK extent|REFUSED message" */
               if (!st && render && getenv("AIRSWEEP_GL") && data) {
                  const char *want = l == 1 ? "!\"air.arg_name\", !\"vs_uniform_buffer\"" : "!\"air.arg_name\", !\"fs_uniform_buffer\"";
                  const char *at = strstr((const char *)data, want);
                  long slot = -1;
                  if (at) {
                     const char *line = at;
                     while (line > (const char *)data && line[-1] != '\n')
                        line--;
                     const char *li = strstr(line, "!\"air.location_index\", i32 ");
                     if (li && li < at)
                        slot = strtol(li + strlen("!\"air.location_index\", i32 "), NULL, 10);
                  }
                  if (slot >= 0 && slot < 32) {
                     struct nvmtl_air_nir_request gr = req;
                     gr.flags = (req.flags & ~(NVMTL_AIR_NIR_REFLECT | NVMTL_AIR_NIR_REFLECT_ONLY)) | NVMTL_AIR_NIR_GL_UNIFORM | NVMTL_AIR_NIR_ALIGN4;
                     gr.gl_uniform_buffer = (uint32_t)slot;
                     struct nvmtl_air_nir_result gres = { sizeof gres };
                     const int gst = to_nir(dev, &gr, &gres);
                     if (gres.nir)
                        free_nir(gres.nir);
                     clean(name);
                     clean(gres.message);
                     if (gst)
                        printf("GLU\t%s\t%s\t%s\t%ld\tREFUSED %s\n", path, name, lists[l][1], slot, gres.message);
                     else
                        printf("GLU\t%s\t%s\t%s\t%ld\tOK %u\n", path, name, lists[l][1], slot, gres.gl_uniform_extent);
                     free(gres.reflection);
                  }
               }
               /* round 12: kept buffers the frontend decided itself, against the translator's module as the plugin lowers
                * it: "KSELF<TAB>file<TAB>function<TAB>stage<TAB>frontend's<TAB>translator's (mask, then each kept one's
                * elem bits, guarded)<TAB>SAME|DIFFERENT|ERR:why" */
               if (!st && (res.resource_flags & NVMTL_AIR_NIR_RES_KEPT_SELF)) {
                  uint32_t kept = 0, guarded = 0;
                  uint8_t bits[32] = { 0 };
                  char ke[512] = { 0 };
                  const int k = kept_buffers(data, lists[l][1], fc_idx, fc_sz, (const uint8_t *const *)fc_pay, fcs ? nfc : 0,
                                             &kept, bits, &guarded, ke, sizeof ke);
                  bool same = !k && kept == res.descriptor_mask && !guarded && !res.descriptor_own;
                  for (unsigned b = 0; same && b < 32; b++)
                     same = !(kept >> b & 1) || bits[b] == 32;
                  /* round 30: the same buffers kept, some in the frontend's own element form (result.descriptor_own) where
                   * the translator's module has another: a class of its own ("FORM"), neither debt nor a bug */
                  bool form = !k && !same && kept == res.descriptor_mask && res.descriptor_own;
                  for (unsigned b = 0; form && b < 32; b++)
                     form = !(kept >> b & 1) || (res.descriptor_own >> b & 1) || (bits[b] == 32 && !(guarded >> b & 1));
                  clean(name);
                  clean(ke);
                  printf("KSELF\t%s\t%s\t%s\t%#x\t%#x", path, name, lists[l][1], res.descriptor_mask, kept);
                  for (unsigned b = 0; !k && b < 32; b++)
                     if (kept >> b & 1)
                        printf(" %u:%u", b, bits[b]);
                  printf(" g%#x", guarded);
                  if (res.descriptor_own)
                     printf(" own%#x", res.descriptor_own);
                  printf("\t%s%s\n", k ? "ERR:" : same ? "SAME" : form ? "FORM" : "DIFFERENT", k ? ke : "");
               }
               /* round 14: with NVMTL_AIR_NIR_REFLECT_ONLY a function refused only for want of its kept buffers is
                * reflected all the same (RES_NO_PIPELINE, descriptor_wanted written): the plugin's pipeline request
                * (no REFLECT_ONLY) is refused and asks again, as before; count it as asked */
               const bool asked = (st && res.descriptor_wanted) ||
                                  (!st && (res.resource_flags & NVMTL_AIR_NIR_RES_NO_PIPELINE) && res.descriptor_wanted);
               if (asked ||
                   (!st && render && getenv("AIRSWEEP_KEPT_ALL") && !(res.resource_flags & NVMTL_AIR_NIR_RES_KEPT_SELF))) {
                  const uint32_t wanted = asked ? res.descriptor_wanted : 0;
                  uint32_t kept = 0, guarded = 0;
                  uint8_t bits[32];
                  char ke[512] = { 0 };
                  const int k = kept_buffers(data, lists[l][1], fc_idx, fc_sz, (const uint8_t *const *)fc_pay, fcs ? nfc : 0,
                                             &kept, bits, &guarded, ke, sizeof ke);
                  clean(name);
                  clean(ke);
                  printf("DSC\t%s\t%s\t%s\t%#x\t", path, name, lists[l][1], wanted);
                  if (k)
                     printf("ERR:%s\t%d\n", ke, st);
                  /* round 26, AIRSWEEP_NO_ORACLE=1: a function refused for want of the buffers the translator keeps, whose
                   * lowered module is not made (no oracle), asked again in the experimental mode
                   * (NVMTL_AIR_NIR_NO_ORACLE: every buffer at its address, validated without an oracle):
                   * "NOC<TAB>file<TAB>function<TAB>stage<TAB>status<TAB>PASS|FAIL<TAB>the report's checks" */
                  if (k && asked && st && getenv("AIRSWEEP_NO_ORACLE")) {
                     struct nvmtl_air_nir_request nr = req;
                     /* round 29: with NVMTL_AIR_NIR_VALIDATE, the development's full validation (nir_validate after
                      * each stage), which the experimental mode alone no longer implies (production's run-time checks) */
                     nr.flags = (req.flags | NVMTL_AIR_NIR_NO_ORACLE | NVMTL_AIR_NIR_VALIDATE) & ~NVMTL_AIR_NIR_REFLECT_ONLY;
                     struct nvmtl_air_nir_result nres = { sizeof nres };
                     const int nst = to_nir(dev, &nr, &nres);
                     if (nres.nir)
                        free_nir(nres.nir);
                     const char *rep = nres.no_oracle ? nres.no_oracle : "";
                     const char *checks = strstr(rep, "\"checks\":");
                     char cbuf[96] = "-";
                     if (checks)
                        snprintf(cbuf, sizeof cbuf, "%.*s", (int)strcspn(checks, "}") + 1, checks);
                     clean(nres.message);
                     printf("NOC\t%s\t%s\t%s\t%d\t%s\t%s\t%s\n", path, name, lists[l][1], nst,
                            !nst && strstr(rep, "\"pass\":true") ? "PASS" : "FAIL", cbuf, nst ? nres.message : "-");
                     free(nres.reflection);
                     free(nres.no_oracle);
                  }
                  else if (!asked)
                     printf("%#x\t%d\n", kept, st);
                  else {
                     free(res.reflection);
                     req.flags = (req.flags | NVMTL_AIR_NIR_DESCRIPTORS) & ~NVMTL_AIR_NIR_REFLECT_ONLY;
                     req.descriptor_buffers = kept;
                     memcpy(req.descriptor_elem_bits, bits, sizeof req.descriptor_elem_bits);
                     req.descriptor_store_guarded = guarded;
                     memset(&res, 0, sizeof res);
                     res.size = sizeof res;
                     st = to_nir(dev, &req, &res);
                     if (res.nir)
                        free_nir(res.nir);
                     printf("%#x\t%d\n", kept, st);
                  }
                  clock_gettime(CLOCK_MONOTONIC, &t2);
               }
               if (getenv("AIRSWEEP_TIME"))
                  printf("TIME\t%s\t%.3f\t%.3f\n", name, (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6,
                         (t2.tv_sec - t1.tv_sec) * 1e3 + (t2.tv_nsec - t1.tv_nsec) / 1e6);
               uint8_t *j = NULL;
               size_t jn = 0;
               char e[512] = { 0 };
               int rc = fcs ? xrefl_fc(data, lists[l][1], fc_idx, fc_sz, fc_pay, nfc, &j, &jn, e, sizeof e)
                            : xrefl(data, lists[l][1], &j, &jn, e, sizeof e);
               clean(res.message);
               clean(res.reflection_why);
               clean(e);
               clean(name);
               /* round 24: a reflection whose buffer access the plugin takes from the translator
                * (NVMTL_AIR_NIR_RES_REFLECT_ACCESS) says so in the message field */
               printf("RFL\t%d\t%s\t%s\t%s\t%s\t", st, path, name, lists[l][1],
                      st || getenv("AIRSWEEP_MESSAGES") ? res.message :
                      res.reflection && (res.resource_flags & NVMTL_AIR_NIR_RES_REFLECT_ACCESS) ? "REFLECT_ACCESS" :
                      res.reflection ? "-" : res.reflection_why);
               if (res.reflection)
                  fwrite(res.reflection, 1, res.reflection_size, stdout);
               else
                  fputs("-", stdout);
               fputs("\t", stdout);
               if (rc == 0 && j) {
                  for (size_t q = 0; q < jn; q++)
                     putchar(j[q] == '\t' || j[q] == '\n' ? ' ' : j[q]);
               } else
                  printf("ERR:%s", e[0] ? e : "?");
               putchar('\n');
               free(res.reflection);
               if (j && xfree)
                  xfree(j, jn);
               alarm(0);
            }
            free(fns);
         }
         fflush(stdout);
         DisposeModule(mod);
         ContextDispose(ctx);
         free(data);
         continue;
      }
      Buf bc = WriteBitcode(mod);
      unsigned kernels = NamedMDCount(mod, "air.kernel");
      Val *nodes = calloc(kernels + 1, sizeof *nodes);
      NamedMDOps(mod, "air.kernel", nodes);
      for (unsigned k = 0; k < kernels; k++) {
         unsigned c = MDCount(nodes[k]);
         Val *ops = calloc(c + 1, sizeof *ops);
         MDOps(nodes[k], ops);
         if (!c || !ops[0] || !IsAFunction(ops[0])) {
            free(ops);
            continue;
         }
         size_t len = 0;
         const char *nm = ValueName(ops[0], &len);
         char name[512];
         snprintf(name, sizeof name, "%.*s", (int)len, nm ? nm : "");
         free(ops);
         if (only && strcmp(name, only))
            continue;
         /* arrays of textures by known index (an element chosen at run time needs the heap, which this layout has not) */
         struct nvmtl_air_nir_request req = { sizeof req, NVMTL_AIR_NIR_TEXTURE_ARRAYS, llvm_path, BufferStart(bc),
                                              BufferSize(bc), name, { 64, 1, 1 } };
         for (unsigned i = 0; i < NVMTL_AIR_NIR_MAX_BUFFERS; i++)
            req.threadgroup_lengths[i] = 1024;
         if (fcs) {
            req.flags |= NVMTL_AIR_NIR_FC_VALUES;
            req.fc_count = nfc;
            req.fc_indices = fc_idx;
            req.fc_sizes = fc_sz;
            req.fc_payloads = fc_pay;
         }
         struct nvmtl_air_nir_result res = { sizeof res };
         int st = to_nir(dev, &req, &res);
         clean(res.message);
         clean(name);
         if (st) {
            printf("REFUSED%d\t%s\t%s\t%s\n", st, path, name, res.message);
            continue;
         }
         VkDescriptorSetLayout sl;
         VkPipelineLayout layout = layout_for(dev, &res, &sl);
         NirInfo ni = { STYPE_NIR, NULL, res.nir };
         VkComputePipelineCreateInfo cpi = {
            VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &ni, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                       VK_NULL_HANDLE, "main", NULL },
            .layout = layout,
         };
         VkPipeline pipe;
         VkResult r = ccp(dev, VK_NULL_HANDLE, 1, &cpi, NULL, &pipe);
         free_nir(res.nir);
         dpl(dev, layout, NULL);
         ddsl(dev, sl, NULL);
         if (r != VK_SUCCESS) {
            printf("PIPELINE%d\t%s\t%s\t%s\n", r, path, name, res.message);
            continue;
         }
         dp(dev, pipe, NULL);
         printf("OK\t%s\t%s\t%s\n", path, name, res.message);
      }
      fflush(stdout);
      free(nodes);
      DisposeBuffer(bc);
      DisposeModule(mod);
      ContextDispose(ctx);
      free(data);
   }
   fclose(list);
   dd(dev, NULL);
   return 0;
}
